cmake_minimum_required(VERSION 3.20.0)
if(NOT DEFINED BOARD_ROOT)
    set(BOARD_ROOT "${CMAKE_CURRENT_LIST_DIR}" CACHE PATH "Board root")
endif()
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(project_ble_keyboard)

target_sources(app PRIVATE
    src/main.c
    src/power_mgr.c
    src/matrix_scan.c
    src/matrix_caf_bridge.c
)

target_sources_ifdef(CONFIG_KBD_HID_KEYMAP app PRIVATE src/hid_keymap.c)
target_sources_ifdef(CONFIG_INPUT_GPIO_QDEC app PRIVATE src/encoder.c)
target_sources_ifdef(CONFIG_KBD_BATTERY_MONITOR app PRIVATE src/battery.c)
target_sources_ifdef(CONFIG_KBD_MODE_SWITCH app PRIVATE src/mode_switch.c src/mode_switch_event.c)
target_sources_ifdef(CONFIG_KBD_IP5306 app PRIVATE src/ip5306.c src/ip5306_event.c)
