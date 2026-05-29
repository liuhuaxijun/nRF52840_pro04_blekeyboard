# pro_keyboard

基于 Nordic nRF52840 / NCS / Zephyr 的 17 键三模数字小键盘固件项目。

本工程面向自定义硬件板 `mini_keyboard/nrf52840`，当前已实现或接入 USB HID、BLE HID、矩阵按键、旋钮编码器、模式切换、电池采样、WS2812 按键灯效、LVGL 状态屏和 USB CDC 上位机协议等模块。2.4G 模式目前只保留模式识别和架构占位，尚未实现私有 2.4G 协议与接收器固件。

## 功能特性

- **主控平台**：E73-2G4M08S1C 模块，核心为 nRF52840。
- **输入**：6x4 电气矩阵，17 个有效键位；EC11 旋钮通过 Zephyr `gpio-qdec` 接入。
- **键盘映射**：矩阵坐标通过 `hid_keymap` 映射为标准 HID Usage。
- **USB HID**：枚举为键盘设备，支持键盘报告和 Consumer Control 报告。
- **BLE HID**：基于 HOGP，支持广播、配对、bond、重连、Battery Service 和 Device Information Service。
- **连接管理**：三段模式开关通过 ADC 判断 USB / 2.4G / BLE 档位，并由 `connection_manager` 路由到当前活动传输。
- **2.4G 预留**：模式可识别，但当前返回不支持，不发送 HID 输入。
- **电池监测**：通过受控分压 + SAADC 周期采样 VBAT，并估算 0%~100% 电量档位。
- **RGB 灯效**：WS2812 SPI 驱动，支持按键渐隐灯效、基础亮度和空闲断电。
- **显示模块**：ST7789V 横屏 + LVGL，显示时间、电量、充电状态、低功耗状态和当前模式。
- **上位机协议**：USB CDC ACM 通道，支持固件信息、时间同步、主题 RGB 等协议能力。
- **低功耗**：基于 CAF power event 与应用空闲超时管理，默认 20 秒进入低功耗状态。

## 默认键位

| 矩阵坐标 | 功能 | HID 报告类型 |
| --- | --- | --- |
| `[0,3]` | 静音 | Consumer Control |
| `[1,0]` | Num Lock | Keyboard |
| `[1,1]` | Keypad `/` | Keyboard |
| `[1,2]` | Keypad `*` | Keyboard |
| `[1,3]` | Keypad `-` | Keyboard |
| `[2,0]` | Keypad `7` | Keyboard |
| `[2,1]` | Keypad `8` | Keyboard |
| `[2,2]` | Keypad `9` | Keyboard |
| `[3,0]` | Keypad `4` | Keyboard |
| `[3,1]` | Keypad `5` | Keyboard |
| `[3,2]` | Keypad `6` | Keyboard |
| `[3,3]` | Keypad `+` | Keyboard |
| `[4,0]` | Keypad `1` | Keyboard |
| `[4,1]` | Keypad `2` | Keyboard |
| `[4,2]` | Keypad `3` | Keyboard |
| `[5,0]` | Keypad `0` | Keyboard |
| `[5,1]` | Keypad `.` | Keyboard |
| `[5,3]` | Keypad Enter | Keyboard |

旋钮默认映射：

| 操作 | 功能 | HID 报告类型 |
| --- | --- | --- |
| 顺时针 | 音量加 | Consumer Control |
| 逆时针 | 音量减 | Consumer Control |

## 硬件资源

主要硬件连接在自定义板级文件中描述：

- 板级定义：`boards/atlhxj/mini_keyboard/`
- Devicetree：`boards/atlhxj/mini_keyboard/mini_keyboard.dts`
- 引脚复用：`boards/atlhxj/mini_keyboard/mini_keyboard-pinctrl.dtsi`
- 自定义 binding：`dts/bindings/`

关键资源摘要：

