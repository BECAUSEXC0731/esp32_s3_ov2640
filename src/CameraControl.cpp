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
static void camera_reset_pulse(uint32_t lowMs, uint32_t settleMs)
{
  if (CAM_PIN_RESET != -1)
  {
    pinMode(CAM_PIN_RESET, OUTPUT);
    digitalWrite(CAM_PIN_RESET, LOW);
    delay(lowMs);
    digitalWrite(CAM_PIN_RESET, HIGH);
  }
  delay(settleMs);
}

static void camera_hw_reset()
{
  camera_reset_pulse(50, 300);
}

// PWDN 可控时做一次软断电/上电，尽量模拟“拔插摄像头”。
// OV2640 PWDN 高有效：HIGH = 掉电，LOW = 正常工作。
// 当前 PCB 的 PWDN 已接地（CAM_PIN_PWDN = -1），此函数为空操作。
static void camera_pwdn_power_cycle()
{
  if (CAM_PIN_PWDN == -1) return;

  Serial.println("Camera: PWDN power cycle");
  pinMode(CAM_PIN_PWDN, OUTPUT);
  digitalWrite(CAM_PIN_PWDN, HIGH);
  delay(CAMERA_PWDN_OFF_MS);
  digitalWrite(CAM_PIN_PWDN, LOW);
  delay(CAMERA_PWDN_ON_MS);
}

// 标准 I2C/SCCB 总线恢复：9 个 SCL 时钟 + STOP，释放被从机拉低的 SDA。
// 必须在 esp_camera_deinit() 之后、I2C 驱动未安装时调用。
static void sccb_bus_recover()
{
  pinMode(CAM_PIN_SIOD, INPUT_PULLUP);
  pinMode(CAM_PIN_SIOC, INPUT_PULLUP);
  delayMicroseconds(5);

  bool sdaStuck = (digitalRead(CAM_PIN_SIOD) == LOW);

  pinMode(CAM_PIN_SIOC, OUTPUT_OPEN_DRAIN);
  digitalWrite(CAM_PIN_SIOC, HIGH);
  delayMicroseconds(5);

  for (int i = 0; i < 9; i++)
  {
    digitalWrite(CAM_PIN_SIOC, LOW);
    delayMicroseconds(5);
    digitalWrite(CAM_PIN_SIOC, HIGH);
    delayMicroseconds(5);
  }

  // STOP：SCL 为高时，SDA 由低变高
  pinMode(CAM_PIN_SIOD, OUTPUT_OPEN_DRAIN);
  digitalWrite(CAM_PIN_SIOD, LOW);
  delayMicroseconds(5);
  digitalWrite(CAM_PIN_SIOC, HIGH);
  delayMicroseconds(5);
  digitalWrite(CAM_PIN_SIOD, HIGH);
  delayMicroseconds(5);

  pinMode(CAM_PIN_SIOD, INPUT_PULLUP);
  pinMode(CAM_PIN_SIOC, INPUT_PULLUP);

  if (sdaStuck)
  {
    Serial.println("Camera: SCCB SDA was low, bus recovery done");
  }
}

// 初始化前把所有摄像头相关引脚拉到确定状态。
// 顺序：先按住 RESET（传感器输出高阻），再配置其它引脚，最后保持一小段时间。
void Camera_PinsPreinit()
{
  // 1) 先让摄像头保持在复位态，避免传感器输出与 ESP32 抢线
  if (CAM_PIN_RESET != -1)
  {
    pinMode(CAM_PIN_RESET, OUTPUT);
    digitalWrite(CAM_PIN_RESET, LOW);
  }

  // 2) PWDN 若由 GPIO 控制：OV2640 PWDN 高有效，LOW = 正常工作
  if (CAM_PIN_PWDN != -1)
  {
    pinMode(CAM_PIN_PWDN, OUTPUT);
    digitalWrite(CAM_PIN_PWDN, LOW);
  }

  // 3) SCCB 空闲状态为高
  pinMode(CAM_PIN_SIOD, INPUT_PULLUP);
  pinMode(CAM_PIN_SIOC, INPUT_PULLUP);

  // 4) 并口数据/同步/时钟统一为输入下拉，避免上电时悬空
  static const int kInputPins[] = {
      CAM_PIN_D0, CAM_PIN_D1, CAM_PIN_D2, CAM_PIN_D3,
      CAM_PIN_D4, CAM_PIN_D5, CAM_PIN_D6, CAM_PIN_D7,
      CAM_PIN_PCLK, CAM_PIN_VSYNC, CAM_PIN_HREF,
  };
  for (size_t i = 0; i < sizeof(kInputPins) / sizeof(kInputPins[0]); i++)
  {
    pinMode(kInputPins[i], INPUT_PULLDOWN);
  }

  // 5) XCLK 由 ESP32 产生时也先给一个确定电平，驱动之后会重新配置为 LEDC 输出
  if (CAM_PIN_XCLK != -1)
  {
    pinMode(CAM_PIN_XCLK, INPUT_PULLDOWN);
  }

  delay(10);
}

// 在 kFramesizes（小 → 大）里向下退一档，用于内存不足时的降级
static framesize_t camera_lower_framesize(framesize_t fs)
{
  for (size_t i = 1; i < kFramesizeCount; i++)
  {
    if (kFramesizes[i].value == fs) return kFramesizes[i - 1].value;
  }
  return FRAMESIZE_QQVGA;
}

