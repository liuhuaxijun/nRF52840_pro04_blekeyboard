# USB HID 通信实现方案与验证方案

## 配置表

| 配置项 | 选择 |
| --- | --- |
| 使用子任务 | 禁用 |
| 编程范式 | 事件驱动 + 表驱动 |
| 语言 | C / Zephyr Devicetree / Kconfig |
| 项目类型 | NCS/Zephyr USB HID 数字小键盘固件 |
| 评论风格 | 极简主义，关键协议路径补充说明 |
| 代码结构 | 模块化：hid_keymap + hid_report_builder + usb_hid_transport |
| 错误处理策略 | 稳健 + USB 状态上下文日志 |
| 性能优化级别 | 中，优先枚举稳定和报告正确 |

## 目标

实现 USB HID 通信，让主机能收到：

- 矩阵按键的小键盘输入。
- `[0,3]` 按下时的静音切换。
- 旋钮顺时针时的音量增加。
- 旋钮逆时针时的音量减少。

当前工程已经完成 `hid_keymap`，能把矩阵坐标和旋钮方向映射成 HID usage。但这还不等于 USB 键盘。USB HID 通信还必须补齐：

- USB device stack。
- HID device 节点。
- HID report descriptor。
- Keyboard / Consumer Control report builder。
- USB HID transport 初始化、枚举状态管理和 report 发送。

这里要直说：插 USB 没有主机输入，不是按键映射失败，而是现在还没有真正把 report 发到 USB 主机。

## 推荐路线

本项目当前 NCS/Zephyr 版本为 NCS 3.2.3 / Zephyr 4.2.99。本机官方样例 `zephyr/samples/subsys/usb/hid-keyboard` 使用的是新 USB device stack：

```text
CONFIG_USB_DEVICE_STACK_NEXT=y
CONFIG_USBD_HID_SUPPORT=y
hid_device_register()
hid_device_submit_report()
```

推荐第一版采用新栈，不走 legacy `usb_enable()` / `hid_int_ep_write()`。原因：

- legacy API 已在头文件中标记 deprecated。
- 官方 keyboard HID 样例已经切到 `usbd_hid`。
- 后续要扩展 CDC、复合设备、2.4G Dongle 相关 USB 功能时，新栈更合适。

## HID 报告设计

### 1. Report ID 规划

本设备需要同时支持 Keyboard Page 和 Consumer Page，因此建议一个 HID interface 内使用两个 Report ID：

| Report ID | 类型 | 用途 | report 长度 |
| --- | --- | --- | --- |
| `1` | Keyboard Input Report | 小键盘数字、符号、Enter、Num Lock | 9 字节，含 Report ID |
| `2` | Consumer Control Input Report | 静音、音量增加、音量减少 | 3 字节，含 Report ID |

Keyboard report 内容：

```text
byte0: report_id = 1
byte1: modifier = 0
byte2: reserved = 0
byte3~byte8: 最多 6 个 keyboard usage
```

Consumer report 内容：

```text
byte0: report_id = 2
byte1: usage low byte
byte2: usage high byte
```

释放语义：

- Keyboard：松开某个键后，从 `byte3~byte8` 中移除该 usage，再发送一次 report。
- Consumer：发送 `usage` 后必须发送 `0x0000`，否则主机会认为音量键或静音键一直按着。

### 2. 为什么不用单一 Keyboard Report

数字小键盘属于 HID Keyboard Page `0x07`，但静音和音量属于 Consumer Page `0x0C`。把静音、音量塞进 Keyboard Report 是错误路线，主机侧可能完全不响应。

正确边界：

- `[1,0]` 到 `[5,3]` 的普通小键盘功能走 Keyboard Report。
- `[0,3]` 静音按键走 Consumer Report，usage `0x00E2`。
- 旋钮顺时针走 Consumer Report，usage `0x00E9`。
- 旋钮逆时针走 Consumer Report，usage `0x00EA`。

## 软件模块设计

### 1. `hid_keymap`

当前已存在：

```text
src/hid_keymap.c
src/hid_keymap.h
```

职责保持不变：

- 提供 `hid_keymap_lookup(row, col)`。
- 提供 `hid_keymap_lookup_encoder(clockwise)`。
- 返回产品语义值、内部键枚举、report 类型、usage page、usage id。

USB HID 层不应重新写一份映射表。所有 USB/BLE/2.4G 输入都必须复用这一份映射，否则后面改键会变成多处同步灾难。

### 2. 新增 `hid_report_builder`

建议新增：