| 功能 | 资源 |
| --- | --- |
| 主控 | nRF52840 QIAA |
| 行线 | P0.15、P0.07、P0.12、P0.04、P1.09、P0.08 |
| 列线 | P0.05、P0.06、P0.26、P0.30 |
| 旋钮 A/B | P0.10、P1.06 |
| RGB 数据 | SPI1，WS2812 chain-length 17 |
| RGB 电源使能 | P0.13 |
| 屏幕 | SPI3 + ST7789V，320x172，横屏 |
| 屏幕背光 | P1.11，低有效 |
| 电池 ADC | AIN7 / P0.31 |
| 电池分压使能 | P0.09 |
| 模式开关 ADC | AIN5 / P0.29 |
| IP5306 I2C | TWIM1，当前默认关闭 |
| USB | nRF52840 USB device |

> 注意：当前 RGB 使用 SPI1；IP5306 计划使用 TWIM1。nRF52840 的 SPI1 与 TWIM1 共享同一个串行外设实例，因此默认配置关闭 `CONFIG_KBD_IP5306`，避免与 RGB 冲突。

## 项目结构

```text
.
├── CMakeLists.txt                    # Zephyr 应用入口和模块源码列表
├── Kconfig                           # 应用级 Kconfig 选项
├── prj.conf                          # 默认功能配置
├── pm_static.yml                     # 静态分区配置
├── sysbuild/                         # sysbuild 入口
├── boards/atlhxj/mini_keyboard/      # 自定义 nRF52840 板级定义
├── dts/bindings/                     # 自定义 devicetree binding
├── src/                              # 固件源码
├── docs/                             # 设计与调试文档
└── extern/                           # 原理图、芯片手册等外部资料
```

核心源码模块：

| 模块 | 说明 |
| --- | --- |
| `main.c` | 初始化 App Event Manager，其他模块通过 `SYS_INIT` 接入启动流程。 |
| `matrix_scan.c` | 基于 Zephyr input 矩阵设备接收按键事件。 |
| `matrix_caf_bridge.c` | 将 input 事件桥接为 CAF button event / 应用事件。 |
| `hid_keymap.c` | 物理矩阵坐标和旋钮方向到 HID usage 的映射表。 |
| `hid_report_builder.c` | 构造键盘报告和 Consumer Control 报告。 |
| `usb_hid_transport.c` | USB HID 传输。 |
| `ble_hid_transport.c` | BLE HOGP 传输。 |
| `connection_manager.c` | 根据模式开关选择活动 HID 传输。 |
| `mode_switch.c` | ADC 三段模式开关检测。 |
| `battery.c` | 电池电压采样与百分比估算。 |
| `encoder.c` | 旋钮方向解析。 |
| `led_strip_service.c` | WS2812 灯带服务。 |
| `display.c` | LVGL 状态屏。 |
| `host_cdc_protocol.c` | USB CDC 上位机协议。 |
| `power_mgr.c` | 应用低功耗状态管理。 |

## 构建环境

推荐使用 Nordic nRF Connect SDK / Zephyr 环境构建。项目文档以 NCS 3.2.x 环境为目标，实际构建前请确保已安装：

- nRF Connect SDK / Zephyr SDK
- `west`
- CMake、Ninja、Python 依赖
- nRF Command Line Tools，或 VS Code nRF Connect 扩展

如果使用 VS Code，可直接通过 nRF Connect 扩展打开本仓库并选择自定义板 `mini_keyboard/nrf52840` 构建。

## 构建

在已激活 Zephyr/NCS 环境的终端中执行：

```powershell
west build -b mini_keyboard/nrf52840 . --pristine
```

如果使用 sysbuild：

```powershell
west build --sysbuild -b mini_keyboard/nrf52840 . --pristine
```

常用增量构建：

```powershell
west build
```

构建产物通常位于：

```text
build/project_ble_keyboard/zephyr/
```

常见固件文件：

- `zephyr.hex`
- `zephyr.bin`
- `zephyr.elf`

## 烧录

连接 nRF52840 调试器后执行：

```powershell
west flash
```

也可以使用 nRF Connect for Desktop / Programmer 或 VS Code nRF Connect 扩展烧录构建产物。

## 调试日志

默认配置开启 RTT 日志：

