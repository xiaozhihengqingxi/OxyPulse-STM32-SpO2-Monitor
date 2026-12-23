"""
MAX30102 PPG Signal Processing & SpO2 / Heart-Rate Detection Engine.

Tailored to work alongside the STM32F103C8T6 + MAX30102 firmware (100 Hz, 18-bit RED & IR):
  1. Configurable medical-grade filtering pipeline:
     - 50 Hz IIR Notch filter for power-line / indoor light flicker suppression
     - Zero-phase Butterworth Bandpass filter (0.5 - 5.0 Hz)
     - Savitzky-Golay smoothing preserving systolic peak & dicrotic notch morphology
  2. Robust dual-method HR & Beer-Lambert SpO2 estimation:
     - Time-domain systolic peak RR inlier estimation cross-checked with normalized autocorrelation
     - Strict physiological display bounds: HR in [40, 200] BPM, SpO2 in [90, 100] %
     - Commercial-oximeter temporal stabilizer: finger-settling gate, rolling median,
       jump confirmation, time-constant EMA, slew-rate limiter, Schmitt hysteresis,
       and brief motion-artifact hold.
  3. Real-time FFT spectrum for filter verification.
"""

from __future__ import annotations

import math
import time
from collections import deque
from dataclasses import dataclass
from typing import Deque, Optional, Tuple

import numpy as np
from scipy import signal

HR_MIN_BPM = 40.0
HR_MAX_BPM = 200.0
SPO2_MIN_PCT = 90.0
SPO2_MAX_PCT = 100.0


@dataclass
class FilterConfig:
    enabled: bool = True
    bandpass_enabled: bool = True
    lowcut_hz: float = 0.5
    highcut_hz: float = 5.0
    filter_order: int = 3
    notch_enabled: bool = True
    notch_freq_hz: float = 50.0
    notch_q: float = 30.0
    savgol_enabled: bool = True
    savgol_window: int = 11
    savgol_polyorder: int = 3
    remove_dc: bool = False
    invert_ppg: bool = False
    sample_rate_hz: float = 100.0
    # Calibration constants for Linear SpO2 = lin_offset - lin_slope * R
    lin_offset: float = 110.0
    lin_slope: float = 25.0


@dataclass
class VitalMetrics:
    spo2_nonlinear: Optional[float] = None
    spo2_linear: Optional[float] = None
    heart_rate_bpm: Optional[float] = None
    ratio_r: Optional[float] = None
    perfusion_index_pct: Optional[float] = None
    finger_detected: bool = False
    signal_quality: str = "等待信号"
    sqi_score: float = 0.0
    red_dc: float = 0.0
    red_ac: float = 0.0
    ir_dc: float = 0.0
    ir_ac: float = 0.0


@dataclass
class ProcessedBatch:
    time_s: np.ndarray
    red_raw_disp: np.ndarray
    ir_raw_disp: np.ndarray
    red_filt_disp: np.ndarray
    ir_filt_disp: np.ndarray
    ir_peak_indices: np.ndarray
    metrics: VitalMetrics
    fft_freqs: np.ndarray
    fft_raw_db: np.ndarray
    fft_filt_db: np.ndarray


