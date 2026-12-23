"""
Thread-safe Backend Bridge exposing STM32 Serial I/O, DSP Filtering, PC & MCU SpO2 Comparison,
Simulator, and Native CSV/PNG Export to the WebView2 UI.
"""

from __future__ import annotations

import base64
import csv
import datetime
import threading
import time
from collections import deque
from typing import Any, Deque, Dict, List, Optional

import numpy as np

from .dsp_engine import FilterConfig, PPGDspEngine
from .serial_manager import PPGSample, SerialConfig, SerialWorker, list_serial_ports
from .simulator import MAX30102Simulator, SimulatorParams


class HostBridgeApi:
    """JS-callable API exposed via pywebview."""

    def __init__(self) -> None:
        self._window = None
        self._lock = threading.Lock()
        self._dsp = PPGDspEngine()
        self._filter_cfg = FilterConfig()
        self._sim = MAX30102Simulator(SimulatorParams())
        self._serial_worker: Optional[SerialWorker] = None

        self._connected = False
        self._status_text = "待机中"
        self._last_error = ""
        self._sim_active = False
        self._sim_thread: Optional[threading.Thread] = None
        self._paused = False
        self._window_sec = 6.0

        # Rolling sample buffers
        self._red_buf: Deque[float] = deque(maxlen=4000)
        self._ir_buf: Deque[float] = deque(maxlen=4000)
        # Export log tuples: (ts, red, ir, mcu_hr, mcu_hr_v, mcu_spo2, mcu_spo2_v, mcu_finger)
        self._export_log: Deque[tuple] = deque(maxlen=36000)
        self._rate_times: Deque[float] = deque(maxlen=200)
        self._latest_raw_text = "等待 STM32 串口数据..."
        self._total_frames = 0

        # Latest STM32 MCU telemetry & diagnostics
        self._mcu_hr: Optional[int] = None
        self._mcu_hr_valid: Optional[bool] = None
        self._mcu_spo2: Optional[int] = None
        self._mcu_spo2_valid: Optional[bool] = None
        self._mcu_finger: Optional[bool] = None
        self._mcu_warmup: bool = False
        self._part_id: Optional[str] = None
        self._mcu_alert: str = ""
        self._mcu_alert_ts: float = 0.0

        # Trend buffers
        self._trend_start_t: Optional[float] = None
        self._trend_t: Deque[float] = deque(maxlen=600)
        self._trend_spo2_nl: Deque[float] = deque(maxlen=600)
        self._trend_spo2_lin: Deque[float] = deque(maxlen=600)
        self._trend_hr: Deque[float] = deque(maxlen=600)
        self._last_trend_push = 0.0

        # Console ring buffer
        self._console_logs: Deque[Dict[str, str]] = deque(maxlen=300)
        self._log_seq = 0

    def attach_window(self, window: Any) -> None:
        self._window = window

    def shutdown(self) -> None:
        self._sim_active = False
        if self._serial_worker and self._serial_worker.is_alive():
            self._serial_worker.stop()
            self._serial_worker.join(timeout=1.2)

    # -------------------------------------------------------------------------
    # Serial Port APIs
    # -------------------------------------------------------------------------
    def list_ports(self) -> List[Dict[str, str]]:
        return [{"device": dev, "label": lbl} for dev, lbl in list_serial_ports()]

    def connect_serial(self, params: Dict[str, Any]) -> Dict[str, Any]:
        port = str(params.get("port", "")).strip()
        if not port:
            return {"ok": False, "error": "请先选择 STM32 连接的串口（如 COM3 / COM6）"}

        self.stop_simulation()
        self.disconnect_serial()
        self.clear_data()

        cfg = SerialConfig(
            port=port,
            baudrate=int(params.get("baudrate", 115200)),
            databits=int(params.get("databits", 8)),
            parity=str(params.get("parity", "N")),
            stopbits=float(params.get("stopbits", 1.0)),
            protocol=str(params.get("protocol", "auto")),
            swap_red_ir=bool(params.get("swap_red_ir", False)),
        )
        self._last_error = ""
        worker = SerialWorker(
            config=cfg,
            on_samples=self._on_samples,
            on_log=self._append_log,
            on_state=self._on_serial_state,
            on_error=self._on_serial_error,
            on_diag=self._on_stm32_diag,
        )
        self._serial_worker = worker
        worker.start()
        time.sleep(0.18)
        if not self._connected and self._last_error:
            return {"ok": False, "error": self._last_error}
        return {"ok": True}

    def disconnect_serial(self) -> Dict[str, Any]:
        worker = self._serial_worker
        if worker and worker.is_alive():
            worker.stop()
            worker.join(timeout=1.2)
        self._serial_worker = None
        self._connected = False
        if not self._sim_active:
            self._status_text = "待机中"
        return {"ok": True}

    def send_tx(self, text: str, is_hex: bool = False) -> Dict[str, Any]:
        worker = self._serial_worker
        if not (worker and worker.is_alive() and self._connected):
            self._append_log("SYS", f"未连接串口，未能发送: {text.strip()}")
            return {"ok": False, "error": "当前未连接真实串口"}

        raw = text.strip()
        if not raw:
            return {"ok": False, "error": "发送内容为空"}

        if is_hex:
            try:
                payload = bytes.fromhex(raw.replace(" ", ""))
            except ValueError:
                self._append_log("SYS", f"HEX 格式错误: {raw}")
                return {"ok": False, "error": "HEX 格式错误"}
        else:
            payload = (raw + "\r\n").encode("utf-8")

        worker.queue_tx(payload)
        return {"ok": True}

    def update_serial_options(self, protocol: str, swap_red_ir: bool) -> Dict[str, Any]:
        if self._serial_worker:
            self._serial_worker.set_protocol(protocol)
            self._serial_worker.set_swap_red_ir(bool(swap_red_ir))
        return {"ok": True}

    # -------------------------------------------------------------------------
    # Simulation APIs
    # -------------------------------------------------------------------------
    def start_simulation(self) -> Dict[str, Any]:
        self.disconnect_serial()
        self.clear_data()
        with self._lock:
            self._sim_active = True
            self._status_text = "仿真演示"
            self._part_id = "0x15"
            self._sim.params.sample_rate_hz = self._filter_cfg.sample_rate_hz
        self._append_log("SYS", "已启动 STM32 + MAX30102 协议仿真器 (100 Hz · PartID=0x15)")

        def _sim_loop() -> None:
            dt_tick = 0.04
            while self._sim_active:
                t0 = time.perf_counter()
                n_s = max(1, int(round(self._sim.params.sample_rate_hz * dt_tick)))
                samples = self._sim.step(n_s)
                self._on_samples(samples)
                elapsed = time.perf_counter() - t0
                time.sleep(max(0.005, dt_tick - elapsed))

        self._sim_thread = threading.Thread(target=_sim_loop, daemon=True)
        self._sim_thread.start()
        return {"ok": True}

    def stop_simulation(self) -> Dict[str, Any]:
        was_active = self._sim_active
        self._sim_active = False
        if self._sim_thread and self._sim_thread.is_alive():
            self._sim_thread.join(timeout=0.4)
        self._sim_thread = None
        if was_active:
            if not self._connected:
                self._status_text = "待机中"
            self._append_log("SYS", "仿真演示已停止")
        return {"ok": True}

    def set_sim_params(self, params: Dict[str, Any]) -> Dict[str, Any]:
        p = self._sim.params
        if "heart_rate_bpm" in params:
            p.heart_rate_bpm = float(params["heart_rate_bpm"])
        if "target_spo2" in params:
            p.target_spo2 = float(params["target_spo2"])
        if "noise_50hz_amp" in params:
            p.noise_50hz_amp = float(params["noise_50hz_amp"])
        if "white_noise_amp" in params:
            p.white_noise_amp = float(params["white_noise_amp"])
        if "baseline_wander_amp" in params:
            p.baseline_wander_amp = float(params["baseline_wander_amp"])
        if "finger_present" in params:
            p.finger_present = bool(params["finger_present"])
        return {"ok": True}

    # -------------------------------------------------------------------------
    # DSP & View Settings
    # -------------------------------------------------------------------------
    def set_filter_config(self, cfg: Dict[str, Any]) -> Dict[str, Any]:
        with self._lock:
            c = self._filter_cfg
            for k in (
                "enabled",
                "bandpass_enabled",
                "notch_enabled",
                "savgol_enabled",
                "remove_dc",
                "invert_ppg",
            ):
                if k in cfg:
                    setattr(c, k, bool(cfg[k]))
            for k in ("lowcut_hz", "highcut_hz", "sample_rate_hz", "lin_offset", "lin_slope"):
                if k in cfg:
                    setattr(c, k, float(cfg[k]))
            if "filter_order" in cfg:
                c.filter_order = int(cfg["filter_order"])
            if "window_sec" in cfg:
                self._window_sec = max(2.0, min(15.0, float(cfg["window_sec"])))
            self._sim.params.sample_rate_hz = c.sample_rate_hz
        return {"ok": True}

    def set_paused(self, paused: bool) -> Dict[str, Any]:
        self._paused = bool(paused)
        return {"ok": True, "paused": self._paused}

    def clear_data(self) -> Dict[str, Any]:
        with self._lock:
            self._red_buf.clear()
            self._ir_buf.clear()
            self._export_log.clear()
            self._rate_times.clear()
            self._trend_t.clear()
            self._trend_spo2_nl.clear()
            self._trend_spo2_lin.clear()
            self._trend_hr.clear()
            self._trend_start_t = None
            self._total_frames = 0
            self._latest_raw_text = "等待 STM32 串口数据..."
            self._mcu_hr = None
            self._mcu_hr_valid = None
            self._mcu_spo2 = None
            self._mcu_spo2_valid = None
            self._mcu_finger = None
            self._mcu_warmup = False
            self._mcu_alert = ""
            self._part_id = None
            self._dsp.reset_smoothing()
        return {"ok": True}

    def clear_logs(self) -> Dict[str, Any]:
        with self._lock:
            self._console_logs.clear()
        return {"ok": True}

    # -------------------------------------------------------------------------
    # High-Frequency Telemetry Snapshot
    # -------------------------------------------------------------------------
    def get_frame(self, active_view: str = "ppg", want_raw: bool = True, last_log_seq: int = 0) -> Dict[str, Any]:
        now = time.perf_counter()
        with self._lock:
            win_sec = self._window_sec
            cfg_copy = FilterConfig(**self._filter_cfg.__dict__)
            win_samples = max(60, int(round(win_sec * cfg_copy.sample_rate_hz)))
            red_arr = np.fromiter(self._red_buf, dtype=np.float64)[-win_samples:] if self._red_buf else np.array([])
            ir_arr = np.fromiter(self._ir_buf, dtype=np.float64)[-win_samples:] if self._ir_buf else np.array([])
            raw_text = self._latest_raw_text
            total_frames = self._total_frames
            rate_times = list(self._rate_times)
            connected = self._connected
            sim_active = self._sim_active
            status_text = self._status_text
            new_logs = [entry for entry in self._console_logs if entry["seq"] > last_log_seq]
            cur_log_seq = self._log_seq
            paused = self._paused

            mcu_hr_ok = (
                bool(self._mcu_hr_valid)
                and self._mcu_hr is not None
                and 40 <= self._mcu_hr <= 200
            )
            mcu_spo2_ok = (
                bool(self._mcu_spo2_valid)
                and self._mcu_spo2 is not None
                and 90 <= self._mcu_spo2 <= 100
            )
            mcu_state = {
                "hr": self._mcu_hr if mcu_hr_ok else None,
                "hr_valid": mcu_hr_ok,
                "spo2": self._mcu_spo2 if mcu_spo2_ok else None,
                "spo2_valid": mcu_spo2_ok,
                "finger": self._mcu_finger,
                "warmup": self._mcu_warmup,
                "part_id": self._part_id,
                "alert": self._mcu_alert if (now - self._mcu_alert_ts < 4.0) else "",
            }

        fps_hz = 0.0
        if len(rate_times) >= 5:
            dt = rate_times[-1] - rate_times[0]
            if dt > 0.05:
                fps_hz = (len(rate_times) - 1) / dt
        if not rate_times or (now - rate_times[-1]) > 1.5:
            fps_hz = 0.0

        batch = self._dsp.process_window(
            red_buf=red_arr,
            ir_buf=ir_arr,
            cfg=cfg_copy,
            mcu_finger=mcu_state["finger"],
        )
        m = batch.metrics

        if (
            not paused
            and m.finger_detected
            and m.spo2_nonlinear is not None
            and m.heart_rate_bpm is not None
            and 90.0 <= m.spo2_nonlinear <= 100.0
            and 40.0 <= m.heart_rate_bpm <= 200.0
            and (now - self._last_trend_push >= 0.5)
        ):
            with self._lock:
                if self._trend_start_t is None:
                    self._trend_start_t = now
                self._trend_t.append(round(now - self._trend_start_t, 1))
                self._trend_spo2_nl.append(round(m.spo2_nonlinear, 2))
                self._trend_spo2_lin.append(
                    round(m.spo2_linear if m.spo2_linear is not None else m.spo2_nonlinear, 2)
                )
                self._trend_hr.append(round(m.heart_rate_bpm, 1))
                self._last_trend_push = now

        resp: Dict[str, Any] = {
            "mode": "connected" if connected else ("sim" if sim_active else "idle"),
            "status_text": status_text,
            "paused": paused,
            "window_sec": win_sec,
            "fps_hz": round(fps_hz, 1),
            "total_frames": total_frames,
            "raw_text": raw_text,
            "log_seq": cur_log_seq,
            "logs": new_logs,
            "mcu": mcu_state,
            "metrics": {
                "spo2_nl": None if m.spo2_nonlinear is None else round(m.spo2_nonlinear, 2),
                "spo2_lin": None if m.spo2_linear is None else round(m.spo2_linear, 2),
                "hr": None if m.heart_rate_bpm is None else round(m.heart_rate_bpm, 1),
                "ratio_r": None if m.ratio_r is None else round(m.ratio_r, 4),
                "pi": None if m.perfusion_index_pct is None else round(m.perfusion_index_pct, 2),
                "finger": m.finger_detected,
                "sqi_label": m.signal_quality,
                "sqi_score": round(m.sqi_score, 1),
                "red_dc": round(m.red_dc, 0),
                "red_ac": round(m.red_ac, 0),
                "ir_dc": round(m.ir_dc, 0),
                "ir_ac": round(m.ir_ac, 0),
            },
        }

        if active_view == "ppg":
            resp["ppg"] = {
                "t": np.round(batch.time_s, 3).tolist(),
                "red_filt": np.round(batch.red_filt_disp, 1).tolist(),
                "ir_filt": np.round(batch.ir_filt_disp, 1).tolist(),
                "red_raw": np.round(batch.red_raw_disp, 1).tolist() if want_raw else [],
                "ir_raw": np.round(batch.ir_raw_disp, 1).tolist() if want_raw else [],
                "peaks": batch.ir_peak_indices.tolist(),
            }
        elif active_view == "fft":
            resp["fft"] = {
                "freqs": np.round(batch.fft_freqs, 2).tolist(),
                "raw_db": np.round(batch.fft_raw_db, 1).tolist(),
                "filt_db": np.round(batch.fft_filt_db, 1).tolist(),
                "lowcut": cfg_copy.lowcut_hz,
                "highcut": cfg_copy.highcut_hz,
            }
        elif active_view == "trend":
            with self._lock:
                resp["trend"] = {
                    "t": list(self._trend_t),
                    "spo2_nl": list(self._trend_spo2_nl),
                    "spo2_lin": list(self._trend_spo2_lin),
                    "hr": list(self._trend_hr),
                }

        return resp

    # -------------------------------------------------------------------------
    # Native File Export (CSV & PNG Screenshot)
    # -------------------------------------------------------------------------
    def export_csv(self) -> Dict[str, Any]:
        with self._lock:
            rows = list(self._export_log)
            cfg_copy = FilterConfig(**self._filter_cfg.__dict__)

        if not rows:
            return {"ok": False, "error": "当前缓冲区暂无可导出的 PPG 数据"}

        import webview

        default_name = f"MAX30102_PPG_{datetime.datetime.now().strftime('%Y%m%d_%H%M%S')}.csv"
        save_path = self._window.create_file_dialog(
            webview.FileDialog.SAVE,
            save_filename=default_name,
            file_types=("CSV 数据文件 (*.csv)",),
        )
        if not save_path:
            return {"ok": False, "cancelled": True}
        if isinstance(save_path, (list, tuple)):
            save_path = save_path[0]

        t0 = rows[0][0]
        red_arr = np.array([r[1] for r in rows], dtype=np.float64)
        ir_arr = np.array([r[2] for r in rows], dtype=np.float64)
        batch = self._dsp.process_window(red_arr, ir_arr, cfg_copy, update_state=False)

        try:
            with open(save_path, "w", newline="", encoding="utf-8-sig") as f:
                writer = csv.writer(f)
                writer.writerow([
                    "Time_s", "RED_Raw", "IR_Raw", "RED_Filtered", "IR_Filtered",
                    "MCU_HR", "MCU_HR_Valid", "MCU_SpO2", "MCU_SpO2_Valid", "MCU_Finger",
                ])
                for i, (ts, r_raw, i_raw, m_hr, m_hrv, m_sp, m_spv, m_fg) in enumerate(rows):
                    writer.writerow([
                        f"{ts - t0:.4f}",
                        f"{r_raw:.0f}",
                        f"{i_raw:.0f}",
                        f"{batch.red_filt_disp[i]:.2f}",
                        f"{batch.ir_filt_disp[i]:.2f}",
                        "" if m_hr is None else m_hr,
                        "" if m_hrv is None else int(m_hrv),
                        "" if m_sp is None else m_sp,
                        "" if m_spv is None else int(m_spv),
                        "" if m_fg is None else int(m_fg),
                    ])
            return {"ok": True, "path": save_path, "count": len(rows)}
        except Exception as exc:
            return {"ok": False, "error": str(exc)}

    def save_png_dataurl(self, data_url: str) -> Dict[str, Any]:
        import webview

        default_name = f"OxyPulse_Wave_{datetime.datetime.now().strftime('%Y%m%d_%H%M%S')}.png"
        save_path = self._window.create_file_dialog(
            webview.FileDialog.SAVE,
            save_filename=default_name,
            file_types=("PNG 图片 (*.png)",),
        )
        if not save_path:
            return {"ok": False, "cancelled": True}
        if isinstance(save_path, (list, tuple)):
            save_path = save_path[0]

        try:
            _, b64 = data_url.split(",", 1)
            with open(save_path, "wb") as f:
                f.write(base64.b64decode(b64))
            return {"ok": True, "path": save_path}
        except Exception as exc:
            return {"ok": False, "error": str(exc)}

    # -------------------------------------------------------------------------
    # Internal Callbacks
    # -------------------------------------------------------------------------
    def _on_samples(self, samples: List[PPGSample]) -> None:
        if self._paused or not samples:
            return
        now = time.perf_counter()
        log_line: Optional[str] = None
        with self._lock:
            for s in samples:
                self._red_buf.append(s.red)
                self._ir_buf.append(s.ir)
                self._export_log.append((
                    s.timestamp, s.red, s.ir,
                    s.mcu_hr, s.mcu_hr_valid, s.mcu_spo2, s.mcu_spo2_valid, s.mcu_finger,
                ))
                self._latest_raw_text = s.raw_text
                self._total_frames += 1
                self._rate_times.append(now)

                self._mcu_warmup = s.is_warmup
                if not s.is_warmup:
                    if s.mcu_hr is not None:
                        self._mcu_hr = s.mcu_hr
                    if s.mcu_hr_valid is not None:
                        self._mcu_hr_valid = s.mcu_hr_valid
                    if s.mcu_spo2 is not None:
                        self._mcu_spo2 = s.mcu_spo2
                    if s.mcu_spo2_valid is not None:
                        self._mcu_spo2_valid = s.mcu_spo2_valid
                    if s.mcu_finger is not None:
                        self._mcu_finger = s.mcu_finger
            if self._total_frames % 50 < len(samples):
                log_line = samples[-1].raw_text

        if log_line is not None:
            self._append_log("RX", log_line)

    def _on_stm32_diag(self, ev_type: str, payload: str) -> None:
        with self._lock:
            if ev_type == "part_id":
                self._part_id = payload
            elif ev_type == "err_i2c":
                self._mcu_alert = "I2C / INT 通信超时"
                self._mcu_alert_ts = time.perf_counter()
            elif ev_type == "warn_partid":
                self._mcu_alert = "PartID 异常（非 0x15）"
                self._mcu_alert_ts = time.perf_counter()
            elif ev_type == "warn_finger":
                self._mcu_finger = False

    def _append_log(self, direction: str, text: str) -> None:
        ts = datetime.datetime.now().strftime("%H:%M:%S.%f")[:-3]
        with self._lock:
            self._log_seq += 1
            self._console_logs.append(
                {"seq": self._log_seq, "ts": ts, "dir": direction, "text": text}
            )

    def _on_serial_state(self, connected: bool, message: str) -> None:
        with self._lock:
            self._connected = connected
            if connected or not self._sim_active:
                self._status_text = message

    def _on_serial_error(self, err: str) -> None:
        self._last_error = err
        self._append_log("ERR", err)