```text
CONFIG_USE_SEGGER_RTT=y
CONFIG_RTT_CONSOLE=y
CONFIG_LOG_BACKEND_RTT=y
```

可通过 J-Link RTT Viewer、nRF Connect VS Code 串口/RTT 工具或其他 RTT 客户端查看日志。

常用调试开关：

| 配置项 | 作用 |
| --- | --- |
| `CONFIG_KBD_HID_KEYMAP_PRESS_LOG` | 按键时打印 HID usage。 |
| `CONFIG_KBD_HID_KEYMAP_DEBUG_LOG` | 启动时打印完整键位表。 |
| `CONFIG_KBD_BATTERY_DEBUG_LOG` | 打印电池采样值。 |
| `CONFIG_KBD_MODE_SWITCH_DEBUG_LOG` | 打印模式开关周期采样。 |
| `CONFIG_KBD_LED_EFFECT_DEBUG_LOG` | 打印灯效调试日志。 |
| `CONFIG_KBD_BLE_HID_DEBUG_LOG` | 打印 BLE HID 调试日志。 |

## 当前默认配置

`prj.conf` 中默认启用：

- GPIO、ADC、I2C、SPI
- Zephyr input 矩阵键盘、input keymap、gpio qdec
- CAF / App Event Manager
- USB HID + USB CDC ACM
- BLE HID / HIDS / BAS / DIS / settings / NVS
- ST7789V + LVGL 显示
- 电池采样
- 三段模式开关
- WS2812 按键灯效
- RTT 日志

默认关闭：

- `CONFIG_KBD_IP5306`：避免与 RGB 的 SPI1/TWIM1 外设实例冲突。
- `CONFIG_KBD_RF_2G`：2.4G 协议尚未实现。

## Flash 分区

当前 `pm_static.yml` 预留：

| 分区 | 地址范围 | 大小 | 用途 |
| --- | --- | --- | --- |
| `app` | `0x00000` - `0xf8000` | `0xf8000` | 应用固件区域 |
| `settings_storage` | `0xf8000` - `0x100000` | `0x8000` | settings / NVS 存储 |

板级 DTS 中也保留了 MCUBoot 双槽分区描述，用于后续升级方案演进。

## 相关文档

`docs/` 目录包含更细的设计和调试记录：

- `docs/总体规划.md`
- `docs/矩阵按键.md`
- `docs/键盘映射.md`
- `docs/USB_HID.md`
- `docs/BLE_HID.md`
- `docs/模式切换开关.md`
- `docs/旋钮编码器.md`
- `docs/电池电量.md`
- `docs/低功耗.md`
- `docs/按键灯效.md`
- `docs/显示模块.md`
- `docs/上位机.md`

`extern/` 目录保存原理图和芯片手册等资料，适合硬件 bring-up 时对照使用。

## 开发注意事项

1. **键位修改**：优先修改 `src/hid_keymap.c`；如果物理矩阵发生变化，再同步修改 `mini_keyboard.dts` 中的 `actual-key-mask` 和 `input-keymap`。
2. **模式切换阈值**：USB / 2.4G / BLE 阈值在 `src/mode_switch.c` 中定义，实际硬件应结合 ADC 日志校准。
3. **电池比例校准**：根据万用表实测 VBAT 与 RTT 日志中的 ADC 电压，调整 `CONFIG_KBD_BATTERY_ADC_SCALE_NUMERATOR` 和 `CONFIG_KBD_BATTERY_ADC_SCALE_DENOMINATOR`。
4. **RGB 与 IP5306 冲突**：默认不要同时启用 `CONFIG_KBD_LED_EFFECT` 和 `CONFIG_KBD_IP5306`，除非已经调整硬件或外设实例分配。
5. **BLE 调试**：默认启用 `CONFIG_KBD_BLE_HID_FORCE_ADVERTISING` 和随机 identity，便于 Windows 发现和处理旧 bond 缓存；产品化前可按需求收紧。
6. **2.4G 模式**：当前只作为保留状态，不应当作为可交付无线传输能力宣传。

## 许可证

仓库目前未声明许可证。如需公开发布或协作使用，建议补充明确的开源许可证文件。
