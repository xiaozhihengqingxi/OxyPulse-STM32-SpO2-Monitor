"""
Physiological MAX30102 Reflective PPG Simulator mirroring the user's STM32F103C8T6 firmware.

Emits telemetry in the exact format of `main.c`:
  red=127401, ir=111262, HR=75, HRvalid=1, SpO2=98, SPO2Valid=1, finger=1
"""

from __future__ import annotations

import math
import time
from dataclasses import dataclass
from typing import List

import numpy as np

from .serial_manager import PPGSample


@dataclass
class SimulatorParams:
    sample_rate_hz: float = 100.0
    heart_rate_bpm: float = 75.0
    target_spo2: float = 98.2
    noise_50hz_amp: float = 45.0
    white_noise_amp: float = 22.0
    baseline_wander_amp: float = 140.0
    finger_present: bool = True


class MAX30102Simulator:
    """Real-time stateful generator mimicking STM32 + MAX30102 telemetry."""

    def __init__(self, params: SimulatorParams | None = None) -> None:
        self.params = params or SimulatorParams()
        self._t = 0.0
        self._phase = 0.0
        self._rng = np.random.default_rng(42)

    @staticmethod
    def _solve_r_for_spo2(target_spo2: float) -> float:
        """Invert Maxim quadratic SpO2 = -45.060*R^2 + 30.354*R + 94.845."""
        s = max(65.0, min(99.9, float(target_spo2)))
        a = -45.060
        b = 30.354
        c = 94.845 - s
        disc = max(0.0, b * b - 4.0 * a * c)
        r = (-b - math.sqrt(disc)) / (2.0 * a)
        return max(0.35, min(1.5, r))

    @staticmethod
    def _cardiac_pulse_shape(phase_01: float) -> float:
        """Synthesize one reflective PPG pulse cycle with systolic dip & dicrotic notch."""
        systole = 1.00 * math.exp(-((phase_01 - 0.16) / 0.055) ** 2)
        shoulder = 0.36 * math.exp(-((phase_01 - 0.27) / 0.085) ** 2)
        dicrotic = 0.26 * math.exp(-((phase_01 - 0.44) / 0.095) ** 2)
        runoff = 0.12 * math.exp(-((phase_01 - 0.65) / 0.14) ** 2)
        return -((systole + shoulder + dicrotic + runoff) - 0.34)

    def step(self, n_samples: int) -> List[PPGSample]:
        p = self.params
        fs = max(10.0, float(p.sample_rate_hz))
        dt = 1.0 / fs
        samples: List[PPGSample] = []

        if not p.finger_present:
            for _ in range(n_samples):
                self._t += dt
                red_i = max(0, int(round(1150.0 + float(self._rng.normal(0.0, 18.0)))))
                ir_i = max(0, int(round(980.0 + float(self._rng.normal(0.0, 16.0)))))
                raw = f"red={red_i}, ir={ir_i}, HR=-999, HRvalid=0, SpO2=-999, SPO2Valid=0, finger=0"
                samples.append(
                    PPGSample(
                        timestamp=time.perf_counter(),
                        red=float(red_i),
                        ir=float(ir_i),
                        raw_text=raw,
                        mcu_hr=-999,
                        mcu_hr_valid=False,
                        mcu_spo2=-999,
                        mcu_spo2_valid=False,
                        mcu_finger=False,
                        is_warmup=False,
                    )
                )
            return samples

        # Typical MAX30102 counts at LED_PA=0x24 (~7mA) & ADC_RGE=4096nA
        red_dc = 127150.0
        ir_dc = 111050.0
        ir_ac_scale = 480.0
        target_r = self._solve_r_for_spo2(p.target_spo2)
        red_ac_scale = ir_ac_scale * target_r * (red_dc / ir_dc)

        mcu_hr_int = int(round(p.heart_rate_bpm))
        mcu_spo2_int = int(round(p.target_spo2))

        for _ in range(n_samples):
            self._t += dt
            inst_hr = p.heart_rate_bpm + 1.8 * math.sin(2.0 * math.pi * 0.22 * self._t)
            self._phase = (self._phase + (inst_hr / 60.0) * dt) % 1.0

            pulse = self._cardiac_pulse_shape(self._phase)
            resp_wander = p.baseline_wander_amp * math.sin(2.0 * math.pi * 0.23 * self._t)
            mains_50 = p.noise_50hz_amp * math.cos(2.0 * math.pi * 50.0 * self._t + 0.4)
            n_red = float(self._rng.normal(0.0, p.white_noise_amp))
            n_ir = float(self._rng.normal(0.0, p.white_noise_amp * 0.9))

            red_val = red_dc + red_ac_scale * pulse + resp_wander * 1.08 + mains_50 + n_red
            ir_val = ir_dc + ir_ac_scale * pulse + resp_wander * 0.95 + mains_50 * 0.9 + n_ir

            red_i = max(0, min(262143, int(round(red_val))))
            ir_i = max(0, min(262143, int(round(ir_val))))

            raw = (
                f"red={red_i}, ir={ir_i}, HR={mcu_hr_int}, HRvalid=1, "
                f"SpO2={mcu_spo2_int}, SPO2Valid=1, finger=1"
            )
            samples.append(
                PPGSample(
                    timestamp=time.perf_counter(),
                    red=float(red_i),
                    ir=float(ir_i),
                    raw_text=raw,
                    mcu_hr=mcu_hr_int,
                    mcu_hr_valid=True,
                    mcu_spo2=mcu_spo2_int,
                    mcu_spo2_valid=True,
                    mcu_finger=True,
                    is_warmup=False,
                )
            )

        return samples