class _VitalStabilizer:
    """
    Commercial pulse-oximeter style time-based vital tracker.

    Completely decoupled from UI polling FPS:
      - Samples instantaneous readings on a fixed cadence (~4 Hz)
      - Acquires initial lock only after consecutive readings agree within lock_spread
      - Rejects transient spikes (> jump_thresh) unless sustained for jump_confirm_sec
      - Combines rolling median + exponential smoothing (tau_sec) + slew-rate clamp
      - Applies Schmitt display hysteresis to eliminate ±1 digit flicker
      - Holds last locked value briefly during motion artifacts (hold_sec)
    """

    def __init__(
        self,
        vmin: float,
        vmax: float,
        lock_count: int,
        lock_spread: float,
        jump_thresh: float,
        jump_confirm_sec: float,
        tau_sec: float,
        max_rate_per_sec: float,
        hysteresis: float,
        quant_step: float,
        hold_sec: float = 6.0,
        hist_maxlen: int = 12,
        sample_interval: float = 0.25,
    ) -> None:
        self.vmin = vmin
        self.vmax = vmax
        self.lock_count = lock_count
        self.lock_spread = lock_spread
        self.jump_thresh = jump_thresh
        self.jump_confirm_sec = jump_confirm_sec
        self.tau_sec = tau_sec
        self.max_rate_per_sec = max_rate_per_sec
        self.hysteresis = hysteresis
        self.quant_step = quant_step
        self.hold_sec = hold_sec
        self.sample_interval = sample_interval

        self._hist: Deque[float] = deque(maxlen=hist_maxlen)
        self._locked: bool = False
        self._ema: Optional[float] = None
        self._disp: Optional[float] = None
        self._last_tick: Optional[float] = None
        self._last_valid_ts: Optional[float] = None
        self._jump_since: Optional[float] = None

    @property
    def locked(self) -> bool:
        return self._locked

    @property
    def value(self) -> Optional[float]:
        if not self._locked or self._disp is None:
            return None
        return float(np.clip(self._disp, self.vmin, self.vmax))

    def reset(self) -> None:
        self._hist.clear()
        self._locked = False
        self._ema = None
        self._disp = None
        self._last_tick = None
        self._last_valid_ts = None
        self._jump_since = None

    def update(self, raw_val: Optional[float], now: float, allow_update: bool = True) -> Optional[float]:
        if not allow_update:
            return self.value

        # Throttle filter updates so 25 FPS UI polling does not collapse filter time constants
        if self._last_tick is not None and (now - self._last_tick) < self.sample_interval:
            return self.value

        dt = self.sample_interval if self._last_tick is None else min(1.5, max(0.05, now - self._last_tick))
        self._last_tick = now

        valid = raw_val is not None and math.isfinite(raw_val) and (self.vmin <= raw_val <= self.vmax)
        if not valid:
            if self._locked and self._last_valid_ts is not None:
                if (now - self._last_valid_ts) > self.hold_sec:
                    self.reset()
            return self.value

        val = float(raw_val)
        self._last_valid_ts = now

        # Stage 1: Acquisition lock phase
        if not self._locked:
            self._hist.append(val)
            if len(self._hist) >= self.lock_count:
                arr = np.sort(np.fromiter(self._hist, dtype=np.float64))
                if len(arr) >= 6:
                    # Trimmed interquartile spread resists a single outlier during startup
                    spread = float(arr[-2] - arr[1])
                else:
                    spread = float(arr[-1] - arr[0])
                if spread <= self.lock_spread:
                    med = float(np.median(arr))
                    self._hist.clear()
                    for _ in range(self._hist.maxlen or 8):
                        self._hist.append(med)
                    self._ema = med
                    self._disp = round(med / self.quant_step) * self.quant_step
                    self._locked = True
                    self._jump_since = None
            return self.value

        # Stage 2: Locked steady tracking
        # Compare incoming value against history median (so an in-progress slew glide never re-triggers jump lock!)
        assert self._ema is not None and self._disp is not None
        cur_med = float(np.median(np.fromiter(self._hist, dtype=np.float64)))
        if abs(val - cur_med) > self.jump_thresh:
            if self._jump_since is None:
                self._jump_since = now
            if (now - self._jump_since) >= self.jump_confirm_sec:
                # Genuine sustained physiological shift confirmed -> re-center median window
                self._jump_since = None
                for _ in range(max(4, (self._hist.maxlen or 8) * 2 // 3)):
                    self._hist.append(val)
        else:
            self._jump_since = None
            self._hist.append(val)

        med = float(np.median(np.fromiter(self._hist, dtype=np.float64)))
        alpha = 1.0 - math.exp(-dt / max(0.2, self.tau_sec))
        delta = alpha * (med - self._ema)
        max_step = self.max_rate_per_sec * dt
        delta = max(-max_step, min(max_step, delta))
        self._ema = float(np.clip(self._ema + delta, self.vmin, self.vmax))

        # Schmitt display hysteresis to prevent boundary digit flicker
        if abs(self._ema - self._disp) >= self.hysteresis:
            self._disp = round(self._ema / self.quant_step) * self.quant_step
            self._disp = float(np.clip(self._disp, self.vmin, self.vmax))

        return self.value


class PPGDspEngine:
    """Windowed + medical-grade stabilized physiological DSP processor for MAX30102 streams."""

    def __init__(self) -> None:
        self._hr_tracker = _VitalStabilizer(
            vmin=HR_MIN_BPM,
            vmax=HR_MAX_BPM,
            lock_count=4,
            lock_spread=12.0,
            jump_thresh=16.0,
            jump_confirm_sec=2.5,
            tau_sec=3.0,
            max_rate_per_sec=2.5,
            hysteresis=0.68,
            quant_step=1.0,
            hold_sec=6.0,
            hist_maxlen=12,
            sample_interval=0.25,
        )
        self._spo2_nl_tracker = _VitalStabilizer(
            vmin=SPO2_MIN_PCT,
            vmax=SPO2_MAX_PCT,
            lock_count=4,
            lock_spread=2.2,
            jump_thresh=2.5,
            jump_confirm_sec=2.5,
            tau_sec=4.0,
            max_rate_per_sec=0.6,
            hysteresis=0.14,
            quant_step=0.1,
            hold_sec=6.0,
            hist_maxlen=12,
            sample_interval=0.25,
        )
        self._spo2_lin_tracker = _VitalStabilizer(
            vmin=SPO2_MIN_PCT,
            vmax=SPO2_MAX_PCT,
            lock_count=4,
            lock_spread=2.5,
            jump_thresh=3.0,
            jump_confirm_sec=2.5,
            tau_sec=4.0,
            max_rate_per_sec=0.6,
            hysteresis=0.14,
            quant_step=0.1,
            hold_sec=6.0,
            hist_maxlen=12,
            sample_interval=0.25,
        )
        self._ema_r: Optional[float] = None
        self._ema_pi: Optional[float] = None
        self._last_aux_ts: Optional[float] = None

        # Finger contact & polarity hysteresis state
        self._finger_since: Optional[float] = None
        self._finger_lost_since: Optional[float] = None
        self._polarity_sign: float = -1.0

    def reset_smoothing(self) -> None:
        self._hr_tracker.reset()
        self._spo2_nl_tracker.reset()
        self._spo2_lin_tracker.reset()
        self._ema_r = None
        self._ema_pi = None
        self._last_aux_ts = None
        self._finger_since = None
        self._finger_lost_since = None
        self._polarity_sign = -1.0

    def _apply_filters(self, x: np.ndarray, cfg: FilterConfig) -> Tuple[np.ndarray, np.ndarray]:
        n = len(x)
        if n < 20:
            dc = float(np.mean(x)) if n > 0 else 0.0
            ac = x - dc
            return ac, (ac if cfg.remove_dc else x.copy())

        fs = max(10.0, float(cfg.sample_rate_hz))
        nyq = 0.5 * fs
        dc_mean = float(np.mean(x))
        work = x.astype(np.float64) - dc_mean

        ac_for_algo = self._run_filter_chain(work, fs, nyq, cfg, force_all=False)
        if not cfg.enabled:
            disp_sig = work if cfg.remove_dc else x.astype(np.float64).copy()
            ac_clean = self._run_filter_chain(work, fs, nyq, cfg, force_all=True)
            return ac_clean, disp_sig

        disp_sig = ac_for_algo if cfg.remove_dc else (ac_for_algo + dc_mean)
        return ac_for_algo, disp_sig

    def _run_filter_chain(
        self,
        work: np.ndarray,
        fs: float,
        nyq: float,
        cfg: FilterConfig,
        force_all: bool = False,
    ) -> np.ndarray:
        n = len(work)
        y = work.copy()

        if n >= 16:
            y = signal.detrend(y, type="linear")

        if (force_all or cfg.notch_enabled) and cfg.notch_freq_hz < nyq * 0.92 and n > 24:
            try:
                w0 = cfg.notch_freq_hz / nyq
                b_notch, a_notch = signal.iirnotch(w0, max(5.0, float(cfg.notch_q)))
                padlen = min(3 * max(len(a_notch), len(b_notch)), n - 2)
                if padlen > 0:
                    y = signal.filtfilt(b_notch, a_notch, y, padlen=padlen)
            except ValueError:
                pass

        if (force_all or cfg.bandpass_enabled) and n > 30:
            low = max(0.15, min(float(cfg.lowcut_hz), nyq * 0.45))
            high = max(low + 0.5, min(float(cfg.highcut_hz), nyq * 0.90))
            order = max(1, min(6, int(cfg.filter_order)))
            try:
                sos = signal.butter(order, [low / nyq, high / nyq], btype="bandpass", output="sos")
                padlen = min(3 * (2 * len(sos) + 1), n - 2)
                if padlen > 0:
                    y = signal.sosfiltfilt(sos, y, padlen=padlen)
            except ValueError:
                pass

        if (force_all or cfg.savgol_enabled) and n >= 15:
            win = int(cfg.savgol_window)
            if win % 2 == 0:
                win += 1
            win = max(5, min(win, n if n % 2 == 1 else n - 1))
            poly = min(int(cfg.savgol_polyorder), win - 2)
            if poly >= 1 and win >= 5:
                try:
                    y = signal.savgol_filter(y, window_length=win, polyorder=poly)
                except ValueError:
                    pass

        return y

    def process_window(
        self,
        red_buf: np.ndarray,
        ir_buf: np.ndarray,
        cfg: FilterConfig,
        mcu_finger: Optional[bool] = None,
        now: Optional[float] = None,
        update_state: bool = True,
    ) -> ProcessedBatch:
        n = min(len(red_buf), len(ir_buf))
        fs = max(10.0, float(cfg.sample_rate_hz))
        ts = time.perf_counter() if now is None else float(now)

        if n == 0:
            empty = np.array([], dtype=np.float64)
            return ProcessedBatch(
                time_s=empty,
                red_raw_disp=empty,
                ir_raw_disp=empty,
                red_filt_disp=empty,
                ir_filt_disp=empty,
                ir_peak_indices=np.array([], dtype=np.int64),
                metrics=VitalMetrics(),
                fft_freqs=empty,
                fft_raw_db=empty,
                fft_filt_db=empty,
            )

        red_raw = np.asarray(red_buf[-n:], dtype=np.float64)
        ir_raw = np.asarray(ir_buf[-n:], dtype=np.float64)
        time_s = np.arange(n, dtype=np.float64) / fs

        red_ac, red_filt_disp = self._apply_filters(red_raw, cfg)
        ir_ac, ir_filt_disp = self._apply_filters(ir_raw, cfg)

        red_dc_all = float(np.mean(red_raw))
        ir_dc_all = float(np.mean(ir_raw))
        red_raw_disp = (red_raw - red_dc_all) if cfg.remove_dc else red_raw.copy()
        ir_raw_disp = (ir_raw - ir_dc_all) if cfg.remove_dc else ir_raw.copy()

        if cfg.invert_ppg:
            if cfg.remove_dc:
                red_raw_disp = -red_raw_disp
                ir_raw_disp = -ir_raw_disp
                red_filt_disp = -red_filt_disp
                ir_filt_disp = -ir_filt_disp
            else:
                red_raw_disp = 2.0 * red_dc_all - red_raw_disp
                ir_raw_disp = 2.0 * ir_dc_all - ir_raw_disp
                red_filt_disp = 2.0 * red_dc_all - red_filt_disp
                ir_filt_disp = 2.0 * ir_dc_all - ir_filt_disp

        # If finger was recently placed inside the window, strip the pre-contact no-finger cliff
        # so Butterworth bandpass ringing from 1,000 -> 110,000 never corrupts HR/SpO2 calculation.
        v_offset = 0
        recent_n = max(10, int(0.25 * fs))
        if n >= recent_n and float(np.mean(ir_raw[-recent_n:])) >= 10000.0:
            below = np.flatnonzero(ir_raw < 10000.0)
            if len(below) > 0:
                ramp_skip = int(0.40 * fs)
                cand_start = int(below[-1]) + 1 + ramp_skip
                if cand_start < n:
                    v_offset = cand_start

        if v_offset > 0:
            v_red_raw = red_raw[v_offset:]
            v_ir_raw = ir_raw[v_offset:]
            v_red_ac, _ = self._apply_filters(v_red_raw, cfg)
            v_ir_ac, _ = self._apply_filters(v_ir_raw, cfg)
        else:
            v_red_raw = red_raw
            v_ir_raw = ir_raw
            v_red_ac = red_ac
            v_ir_ac = ir_ac

        metrics, peak_indices = self._compute_vitals(
            red_raw=v_red_raw,
            ir_raw=v_ir_raw,
            red_ac=v_red_ac,
            ir_ac=v_ir_ac,
            cfg=cfg,
            mcu_finger=mcu_finger,
            now=ts,
            update_state=update_state,
        )
        if v_offset > 0 and len(peak_indices) > 0:
            peak_indices = peak_indices + v_offset

        fft_freqs, fft_raw_db, fft_filt_db = self._compute_fft(ir_raw - ir_dc_all, ir_ac, fs)

        return ProcessedBatch(
            time_s=time_s,
            red_raw_disp=red_raw_disp,
            ir_raw_disp=ir_raw_disp,
            red_filt_disp=red_filt_disp,
            ir_filt_disp=ir_filt_disp,
            ir_peak_indices=peak_indices,
            metrics=metrics,
            fft_freqs=fft_freqs,
            fft_raw_db=fft_raw_db,
            fft_filt_db=fft_filt_db,
        )

    @staticmethod
    def _estimate_hr_autocorr(seg: np.ndarray, fs: float) -> Tuple[Optional[float], float]:
        """Estimate fundamental cardiac rate via normalized autocorrelation in [40, 200] BPM."""
        m = len(seg)
        lag_min = max(1, int(round(0.30 * fs)))   # 200 BPM
        lag_max = min(m // 2, int(round(1.50 * fs)))  # 40 BPM
        if lag_max <= lag_min + 2:
            return None, 0.0

        x = seg - float(np.mean(seg))
        energy = float(np.dot(x, x))
        if energy <= 1e-9:
            return None, 0.0

        n_fft = 1 << (2 * m - 1).bit_length()
        spec = np.fft.rfft(x, n=n_fft)
        acf = np.fft.irfft(spec * np.conj(spec), n=n_fft)[: lag_max + 2]
        # Bias-corrected normalization by overlap count so longer lags aren't penalized
        counts = np.arange(m, m - len(acf), -1, dtype=np.float64)
        acf_norm = (acf / counts) / (acf[0] / m)

        search = acf_norm[lag_min : lag_max + 1]
        peaks, _ = signal.find_peaks(search, prominence=0.08)
        if len(peaks) == 0:
            return None, float(np.max(search)) if len(search) > 0 else 0.0

        # Pick strongest peak (if a harmonic at 2*T is barely taller, prefer fundamental T)
        heights = search[peaks]
        best_i = int(np.argmax(heights))
        best_lag = lag_min + int(peaks[best_i])
        best_corr = float(heights[best_i])

        # Guard against sub-harmonic lock (half HR): check if half-lag also has strong correlation
        half_lag = best_lag // 2
        if half_lag >= lag_min:
            lo = max(lag_min, half_lag - max(2, int(0.05 * fs)))
            hi = min(lag_max, half_lag + max(2, int(0.05 * fs)))
            sub_val = float(np.max(acf_norm[lo : hi + 1]))
            if sub_val >= 0.80 * best_corr and sub_val >= 0.40:
                best_lag = lo + int(np.argmax(acf_norm[lo : hi + 1]))
                best_corr = sub_val

        # Parabolic interpolation around best_lag for sub-sample HR precision
        if 1 <= best_lag < len(acf_norm) - 1:
            y0, y1, y2 = acf_norm[best_lag - 1], acf_norm[best_lag], acf_norm[best_lag + 1]
            denom = y0 - 2.0 * y1 + y2
            if abs(denom) > 1e-9:
                shift = 0.5 * (y0 - y2) / denom
                if abs(shift) <= 0.6:
                    best_lag_f = best_lag + shift
                else:
                    best_lag_f = float(best_lag)
            else:
                best_lag_f = float(best_lag)
        else:
            best_lag_f = float(best_lag)

        hr_acf = 60.0 * fs / best_lag_f
        if HR_MIN_BPM <= hr_acf <= HR_MAX_BPM:
            return float(hr_acf), best_corr
        return None, best_corr

    def _compute_vitals(
        self,
        red_raw: np.ndarray,
        ir_raw: np.ndarray,
        red_ac: np.ndarray,
        ir_ac: np.ndarray,
        cfg: FilterConfig,
        mcu_finger: Optional[bool],
        now: float,
        update_state: bool,
    ) -> Tuple[VitalMetrics, np.ndarray]:
        n = len(ir_raw)
        fs = max(10.0, float(cfg.sample_rate_hz))

        trim = min(int(0.10 * n), int(0.4 * fs))
        s_slice = slice(trim, n - trim) if (n - 2 * trim >= 30) else slice(0, n)

        red_dc = float(np.mean(red_raw[s_slice]))
        ir_dc = float(np.mean(ir_raw[s_slice]))
        red_ac_seg = red_ac[s_slice]
        ir_ac_seg = ir_ac[s_slice]

        red_rms = float(np.sqrt(np.mean(red_ac_seg**2))) if len(red_ac_seg) > 0 else 0.0
        ir_rms = float(np.sqrt(np.mean(ir_ac_seg**2))) if len(ir_ac_seg) > 0 else 0.0
        red_pp = float(np.percentile(red_ac_seg, 95) - np.percentile(red_ac_seg, 5)) if len(red_ac_seg) > 5 else 0.0
        ir_pp = float(np.percentile(ir_ac_seg, 95) - np.percentile(ir_ac_seg, 5)) if len(ir_ac_seg) > 5 else 0.0

        metrics = VitalMetrics(red_dc=red_dc, red_ac=red_pp, ir_dc=ir_dc, ir_ac=ir_pp)

        if n < int(1.5 * fs):
            metrics.signal_quality = "采集中..."
            metrics.sqi_score = 20.0
            return metrics, np.array([], dtype=np.int64)

        # Dual finger check aligned with STM32 FINGER_TH (30000)
        recent_n = max(10, int(0.25 * fs))
        ir_recent = float(np.mean(ir_raw[-recent_n:]))
        red_recent = float(np.mean(red_raw[-recent_n:]))
        finger_absent = (ir_recent < 10000.0) or (red_recent < 10000.0) or (ir_rms < 5.0)
        if mcu_finger is False and ir_recent < 30000.0:
            finger_absent = True

        if finger_absent:
            if update_state:
                if self._finger_lost_since is None:
                    self._finger_lost_since = now
                if (now - self._finger_lost_since) >= 0.35:
                    self.reset_smoothing()
            metrics.finger_detected = False
            metrics.signal_quality = "未检测到手指"
            metrics.sqi_score = 0.0
            return metrics, np.array([], dtype=np.int64)

        if update_state:
            self._finger_lost_since = None
            if self._finger_since is None:
                self._finger_since = now

        metrics.finger_detected = True
        pi_pct = (ir_pp / max(ir_dc, 1.0)) * 100.0

        # Detect large finger-placement DC step inside the current window
        ir_raw_seg = ir_raw[s_slice]
        dc_span_ratio = (
            float(np.percentile(ir_raw_seg, 98) - np.percentile(ir_raw_seg, 2)) / max(ir_dc, 1.0)
            if len(ir_raw_seg) > 10
            else 0.0
        )
        dc_transient = dc_span_ratio > 0.15

        # Hysteretic polarity selection (prevents frame-to-frame flip jitter around skew ~ 0.15)
        if update_state and np.std(ir_ac_seg) > 1e-6:
            skew = float(np.mean(((ir_ac_seg - np.mean(ir_ac_seg)) / np.std(ir_ac_seg)) ** 3))
            if self._polarity_sign < 0 and skew > 0.45:
                self._polarity_sign = 1.0
            elif self._polarity_sign > 0 and skew < -0.45:
                self._polarity_sign = -1.0
        detect_sig = self._polarity_sign * ir_ac

        # Time-domain systolic peak detection (min_dist = 0.30s -> 200 BPM max)
        min_dist = max(1, int(round(0.30 * fs)))
        prominence = max(ir_rms * 0.72, 10.0)
        peaks, _ = signal.find_peaks(detect_sig, distance=min_dist, prominence=prominence)

        # Secondary amplitude consistency filter to reject residual dicrotic notches
        if len(peaks) >= 3:
            p_vals = detect_sig[peaks] - float(np.median(detect_sig))
            sorted_h = np.sort(p_vals)
            ref_h = float(sorted_h[-2])
            if ref_h > 0:
                peaks = peaks[p_vals >= 0.42 * ref_h]

        hr_time: Optional[float] = None
        rr_cv = 1.0
        if len(peaks) >= 3:
            rr_intervals = np.diff(peaks) / fs
            valid_rr = rr_intervals[(rr_intervals >= 0.30) & (rr_intervals <= 1.50)]
            if len(valid_rr) >= 2:
                med_rr = float(np.median(valid_rr))
                inliers = valid_rr[(valid_rr >= 0.80 * med_rr) & (valid_rr <= 1.20 * med_rr)]
                if len(inliers) >= 2 and len(inliers) * 2 >= len(valid_rr):
                    mean_rr = float(np.mean(inliers))
                    cand = 60.0 / mean_rr
                    if HR_MIN_BPM <= cand <= HR_MAX_BPM:
                        hr_time = cand
                        rr_cv = float(np.std(inliers) / mean_rr) if mean_rr > 0 else 0.15

        # Autocorrelation periodicity cross-check (immune to dicrotic double-counting & random motion)
        hr_acf, acf_corr = self._estimate_hr_autocorr(ir_ac_seg, fs)

        hr_bpm: Optional[float] = None
        if not dc_transient:
            if hr_time is not None and hr_acf is not None and acf_corr >= 0.35:
                rel_diff = abs(hr_time - hr_acf) / max(hr_acf, 1.0)
                if rel_diff <= 0.14:
                    # Both time-domain and autocorrelation agree -> high-precision fused HR
                    hr_bpm = 0.6 * hr_time + 0.4 * hr_acf
                elif acf_corr >= 0.55 and abs(hr_time - 2.0 * hr_acf) / max(2.0 * hr_acf, 1.0) <= 0.18:
                    # Time-domain accidentally double-counted dicrotic notches -> trust autocorrelation
                    hr_bpm = hr_acf
                elif acf_corr >= 0.55:
                    hr_bpm = hr_acf
            elif hr_time is not None and rr_cv <= 0.12 and acf_corr >= 0.25:
                hr_bpm = hr_time
            elif hr_acf is not None and acf_corr >= 0.58:
                hr_bpm = hr_acf

        if hr_bpm is not None and not (HR_MIN_BPM <= hr_bpm <= HR_MAX_BPM):
            hr_bpm = None

        corr = 0.0
        if red_rms > 1e-6 and ir_rms > 1e-6:
            c_mat = np.corrcoef(red_ac_seg, ir_ac_seg)
            if np.isfinite(c_mat[0, 1]):
                corr = float(c_mat[0, 1])

        ratio_r: Optional[float] = None
        spo2_nl_raw: Optional[float] = None
        spo2_lin_raw: Optional[float] = None

        if not dc_transient and ir_rms > 1e-6 and red_dc > 1.0 and ir_dc > 1.0 and corr >= 0.50:
            ratio_r = (red_rms / red_dc) / (ir_rms / ir_dc)
            if 0.05 <= ratio_r <= 2.2:
                nl_calc = -45.060 * (ratio_r**2) + 30.354 * ratio_r + 94.845
                lin_calc = cfg.lin_offset - cfg.lin_slope * ratio_r
                # Strict [90, 100]% display window: reject abnormal < 90% readings instead of displaying garbage
                if SPO2_MIN_PCT <= nl_calc <= 104.0:
                    spo2_nl_raw = min(SPO2_MAX_PCT, float(nl_calc))
                if SPO2_MIN_PCT <= lin_calc <= 104.0:
                    spo2_lin_raw = min(SPO2_MAX_PCT, float(lin_calc))

        corr_score = np.clip((corr - 0.3) / 0.65, 0.0, 1.0) * 50.0
        acf_score = np.clip((acf_corr - 0.20) / 0.65, 0.0, 1.0) * 20.0
        rr_score = np.clip(1.0 - rr_cv / 0.35, 0.0, 1.0) * 15.0 if hr_bpm is not None else 0.0
        pi_score = np.clip(pi_pct / 0.8, 0.0, 1.0) * 15.0
        sqi = float(np.clip(corr_score + acf_score + rr_score + pi_score, 0.0, 100.0))

        # Initial finger-placement settling gate (~2.0s after finger touch before feeding lock tracker)
        settled = (self._finger_since is not None) and ((now - self._finger_since) >= 2.0) and (not dc_transient)
        feed_ok = update_state and settled

        hr_stable = self._hr_tracker.update(hr_bpm if settled else None, now, allow_update=update_state)
        spo2_nl_stable = self._spo2_nl_tracker.update(spo2_nl_raw if settled else None, now, allow_update=update_state)
        spo2_lin_stable = self._spo2_lin_tracker.update(spo2_lin_raw if settled else None, now, allow_update=update_state)

        if feed_ok and (self._last_aux_ts is None or (now - self._last_aux_ts) >= 0.25):
            dt_aux = 0.25 if self._last_aux_ts is None else min(1.5, max(0.05, now - self._last_aux_ts))
            alpha_aux = 1.0 - math.exp(-dt_aux / 2.5)
            self._last_aux_ts = now
            if ratio_r is not None:
                self._ema_r = ratio_r if self._ema_r is None else (1.0 - alpha_aux) * self._ema_r + alpha_aux * ratio_r
            self._ema_pi = pi_pct if self._ema_pi is None else (1.0 - alpha_aux) * self._ema_pi + alpha_aux * pi_pct

        if not self._hr_tracker.locked and not self._spo2_nl_tracker.locked:
            q_label = "稳定测量中..."
        elif sqi >= 75.0:
            q_label = "信号优良"
        elif sqi >= 45.0:
            q_label = "信号良好"
        else:
            q_label = "信号较弱"

        metrics.spo2_nonlinear = spo2_nl_stable
        metrics.spo2_linear = spo2_lin_stable
        metrics.heart_rate_bpm = hr_stable
        metrics.ratio_r = self._ema_r
        metrics.perfusion_index_pct = self._ema_pi
        metrics.sqi_score = sqi
        metrics.signal_quality = q_label

        return metrics, peaks

    @staticmethod
    def _compute_fft(raw_ac: np.ndarray, filt_ac: np.ndarray, fs: float) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
        n = len(raw_ac)
        if n < 32:
            empty = np.array([], dtype=np.float64)
            return empty, empty, empty

        win = np.hanning(n)
        freqs = np.fft.rfftfreq(n, d=1.0 / fs)
        raw_mag = np.abs(np.fft.rfft(raw_ac * win)) / (n / 2.0)
        filt_mag = np.abs(np.fft.rfft(filt_ac * win)) / (n / 2.0)

        raw_db = 20.0 * np.log10(np.maximum(raw_mag, 1e-3))
        filt_db = 20.0 * np.log10(np.maximum(filt_mag, 1e-3))
        return freqs, raw_db, filt_db
