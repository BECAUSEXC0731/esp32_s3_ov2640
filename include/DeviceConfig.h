#ifndef DEVICE_CONFIG_H
#define DEVICE_CONFIG_H

#include <Arduino.h>

// NVS 版本与魔数：结构体改动时必须 bump VERSION，否则旧数据会被丢弃
#define DEVICE_CONFIG_MAGIC 0x434D4131u // "CMA1"
#define DEVICE_CONFIG_VERSION 3

// 图传后端（与 Config.h 的 BACKEND_* 对应）
typedef struct
{
  uint32_t magic;
  uint16_t version;

  uint8_t backend; // 0 = micro_ros, 1 = http_mjpeg

  char wifiSsid[33];
  char wifiPass[65];

  char agentIp[16];
  uint16_t agentPort;

  uint8_t framesize;   // framesize_t
  uint8_t quality;     // 0..63
  uint8_t fpsLimit;    // 0 = 不限
  uint8_t pad0;

  int8_t vflip;
  int8_t hmirror;
  int8_t brightness; // -2..2
  int8_t contrast;
  int8_t saturation;
  uint8_t pad1[3];

  char rosNamespace[32]; // 空 = 无命名空间
  char rosNodeName[32];
} DeviceConfig;

extern DeviceConfig g_deviceConfig;

// 从 NVS 读取；无有效数据时写入默认值（不落盘）
void DeviceConfig_Load();

// 保存到 NVS，返回是否成功
bool DeviceConfig_Save();

// 清除 NVS 并恢复编译期默认值（不落盘，需再 Save）
void DeviceConfig_Reset();

// 用 Config.h 的宏填充默认值
void DeviceConfig_ApplyDefaults();

// 当前 framesize 的字符串名（供网页展示）
const char *DeviceConfig_FramesizeName(uint8_t fs);

#endif
