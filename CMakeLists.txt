cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

project(project_ble_keyboard)

target_sources(app PRIVATE
    src/main.c
    src/power_mgr.c
    src/matrix_scan.c
    src/matrix_caf_bridge.c
)
