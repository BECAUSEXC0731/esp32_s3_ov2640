#ifndef CONFIG_SERVER_H
#define CONFIG_SERVER_H

#include <Arduino.h>

// 启动 AP + 配置网页（开放网络，SSID = AP_SSID_PREFIX + MAC 后 4 位）
bool ConfigServer_Start();
void ConfigServer_Stop();
bool ConfigServer_Active();

// 需要在 loop 中调用：处理「保存后延迟重启」
void ConfigServer_Poll();

// 当前 AP 的 SSID（未启动时为空串）
const char *ConfigServer_Ssid();

#endif
