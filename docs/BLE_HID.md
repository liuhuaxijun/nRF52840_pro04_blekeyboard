# BLE HID 通信实现方案与验证方案

## 配置表

| 配置项 | 选择 |
| --- | --- |
| 使用子任务 | 禁用 |
| 编程范式 | 事件驱动 + 状态机 + 表驱动 |
| 语言 | C / Zephyr Devicetree / Kconfig |
| 项目类型 | NCS/Zephyr 三模数字小键盘固件 |
| 评论风格 | 描述性 + 关键协议路径说明 |
| 代码结构 | 模块化：input + keymap + report builder + USB/BLE transport + connection manager |
| 错误处理策略 | 稳健 + 连接状态上下文日志 |
| 性能优化级别 | 中 + 低功耗/可扩展性优先 |

## 术语校正

用户要求中写到“使用 HPGP”。在 BLE HID 语境里，正式标准名称是 **HOGP**，即 HID over GATT Profile。Bluetooth SIG 对 HOGP 的定义是让 BLE 设备通过 GATT 支持 HID 服务。

因此本文档按 **HOGP** 设计 BLE HID。若“HPGP”另有所指，需要后续单独确认；在当前键盘项目里，不建议引入一个不明确的协议名污染架构。

## 目标

实现 BLE HID 通信，使 BLE 模式下主机能够和 USB HID 模式一样获取：

- 矩阵键盘按键。
- `[0,3]` 旋钮按压静音键。
- 旋钮顺时针音量增加。
- 旋钮逆时针音量减少。

三段模式开关定义为：

| 物理档位 | 软件模式 | 第一版行为 |
| --- | --- | --- |
| 第一档 | USB | 只向 USB HID 发送输入 |
| 第二档 | 2.4G | 预留，不发送 USB/BLE HID，输出明确日志 |
| 第三档 | BLE | 只向 BLE HID 发送输入，支持 HOGP、配对、bond、重连 |

这里要直接说清楚：不能让 USB 和 BLE 同时吃同一份输入，否则用户会在两台主机上得到重复按键。模式开关既然已经定义了三档，第一版应按物理档位严格选择 active transport，不做“USB 不可用就自动发 BLE”的隐式 fallback。

## 当前工程基础

当前代码已经具备 BLE HID 所需的上游基础：

| 模块 | 当前状态 | BLE HID 复用策略 |
| --- | --- | --- |
| `src/hid_keymap.c` | 已实现矩阵/旋钮到 HID usage 的映射 | 必须复用，BLE 不另写映射表 |
| `src/hid_report_builder.c` | 已生成 Keyboard 和 Consumer report | BLE 复用，但发送前需要处理 Report ID 差异 |
| `src/usb_hid_transport.c` | 已实现 USB HID report descriptor 和发送队列 | 作为 BLE transport 的结构参考 |
| `src/matrix_scan.c` | 当前直接调用 USB HID | 后续改为调用 connection manager/router |
| `src/encoder.c` | 当前直接调用 USB HID 音量控制 | 后续改为调用 connection manager/router |
| `src/mode_switch.c` | 已识别 USB/2.4G/BLE 三档并发布事件 | 作为 active transport 的输入 |

关键判断：BLE HID 不应该从矩阵扫描重新开始做一套链路。正确路径是把当前 USB HID 的上半部分抽成公共路径，BLE 只实现新的无线 transport。

## 架构设计

### 1. 总体分层

推荐目标结构：

```text
输入硬件
├─ matrix_scan.c      -> 原始矩阵坐标 + pressed
└─ encoder.c          -> clockwise / counter-clockwise

公共 HID 层
├─ hid_keymap.c       -> 坐标/方向到 HID usage
└─ hid_report_builder.c -> usage 到 report bytes

连接路由层
└─ connection_manager.c -> 根据 USB/2.4G/BLE 模式选择 active transport

传输层
├─ usb_hid_transport.c -> USB HID
├─ ble_hid_transport.c -> BLE HOGP
└─ rf_2g_transport.c   -> 预留，默认关闭
```

第一版建议新增：

```text
src/connection_manager.c
src/connection_manager.h
src/ble_hid_transport.c
src/ble_hid_transport.h
```

2.4G 暂时只保留接口和状态，不新增真实 radio 协议。

### 2. 输入路由策略

当前 `matrix_scan.c` 和 `encoder.c` 直接调用 `usb_hid_transport_*()`。实现 BLE 前需要先加一个统一入口：