```text
src/hid_report_builder.c
src/hid_report_builder.h
```

职责：

- 维护当前按下的 Keyboard usage 集合。
- 把 `hid_keymap_entry` 转成 USB HID report bytes。
- 支持按下、释放、多键同时按下。
- 支持 Consumer Control 短按 report。

建议接口：

```c
void hid_report_builder_reset(void);
int hid_report_builder_keyboard_update(uint16_t usage, bool pressed,
				       uint8_t report[9]);
int hid_report_builder_consumer_press(uint16_t usage,
				      uint8_t press_report[3],
				      uint8_t release_report[3]);
```

处理策略：

- Keyboard 最多保留 6 个 usage。
- 重复按下同一个 usage 不重复插入。
- 释放不存在的 usage 不报错，只保持状态不变。
- 超过 6 个 keyboard usage 时第一版返回 `-ENOSPC` 并打印一次警告，不强行发送 rollover error。数字小键盘真实场景里 6KRO 已经足够。

### 3. 新增 `usb_hid_transport`

建议新增：

```text
src/usb_hid_transport.c
src/usb_hid_transport.h
```

职责：

- 注册 HID report descriptor。
- 初始化 USB device stack。
- 维护 USB configured / HID interface ready 状态。
- 提供发送 Keyboard report 和 Consumer report 的接口。
- 对外暴露输入事件入口，供矩阵和旋钮调用。

建议接口：

```c
int usb_hid_transport_init(void);
bool usb_hid_transport_ready(void);
int usb_hid_transport_matrix_key(uint8_t row, uint8_t col, bool pressed);
int usb_hid_transport_encoder(bool clockwise);
```

发送策略：

- `usb_hid_transport_matrix_key()` 先查 `hid_keymap`。
- 如果 report 类型是 Keyboard，调用 `hid_report_builder_keyboard_update()`，然后 `hid_device_submit_report()`。
- 如果 report 类型是 Consumer，按下时发送 press + release；释放时忽略或发送 release。第一版建议只在按下时触发静音，避免主机差异导致重复切换。
- `usb_hid_transport_encoder()` 每个有效旋钮步进发送 Consumer press + release。

### 4. 输入层接入点

当前输入来源：

| 来源 | 当前文件 | 接入方式 |
| --- | --- | --- |
| 矩阵原始坐标 | `src/matrix_scan.c` | 在 `INPUT_BTN_TOUCH` 事件处调用 `usb_hid_transport_matrix_key(row, col, pressed)` |
| 旋钮方向 | `src/encoder.c` | 在计算 `delta_steps` 后调用 `usb_hid_transport_encoder(delta_steps > 0)` |

必须保留 `power_mgr_mark_activity()`。USB HID 发送不是活动状态管理的替代品。

## Devicetree 方案

在板级 DTS 增加 HID device 节点，参考官方样例：

```dts
/ {
	hid_dev_0: hid_dev_0 {
		compatible = "zephyr,hid-device";
		label = "HID0";
		protocol-code = "keyboard";
		in-report-size = <64>;
		in-polling-period-us = <1000>;
	};
};
```

关键判断：

- `protocol-code = "keyboard"` 让主机按键盘类设备处理。
- `in-report-size = <64>` 足够容纳当前 9 字节 Keyboard report 和 3 字节 Consumer report。
- `in-polling-period-us = <1000>` 对应 1 ms 轮询，第一版足够。

## Kconfig / prj.conf 方案

建议新增项目配置：

```text
CONFIG_KBD_USB_HID=y
CONFIG_KBD_USB_HID_DEBUG_LOG=y
```

建议启用 USB 新栈配置：

```conf
CONFIG_USB_DEVICE_STACK_NEXT=y
CONFIG_CDC_ACM_SERIAL_INITIALIZE_AT_BOOT=n
CONFIG_USBD_HID_SUPPORT=y
CONFIG_USBD_HID_SET_POLLING_PERIOD=y

CONFIG_SAMPLE_USBD_PID=0x0007
CONFIG_SAMPLE_USBD_PRODUCT="NCS BLE Keyboard USB HID"

CONFIG_USBD_LOG_LEVEL_WRN=y
CONFIG_USBD_HID_LOG_LEVEL_WRN=y
CONFIG_UDC_DRIVER_LOG_LEVEL_WRN=y
```

`CONFIG_SAMPLE_USBD_*` 这些名字来自 Zephyr USB sample common 配置。如果不复用 sample common，需要在项目内自定义 VID/PID/product 配置项，并用 `USBD_DEVICE_DEFINE()` 注册。第一版建议少绕路，先参考官方 sample 的结构实现，等枚举稳定后再整理为项目自有命名。

