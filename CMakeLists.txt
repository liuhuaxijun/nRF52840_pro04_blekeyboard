cmake_minimum_required(VERSION 3.20.0)
if(NOT DEFINED BOARD_ROOT)
    # 让 west 能在当前仓库中找到自定义板级目录。
    set(BOARD_ROOT "${CMAKE_CURRENT_LIST_DIR}" CACHE PATH "Board root")
endif()
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(project_ble_keyboard)

target_sources(app PRIVATE
    # 键盘应用始终编译的核心模块。
    src/main.c
    src/power_mgr.c
    src/matrix_scan.c
    src/matrix_caf_bridge.c
)

target_sources_ifdef(CONFIG_KBD_HID_KEYMAP app PRIVATE src/hid_keymap.c)
# 可选功能模块只在对应 Kconfig 开关启用时编译。
if(CONFIG_KBD_USB_HID OR CONFIG_KBD_BLE_HID)
    target_sources(app PRIVATE src/hid_report_builder.c)
endif()
target_sources_ifdef(CONFIG_KBD_CONNECTION_MANAGER app PRIVATE src/connection_manager.c)
target_sources_ifdef(CONFIG_KBD_USB_HID app PRIVATE src/usb_hid_transport.c)
target_sources_ifdef(CONFIG_KBD_BLE_HID app PRIVATE src/ble_hid_transport.c)
target_sources_ifdef(CONFIG_USBD_CDC_ACM_CLASS app PRIVATE src/host_cdc_protocol.c)
target_sources_ifdef(CONFIG_INPUT_GPIO_QDEC app PRIVATE src/encoder.c)
target_sources_ifdef(CONFIG_KBD_BATTERY_MONITOR app PRIVATE src/battery.c)
target_sources_ifdef(CONFIG_KBD_MODE_SWITCH app PRIVATE src/mode_switch.c src/mode_switch_event.c)
target_sources_ifdef(CONFIG_KBD_IP5306 app PRIVATE src/ip5306.c src/ip5306_event.c)
target_sources_ifdef(CONFIG_KBD_DISPLAY app PRIVATE src/display.c)
target_sources_ifdef(CONFIG_KBD_LED_EFFECT app PRIVATE
    src/led_effect_event.c
    src/led_strip_service.c
)