```text
connection_manager_matrix_key(row, col, pressed)
connection_manager_encoder(clockwise)
```

路由规则：

| 当前模式 | 行为 |
| --- | --- |
| USB | 调用 `usb_hid_transport_matrix_key()` / `usb_hid_transport_encoder()` |
| 2.4G | 返回 `-ENOTSUP` 或静默丢弃，并保留一次性状态日志 |
| BLE | 调用 `ble_hid_transport_matrix_key()` / `ble_hid_transport_encoder()` |

模式切换时必须处理释放状态：

- 从 USB 切到 BLE 前，如果 USB ready，应先向 USB 主机发送全释放 report，再 reset report builder。
- 从 BLE 切到 USB 前，如果 BLE connected 且 notifications enabled，应先向 BLE 主机发送全释放 report，再 reset report builder。
- 从任意模式切到 2.4G 预留模式，也要清空当前键盘状态，避免旧主机残留“按键一直按下”。

这个点很容易被低估。用户切模式时手可能还按着键；如果不补全释放，主机会出现卡键，体验会非常糟糕。

### 3. BLE HOGP 服务设计

BLE HID transport 使用 Nordic/NCS 的 HIDS 服务 API：

- `BT_HIDS_DEF(...)`
- `bt_hids_init(...)`
- `bt_hids_connected(...)`
- `bt_hids_disconnected(...)`
- `bt_hids_inp_rep_send(...)`
- `bt_hids_boot_kb_inp_rep_send(...)`

建议 HIDS report 规划：

| Report | Report ID | HIDS report index | BLE report payload 长度 | 用途 |
| --- | ---: | ---: | ---: | --- |
| Keyboard Input | `1` | `0` | 8 字节 | 小键盘按键 |
| Consumer Input | `2` | `1` | 2 字节 | 静音、音量加、音量减 |

注意：USB HID 当前发送的 report 数组包含 Report ID：

```text
Keyboard: byte0=Report ID, byte1..byte8=8 字节键盘报告
Consumer: byte0=Report ID, byte1..byte2=2 字节 Consumer usage
```

BLE HIDS 的 Input Report 特征值本身不再携带 Report ID，Report ID 在 Report Reference Descriptor 中声明。因此 BLE 发送时应：

- Keyboard：使用 `&report[1]`，长度 8。
- Consumer：使用 `&report[1]`，长度 2。

这是 BLE 与 USB 的关键差异。若把 USB 的 9 字节/3 字节 report 原样塞给 BLE，Windows 可能能配对但按键行为会错位或完全无响应。

### 4. HID Report Map

BLE 的 Report Map 应和 USB HID descriptor 语义一致：

- Report ID 1：Keyboard/Keypad，modifier + reserved + 6KRO usages。
- Report ID 2：Consumer Control，16-bit usage。

BLE HIDS 初始化参数需要声明：

- `info.bcd_hid = 0x0101` 或更合适的 USB HID 基础版本。
- `info.b_country_code = 0x00`。
- `info.flags = BT_HIDS_REMOTE_WAKE | BT_HIDS_NORMALLY_CONNECTABLE`。
- `is_kb = true`。
- `inp_rep_group_init.cnt = 2`。
- 第 0 个 input report：id 1，size 8。
- 第 1 个 input report：id 2，size 2。

Boot Protocol 可以只支持 Keyboard。Consumer Control 没有 boot report；Windows 正常情况下会走 Report Protocol，但如果主机切到 Boot Protocol，音量/静音不可用是可接受的第一版限制。

### 5. BLE 基础服务

HOGP 键盘不应只暴露 HIDS。第一版建议同时启用：

| 服务 | Kconfig | 用途 |
| --- | --- | --- |
| HIDS | `CONFIG_BT_HIDS=y` | BLE HID 主服务 |
| BAS | `CONFIG_BT_BAS=y` | Battery Service，HOGP 常规兼容项 |
| DIS | `CONFIG_BT_DIS=y` | Device Information Service，提供厂商和 PnP 信息 |
| Settings | `CONFIG_BT_SETTINGS=y` + `CONFIG_SETTINGS=y` | 保存 bond 和 CCCD |

当前项目已经有 `battery_get_level_percent()` 路径，后续可周期调用 `bt_bas_set_battery_level()`，让主机显示键盘电量。

### 6. 配对、bond 与安全

第一版建议：

