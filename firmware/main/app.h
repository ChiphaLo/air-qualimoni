/* main 组件内部共用的声明。 */
#pragma once

#include "am_app.h"

extern am_app_t g_app;

#define APP_SD_MOUNT "/sdcard"

const char *app_device_id(void);  /* "am-" + MAC 后三字节 */
const char *app_fw_version(void); /* 工程版本号（CMakeLists.txt 的 PROJECT_VER） */
