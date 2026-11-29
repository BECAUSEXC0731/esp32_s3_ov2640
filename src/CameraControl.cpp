#include "CameraControl.h"
#include "Config.h"
#include "DeviceConfig.h"
#include <string.h>

static sensor_t *g_sensor = nullptr;

struct FramesizeEntry
{
  const char *name;
  framesize_t value;
};

static const FramesizeEntry kFramesizes[] = {
    {"qqvga", FRAMESIZE_QQVGA}, // 160x120
    {"qvga", FRAMESIZE_QVGA},   // 320x240
    {"vga", FRAMESIZE_VGA},     // 640x480
    {"svga", FRAMESIZE_SVGA},   // 800x600
    {"xga", FRAMESIZE_XGA},     // 1024x768
    {"uxga", FRAMESIZE_UXGA},   // 1600x1200（OV2640 最大，仅建议抓单帧）
};

static const size_t kFramesizeCount = sizeof(kFramesizes) / sizeof(kFramesizes[0]);

const char *Camera_GetFramesizeNameOf(framesize_t fs)
{
  for (size_t i = 0; i < kFramesizeCount; i++)
  {
    if (kFramesizes[i].value == fs) return kFramesizes[i].name;
  }
  return "unknown";
}

// 摄像头硬件复位。
//
// esp_camera_init() 内部也会拉 RESET，但释放后只等约 10~20 ms 就做 SCCB
// 探测。对晶振/内部稳压起振较慢的模组（换板后走线、负载不同）可能不够，
// 表现就是偶发 probe 失败。这里统一由本函数复位并留足建立时间，同时把
// config.pin_reset 设为 -1，避免驱动用它的短复位覆盖这段等待。
static void camera_hw_reset()
{
  if (CAM_PIN_RESET != -1)
  {
    pinMode(CAM_PIN_RESET, OUTPUT);
    digitalWrite(CAM_PIN_RESET, LOW);
    delay(50);
    digitalWrite(CAM_PIN_RESET, HIGH);
    delay(300);
  }
}