- `CONFIG_BT_SMP=y`
- `CONFIG_BT_SETTINGS=y`
- `CONFIG_SETTINGS=y`
- `CONFIG_FLASH=y`
- `CONFIG_FLASH_MAP=y`
- `CONFIG_NVS=y`
- `CONFIG_BT_MAX_CONN=1`
- `CONFIG_BT_MAX_PAIRED=4` 或 `8`
- `CONFIG_BT_HIDS_DEFAULT_PERM_RW_ENCRYPT=y`

安全策略建议先使用加密链路 + bond，不强制 MITM：

- 没有屏幕时，强制 passkey 显示并不现实。
- Just Works/无 MITM 的安全性弱于带显示或确认的配对；这是产品风险，不应假装不存在。
- 如果后续屏幕可用，再升级为 Passkey Display 或 Numeric Comparison。

断线重连策略：

- BLE 模式下，如果未连接，启动 connectable advertising。
- 已 bonded 但断线后，继续广播，让主机自动重连。
- USB 或 2.4G 模式下，停止 BLE HID 广播；是否主动断开已有 BLE 连接按产品体验决定，第一版建议主动断开，语义最清晰。

### 7. Swift Pair 方案

Swift Pair 依赖 BLE advertising。Microsoft 要求 Swift Pair vendor section 在配对模式的广告包中出现，且设备名或类别信息要和 Swift Pair payload 放在同一个 advertising packet 中；Windows 不依赖 scan response 获取这些信息。

推荐两条实现路径，第一版优先选 A：

| 路线 | 说明 | 判断 |
| --- | --- | --- |
| A. 使用 NCS Swift Pair advertising provider | NCS 3.2.3 已有 `BT_ADV_PROV_SWIFT_PAIR` provider，payload 为 Microsoft vendor data | 推荐，少手写协议细节 |
| B. 自己组装 `BT_DATA_MANUFACTURER_DATA` | 手动加入 `06 00 03 00 80` | 可控，但必须自己实现 cool-down 和广告切换 |

NCS 本地已有参考：

```text
D:\software\ncs\v3.2.3\nrf\subsys\bluetooth\adv_prov\providers\swift_pair.c
D:\software\ncs\v3.2.3\nrf\subsys\bluetooth\adv_prov\providers\Kconfig.swift_pair
```

Swift Pair LE-only payload 核心字节：

```text
06 00   Microsoft Vendor ID，little-endian
03      Microsoft Beacon ID
00      Sub Scenario：Pairing over Bluetooth LE only
80      Reserved RSSI byte
```

广告时序建议：

| 阶段 | 行为 |
| --- | --- |
| 刚进入 BLE 配对模式 | 30 ms 左右快速广播，至少 30 秒 |
| 持续配对窗口 | 100 ms 或 152.5 ms 正常广播 |
| 退出配对前 | 至少提前 30 秒移除 Swift Pair vendor section，只保留普通 BLE 广播或停止广播 |

广告包长度风险：

- Legacy advertising 只有 31 字节。
- Swift Pair 要求设备名或类别信息与 vendor section 在同一个 advertising packet。
- 完整长名称、HIDS/BAS UUID、Appearance、Swift Pair payload 全塞进去很可能超长。

第一版建议：

- `CONFIG_BT_DEVICE_APPEARANCE=961`，声明为 Keyboard。
- Swift Pair 配对广告使用短设备名，例如 `MiniKBD`。
- 普通广播可把完整名称放到 scan response，但 Swift Pair 期间必须保证同包可识别。

### 8. 设备名称设置位置

BLE 设备名称设置位置在 `prj.conf`：

```conf
CONFIG_BT_DEVICE_NAME="MiniKBD"
```

如果后续使用动态改名，再启用：

```conf
CONFIG_BT_DEVICE_NAME_DYNAMIC=y
CONFIG_BT_DEVICE_NAME_MAX=32
```

但第一版不建议动态改名，先让 bond、Swift Pair、重连行为稳定。

需要区分三个名字：

| 名称 | 设置位置 | 作用 |
| --- | --- | --- |
| BLE GAP 设备名 | `prj.conf` 的 `CONFIG_BT_DEVICE_NAME` | 手机/Windows 蓝牙列表和 GATT Device Name |
| Swift Pair 广告显示名 | 广告包内 `BT_DATA_NAME_COMPLETE` 或 Swift Pair Display Name fallback | Windows Swift Pair 通知 |
| USB 产品名 | `Kconfig` / `prj.conf` 的 `CONFIG_KBD_USB_HID_PRODUCT` | USB 枚举字符串 |

