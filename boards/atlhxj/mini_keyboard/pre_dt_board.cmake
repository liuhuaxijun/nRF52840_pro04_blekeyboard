# 关闭 Nordic 固定分区重叠场景下的 unique_unit_address_if_enabled 警告。
list(APPEND EXTRA_DTC_FLAGS "-Wno-unique_unit_address_if_enabled")