bool Camera_Init()
{
  // 复位摄像头（复位脚由本文件控制，不交给 esp_camera_init）
  camera_hw_reset();

  // 分辨率/质量/镜像等一律来自 NVS 配置（DeviceConfig），不再硬编码宏
  camera_config_t config;
  memset(&config, 0, sizeof(config));
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  config.pin_d0 = CAM_PIN_D0;
  config.pin_d1 = CAM_PIN_D1;
  config.pin_d2 = CAM_PIN_D2;
  config.pin_d3 = CAM_PIN_D3;
  config.pin_d4 = CAM_PIN_D4;
  config.pin_d5 = CAM_PIN_D5;
  config.pin_d6 = CAM_PIN_D6;
  config.pin_d7 = CAM_PIN_D7;
  config.pin_xclk = CAM_PIN_XCLK;
  config.pin_pclk = CAM_PIN_PCLK;
  config.pin_vsync = CAM_PIN_VSYNC;
  config.pin_href = CAM_PIN_HREF;
  config.pin_sccb_sda = CAM_PIN_SIOD;
  config.pin_sccb_scl = CAM_PIN_SIOC;
  config.pin_pwdn = CAM_PIN_PWDN;
  config.pin_reset = -1; // 已由 camera_hw_reset() 完成，避免驱动短复位覆盖

  config.xclk_freq_hz = CAM_XCLK_HZ;
  config.pixel_format = PIXFORMAT_JPEG;
  config.frame_size = (framesize_t)g_deviceConfig.framesize;
  config.jpeg_quality = g_deviceConfig.quality;
  config.fb_count = 2;
  config.fb_location = CAMERA_FB_IN_PSRAM;

  Serial.printf("Camera init: heap=%u psram=%u\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());

  // 偶发的 SCCB/上电时序问题不应该让这一轮开机永久失去摄像头：
  // 最多尝试 3 次，每次失败先 deinit 清掉半初始化状态（否则下一次
  // esp_camera_init 可能直接返回 0x103），重新复位后再试。
  const int kMaxAttempts = 3;
  esp_err_t err = ESP_FAIL;
  for (int attempt = 0; attempt < kMaxAttempts; attempt++)
  {
    err = esp_camera_init(&config);
    if (err == ESP_OK) break;

    Serial.printf("Camera init attempt %d/%d failed: 0x%x (%s)\n",
                  attempt + 1, kMaxAttempts, err, esp_err_to_name(err));
    esp_camera_deinit();

    if (attempt + 1 < kMaxAttempts)
    {
      delay(100 * (attempt + 1));
      camera_hw_reset();
    }
  }

  if (err != ESP_OK)
  {
    Serial.printf("Camera init failed after %d attempts: 0x%x (%s)\n",
                  kMaxAttempts, err, esp_err_to_name(err));
    return false;
  }

  g_sensor = esp_camera_sensor_get();
  if (g_sensor)
  {
    Serial.printf("Camera sensor PID=0x%04x VER=0x%02x\n",
                  g_sensor->id.PID, g_sensor->id.VER);
    g_sensor->set_brightness(g_sensor, g_deviceConfig.brightness);
    g_sensor->set_contrast(g_sensor, g_deviceConfig.contrast);
    g_sensor->set_saturation(g_sensor, g_deviceConfig.saturation);
    g_sensor->set_whitebal(g_sensor, 1);
    g_sensor->set_gain_ctrl(g_sensor, 0);
    g_sensor->set_exposure_ctrl(g_sensor, 1);
    g_sensor->set_hmirror(g_sensor, g_deviceConfig.hmirror ? 1 : 0);
    g_sensor->set_vflip(g_sensor, g_deviceConfig.vflip ? 1 : 0);
  }

  Serial.printf("Camera ready (%s, quality %d, xclk %d Hz)\n",
                Camera_GetFramesizeName(), g_deviceConfig.quality, CAM_XCLK_HZ);
  return true;
}

sensor_t *Camera_Handle() { return g_sensor; }

bool Camera_SetFramesizeName(const char *name)
{
  if (g_sensor == nullptr || name == nullptr) return false;

  for (size_t i = 0; i < kFramesizeCount; i++)
  {
    if (strcasecmp(kFramesizes[i].name, name) == 0)
    {
      // 先降质量等级可降低切分辨率瞬间的峰值内存；这里直接切换即可，
      // esp32-camera 会重新分配帧缓冲。
      if (g_sensor->set_framesize(g_sensor, kFramesizes[i].value) != 0) return false;
      return true;
    }
  }
  return false;
}

bool Camera_SetQuality(int quality)
{
  if (g_sensor == nullptr) return false;
  if (quality < 0) quality = 0;
  if (quality > 63) quality = 63;
  return g_sensor->set_quality(g_sensor, quality) == 0;
}

bool Camera_SetVFlip(int on) { return g_sensor && g_sensor->set_vflip(g_sensor, on) == 0; }
bool Camera_SetHMirror(int on) { return g_sensor && g_sensor->set_hmirror(g_sensor, on) == 0; }

bool Camera_SetBrightness(int v)
{
  if (g_sensor == nullptr) return false;
  if (v < -2) v = -2;
  if (v > 2) v = 2;
  return g_sensor->set_brightness(g_sensor, v) == 0;
}

bool Camera_SetContrast(int v)
{
  if (g_sensor == nullptr) return false;
  if (v < -2) v = -2;
  if (v > 2) v = 2;
  return g_sensor->set_contrast(g_sensor, v) == 0;
}

bool Camera_SetSaturation(int v)
{
  if (g_sensor == nullptr) return false;
  if (v < -2) v = -2;
  if (v > 2) v = 2;
  return g_sensor->set_saturation(g_sensor, v) == 0;
}

framesize_t Camera_GetFramesize()
{
  if (g_sensor == nullptr) return FRAMESIZE_INVALID;
  return g_sensor->status.framesize;
}

int Camera_GetQuality()
{
  if (g_sensor == nullptr) return -1;
  return g_sensor->status.quality;
}

const char *Camera_GetFramesizeName() { return Camera_GetFramesizeNameOf(Camera_GetFramesize()); }