结论：用户要改 BLE 设备名，第一优先改 `prj.conf` 里的 `CONFIG_BT_DEVICE_NAME`。若 Swift Pair 不弹窗或显示泛化名称，再检查 `ble_hid_transport.c` 或后续 advertising manager 中是否把这个名称放在同一个 primary advertising packet，而不是只放在 scan response。

## 推荐 Kconfig/prj.conf 方案

建议新增项目选项：

```text
CONFIG_KBD_BLE_HID
CONFIG_KBD_BLE_HID_DEBUG_LOG
CONFIG_KBD_CONNECTION_MANAGER
CONFIG_KBD_RF_2G
```

建议第一版 `prj.conf` 增加或预留：

```conf
# BLE HID / HOGP
CONFIG_KBD_BLE_HID=y
CONFIG_BT=y
CONFIG_BT_PERIPHERAL=y
CONFIG_BT_SMP=y
CONFIG_BT_HIDS=y
CONFIG_BT_HIDS_DEFAULT_PERM_RW_ENCRYPT=y
CONFIG_BT_BAS=y
CONFIG_BT_DIS=y
CONFIG_BT_DEVICE_NAME="MiniKBD"
CONFIG_BT_DEVICE_NAME_MAX=32
CONFIG_BT_DEVICE_APPEARANCE=961
CONFIG_BT_MAX_CONN=1
CONFIG_BT_MAX_PAIRED=4

# Bond storage
CONFIG_BT_SETTINGS=y
CONFIG_SETTINGS=y
CONFIG_FLASH=y
CONFIG_FLASH_MAP=y
CONFIG_NVS=y

# Swift Pair
CONFIG_BT_ADV_PROV=y
CONFIG_BT_ADV_PROV_SWIFT_PAIR=y
CONFIG_BT_ADV_PROV_SWIFT_PAIR_COOL_DOWN_DURATION=30
```

是否使用 `CONFIG_BT_PRIVACY=y`：

- 如果设备会在没有明确用户动作时长期广播，建议启用。
- Swift Pair 会话期间地址不要频繁轮换，否则 Windows 可能把同一个设备当成多个设备。
- 第一版可先不启用隐私，优先验证配对和输入；产品化阶段必须重新评估隐私与功耗。

## 建议文件结构

```text
project_ble_keyboard/
├─ docs/
│  └─ BLE_HID.md
├─ src/
│  ├─ connection_manager.c
│  ├─ connection_manager.h
│  ├─ ble_hid_transport.c
│  ├─ ble_hid_transport.h
│  ├─ hid_keymap.c
│  ├─ hid_keymap.h
│  ├─ hid_report_builder.c
│  ├─ hid_report_builder.h
│  ├─ usb_hid_transport.c
│  └─ usb_hid_transport.h
├─ Kconfig
├─ prj.conf
└─ CMakeLists.txt
```

## 落地顺序

1. 先新增 `CONFIG_KBD_BLE_HID`、`CONFIG_KBD_CONNECTION_MANAGER` 规划，不急着改输入业务。
2. 新增 `connection_manager`，把 `matrix_scan.c` 和 `encoder.c` 从直接调用 USB 改为调用统一路由。
3. 新增 `ble_hid_transport`，先只完成 BLE init、HIDS init、advertising、connect/disconnect、bond。
4. 接入 Keyboard report：复用 `hid_keymap` 和 `hid_report_builder`，BLE 发送时剥掉 Report ID。
5. 接入 Consumer report：静音、音量加、音量减均发送 press + release。
6. 接入 `mode_switch_event`：USB/2.4G/BLE 三档切换 active transport。
7. 加入 Swift Pair 广告 payload 和 cool-down。
8. 再做电量 BAS、DIS PnP 信息、低功耗优化。

## 验证方案

### 1. 静态配置验证

构建后检查 `.config`：

```powershell
rg -n "CONFIG_BT=|CONFIG_BT_PERIPHERAL|CONFIG_BT_SMP|CONFIG_BT_HIDS|CONFIG_BT_BAS|CONFIG_BT_DIS|CONFIG_BT_DEVICE_NAME|CONFIG_BT_DEVICE_APPEARANCE|CONFIG_BT_SETTINGS|CONFIG_SETTINGS|CONFIG_KBD_BLE_HID" build\project_ble_keyboard\zephyr\.config
```

期望：

