cmake_minimum_required(VERSION 3.16)

set(PROJECT_VER "0.4.0")
# 引脚相关的 sdkconfig 选项由 hardware/tools/gen_pinmap.py 从 pinmap.yaml 生成，不在这里手写
set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;${CMAKE_CURRENT_LIST_DIR}/../hardware/generated/sdkconfig.pins")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(air_monitor)