## HID Descriptor 方案

第一版不要直接使用 `HID_KEYBOARD_REPORT_DESC()`，因为它只覆盖 Keyboard Report，不包含 Consumer Control Report。

需要自定义 report descriptor：

- Report ID 1：Keyboard。
- Report ID 2：Consumer Control。
- Keyboard report 包含 modifier、reserved、6 个 usage。
- Consumer report 包含 16-bit consumer usage。

关键 usage：

| 功能 | Usage Page | Usage |
| --- | --- | --- |
| Keyboard/Keypad | `0x07` | `0x53` ~ `0x63` |
| Mute | `0x0C` | `0x00E2` |
| Volume Increment | `0x0C` | `0x00E9` |
| Volume Decrement | `0x0C` | `0x00EA` |

风险点：Consumer usage 是 16 bit。Descriptor、report builder 和发送数据长度必须一致，否则 Windows 可能能枚举设备但不响应音量键。

## USB 状态机

USB HID 发送不能无脑调用。需要状态门控：

| 状态 | 行为 |
| --- | --- |
| USB 未插入 | 丢弃 report，必要时 `LOG_DBG` |
| VBUS ready | 启用 USBD |
| configured | 允许 HID interface ready |
| HID interface ready | 允许 `hid_device_submit_report()` |
| suspend | 按键按下时可尝试 remote wakeup，第一版可先只打印并跳过 |
| VBUS removed | 清空按键状态，禁止发送 report |

第一版建议：

- 枚举完成前不发送 report。
- VBUS 移除时调用 `hid_report_builder_reset()`。
- 如果提交 report 返回错误，不阻塞输入线程，只打印有限错误。

## 发送流程

### 1. 矩阵按键

流程：

1. `matrix_scan.c` 收到 `[row,col]` 和 `pressed`。
2. 调用 `usb_hid_transport_matrix_key(row, col, pressed)`。
3. `usb_hid_transport` 调用 `hid_keymap_lookup(row, col)`。
4. 如果未映射，返回 `-ENOENT`。
5. 如果是 Keyboard report：
   - 更新 6KRO 状态。
   - 发送 9 字节 report。
6. 如果是 Consumer report：
   - 第一版只在 `pressed == true` 时发送 press + release。
   - 释放事件忽略。

### 2. 旋钮

流程：

1. `encoder.c` 得到 `delta_steps`。
2. 根据正负判断方向。
3. 每个有效事件调用 `usb_hid_transport_encoder(clockwise)`。
4. 顺时针发送 `0x00E9` press + release。
5. 逆时针发送 `0x00EA` press + release。

如果 `delta_steps` 一次大于 1 或小于 -1，有两种策略：

- 第一版简单策略：只发送一次音量事件。
- 更准确策略：按 `abs(delta_steps)` 循环发送多次音量事件。

建议第一版采用更准确策略，但设置上限，例如单次最多发送 8 次，防止异常抖动刷爆 USB report。

## 验证方案

### 1. 静态配置验证

构建后检查：

```powershell
rg -n "CONFIG_USB_DEVICE_STACK_NEXT|CONFIG_USBD_HID_SUPPORT|CONFIG_KBD_USB_HID" build\project_ble_keyboard\zephyr\.config
rg -n "zephyr,hid-device|hid_dev_0|zephyr_udc0" build\project_ble_keyboard\zephyr\zephyr.dts
```

期望：

- `CONFIG_USB_DEVICE_STACK_NEXT=y`
- `CONFIG_USBD_HID_SUPPORT=y`
- `CONFIG_KBD_USB_HID=y`
- 生成 DTS 中存在 `zephyr,hid-device` 节点。

### 2. 构建验证

使用当前可工作的 CMake 构建路径：

```powershell
D:\software\ncs\toolchains\fd21892d0f\opt\bin\cmake.exe --build build\project_ble_keyboard
```

合格标准：

- 无 Kconfig 错误。
- 无 Devicetree binding 错误。
- 无 HID descriptor 长度相关编译错误。
- 生成 `build/project_ble_keyboard/zephyr/zephyr.elf`。

### 3. 枚举验证

烧录后插入 USB：

Windows 期望：

- 设备管理器出现 HID Keyboard Device。
- 可以在“蓝牙和其他设备”或设备管理器里看到新的 HID 设备。
- 不应出现未知 USB 设备或反复断连。