- `CONFIG_BT=y`
- `CONFIG_BT_PERIPHERAL=y`
- `CONFIG_BT_SMP=y`
- `CONFIG_BT_HIDS=y`
- `CONFIG_BT_BAS=y`
- `CONFIG_BT_DIS=y`
- `CONFIG_BT_DEVICE_NAME="MiniKBD"` 或项目最终名称
- `CONFIG_BT_DEVICE_APPEARANCE=961`
- `CONFIG_BT_SETTINGS=y`
- `CONFIG_SETTINGS=y`
- `CONFIG_KBD_BLE_HID=y`

### 2. 构建验证

使用当前工程构建方式：

```powershell
D:\software\ncs\toolchains\fd21892d0f\opt\bin\cmake.exe --build build\project_ble_keyboard
```

合格标准：

- 无 Kconfig 冲突。
- 无 Bluetooth/HIDS API 编译错误。
- 无 settings/NVS 分区错误。
- 生成 `build/project_ble_keyboard/zephyr/zephyr.elf`。

### 3. BLE 广播验证

工具：

- nRF Connect for Mobile。
- Windows 蓝牙设置。
- 可选：nRF Sniffer / Ellisys / Frontline 抓包。

BLE 模式下期望广播内容：

| 字段 | 期望 |
| --- | --- |
| Flags | LE General Discoverable + BR/EDR Not Supported |
| Complete/Shortened Local Name | `MiniKBD` 或最终短名 |
| Appearance | Keyboard，数值 961 |
| UUID16 | 至少包含 HIDS `0x1812`，可包含 BAS `0x180F` |
| Manufacturer Data | Swift Pair 阶段包含 Microsoft payload |

如果 Swift Pair 不弹窗，优先检查：

- Windows 设置里是否打开 Swift Pair 通知。
- 设备是否未配对、处于 pairing mode。
- 名称/Appearance 是否和 Microsoft vendor section 在同一个 advertising packet。
- 广告包是否超出 31 字节导致字段被移到 scan response 或丢失。
- Swift Pair vendor section 是否在退出配对前提前进入 cool-down。

### 4. GATT 服务验证

配对连接后，用 nRF Connect 检查：

| 服务 | UUID | 期望 |
| --- | --- | --- |
| GAP | `0x1800` | Device Name 正确 |
| HIDS | `0x1812` | 有 Report Map、Protocol Mode、Control Point、Input Reports |
| BAS | `0x180F` | Battery Level 可读 |
| DIS | `0x180A` | Manufacturer/PnP 信息可读 |

HIDS 重点检查：

- Report Map 中存在 Report ID 1 Keyboard。
- Report Map 中存在 Report ID 2 Consumer Control。
- Keyboard Input Report 的 Report Reference 为 ID 1 / Input。
- Consumer Input Report 的 Report Reference 为 ID 2 / Input。
- CCCD 可写，主机启用 notification 后固件才发送输入。

### 5. 配对与 bond 验证

Windows 验证流程：

1. 把模式开关拨到 BLE。
2. 删除 Windows 上旧的同名设备。
3. 进入 pairing mode。
4. 使用 Swift Pair 通知或 Windows 蓝牙设置完成配对。
5. 断电重启设备。
6. 再拨到 BLE，确认能自动重连。

合格标准：

- 首次配对成功。
- 重启后 bond 存在，不要求每次重新配对。
- 断线后能重新 advertising 并被主机重连。
- 未连接状态下按键不会导致崩溃或阻塞。

### 6. Keyboard Report 验证

在 Windows 文本框验证：

| 输入 | 期望 |
| --- | --- |
| `[1,0]` | Num Lock 切换 |
| `[1,1]` | `/` |
| `[1,2]` | `*` |
| `[1,3]` | `-` |
| `[2,0]` | `7` |
| `[2,1]` | `8` |
| `[2,2]` | `9` |
| `[3,0]` | `4` |
| `[3,1]` | `5` |
| `[3,2]` | `6` |
| `[3,3]` | `+` |
| `[4,0]` | `1` |
| `[4,1]` | `2` |
| `[4,2]` | `3` |
| `[5,0]` | `0` |
| `[5,1]` | `.` |
| `[5,3]` | 小键盘 Enter |

测试前先确认 Num Lock 状态，避免主机把小键盘数字解释成导航键。

### 7. Consumer Report 验证

| 输入 | 期望 |
| --- | --- |
| `[0,3]` 按下 | 系统静音切换一次 |
| 旋钮顺时针一格 | 系统音量增加一次 |
| 旋钮逆时针一格 | 系统音量减少一次 |

重点检查：

- 静音不应一次按下切换两次。
- 音量不应卡住持续增加/减少。
- 每次 Consumer usage 后必须发送 `0x0000` release。
- BLE 发送的 Consumer payload 长度必须是 2 字节，不包含 Report ID。

