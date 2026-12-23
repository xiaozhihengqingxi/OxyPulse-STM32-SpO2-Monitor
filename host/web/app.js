/**
 * OxyPulse — Retina 60fps Canvas PPG / FFT / Trend Engine & WebView2 UI Controller
 */

(function () {
  "use strict";

  const state = {
    activeView: "ppg",
    mode: "idle",
    paused: false,
    wantOverlay: true,
    wantPeaks: true,
    logPaused: false,
    lastLogSeq: 0,
    lastFrame: null,
    polling: false,
  };

  const $ = (id) => document.getElementById(id);

  // =========================================================================
  // Theme Helper (Reads active CSS tokens so Canvas stays 100% synced)
  // =========================================================================
  function getTokens() {
    const cs = getComputedStyle(document.documentElement);
    const get = (v) => cs.getPropertyValue(v).trim();
    const isDark = document.documentElement.getAttribute("data-theme") === "dark";
    return {
      isDark,
      bgSurface: get("--bg-surface"),
      gridLine: get("--grid-line"),
      gridAxis: get("--grid-axis"),
      axisInk: get("--axis-ink"),
      inkPrimary: get("--ink-primary"),
      red: get("--accent-red"),
      ir: get("--accent-ir"),
      teal: get("--accent-teal"),
      amber: get("--accent-amber"),
      redFillTop: isDark ? "rgba(251, 86, 114, 0.20)" : "rgba(225, 29, 72, 0.11)",
      redFillBot: isDark ? "rgba(251, 86, 114, 0.00)" : "rgba(225, 29, 72, 0.00)",
      redRaw: isDark ? "rgba(251, 86, 114, 0.28)" : "rgba(225, 29, 72, 0.22)",
      irFillTop: isDark ? "rgba(56, 189, 248, 0.20)" : "rgba(2, 132, 199, 0.11)",
      irFillBot: isDark ? "rgba(56, 189, 248, 0.00)" : "rgba(2, 132, 199, 0.00)",
      irRaw: isDark ? "rgba(56, 189, 248, 0.28)" : "rgba(2, 132, 199, 0.22)",
      tealFillTop: isDark ? "rgba(45, 212, 191, 0.22)" : "rgba(13, 148, 136, 0.14)",
      tealFillBot: isDark ? "rgba(45, 212, 191, 0.00)" : "rgba(13, 148, 136, 0.00)",
      passbandBg: isDark ? "rgba(45, 212, 191, 0.07)" : "rgba(13, 148, 136, 0.06)",
    };
  }

  let toastTimer = null;
  function showToast(msg) {
    const el = $("toast");
    el.textContent = msg;
    el.classList.add("show");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => el.classList.remove("show"), 2600);
  }

  function api() {
    return window.pywebview && window.pywebview.api ? window.pywebview.api : null;
  }

  // =========================================================================
  // Retina Canvas Sizing & Drawing Primitives
  // =========================================================================
  function prepCanvas(canvas) {
    const rect = canvas.parentElement.getBoundingClientRect();
    const dpr = Math.min(window.devicePixelRatio || 1, 2.5);
    const w = Math.max(10, Math.floor(rect.width));
    const h = Math.max(10, Math.floor(rect.height));
    const pw = Math.floor(w * dpr);
    const ph = Math.floor(h * dpr);
    if (canvas.width !== pw || canvas.height !== ph) {
      canvas.width = pw;
      canvas.height = ph;
    }
    const ctx = canvas.getContext("2d");
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, w, h);
    return { ctx, w, h };
  }

  function niceStep(range, targetTicks) {
    if (range <= 0) return 1;
    const rough = range / targetTicks;
    const mag = Math.pow(10, Math.floor(Math.log10(rough)));
    const norm = rough / mag;
    let nice = 1;
    if (norm < 1.5) nice = 1;
    else if (norm < 3.5) nice = 2;
    else if (norm < 7.5) nice = 5;
    else nice = 10;
    return nice * mag;
  }

  function drawGrid(ctx, pad, plotW, plotH, xMin, xMax, yMin, yMax, xUnit, yFmt, tk) {
    ctx.save();
    ctx.font = '500 10.5px "Cascadia Mono", "Consolas", monospace';

    // Horizontal grid & Y labels
    const yStep = niceStep(yMax - yMin, 4);
    const yStart = Math.ceil(yMin / yStep) * yStep;
    ctx.textAlign = "right";
    ctx.textBaseline = "middle";
    for (let yv = yStart; yv <= yMax + yStep * 0.01; yv += yStep) {
      const py = pad.t + plotH * (1 - (yv - yMin) / (yMax - yMin));
      if (py < pad.t - 2 || py > pad.t + plotH + 2) continue;
      ctx.strokeStyle = tk.gridLine;
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(pad.l, Math.round(py) + 0.5);
      ctx.lineTo(pad.l + plotW, Math.round(py) + 0.5);
      ctx.stroke();

      ctx.fillStyle = tk.axisInk;
      ctx.fillText(yFmt(yv), pad.l - 10, py);
    }

    // Vertical grid & X labels
    const xStep = niceStep(xMax - xMin, 6);
    const xStart = Math.ceil(xMin / xStep) * xStep;
    ctx.textAlign = "center";
    ctx.textBaseline = "top";
    for (let xv = xStart; xv <= xMax + xStep * 0.01; xv += xStep) {
      const px = pad.l + plotW * ((xv - xMin) / (xMax - xMin));
      if (px < pad.l - 2 || px > pad.l + plotW + 2) continue;
      ctx.strokeStyle = tk.gridLine;
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(Math.round(px) + 0.5, pad.t);
      ctx.lineTo(Math.round(px) + 0.5, pad.t + plotH);
      ctx.stroke();

      ctx.fillStyle = tk.axisInk;
      const lbl = Math.abs(xv - Math.round(xv)) < 1e-3 ? `${Math.round(xv)}${xUnit}` : `${xv.toFixed(1)}${xUnit}`;
      ctx.fillText(lbl, px, pad.t + plotH + 7);
    }

    // Subtle bottom baseline
    ctx.strokeStyle = tk.gridAxis;
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(pad.l, Math.round(pad.t + plotH) + 0.5);
    ctx.lineTo(pad.l + plotW, Math.round(pad.t + plotH) + 0.5);
    ctx.stroke();
    ctx.restore();
  }

  function renderPPGChannel(canvas, t, filt, raw, peaks, winSec, color, fillTop, fillBot, rawColor, tk) {
    const { ctx, w, h } = prepCanvas(canvas);
    const pad = { l: 64, r: 18, t: 14, b: 26 };
    const plotW = Math.max(10, w - pad.l - pad.r);
    const plotH = Math.max(10, h - pad.t - pad.b);

    if (!t || t.length < 2) {
      drawGrid(ctx, pad, plotW, plotH, 0, winSec, 0, 100, "s", (v) => `${Math.round(v)}`, tk);
      return;
    }

    const xMax = Math.max(winSec, t[t.length - 1]);
    let lo = Infinity;
    let hi = -Infinity;
    for (let i = 0; i < filt.length; i++) {
      if (filt[i] < lo) lo = filt[i];
      if (filt[i] > hi) hi = filt[i];
    }
    if (raw && raw.length === filt.length) {
      for (let i = 0; i < raw.length; i++) {
        if (raw[i] < lo) lo = raw[i];
        if (raw[i] > hi) hi = raw[i];
      }
    }
    const span = Math.max(hi - lo, 24);
    const yMin = lo - span * 0.16;
    const yMax = hi + span * 0.16;

    const toX = (xv) => pad.l + (xv / xMax) * plotW;
    const toY = (yv) => pad.t + (1 - (yv - yMin) / (yMax - yMin)) * plotH;

    drawGrid(
      ctx,
      pad,
      plotW,
      plotH,
      0,
      xMax,
      yMin,
      yMax,
      "s",
      (v) => (Math.abs(v) >= 1000 ? Math.round(v).toLocaleString("en-US") : `${Math.round(v)}`),
      tk
    );

    ctx.save();
    ctx.beginPath();
    ctx.rect(pad.l, pad.t, plotW, plotH);
    ctx.clip();

    // 1. Optional Raw Noisy Signal Overlay (delicate background trace)
    if (raw && raw.length === t.length) {
      ctx.beginPath();
      ctx.strokeStyle = rawColor;
      ctx.lineWidth = 1.15;
      ctx.lineJoin = "round";
      for (let i = 0; i < t.length; i++) {
        const x = toX(t[i]);
        const y = toY(raw[i]);
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }
      ctx.stroke();
    }

    // 2. Soft Vertical Area Fill beneath filtered PPG curve
    const grad = ctx.createLinearGradient(0, pad.t, 0, pad.t + plotH);
    grad.addColorStop(0, fillTop);
    grad.addColorStop(1, fillBot);
    ctx.beginPath();
    for (let i = 0; i < t.length; i++) {
      const x = toX(t[i]);
      const y = toY(filt[i]);
      if (i === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }
    ctx.lineTo(toX(t[t.length - 1]), pad.t + plotH);
    ctx.lineTo(toX(t[0]), pad.t + plotH);
    ctx.closePath();
    ctx.fillStyle = grad;
    ctx.fill();

    // 3. Crisp Main Filtered Curve
    ctx.beginPath();
    ctx.strokeStyle = color;
    ctx.lineWidth = 2.15;
    ctx.lineCap = "round";
    ctx.lineJoin = "round";
    for (let i = 0; i < t.length; i++) {
      const x = toX(t[i]);
      const y = toY(filt[i]);
      if (i === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }
    ctx.stroke();

    // 4. Subtle Leading-Edge Cursor Dot
    const lastX = toX(t[t.length - 1]);
    const lastY = toY(filt[filt.length - 1]);
    ctx.beginPath();
    ctx.arc(lastX, lastY, 6, 0, Math.PI * 2);
    ctx.fillStyle = fillTop;
    ctx.fill();
    ctx.beginPath();
    ctx.arc(lastX, lastY, 3, 0, Math.PI * 2);
    ctx.fillStyle = color;
    ctx.fill();

    // 5. Crisp Hollow-Ring Beat Peak Markers (IR Channel)
    if (peaks && peaks.length > 0) {
      for (let k = 0; k < peaks.length; k++) {
        const idx = peaks[k];
        if (idx >= 0 && idx < t.length) {
          const px = toX(t[idx]);
          const py = toY(filt[idx]);
          ctx.beginPath();
          ctx.arc(px, py, 4.2, 0, Math.PI * 2);
          ctx.fillStyle = tk.bgSurface;
          ctx.fill();
          ctx.lineWidth = 2;
          ctx.strokeStyle = color;
          ctx.stroke();
        }
      }
    }

    ctx.restore();
  }

  function renderFFT(canvas, fft, tk) {
    const { ctx, w, h } = prepCanvas(canvas);
    const pad = { l: 58, r: 22, t: 18, b: 30 };
    const plotW = Math.max(10, w - pad.l - pad.r);
    const plotH = Math.max(10, h - pad.t - pad.b);

    const xMax = 52;
    const yMin = -65;
    const yMax = 55;
    const toX = (xv) => pad.l + (xv / xMax) * plotW;
    const toY = (yv) => pad.t + (1 - (yv - yMin) / (yMax - yMin)) * plotH;

    // Shaded physiological passband
    if (fft && fft.lowcut != null && fft.highcut != null) {
      const bx1 = toX(fft.lowcut);
      const bx2 = toX(fft.highcut);
      ctx.fillStyle = tk.passbandBg;
      ctx.fillRect(bx1, pad.t, Math.max(2, bx2 - bx1), plotH);
    }

    drawGrid(ctx, pad, plotW, plotH, 0, xMax, yMin, yMax, "Hz", (v) => `${Math.round(v)} dB`, tk);

    // 50 Hz mains reference hairline
    const x50 = toX(50);
    ctx.save();
    ctx.setLineDash([4, 4]);
    ctx.strokeStyle = tk.red;
    ctx.globalAlpha = 0.45;
    ctx.beginPath();
    ctx.moveTo(x50, pad.t);
    ctx.lineTo(x50, pad.t + plotH);
    ctx.stroke();
    ctx.setLineDash([]);
    ctx.globalAlpha = 0.85;
    ctx.fillStyle = tk.red;
    ctx.font = '600 10.5px "Segoe UI", sans-serif';
    ctx.textAlign = "right";
    ctx.fillText("50 Hz 工频", x50 - 6, pad.t + 14);
    ctx.restore();

    if (!fft || !fft.freqs || fft.freqs.length < 2) return;

    ctx.save();
    ctx.beginPath();
    ctx.rect(pad.l, pad.t, plotW, plotH);
    ctx.clip();

    // Raw FFT
    ctx.beginPath();
    ctx.strokeStyle = tk.red;
    ctx.globalAlpha = 0.5;
    ctx.lineWidth = 1.4;
    for (let i = 0; i < fft.freqs.length; i++) {
      const x = toX(fft.freqs[i]);
      const y = toY(Math.max(yMin, Math.min(yMax, fft.raw_db[i])));
      if (i === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }
    ctx.stroke();
    ctx.globalAlpha = 1;

    // Filtered FFT area + stroke
    const grad = ctx.createLinearGradient(0, pad.t, 0, pad.t + plotH);
    grad.addColorStop(0, tk.tealFillTop);
    grad.addColorStop(1, tk.tealFillBot);
    ctx.beginPath();
    for (let i = 0; i < fft.freqs.length; i++) {
      const x = toX(fft.freqs[i]);
      const y = toY(Math.max(yMin, Math.min(yMax, fft.filt_db[i])));
      if (i === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }
    ctx.lineTo(toX(fft.freqs[fft.freqs.length - 1]), pad.t + plotH);
    ctx.lineTo(toX(fft.freqs[0]), pad.t + plotH);
    ctx.closePath();
    ctx.fillStyle = grad;
    ctx.fill();

    ctx.beginPath();
    ctx.strokeStyle = tk.teal;
    ctx.lineWidth = 2.1;
    for (let i = 0; i < fft.freqs.length; i++) {
      const x = toX(fft.freqs[i]);
      const y = toY(Math.max(yMin, Math.min(yMax, fft.filt_db[i])));
      if (i === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }
    ctx.stroke();
    ctx.restore();
  }

  function renderTrend(canvas, t, y1, y2, yMin, yMax, unit, c1, c2, normalBand, tk) {
    const { ctx, w, h } = prepCanvas(canvas);
    const pad = { l: 56, r: 20, t: 14, b: 26 };
    const plotW = Math.max(10, w - pad.l - pad.r);
    const plotH = Math.max(10, h - pad.t - pad.b);
    const xMax = t && t.length > 1 ? Math.max(30, t[t.length - 1]) : 30;
    const toX = (xv) => pad.l + (xv / xMax) * plotW;
    const toY = (yv) => pad.t + (1 - (yv - yMin) / (yMax - yMin)) * plotH;

    if (normalBand) {
      const topY = toY(normalBand[1]);
      const botY = toY(normalBand[0]);
      ctx.fillStyle = tk.passbandBg;
      ctx.fillRect(pad.l, topY, plotW, botY - topY);
    }

    drawGrid(ctx, pad, plotW, plotH, 0, xMax, yMin, yMax, "s", (v) => `${Math.round(v)}${unit}`, tk);
    if (!t || t.length < 2) return;

    ctx.save();
    ctx.beginPath();
    ctx.rect(pad.l, pad.t, plotW, plotH);
    ctx.clip();

    if (y2 && y2.length === t.length) {
      ctx.beginPath();
      ctx.setLineDash([5, 4]);
      ctx.strokeStyle = c2;
      ctx.lineWidth = 1.6;
      for (let i = 0; i < t.length; i++) {
        const x = toX(t[i]);
        const y = toY(y2[i]);
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }
      ctx.stroke();
      ctx.setLineDash([]);
    }

    ctx.beginPath();
    ctx.strokeStyle = c1;
    ctx.lineWidth = 2.2;
    for (let i = 0; i < t.length; i++) {
      const x = toX(t[i]);
      const y = toY(y1[i]);
      if (i === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }
    ctx.stroke();
    ctx.restore();
  }

  // =========================================================================
  // UI Data Update
  // =========================================================================
  function applyFrame(frame) {
    state.lastFrame = frame;
    const m = frame.metrics;
    const tk = getTokens();

    // Header Status
    state.mode = frame.mode;
    const sb = $("statusBadge");
    sb.setAttribute("data-mode", frame.mode);
    $("statusText").textContent = frame.status_text;

    const btnConn = $("btnConnect");
    if (frame.mode === "connected") {
      btnConn.textContent = "断开串口";
      btnConn.classList.add("is-danger");
      $("portSelect").disabled = true;
      $("baudSelect").disabled = true;
    } else {
      btnConn.textContent = "连接串口";
      btnConn.classList.remove("is-danger");
      $("portSelect").disabled = false;
      $("baudSelect").disabled = false;
    }

    const simActive = frame.mode === "sim";
    $("btnSim").textContent = simActive ? "停止仿真" : "仿真演示";
    $("btnSim").classList.toggle("is-active", simActive);
    $("btnSimDrawer").textContent = simActive ? "停止仿真演示" : "启动仿真演示";
    $("btnSimDrawer").classList.toggle("is-danger", simActive);

    // KPI Cards (strict physiological display bounds: SpO2 90~100%, HR 40~200 BPM)
    const validSpo2Nl = m.finger && m.spo2_nl != null && m.spo2_nl >= 90 && m.spo2_nl <= 100;
    if (validSpo2Nl) {
      $("valSpo2Nl").textContent = m.spo2_nl.toFixed(1);
      const pct = Math.max(0, Math.min(100, ((m.spo2_nl - 90) / 10) * 100));
      $("barSpo2Nl").style.width = `${pct}%`;
      const pill = $("spo2Grade");
      if (m.spo2_nl >= 95) {
        pill.textContent = "血氧正常";
        pill.className = "kpi-pill pill-teal";
      } else {
        pill.textContent = "轻度偏低";
        pill.className = "kpi-pill pill-amber";
      }
    } else {
      $("valSpo2Nl").textContent = "--.-";
      $("barSpo2Nl").style.width = "0%";
      $("spo2Grade").textContent = m.finger ? "稳定中" : "Maxim";
      $("spo2Grade").className = m.finger ? "kpi-pill pill-amber" : "kpi-pill pill-teal";
    }

    const validSpo2Lin = m.finger && m.spo2_lin != null && m.spo2_lin >= 90 && m.spo2_lin <= 100;
    if (validSpo2Lin) {
      $("valSpo2Lin").textContent = m.spo2_lin.toFixed(1);
      const pct = Math.max(0, Math.min(100, ((m.spo2_lin - 90) / 10) * 100));
      $("barSpo2Lin").style.width = `${pct}%`;
      $("subRatioR").textContent = m.ratio_r != null ? `光吸收比 R = ${m.ratio_r.toFixed(4)}` : "光吸收比 R = --";
    } else {
      $("valSpo2Lin").textContent = "--.-";
      $("barSpo2Lin").style.width = "0%";
      $("subRatioR").textContent = m.finger ? "等待血氧稳定锁定..." : "光吸收比 R = --";
    }

    const heart = $("heartIcon");
    const validHr = m.finger && m.hr != null && m.hr >= 40 && m.hr <= 200;
    if (validHr) {
      $("valHr").textContent = Math.round(m.hr).toString();
      const pct = Math.max(0, Math.min(100, ((m.hr - 40) / 160) * 100));
      $("barHr").style.width = `${pct}%`;
      $("subPi").textContent = m.pi != null ? `灌注指数 PI ${m.pi.toFixed(2)}%` : "灌注指数 PI --";
      heart.style.setProperty("--beat-dur", `${(60 / Math.max(40, Math.min(200, m.hr))).toFixed(2)}s`);
      heart.classList.add("beating");
    } else {
      $("valHr").textContent = "--";
      $("barHr").style.width = "0%";
      $("subPi").textContent = m.finger ? "正在平稳测量心率..." : "等待脉搏波检出";
      heart.classList.remove("beating");
    }

    // STM32 MCU Reference Card
    const mcu = frame.mcu || {};
    const mcuSpo2Ok = mcu.spo2 != null && mcu.spo2 >= 90 && mcu.spo2 <= 100;
    const mcuHrOk = mcu.hr != null && mcu.hr >= 40 && mcu.hr <= 200;
    $("valMcuSpo2").textContent = mcuSpo2Ok ? `${mcu.spo2}` : "--";
    $("valMcuHr").textContent = mcuHrOk ? `${mcu.hr}` : "--";
    const mcuBadge = $("mcuBadge");
    if (mcu.alert) {
      mcuBadge.textContent = "异常告警";
      mcuBadge.className = "kpi-pill pill-red";
      $("subMcu").textContent = mcu.alert;
    } else if (frame.total_frames === 0) {
      mcuBadge.textContent = "等待连接";
      mcuBadge.className = "kpi-pill pill-neutral";
      $("subMcu").textContent = "STM32 查表算法实时对照";
    } else if (mcu.warmup) {
      mcuBadge.textContent = "预热 5s";
      mcuBadge.className = "kpi-pill pill-amber";
      $("subMcu").textContent = "STM32 正在采集前 500 点初始化窗口...";
    } else if (mcu.finger === false) {
      mcuBadge.textContent = "未放手指";
      mcuBadge.className = "kpi-pill pill-amber";
      $("subMcu").textContent = "finger=0（IR 直流低于 30000 阈值）";
    } else if (mcu.spo2_valid || mcu.hr_valid) {
      mcuBadge.textContent = mcu.part_id ? `ID ${mcu.part_id}` : "MCU 有效";
      mcuBadge.className = "kpi-pill pill-teal";
      const fgTxt = mcu.finger === true ? "finger=1 · 接触良好" : "MCU 算法有效";
      $("subMcu").textContent = `${fgTxt} · 100 Hz`;
    } else {
      mcuBadge.textContent = "计算中";
      mcuBadge.className = "kpi-pill pill-neutral";
      $("subMcu").textContent = "等待 STM32 输出有效 HR / SpO₂";
    }

    // Read Buffer & SQI
    $("readBuffer").textContent = frame.raw_text;
    $("readBuffer").title = frame.raw_text;
    $("bufferStats").textContent = `速率 ${frame.fps_hz.toFixed(1)} Hz · 累计 ${frame.total_frames.toLocaleString("en-US")} 帧`;
    const sqiEl = $("sqiBadge");
    sqiEl.textContent = m.sqi_label;
    if (!m.finger) {
      sqiEl.className = frame.total_frames > 0 ? "kpi-pill pill-amber" : "kpi-pill pill-neutral";
    } else if (m.sqi_score >= 75) {
      sqiEl.className = "kpi-pill pill-teal";
    } else {
      sqiEl.className = "kpi-pill pill-amber";
    }

    // Channel Stats & Empty State
    const hasData = frame.total_frames > 0;
    $("emptyHintRed").classList.toggle("hidden-hint", hasData);
    $("statsRed").textContent = hasData
      ? `DC ${Math.round(m.red_dc).toLocaleString("en-US")} · AC ${Math.round(m.red_ac).toLocaleString("en-US")}`
      : "DC -- · AC --";
    $("statsIr").textContent = hasData
      ? `DC ${Math.round(m.ir_dc).toLocaleString("en-US")} · AC ${Math.round(m.ir_ac).toLocaleString("en-US")}`
      : "DC -- · AC --";

    // Render Active Canvases
    if (state.activeView === "ppg" && frame.ppg) {
      renderPPGChannel(
        $("canvasRed"),
        frame.ppg.t,
        frame.ppg.red_filt,
        state.wantOverlay ? frame.ppg.red_raw : null,
        null,
        frame.window_sec,
        tk.red,
        tk.redFillTop,
        tk.redFillBot,
        tk.redRaw,
        tk
      );
      renderPPGChannel(
        $("canvasIr"),
        frame.ppg.t,
        frame.ppg.ir_filt,
        state.wantOverlay ? frame.ppg.ir_raw : null,
        state.wantPeaks ? frame.ppg.peaks : null,
        frame.window_sec,
        tk.ir,
        tk.irFillTop,
        tk.irFillBot,
        tk.irRaw,
        tk
      );
    } else if (state.activeView === "fft" && frame.fft) {
      renderFFT($("canvasFft"), frame.fft, tk);
    } else if (state.activeView === "trend" && frame.trend) {
      renderTrend(
        $("canvasTrendSpo2"),
        frame.trend.t,
        frame.trend.spo2_nl,
        frame.trend.spo2_lin,
        89,
        101,
        "%",
        tk.teal,
        tk.ir,
        [95, 100],
        tk
      );
      renderTrend(
        $("canvasTrendHr"),
        frame.trend.t,
        frame.trend.hr,
        null,
        40,
        200,
        "",
        tk.red,
        null,
        [60, 100],
        tk
      );
    }

    // Append new serial logs
    if (frame.logs && frame.logs.length > 0) {
      state.lastLogSeq = frame.log_seq;
      if (!state.logPaused) {
        const box = $("terminalLog");
        const frag = document.createDocumentFragment();
        for (const entry of frame.logs) {
          const div = document.createElement("div");
          div.className = "log-line";
          div.innerHTML = `<span style="opacity:.55">[${entry.ts}]</span> <span class="log-dir-${entry.dir}">[${entry.dir}]</span> ${escapeHtml(entry.text)}`;
          frag.appendChild(div);
        }
        box.appendChild(frag);
        while (box.childNodes.length > 260) box.removeChild(box.firstChild);
        box.scrollTop = box.scrollHeight;
      }
    }
  }

  function escapeHtml(str) {
    return str.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;");
  }

  // =========================================================================
  // Polling Loop (Natural Backpressure ~25 FPS)
  // =========================================================================
  async function pollTick() {
    const a = api();
    if (!a || state.polling) return;
    state.polling = true;
    try {
      const frame = await a.get_frame(state.activeView, state.wantOverlay, state.lastLogSeq);
      applyFrame(frame);
    } catch (_) {
      // Ignore transient shutdown errors
    } finally {
      state.polling = false;
    }
  }

  // =========================================================================
  // Controls & Event Bindings
  // =========================================================================
  async function refreshPorts() {
    const a = api();
    if (!a) return;
    const sel = $("portSelect");
    const prev = sel.value;
    const ports = await a.list_ports();
    sel.innerHTML = "";
    if (!ports || ports.length === 0) {
      const opt = document.createElement("option");
      opt.value = "";
      opt.textContent = "未检测到串口";
      sel.appendChild(opt);
    } else {
      for (const p of ports) {
        const opt = document.createElement("option");
        opt.value = p.device;
        opt.textContent = p.label;
        sel.appendChild(opt);
      }
      if (prev && ports.some((p) => p.device === prev)) sel.value = prev;
    }
  }

  function syncFilterToBackend() {
    const a = api();
    if (!a) return;
    const cfg = {
      enabled: $("swFilterMaster").checked,
      notch_enabled: $("swNotch").checked,
      bandpass_enabled: $("swBandpass").checked,
      lowcut_hz: parseFloat($("rngLowcut").value),
      highcut_hz: parseFloat($("rngHighcut").value),
      filter_order: parseInt($("rngOrder").value, 10),
      savgol_enabled: $("swSavgol").checked,
      remove_dc: $("swRemoveDc").checked,
      invert_ppg: $("swInvert").checked,
      sample_rate_hz: parseFloat($("selSampleRate").value),
      window_sec: parseFloat($("selWindowSec").value),
      lin_offset: parseFloat($("inpLinA").value) || 110.0,
      lin_slope: parseFloat($("inpLinB").value) || 25.0,
    };
    $("quickFilterToggle").classList.toggle("active", cfg.enabled);
    $("quickInvertToggle").classList.toggle("active", cfg.invert_ppg);
    a.set_filter_config(cfg);
  }

  function syncSimToBackend() {
    const a = api();
    if (!a) return;
    a.set_sim_params({
      heart_rate_bpm: parseFloat($("rngSimHr").value),
      target_spo2: parseFloat($("rngSimSpo2").value),
      noise_50hz_amp: parseFloat($("rngSim50").value),
      white_noise_amp: parseFloat($("rngSimNoise").value),
      baseline_wander_amp: parseFloat($("rngSimWander").value),
      finger_present: $("swSimFinger").checked,
    });
  }

  function openDrawer(tabName) {
    $("drawerBackdrop").classList.add("open");
    $("settingsDrawer").classList.add("open");
    $("settingsDrawer").setAttribute("aria-hidden", "false");
    if (tabName) switchDrawerTab(tabName);
  }

  function closeDrawer() {
    $("drawerBackdrop").classList.remove("open");
    $("settingsDrawer").classList.remove("open");
    $("settingsDrawer").setAttribute("aria-hidden", "true");
  }

  function switchDrawerTab(name) {
    document.querySelectorAll(".dtab").forEach((b) => b.classList.toggle("active", b.dataset.tab === name));
    $("dtabDsp").classList.toggle("active", name === "dsp");
    $("dtabSerial").classList.toggle("active", name === "serial");
    $("dtabSim").classList.toggle("active", name === "sim");
  }

  function composeScreenshotPng() {
    const tk = getTokens();
    const canvases =
      state.activeView === "ppg"
        ? [$("canvasRed"), $("canvasIr")]
        : state.activeView === "fft"
        ? [$("canvasFft")]
        : [$("canvasTrendSpo2"), $("canvasTrendHr")];

    const out = document.createElement("canvas");
    const pad = 32;
    const hdrH = 72;
    const gap = 20;
    const cw = Math.max(...canvases.map((c) => c.width), 1200);
    const totalH = hdrH + canvases.reduce((s, c) => s + c.height, 0) + gap * (canvases.length - 1) + pad * 2;
    out.width = cw + pad * 2;
    out.height = totalH;

    const ctx = out.getContext("2d");
    ctx.fillStyle = tk.bgSurface;
    ctx.fillRect(0, 0, out.width, out.height);

    // Header summary
    ctx.fillStyle = tk.inkPrimary;
    ctx.font = '700 26px "Segoe UI", "Microsoft YaHei UI", sans-serif';
    ctx.fillText("OxyPulse · MAX30102 PPG & SpO₂ 监测记录", pad, pad + 26);

    const summary = `SpO₂ (非线性): ${$("valSpo2Nl").textContent}%   |   SpO₂ (线性): ${$("valSpo2Lin").textContent}%   |   HR: ${$("valHr").textContent} BPM   |   STM32参考: ${$("valMcuSpo2").textContent}% / ${$("valMcuHr").textContent} BPM`;
    ctx.fillStyle = tk.axisInk;
    ctx.font = '500 17px "Cascadia Mono", "Consolas", sans-serif';
    ctx.fillText(summary, pad, pad + 56);

    let y = pad + hdrH;
    for (const c of canvases) {
      ctx.drawImage(c, pad, y);
      y += c.height + gap;
    }
    return out.toDataURL("image/png");
  }

  function bindEvents() {
    $("btnRefreshPorts").addEventListener("click", async () => {
      await refreshPorts();
      showToast("已刷新串口列表");
    });

    $("btnConnect").addEventListener("click", async () => {
      const a = api();
      if (!a) return;
      if (state.mode === "connected") {
        await a.disconnect_serial();
        showToast("串口已断开");
      } else {
        const port = $("portSelect").value;
        if (!port) {
          showToast("未检测到可用串口，可先点击「仿真演示」体验");
          return;
        }
        const res = await a.connect_serial({
          port,
          baudrate: parseInt($("baudSelect").value, 10),
          databits: parseInt($("selDatabits").value, 10),
          parity: $("selParity").value,
          stopbits: parseFloat($("selStopbits").value),
          protocol: $("selProtocol").value,
          swap_red_ir: $("swSwapCh").checked,
        });
        if (!res.ok) showToast(res.error || "连接串口失败");
        else showToast(`已连接 ${port}`);
      }
    });

    const toggleSim = async () => {
      const a = api();
      if (!a) return;
      if (state.mode === "sim") {
        await a.stop_simulation();
        showToast("已停止仿真演示");
      } else {
        syncSimToBackend();
        await a.start_simulation();
        showToast("已启动 MAX30102 高保真生理仿真");
      }
    };
    $("btnSim").addEventListener("click", toggleSim);
    $("btnSimDrawer").addEventListener("click", toggleSim);

    // View Switcher
    document.querySelectorAll("#viewSwitcher .seg-btn").forEach((btn) => {
      btn.addEventListener("click", () => {
        state.activeView = btn.dataset.view;
        document.querySelectorAll("#viewSwitcher .seg-btn").forEach((b) => b.classList.toggle("active", b === btn));
        $("viewPpg").classList.toggle("active", state.activeView === "ppg");
        $("viewFft").classList.toggle("active", state.activeView === "fft");
        $("viewTrend").classList.toggle("active", state.activeView === "trend");
        pollTick();
      });
    });

    // Quick Canvas Chips
    $("quickFilterToggle").addEventListener("click", () => {
      $("swFilterMaster").checked = !$("swFilterMaster").checked;
      syncFilterToBackend();
      showToast($("swFilterMaster").checked ? "数字滤波已开启" : "数字滤波已关闭（显示原始信号）");
    });
    $("quickOverlayToggle").addEventListener("click", () => {
      state.wantOverlay = !state.wantOverlay;
      $("swOverlay").checked = state.wantOverlay;
      $("quickOverlayToggle").classList.toggle("active", state.wantOverlay);
    });
    $("quickInvertToggle").addEventListener("click", () => {
      $("swInvert").checked = !$("swInvert").checked;
      syncFilterToBackend();
    });

    // Toolbar Tools
    $("btnPause").addEventListener("click", async () => {
      const a = api();
      if (!a) return;
      state.paused = !state.paused;
      await a.set_paused(state.paused);
      $("btnPause").classList.toggle("active", state.paused);
      $("iconPause").classList.toggle("hidden", state.paused);
      $("iconPlay").classList.toggle("hidden", !state.paused);
      showToast(state.paused ? "波形显示已暂停" : "已恢复实时监测");
    });

    $("btnClear").addEventListener("click", async () => {
      const a = api();
      if (!a) return;
      await a.clear_data();
      showToast("波形与缓存已清空");
    });

    $("btnExportCsv").addEventListener("click", async () => {
      const a = api();
      if (!a) return;
      const res = await a.export_csv();
      if (res.ok) showToast(`已导出 ${res.count} 条记录至 CSV`);
      else if (!res.cancelled) showToast(res.error || "导出失败");
    });

    $("btnScreenshot").addEventListener("click", async () => {
      const a = api();
      if (!a) return;
      const dataUrl = composeScreenshotPng();
      const res = await a.save_png_dataurl(dataUrl);
      if (res.ok) showToast("高清波形图已保存");
      else if (!res.cancelled) showToast(res.error || "保存失败");
    });

    $("btnTheme").addEventListener("click", () => {
      const cur = document.documentElement.getAttribute("data-theme");
      const next = cur === "dark" ? "light" : "dark";
      document.documentElement.setAttribute("data-theme", next);
      $("iconMoon").classList.toggle("hidden", next === "dark");
      $("iconSun").classList.toggle("hidden", next === "light");
      if (state.lastFrame) applyFrame(state.lastFrame);
    });

    // Drawer Controls
    $("btnOpenDrawer").addEventListener("click", () => openDrawer());
    $("btnCloseDrawer").addEventListener("click", closeDrawer);
    $("drawerBackdrop").addEventListener("click", closeDrawer);
    document.addEventListener("keydown", (e) => {
      if (e.key === "Escape") closeDrawer();
    });
    document.querySelectorAll(".dtab").forEach((b) =>
      b.addEventListener("click", () => switchDrawerTab(b.dataset.tab))
    );

    // DSP Controls inside Drawer
    ["swFilterMaster", "swNotch", "swBandpass", "swSavgol", "swRemoveDc", "swInvert", "selSampleRate", "selWindowSec", "inpLinA", "inpLinB"].forEach((id) => {
      $(id).addEventListener("change", syncFilterToBackend);
    });
    $("swOverlay").addEventListener("change", () => {
      state.wantOverlay = $("swOverlay").checked;
      $("quickOverlayToggle").classList.toggle("active", state.wantOverlay);
    });
    $("swPeaks").addEventListener("change", () => {
      state.wantPeaks = $("swPeaks").checked;
    });
    $("rngLowcut").addEventListener("input", () => {
      $("lblLowcut").textContent = `${parseFloat($("rngLowcut").value).toFixed(2)} Hz`;
      syncFilterToBackend();
    });
    $("rngHighcut").addEventListener("input", () => {
      $("lblHighcut").textContent = `${parseFloat($("rngHighcut").value).toFixed(1)} Hz`;
      syncFilterToBackend();
    });
    $("rngOrder").addEventListener("input", () => {
      $("lblOrder").textContent = `${$("rngOrder").value} 阶`;
      syncFilterToBackend();
    });

    // Serial Options & Console
    const syncSerOpt = () => {
      const a = api();
      if (a) a.update_serial_options($("selProtocol").value, $("swSwapCh").checked);
    };
    $("selProtocol").addEventListener("change", syncSerOpt);
    $("swSwapCh").addEventListener("change", syncSerOpt);

    $("btnLogPause").addEventListener("click", () => {
      state.logPaused = !state.logPaused;
      $("btnLogPause").textContent = state.logPaused ? "继续滚动" : "暂停滚动";
    });
    $("btnLogClear").addEventListener("click", async () => {
      $("terminalLog").innerHTML = "";
      const a = api();
      if (a) await a.clear_logs();
    });

    document.querySelectorAll(".quick-cmds button").forEach((b) => {
      b.addEventListener("click", async () => {
        const a = api();
        if (!a) return;
        const res = await a.send_tx(b.dataset.cmd, false);
        if (!res.ok) showToast(res.error);
      });
    });

    const doSendTx = async () => {
      const a = api();
      if (!a) return;
      const txt = $("inpTx").value;
      if (!txt.trim()) return;
      const res = await a.send_tx(txt, $("chkTxHex").checked);
      if (res.ok) $("inpTx").value = "";
      else showToast(res.error);
    };
    $("btnSendTx").addEventListener("click", doSendTx);
    $("inpTx").addEventListener("keydown", (e) => {
      if (e.key === "Enter") doSendTx();
    });

    // Simulator Sliders & Presets
    const bindSimSlider = (id, lblId, fmt) => {
      $(id).addEventListener("input", () => {
        $(lblId).textContent = fmt(parseFloat($(id).value));
        syncSimToBackend();
      });
    };
    bindSimSlider("rngSimHr", "lblSimHr", (v) => `${Math.round(v)} BPM`);
    bindSimSlider("rngSimSpo2", "lblSimSpo2", (v) => `${v.toFixed(1)} %`);
    bindSimSlider("rngSim50", "lblSim50", (v) => `${Math.round(v)} cnt`);
    bindSimSlider("rngSimNoise", "lblSimNoise", (v) => `${Math.round(v)} cnt`);
    bindSimSlider("rngSimWander", "lblSimWander", (v) => `${Math.round(v)} cnt`);
    $("swSimFinger").addEventListener("change", syncSimToBackend);

    const presets = {
      normal: { hr: 75, spo2: 98.2, n50: 40, wn: 20, wander: 120, finger: true },
      noisy: { hr: 82, spo2: 97.6, n50: 210, wn: 80, wander: 360, finger: true },
      hypoxia: { hr: 118, spo2: 91.5, n50: 45, wn: 25, wander: 160, finger: true },
    };
    document.querySelectorAll(".preset-btn").forEach((b) => {
      b.addEventListener("click", async () => {
        const p = presets[b.dataset.preset];
        $("rngSimHr").value = p.hr;
        $("lblSimHr").textContent = `${p.hr} BPM`;
        $("rngSimSpo2").value = p.spo2;
        $("lblSimSpo2").textContent = `${p.spo2.toFixed(1)} %`;
        $("rngSim50").value = p.n50;
        $("lblSim50").textContent = `${p.n50} cnt`;
        $("rngSimNoise").value = p.wn;
        $("lblSimNoise").textContent = `${p.wn} cnt`;
        $("rngSimWander").value = p.wander;
        $("lblSimWander").textContent = `${p.wander} cnt`;
        $("swSimFinger").checked = p.finger;
        syncSimToBackend();
        const a = api();
        if (a && state.mode !== "sim") await a.start_simulation();
        showToast("已切换演示场景");
      });
    });

    window.addEventListener("resize", () => {
      if (state.lastFrame) applyFrame(state.lastFrame);
    });
  }

  // Expose hook for automated visual preview / debugging
  window.__OxyPulseApplyFrame = applyFrame;
  window.__OxyPulseOpenDrawer = openDrawer;
  window.__OxyPulseSetTheme = (theme) => {
    document.documentElement.setAttribute("data-theme", theme);
    $("iconMoon").classList.toggle("hidden", theme === "dark");
    $("iconSun").classList.toggle("hidden", theme === "light");
    if (state.lastFrame) applyFrame(state.lastFrame);
  };

  async function boot() {
    bindEvents();
    if (api()) {
      await refreshPorts();
      syncFilterToBackend();
      setInterval(pollTick, 42);
      pollTick();
    } else {
      window.addEventListener("pywebviewready", async () => {
        await refreshPorts();
        syncFilterToBackend();
        setInterval(pollTick, 42);
        pollTick();
      });
    }
  }

  boot();
})();
