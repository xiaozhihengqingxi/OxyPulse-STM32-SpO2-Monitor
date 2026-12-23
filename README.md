# OxyPulse · 基于 STM32 与 MAX30102 的四层板可穿戴血氧与心率监测系统

[![PCB](https://img.shields.io/badge/PCB-4--Layer%2037.1%C3%9732.6mm-1D4ED8?style=flat-square)](hardware)
[![MCU](https://img.shields.io/badge/MCU-STM32F103C8T6%2072MHz-0052CC?style=flat-square)](firmware/xueyang)
[![Sensor](https://img.shields.io/badge/Sensor-MAX30102%2018--bit%20100Hz-0D9488?style=flat-square)](firmware/xueyang/code/max30102.c)
[![Display](https://img.shields.io/badge/Display-1.3%22%20SH1106%20OLED-059669?style=flat-square)](firmware/xueyang/code/oled.c)
[![Host](https://img.shields.io/badge/PC%20Host-Python%20%2B%20SciPy%20%2B%20WebView2-7C3AED?style=flat-square)](host)
[![Build](https://img.shields.io/badge/Keil%20AC6%2FAC5-0%20Error%200%20Warning-16A34A?style=flat-square)](firmware/xueyang/MDK-ARM/xueyang.uvprojx)
[![License](https://img.shields.io/badge/License-MIT-slate?style=flat-square)](LICENSE)

> **独立完成的端到端嵌入式硬件与信号处理项目**：基于 **嘉立创 EDA 专业版** 完成 **`37.084 mm × 32.639 mm` 四层可穿戴 PCB**（Top Signal / Inner1 GND / Inner2 3V3 / Bottom Signal）原理图与高密度双面贴装布局设计，搭载 **STM32F103C8T6** 主控、**MAX30102** 反射式光电前端、**1.3 寸 SH1106 OLED**（1×4 排母直插）与 **CR1220 VBAT** 掉电保持电路，并配套自研 **OxyPulse** PC 端实时数字滤波与频谱分析上位机，实现接近商用指夹/腕表式血氧仪的平稳测量体验。

| 四层板 3D 正面视图（STM32F103C8T6 / TYPE-C / LDO / OLED 排针 / RGB） | 四层板 3D 背面视图（MAX30102 / CR1220 电池座 / 双按键 / UART1 / SWD） |
| :---: | :---: |
| <img src="hardware/pcb_3d_top.png" width="100%" alt="四层板3D正面视图" /> | <img src="hardware/pcb_3d_bottom.png" width="100%" alt="四层板3D背面视图" /> |

---

## 核心工程亮点

- **四层可穿戴高密度 PCB 设计（`37.084 × 32.639 mm`，完整地/电源内电层）**
  采用标准嘉立创 `JLC04161H-7628` 四层叠层（总板厚 `1.5862 mm`）：`TopLayer (1 oz 信号)` — `Inner1 (0.5 oz 完整 GND 平面)` — `Inner2 (0.5 oz 独立 3V3 电源平面)` — `BottomLayer (1 oz 信号)`；3 mm 圆角外框 + 上下表带穿槽，正反双面高密度布局（正面核心数字与供电电路，背面贴肤侧 MAX30102 光电窗口 + CR1220 备电 + 定制双校徽丝印），为 400 kHz I2C 与微弱 PPG 光电信号提供低阻抗回流路径与电磁屏蔽。
- **100 Hz Data-Ready 硬件节拍同步（零 TIM 定时器占用）**
  通过向 MAX30102 写入 `REG_SPO2_CONFIG = 0x27` 设定片内 18-bit Σ-Δ ADC 采样率 `100 Hz`（411 µs 脉宽），由传感器每 `10 ms` 拉低 `INT (PB5)` 引脚触发 STM32 读取 6 字节 FIFO，从根本上消除 MCU 晶振与传感器振荡器频差导致的 FIFO 漂移。
- **共享 I2C1 总线 + 分时按页刷新（单拍 `9.17 ms < 10 ms` 零丢点）**
  MAX30102（`0xAE`）与 1.3 寸 SH1106 OLED（`0x78`）共用硬件 400 kHz I2C1（`PB6/PB7`）；针对 SH1106 的 132×64 物理显存与 `0x02` 列偏移完成底层消花纹驱动，并将整屏 8 页刷新（`23.2 ms`）拆分为 `oled_proc()` **每 10 ms 突发刷新 1 页（`2.9 ms`）**，单拍总耗时 = 读传感器 `0.35 ms` + 串口 `5.90 ms` + 刷 1 页 OLED `2.90 ms` = **`9.17 ms < 10 ms`**。
- **无 FPU 纯 32 位定点抗重搏波算法 + 5 级成品级平稳滤波**
  下位机全程零浮点运算（静态区分配大数组，规避 1 KB 默认主栈溢出）：最小峰距 `RR_MIN_PT = 30`（0.30 s → 200 BPM 上限）+ 42% 次高峰幅值抗重搏波门控 + 高频/局部运动脉冲门控 + `±20%` 中位内点均值心率 + 12 周期两谷插值查表血氧；叠加上层 **放指 0.4 s 直流回填消台阶 → 2.5 s 稳定门 → 5 点中值 → 跳变 3 次确认 → 定点×16 限速 EMA（`±3 BPM/s`, `±1%/s`）→ `±0.69` 施密特滞回防跳字**，严格约束输出 **HR `40~200 BPM`、SpO₂ `90~100%`**。
- **双校徽矢量线条开机动画 + 3 主界面分层 OLED 交互**
  开机 5 秒预热期间逐笔勾勒 254 段矢量线条（左：江苏科技大学校徽，右：海洋学院院徽），全部矢量线段与 3 张 `64×64` 单色照片（Atkinson 抖动 + 漫画黑线保留）以 `const` 存放 Flash（仅占 `2.5 KB`，0 字节额外 SRAM）。
- **OxyPulse PC 端实时数字滤波与双端对照上位机**
  基于 Python + SciPy + Edge WebView2：集成 50 Hz IIR 陷波、0.5~5.0 Hz 零相位 Butterworth 带通、Savitzky-Golay 形态平滑、时域峰距与归一化自相关双校验、独立时间基准平稳器，支持双通道 PPG 叠加对比、实时 FFT 频谱、历史趋势以及 10 列 CSV / 高清 PNG 一键导出。

---

## 四层板硬件设计（嘉立创 EDA 专业版）

> 完整高清 PDF 工程图纸已归档至 [`hardware/`](hardware)：
> - 原理图 PDF（2 页）：[`OxyPulse_Schematic_4Layer_V1.0.pdf`](hardware/OxyPulse_Schematic_4Layer_V1.0.pdf)
> - 四层 PCB 图纸合集 PDF（3D / 2D / 布线 / 层叠）：[`OxyPulse_PCB_4Layer_V1.0.pdf`](hardware/OxyPulse_PCB_4Layer_V1.0.pdf)

### 1. 四层叠层结构与 2D 布局布线

- **外形尺寸**：`37.084 mm × 32.639 mm`（`R = 3 mm` 圆角可穿戴腕表式板框，上下对称条形表带开槽 + 对角定位孔）
- **四层物理叠层（`JLC04161H-7628`，板厚 `1.5862 mm`）**：
  - **L1 TopLayer（顶层，1 oz / 0.035 mm）**：主控 `STM32F103C8T6`、TYPE-C 16PIN、`AMS1117-3.3` LDO、8 MHz / 32.768 kHz 双晶振、复位按键、LED / RGB 及 GPIO 测试点
  - **L2 Inner1（内层 1，0.5 oz / 0.0152 mm）**：完整 **GND 参考地平面**，显著降低高速时钟与 I2C 回流环路面积
  - **L3 Inner2（内层 2，0.5 oz / 0.0152 mm）**：独立 **3V3 电源内电层**，配合 4×100 nF 芯片近端去耦电容与 2×10 µF 储能电容实现低纹波供电
  - **L4 BottomLayer（底层，1 oz / 0.035 mm）**：贴肤侧 `MAX30102` 光电传感器模块、`CR1220` 纽扣电池座 + `BAT54C` VBAT 自动切换、`SW1/SW2` 硬件消抖按键、`UART1` 与 `SWD` 排针接口

| 2D PCB 顶层预览（Top） | 2D PCB 底层预览（Bottom） |
| :---: | :---: |
| <img src="hardware/pcb_2d_top.png" width="100%" alt="2D PCB顶层预览" /> | <img src="hardware/pcb_2d_bottom.png" width="100%" alt="2D PCB底层预览" /> |

| 四层板全层走线与覆铜视图 | 四层板物理堆叠参数（JLC04161H-7628） |
| :---: | :---: |
| <img src="hardware/pcb_layout_routing.png" width="100%" alt="四层板全层布线视图" /> | <img src="hardware/pcb_4layer_stackup.png" width="100%" alt="四层板物理堆叠参数" /> |

### 2. 系统原理图（2 页完整电路）

| 图页 1：主控电路（MCU / TYPE-C / LDO / 晶振 / 复位 / BOOT / SWD） | 图页 2：外设接口（MAX30102 / 1.3" OLED 排针 / VBAT / RGB / 按键 / UART1） |
| :---: | :---: |
| <img src="hardware/schematic_1_mcu.png" width="100%" alt="原理图页1-主控电路" /> | <img src="hardware/schematic_2_peripherals.png" width="100%" alt="原理图页2-外设接口" /> |

### 3. PCB 模块位号与引脚映射（含模块化排针直插设计）

| 功能模块 | PCB 位号 / 封装 | STM32F103C8T6 引脚 | 设计说明 |
| :--- | :--- | :--- | :--- |
| **主控 MCU** | `U3` (`LQFP-48`, Top) | 72 MHz (`X1` 8 MHz + `X2` 32.768 kHz) | 引出 `TP1~TP6` / `TP10~TP11` 测试点（`PA0~PA3`, `PB8~PB11`） |
| **1.3" SH1106 OLED** | `H2` (`1×4P 2.54mm` 排针, 顶部居中) | `PB6` (SCL), `PB7` (SDA), `3V3`, `GND` | 封装库无现成 OLED 封装，板载 1×4 排针**焊排母后直插 1.3 寸 OLED 模块**，与 MAX30102 共用硬件 I2C1 |
| **MAX30102 血氧模块** | `U5` (`2×4P` 模块焊盘, Bottom 丝印 `MAX10302`) | `PB6` (SCL), `PB7` (SDA), `PB5` (INT), `3V3`, `GND` | 位于 PCB 底层贴肤侧，400 kHz I2C1 通信 + `PB5` 100 Hz Data-Ready 中断同步 |
| **TYPE-C 供电与降压** | `USB1` (`TYPE-C 16PIN`) + `U1` (`AMS1117-3.3`) | `PA12` (`USB_D+`), `PA11` (`USB_D-`) | CC1/CC2 `5.1kΩ` 下拉、D+ `1.5kΩ` 上拉；`+5V → 3V3` 配合 `C1/C2 (10µF)` 与 `C4~C7 (4×100nF)` 去耦 |
| **VBAT 备用电源** | `U6` (`CR1220` 电池座) + `U7` (`BAT54C`) | `VBAT` (Pin 1) | 双肖特基二极管实现 `3V3` 与纽扣电池无感切换，保障内部 RTC 掉电持续走时 |
| **SWD 调试下载口** | `H1` (`1×4P 2.54mm`, Bottom 丝印 `SW下载口`) | `PA13` (SWDIO), `PA14` (SWCLK), `3V3`, `GND` | 标准 4 线 ST-Link 下载与在线仿真接口（带 `C8 100nF` 去耦） |
| **USART1 串口引出** | `H3` (`1×4P 2.54mm`, Bottom 丝印 `UART1`) | `PA9` (TX), `PA10` (RX), `3V3`, `GND` | `115200 bps, 8-N-1` 对接上位机，100 Hz 上传 KV / CSV 实时数据 |
| **按键与指示灯** | `SW0` (复位), `SW1/SW2` (Bottom), `LED1/2`, `LED6` (RGB) | `NRST`, `PA4/PA5`, `PC13`, `PA6/PA7/PB0` | `SW1/SW2` 均带 `100nF` 硬件 RC 消抖；`LED2 (PC13)` 心跳指示，`LED6` 3528 RGB 三色状态灯 |

> **软硬件版本备注**：下位机固件已完成完整上机联调与精度验证（原型联调固件中双按键映射在 `PB12/PB13`，移植至本四层 PCB 实体板时仅需将 `code/fun.h` 中的按键宏切换为 `PA4/PA5` 即可无缝适配，其余 I2C1 `PB6/PB7`、MAX30102 `INT (PB5)`、USART1 `PA9/PA10`、心跳灯 `PC13` 与 SWD 引脚定义 100% 一致）。

---

## 系统架构与算法流水线

<p align="center">
  <img src="docs/images/system_architecture.png" width="92%" alt="系统总体软硬件架构图" />
</p>

<p align="center">
  <img src="docs/images/algorithm_pipeline.png" width="92%" alt="100Hz 同步采集与 5 级平稳滤波流程图" />
</p>

---

## 实机运行效果与验证

### 1. 下位机 OLED 全生命周期界面实景（真机显存像素级渲染）

| 开机双校徽矢量线条动画（5 s 预热） | `LOGO (3/3)` 作者照片墙（3 张 64×64） |
| :---: | :---: |
| <img src="docs/images/oled_boot_anim.png" width="100%" /> | <img src="docs/images/oled_ui_logo.png" width="100%" /> |

| `RESULT` 全 4 态（无指 / 校准 / 锁定运行 / 冻结） | `WAVEFORM` 选通道与 RED / IR 全屏波形 |
| :---: | :---: |
| <img src="docs/images/oled_ui_result.png" width="100%" /> | <img src="docs/images/oled_ui_wave.png" width="100%" /> |

### 2. 上位机 + 下位机真实人体指尖联调对比

- **刚放上手指瞬间**：红外直流由 `~3,000` 跃升至 `~82,755` 产生按压瞬态尖峰，双端自动进入「稳定校准 / 计算中」态，**零异常跳变**；
- **平稳锁定后**：PC 上位机锁定 **`SpO₂ = 99.8% / HR = 76 BPM`**，STM32 下位机同步输出 **`SpO₂ = 100% / HR = 77 BPM`**（心率偏差仅 `1 BPM`，血氧偏差仅 `0.2%`）。

| 放指瞬间瞬态拦截（稳定校准中） | 稳态锁定实测（PC 99.8%/76 BPM vs MCU 100%/77 BPM） |
| :---: | :---: |
| <img src="docs/images/host_live_touch.png" width="100%" /> | <img src="docs/images/host_live_locked.png" width="100%" /> |

### 3. 36 秒抗运动抖动压力测试 & 45~185 BPM 全量程精度

- **36 秒压力测试**：静息 + 2 s 剧烈高频抖动 15 秒区间内，下位机 HR 全程稳锁 `75 BPM`（波动 **`0 BPM`**），阶跃升至 `105 BPM` 时以 `±3 BPM/s` 平滑跟进；
- **全量程精度与编译占用**：`45 / 60 / 75 / 95 / 120 / 150 / 185 BPM`（强重搏波 + 50 Hz + 噪声）单窗误差全为 **`0 BPM`**；`420 BPM` 高频伪信号与 `77%` 低血氧拦截率 **`100%`**；Keil UV4（AC6/AC5）均 **`0 Error / 0 Warning`**（Flash `40.2 KB / 64 KB`，SRAM `12.5 KB / 20 KB`）。

<p align="center">
  <img src="docs/images/stabilizer_36s_test.png" width="90%" alt="36秒抗运动抖动对比测试" />
</p>
<p align="center">
  <img src="docs/images/accuracy_and_footprint.png" width="90%" alt="全量程精度与资源占用" />
</p>

---

## 目录结构

```text
OxyPulse-STM32-SpO2-Monitor/
├── hardware/                    # 四层板 PCB 硬件图纸（嘉立创 EDA 专业版导出）
│   ├── OxyPulse_Schematic_4Layer_V1.0.pdf   # 2 页完整原理图 PDF（主控电路 + 外设接口）
│   ├── OxyPulse_PCB_4Layer_V1.0.pdf         # 6 页四层 PCB 图纸合集 PDF（3D / 2D / 布线 / 叠层）
│   ├── schematic_1_mcu.png / schematic_2_peripherals.png
│   ├── pcb_3d_top.png / pcb_3d_bottom.png / pcb_3d_top_ortho.png / pcb_3d_bottom_ortho.png
│   ├── pcb_2d_top.png / pcb_2d_bottom.png / pcb_layout_routing.png / pcb_4layer_stackup.png
├── firmware/xueyang/            # STM32F103C8T6 下位机完整 Keil uVision + CubeMX 工程
│   ├── code/                    # 核心手写模块（与 CubeMX Core/ 彻底解耦，防重生成覆盖）
│   │   ├── headfile.h           # 统一总头文件与全局状态声明
│   │   ├── fun.c / fun.h        # 6 路非阻塞调度、5 级平稳滤波、按键状态机、OLED 分层 UI
│   │   ├── max30102.c / .h      # MAX30102 100 Hz 驱动与 18-bit FIFO 拼接
│   │   ├── spo2.c / spo2.h      # 纯定点抗重搏波血氧/心率核心算法
│   │   ├── oled.c / oled.h      # 1.3 寸 SH1106 驱动、UI 原语与分帧刷屏
│   │   ├── oled_font.h          # 6x8 / 8x16 ASCII 点阵字库
│   │   └── oled_img.h           # 双校徽 254 段矢量线条 + 3 张 64x64 单色位图
│   ├── Core/                    # STM32CubeMX 生成的外设底层初始化
│   ├── Drivers/                 # STM32F1xx HAL & CMSIS 驱动
│   └── MDK-ARM/xueyang.uvprojx  # Keil uVision 5 工程（支持 ARMCLANG V6 & ARMCC V5）
├── host/                        # OxyPulse PC 端实时监控与数字滤波上位机
│   ├── main.py                  # WebView2 桌面入口（支持 --demo 离线生理信号仿真）
│   ├── core/                    # 串口解析 (serial_manager)、DSP 引擎 (dsp_engine)、桥接 (bridge)、仿真器
│   ├── web/                     # Retina 60fps Canvas 波形 / FFT / 趋势前端界面
│   └── requirements.txt
└── docs/                        # 技术架构图、实测图与深度详解 PDF 文档
    ├── STM32下位机_改写版代码结构与全流程详解.pdf
    └── OxyPulse_代码结构与运行流程详解.pdf
```

---

## 快速开始

### 1. 下位机固件编译与烧录
1. 使用 **Keil MDK-ARM (uVision 5)** 打开 `firmware/xueyang/MDK-ARM/xueyang.uvprojx`；
2. 直接点击 **Build (F7)**（已实测 ARMCLANG V6.16 与 ARMCC V5.06 均 `0 Error, 0 Warning`）；
3. 通过 ST-Link 连接板载 `H1 (SW下载口: PA13/PA14)` 烧录至 STM32F103C8T6，上电 5 秒播放双校徽动画后即进入 `DATA` 主界面。

### 2. 上位机运行（支持真机串口与离线仿真）
```bash
cd host
pip install -r requirements.txt
python main.py          # 连接 UART1 串口 (115200 bps) 实时监测
python main.py --demo   # 无需硬件，直接启动高保真 MAX30102 生理信号仿真
```

---

## 技术文档与图纸

- [四层板系统原理图 (PDF · 2 页)](hardware/OxyPulse_Schematic_4Layer_V1.0.pdf)
- [四层板 PCB 3D / 2D / 布线 / 叠层图纸合集 (PDF · 6 页)](hardware/OxyPulse_PCB_4Layer_V1.0.pdf)
- [STM32 下位机代码结构与全流程详解 (PDF)](docs/STM32下位机_改写版代码结构与全流程详解.pdf)
- [OxyPulse 上位机代码结构与运行流程详解 (PDF)](docs/OxyPulse_代码结构与运行流程详解.pdf)

---

## License

本项目采用 [MIT License](LICENSE) 开源。