### 8. 模式切换验证

| 操作 | 期望 |
| --- | --- |
| 拨到 USB | BLE 不发送输入，USB HID 生效 |
| 拨到 2.4G | USB/BLE 都不发送输入，日志提示 reserved |
| 拨到 BLE | USB 不发送输入，BLE HID 生效 |
| BLE 输入时切到 USB | BLE 主机收到释放或不残留按键，USB 后续可输入 |
| USB 输入时切到 BLE | USB 主机不残留按键，BLE 后续可输入 |

合格标准：

- 同一按键不会同时出现在 USB 主机和 BLE 主机。
- 切换模式不会卡键。
- 2.4G 预留模式不会误发到 USB 或 BLE。

### 9. Swift Pair 验证

Windows 侧：

1. 打开“蓝牙和设备”中的 Swift Pair 通知选项。
2. 删除旧 bond。
3. 设备进入 BLE 配对模式。
4. 观察是否出现 `New MiniKBD found` 或等价通知。
5. 点击 Connect 完成配对。

抓包或 nRF Connect 侧：

- pairing mode 初期存在 Microsoft manufacturer data。
- manufacturer data 中能看到 `06 00 03 00 80`。
- 名称或 Appearance 与 Swift Pair payload 同包出现。
- cool-down 阶段移除 Microsoft vendor section。

### 10. 长稳与功耗验证

| 场景 | 验证点 |
| --- | --- |
| BLE 已连接静置 30 分钟 | 不断连、不刷错误日志 |
| BLE 已连接连续输入 500 次 | 不丢键、不乱序、不崩溃 |
| 旋钮快速旋转 | 音量步进受限，不刷爆 notification |
| BLE 未连接静置 | 广播间隔符合策略，电流不异常 |
| USB/BLE 来回切换 50 次 | 无卡键、无死机、无重复输入 |

## 风险判断

- 最大风险是 BLE HIDS report payload 误带 Report ID。USB 需要 Report ID，BLE HIDS report characteristic 通常不带 Report ID；这点必须写进代码审查 checklist。
- 第二风险是 Swift Pair 广告包超长。Windows 不从 scan response 读取 Swift Pair 需要的外设信息，名字放错位置就不会弹窗。
- 第三风险是模式切换卡键。切 active transport 前不发全释放，主机会残留按键状态。
- 第四风险是 2.4G 预留模式偷懒转发到 BLE。这样短期看“有输入”，但产品语义是错的。
- 第五风险是没有 settings/bond。BLE HID 如果每次上电都重新配对，产品体验不可接受。
- 第六风险是安全策略被忽视。Just Works 适合 bring-up，但量产前必须重新评估 MITM、防误配和隐私。

## 第一版验收标准

- BLE 模式下 Windows 能发现、配对、bond、重连。
- Swift Pair 在支持的 Windows 主机上能弹出配对通知。
- BLE HIDS 暴露 Keyboard 和 Consumer 两个 Input Report。
- 矩阵键盘输入与 USB HID 行为一致。
- `[0,3]` 静音、旋钮音量加/减可用。
- USB/2.4G/BLE 三档严格路由，不重复输入。
- 模式切换不会卡键。
- `prj.conf` 中明确给出 BLE 设备名设置位置。

## 参考资料

- Microsoft Swift Pair 官方说明：https://learn.microsoft.com/en-us/windows-hardware/design/component-guidelines/bluetooth-swift-pair
- Bluetooth SIG HOGP 规格入口：https://www.bluetooth.com/specifications/specs/hid-over-gatt-profile-hogp/
- Zephyr HID Peripheral 示例说明：https://docs.zephyrproject.org/latest/samples/bluetooth/peripheral_hids/README.html
- 本地 NCS HIDS API：`D:\software\ncs\v3.2.3\nrf\include\bluetooth\services\hids.h`
- 本地 NCS Swift Pair provider：`D:\software\ncs\v3.2.3\nrf\subsys\bluetooth\adv_prov\providers\swift_pair.c`

---
下一步的快捷方式：
- 输入“1”代表先设计 `connection_manager.c/.h` 的接口和状态机
- 输入“2”代表开始设计 `ble_hid_transport.c/.h` 的 HIDS 初始化和发送接口
- 输入“3”代表先补充 Swift Pair 广告包长度预算表和设备名策略
或者，您可以输入“继续”或“c”，我会自动继续。