// 这些错误重试也不会好，直接停止
static bool camera_error_fatal(esp_err_t err)
{
  return err == ESP_ERR_INVALID_ARG ||
         err == ESP_ERR_NOT_SUPPORTED ||
         err == ESP_ERR_CAMERA_NOT_SUPPORTED;
}

bool Camera_Init()
{
#if VIDEO_BACKEND == BACKEND_HTTP_MJPEG
  const framesize_t kDefaultFramesize = MJPEG_FRAMESIZE;
  const int kDefaultQuality = MJPEG_JPEG_QUALITY;
#else
  const framesize_t kDefaultFramesize = CAM_FRAME_SIZE;
  const int kDefaultQuality = CAM_JPEG_QUALITY;
#endif

  // NVS 里的值可能来自旧版本或异常写入：先校验，坏值回退到编译期默认值
  framesize_t frameSize = (framesize_t)g_deviceConfig.framesize;
  bool frameSizeValid = false;
  for (size_t i = 0; i < kFramesizeCount; i++)
  {
    if (kFramesizes[i].value == frameSize)
    {
      frameSizeValid = true;
      break;
    }
  }
  if (!frameSizeValid)
  {
    Serial.printf("Camera: invalid framesize %u, fallback to %s\n",
                  (unsigned)g_deviceConfig.framesize,
                  Camera_GetFramesizeNameOf(kDefaultFramesize));
    frameSize = kDefaultFramesize;
  }

  int quality = (int)g_deviceConfig.quality;
  if (quality < 0 || quality > 63)
  {
    Serial.printf("Camera: invalid quality %d, fallback to %d\n", quality, kDefaultQuality);
    quality = kDefaultQuality;
  }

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
  config.pin_pwdn = -1;  // 已由 camera_pwdn_power_cycle() 控制，避免驱动 10 ms 短序列覆盖
  config.pin_reset = -1; // 已由 camera_hw_reset() 完成，避免驱动短复位覆盖

  config.xclk_freq_hz = CAM_XCLK_HZ;
  config.pixel_format = PIXFORMAT_JPEG;
  config.frame_size = frameSize;
  config.jpeg_quality = quality;
  config.fb_count = 2;
  config.fb_location = CAMERA_FB_IN_PSRAM;

  Serial.printf("Camera init: heap=%u psram=%u\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());

  // 偶发的 SCCB/上电时序问题不应该让这一轮开机永久失去摄像头：
  // 最多尝试 3 次，每次失败先 deinit 清掉半初始化状态（否则下一次
  // esp_camera_init 可能直接返回 0x103），重新复位后再试。
  const int kMaxAttempts = 3;
  int attemptsMade = 0;
  esp_err_t err = ESP_FAIL;
  for (int attempt = 0; attempt < kMaxAttempts; attempt++)
  {
    attemptsMade = attempt + 1;

    // 每次初始化前：统一引脚 → PWDN 软断电（若可控）→ SCCB 总线恢复 → RESET
    Camera_PinsPreinit();
    camera_pwdn_power_cycle();
    sccb_bus_recover();
    camera_hw_reset();

    err = esp_camera_init(&config);
    if (err == ESP_OK) break;

    Serial.printf("Camera init attempt %d/%d failed: 0x%x (%s)\n",
                  attempt + 1, kMaxAttempts, err, esp_err_to_name(err));
    esp_camera_deinit();

    if (camera_error_fatal(err))
    {
      Serial.printf("Camera: fatal error 0x%x, stop retrying\n", err);
      break;
    }

    if (attempt + 1 < kMaxAttempts)
    {
      // 内存/帧尺寸类错误：下一次尝试自动降级，避免同样配置必然失败
      if (err == ESP_ERR_NO_MEM)
      {
        if (config.fb_count > 1)
        {
          config.fb_count = 1;
          Serial.println("Camera: fallback fb_count=1");
        }
        else
        {
          framesize_t lower = camera_lower_framesize(config.frame_size);
          if (lower != config.frame_size)
          {
            config.frame_size = lower;
            Serial.printf("Camera: fallback framesize=%s\n",
                          Camera_GetFramesizeNameOf(lower));
          }
        }
      }
      else if (err == ESP_ERR_CAMERA_FAILED_TO_SET_FRAME_SIZE)
      {
        framesize_t lower = camera_lower_framesize(config.frame_size);
        if (lower != config.frame_size)
        {
          config.frame_size = lower;
          Serial.printf("Camera: fallback framesize=%s\n",
                        Camera_GetFramesizeNameOf(lower));
        }
      }

      delay(100 * (attempt + 1));
      // 下一次循环开头会重新 Camera_PinsPreinit() + camera_hw_reset()
    }
  }

  if (err != ESP_OK)
  {
    Serial.printf("Camera init failed after %d attempt(s): 0x%x (%s)\n",
                  attemptsMade, err, esp_err_to_name(err));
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

  Serial.printf("Camera ready (%s, quality %d, xclk %s)\n",
                Camera_GetFramesizeName(), Camera_GetQuality(),
                CAM_PIN_XCLK == -1 ? "external" : "internal");
  return true;
}

void Camera_Deinit()
{
  esp_camera_deinit();
  g_sensor = nullptr;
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