RTT 期望日志：

```text
usb_hid: HID interface ready
usb_hid: configured
```

如果没有枚举：

- 先查 `CONFIG_USB_DEVICE_STACK_NEXT` 是否生效。
- 再查 DTS 是否有 `zephyr_udc0` 和 `zephyr,hid-device`。
- 再查 USB 线是否是数据线，不是纯充电线。

### 4. Keyboard Report 验证

打开记事本或文本输入框：

| 输入 | 期望 |
| --- | --- |
| `[1,1]` | `/` |
| `[1,2]` | `*` |
| `[1,3]` | `-` |
| `[2,0]` | `7` |
| `[2,1]` | `8` |
| `[2,2]` | `9` |
| `[3,3]` | `+` |
| `[5,0]` | `0` |
| `[5,1]` | `.` |
| `[5,3]` | 小键盘回车 |

测试前先确认 Num Lock 状态。Num Lock 关闭时，部分系统可能把小键盘数字解释成导航键，这是主机策略，不是 usage 发送错误。

### 5. Consumer Report 验证

| 输入 | 期望 |
| --- | --- |
| `[0,3]` 按下 | 系统静音状态切换一次 |
| 旋钮顺时针一格 | 系统音量增加一次 |
| 旋钮逆时针一格 | 系统音量减少一次 |

重点检查：

- 旋钮一格不应连续加很多格，除非 `delta_steps` 实际大于 1。
- 静音不应按下一次切换两次。
- 音量键不能卡住持续增加或持续减少。若出现卡住，优先检查 Consumer release report 是否发送 `0x0000`。

### 6. 释放验证

用日志或主机行为验证：

- 按住 `[2,0]` 时 report 中有 `0x5F`。
- 松开 `[2,0]` 后 report 中清零。
- 连续按 `7` 不应出现按键卡住。
- 同时按多个数字键，松开顺序不同也不应残留 usage。

### 7. 插拔验证

测试流程：

1. 上电后插 USB。
2. 确认枚举。
3. 输入数字。
4. 拔 USB。
5. 再插 USB。
6. 再次输入数字。

合格标准：

- 拔出后不应继续尝试发送 report 刷错误日志。
- 重新插入后能重新枚举。
- 重新枚举后 Keyboard 状态清空，不应残留旧按键。

## 风险判断

- 最大风险是只实现 Keyboard Report，忘记 Consumer Report。这样数字键可用，但静音和音量完全没反应。
- 第二风险是 Consumer release report 缺失。音量会卡住，主机体验很糟。
- 第三风险是 USB 新栈初始化顺序。必须先注册 HID device 和 descriptor，再初始化/启用 USBD。
- 第四风险是枚举状态未就绪就发送 report。第一版必须用 `iface_ready` 或 configured 状态门控。
- 第五风险是 Num Lock 导致误判。HID usage 对了，但主机显示不是数字时，先看 Num Lock。
- 第六风险是把 USB HID 与 `hid_keymap` 脱节。所有传输层必须复用同一映射表。

## 第一版验收标准

- 主机能枚举出 HID Keyboard。
- `[1,1]` `/`、`[1,2]` `*`、`[1,3]` `-`、`[3,3]` `+`、数字键、`.`、Enter 可输入。
- `[0,3]` 按下能切换静音。
- 旋钮顺时针能增加音量。
- 旋钮逆时针能减少音量。
- 松开按键后不会卡键。
- USB 拔插后能恢复输入。
- 构建和 RTT 日志能证明 USB configured / HID ready 状态正确。

## 推荐落地顺序

1. 新增 DTS `zephyr,hid-device` 节点。
2. 新增 Kconfig / prj.conf USB HID 配置。
3. 新增 `hid_report_builder`，先本地验证 report bytes。
4. 新增 `usb_hid_transport`，完成枚举和 report 提交。
5. 接入 `matrix_scan.c` 和 `encoder.c`。
6. 先验证数字键，再验证 Consumer 静音/音量。
7. 后续让 AutoGPT 把本文档拆成 `DTS/Kconfig`、`report builder`、`usb transport`、`主机验证` 四个任务推进一次。

---
下一步的快捷方式：
- 输入“1”代表先实现 DTS/Kconfig 的 USB HID 基础配置
- 输入“2”代表开始实现 `hid_report_builder.c` / `hid_report_builder.h`
- 输入“3”代表开始实现 `usb_hid_transport.c` / `usb_hid_transport.h`
或者，您可以输入“继续”或“c”，我会自动继续。
