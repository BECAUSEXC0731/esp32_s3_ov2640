#include <Arduino.h>
#include <WiFi.h>
#include <ESPmDNS.h>
#include "esp_camera.h"

#include "Config.h"
#include "CameraControl.h"
#include "ConfigServer.h"
#include "DeviceConfig.h"
#include "MjpegServer.h"
#include "St7735.h"

#if VIDEO_BACKEND == BACKEND_HTTP_MJPEG
// 方案二：MJPEG HTTP。该环境用 build_src_filter 排除了 RosLink.cpp / Telemetry.cpp，
// 因此这里不能 include 它们的头文件，也不会链接 micro-ROS。
#else
#include "Telemetry.h"
#include "RosLink.h"
#endif

// 说明：舵机控制（Gimbal.cpp）与指令接收（NetLink.cpp）当前未接入主流程，
//       文件保留在 src/ 中供后续扩展；恢复时在 setup/loop 中调用即可。

// 运行时后端选择：初值来自 NVS（缺省时用 Config.h 的 VIDEO_BACKEND）
static int g_videoBackend = VIDEO_BACKEND;

static bool cameraOk = false;

#if VIDEO_BACKEND != BACKEND_HTTP_MJPEG
static unsigned long lastPublishMs = 0;
static unsigned long publishedFrames = 0;

#if PUBLISH_DEBUG_STATS
static unsigned long dbgNullFrames = 0;
static unsigned long dbgNonJpegFrames = 0;
static unsigned long dbgThrottled = 0;
static unsigned long dbgPublishFail = 0;
#endif
#endif

#if PUBLISH_DEBUG_STATS
static unsigned long lastDbgMs = 0;
#endif

// mDNS：让 PC 端用 <MDNS_HOSTNAME>.local 访问，DHCP 换 IP 也不用改订阅端
static void mdns_start()
{
  if (!MDNS.begin(MDNS_HOSTNAME))
  {
    Serial.println("[mdns] start failed");
    return;
  }
#if VIDEO_BACKEND == BACKEND_HTTP_MJPEG
  MDNS.addService("http", "tcp", MJPEG_HTTP_PORT);
  Serial.printf("[mdns] http://%s.local:%d/stream\n", MDNS_HOSTNAME, MJPEG_HTTP_PORT);
#else
  Serial.printf("[mdns] http://%s.local\n", MDNS_HOSTNAME);
#endif
}

static void screen_print(const char *msg)
{
  tft.fillScreen(ST7735_BLACK);
  tft.setCursor(0, 0);
  tft.setTextColor(ST7735_WHITE);
  tft.println(msg);
}

static void wifi_connect_begin(const char *ssid, const char *pass)
{
  Serial.printf("Connecting WiFi \"%s\"", ssid);
  tft.println("Connecting WiFi...");
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, pass);
}

// 返回 false 表示超时（调用方应进入配置模式）
static bool wifi_wait_connected(uint32_t timeoutMs)
{
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED)
  {
    if (millis() - start > timeoutMs)
    {
      Serial.println();
      Serial.printf("WiFi connect timeout (%lu ms)\n", (unsigned long)timeoutMs);
      WiFi.disconnect(true);
      return false;
    }
    delay(250);
    Serial.print(".");
    tft.print(".");
  }
  Serial.println();
  Serial.print("WiFi connected, IP: ");
  Serial.println(WiFi.localIP());
  return true;
}

// 进入 AP 配置模式后不再返回
static void enter_config_mode(const char *reason)
{
  Serial.printf("\n[cfg] enter config mode: %s\n", reason);

  // 先停推流，避免 /stream 任务还在使用摄像头
  MjpegServer_Stop();

  // 配置模式不推流，但不能完全跳过摄像头初始化：
  // OV2640 的状态会跨 EN 复位保留。如果这次启动从头到尾没初始化过传感器，
  // 下一次热复位可能在 probe 阶段起不来，只能靠彻底断电恢复。
  // 这里先初始化一次，把传感器带到确定状态；失败也不影响配置模式。
  if (!cameraOk)
  {
    cameraOk = Camera_Init();
    Serial.printf("[cfg] camera pre-init: %s\n", cameraOk ? "ok" : "failed");
  }

  // 初始化一次后释放驱动：停止 DMA、释放帧缓冲，降低 AP 模式功耗。
  // 传感器寄存器状态保留，下一次启动仍然受益。
  if (cameraOk)
  {
    Camera_Deinit();
    cameraOk = false;
    Serial.println("[cfg] camera deinit (sensor state kept)");
  }

  if (!ConfigServer_Start())
  {
    Serial.println("[cfg] start failed, restart in 5s");
    screen_print("Config failed\nRestart in 5s");
    delay(5000);
    ESP.restart();
  }

  // AP 起来后重新广播 mDNS：此时网卡列表变了，手机/PC 连热点也能用主机名访问
  MDNS.end();
  mdns_start();

  tft.fillScreen(ST7735_BLACK);
  tft.setCursor(0, 0);
  tft.setTextColor(ST7735_WHITE);
  tft.println("Config mode");
  tft.println(ConfigServer_Ssid());
  tft.println("192.168.4.1");

  while (true)
  {
    ConfigServer_Poll();
    delay(20);
  }
}

// 运行时按键检测（去抖）；返回 true 表示应进入配置模式
static bool config_button_pressed()
{
  static int lastLevel = HIGH;
  static unsigned long changedAt = 0;

  int level = digitalRead(CONFIG_BUTTON_PIN);
  unsigned long now = millis();

  if (level != lastLevel)
  {
    lastLevel = level;
    changedAt = now;
    return false;
  }

  return (level == LOW) && (now - changedAt >= CONFIG_BUTTON_DEBOUNCE_MS);
}

// 开机按键判定：冷上电时 GPIO3 可能因电源/上拉未稳而短暂为低。
// 稳定后连续多次采样，全部为低才认为真的按住，避免误进配置模式。
static bool config_button_held_at_boot()
{
  pinMode(CONFIG_BUTTON_PIN, INPUT_PULLUP);
  delay(50);

  int lowCount = 0;
  for (int i = 0; i < CONFIG_BUTTON_BOOT_SAMPLES; i++)
  {
    if (digitalRead(CONFIG_BUTTON_PIN) == LOW) lowCount++;
    delay(CONFIG_BUTTON_BOOT_SAMPLE_MS);
  }

  Serial.printf("[boot] GPIO%d low %d/%d\n",
                CONFIG_BUTTON_PIN, lowCount, CONFIG_BUTTON_BOOT_SAMPLES);
  return lowCount == CONFIG_BUTTON_BOOT_SAMPLES;
}

// 摄像头初始化已抽到 CameraControl.cpp（两个后端共用）

#if VIDEO_BACKEND == BACKEND_HTTP_MJPEG
// 屏幕状态台：1Hz 采样，值没变不重绘（见 St7735_StatusUpdate 的脏值比较）
static void screen_status_refresh()
{
  static unsigned long lastMs = 0;
  static uint32_t lastFrames = 0;
  static char modeStr[16];

  unsigned long now = millis();
  uint32_t elapsed = now - lastMs;
  if (lastMs != 0 && elapsed < 1000) return;

  // 用两次采样之间的帧增量算「真实推流帧率」：没有客户端拉流时 /stream
  // 不抓帧，增量归零 → FPS 自动回落到 0。
  // 不能直接用 MjpegServer_Fps()，它在无客户端时会一直保留断开前的旧值。
  uint32_t frames = MjpegServer_FrameCount();
  int fps10 = 0; // 帧率 ×10，屏幕按 "18.6" 显示
  if (lastMs != 0 && elapsed > 0)
  {
    fps10 = (int)((uint64_t)(frames - lastFrames) * 10000ULL / elapsed);
  }
  lastMs = now;
  lastFrames = frames;

  snprintf(modeStr, sizeof(modeStr), "%s q%d",
           Camera_GetFramesizeName(), Camera_GetQuality());

  St7735Status st;
  st.streamRunning = MjpegServer_IsRunning();
  st.fps10 = fps10;
  st.fpsLimit = MjpegServer_FpsLimit();
  st.frames = frames;
  st.mode = modeStr;
  st.rssi = WiFi.RSSI();
  st.uptimeSec = (uint32_t)(now / 1000);

  St7735_StatusUpdate(st);
}
#endif

#if VIDEO_BACKEND != BACKEND_HTTP_MJPEG
// 按配置的帧率上限限流（0 = 不限），返回本帧是否允许发布
static bool publish_slot_available()
{
  int limit = g_deviceConfig.fpsLimit;
  if (limit <= 0)
  {
    return true;
  }

  unsigned long now = millis();
  if (now - lastPublishMs < (1000UL / (unsigned long)limit))
  {
    return false;
  }
  lastPublishMs = now;
  return true;
}
#endif

void setup()
{
  Serial.begin(115200);

  // 上电后先统一摄像头引脚电平：RESET 拉低、SCCB 上拉、
  // 并口数据/同步/时钟输入下拉，避免悬空或与传感器抢线。
  Camera_PinsPreinit();

  // 冷上电时 3.3V 和摄像头外部晶振需要时间稳定。用户实测“上电时按住
  // 复位、稍后再松开”成功率明显更高；这里先等一段时间，等效一部分
  // 硬件复位保持，避免 setup 跑得太早导致 GPIO3 误判和摄像头 probe 失败。
  delay(BOOT_SETTLE_MS);
  Serial.println("ESP32-S3 OV2640 camera node");

  St7735_Init();
  screen_print("Starting...");

  // 1) 读 NVS 配置（无有效数据则用 Config.h 默认值）
  DeviceConfig_Load();
  g_videoBackend = g_deviceConfig.backend;

  // 2) 开机按住配置键 → 直接进配置模式
  //    冷上电时 GPIO3 可能被电源爬升误读成低，稳定后连续采样再判定。
  if (config_button_held_at_boot())
  {
    enter_config_mode("boot button");
  }

  // 3) 连 WiFi，超时则进配置模式
  wifi_connect_begin(g_deviceConfig.wifiSsid, g_deviceConfig.wifiPass);
  if (!wifi_wait_connected(WIFI_CONNECT_TIMEOUT_MS))
  {
    enter_config_mode("wifi timeout");
  }

  mdns_start();

#if VIDEO_BACKEND == BACKEND_HTTP_MJPEG
  // 必须在连上之后再关省电：在 WiFi.begin() 之前调 esp_wifi_set_ps() 会被连接流程覆盖。
  WiFi.setSleep(false);
  Serial.printf("WiFi sleep: %s\n", WiFi.getSleep() ? "on" : "off");
#endif

  // WiFi 刚连上时射频/电流还在波动，等一小段时间再初始化摄像头
  Serial.printf("Camera: settle %d ms after WiFi\n", CAMERA_WIFI_SETTLE_MS);
  delay(CAMERA_WIFI_SETTLE_MS);

  cameraOk = Camera_Init();
  if (!cameraOk)
  {
    screen_print("Camera init failed");
    return;
  }

  screen_print("Camera ready");

  Serial.printf("Video backend: %s\n", g_videoBackend == BACKEND_HTTP_MJPEG ? "http_mjpeg" : "micro_ros");

#if VIDEO_BACKEND == BACKEND_HTTP_MJPEG
  // 状态台：mDNS 主机名 + 直连 IP + 推流状态 + 帧率 + 分辨率 + RSSI + 运行时长
  char hostAddr[40];
  char localAddr[24];
  snprintf(hostAddr, sizeof(hostAddr), "%s.local:%d", MDNS_HOSTNAME, MJPEG_HTTP_PORT);
  snprintf(localAddr, sizeof(localAddr), "%s:%d",
           WiFi.localIP().toString().c_str(), MJPEG_HTTP_PORT);
  St7735_StatusBegin(hostAddr, localAddr);
  MjpegServer_Start();
  screen_status_refresh(); // 立即画一次，不等第一个 1s 窗口
#else
  // 完整话题名 /cam_a/image/compressed 超出屏宽，拆成两行显示
  tft.printf("/%s/%s", g_deviceConfig.rosNamespace, IMAGE_BASE_TOPIC);
  tft.println();
  tft.print("  /compressed");
  // micro-ROS（连接在 loop 中完成）
  Telemetry_Init();
  Serial.printf("Publishing /%s/%s (sensor_msgs/CompressedImage)\n",
                g_deviceConfig.rosNamespace, IMAGE_TOPIC);
#endif
}

#if VIDEO_BACKEND == BACKEND_HTTP_MJPEG

// ------------------- 方案二：MJPEG HTTP -------------------
// 帧由 httpd 任务自己抓（见 MjpegServer.cpp），主循环只做空闲统计。
void loop()
{
  // 运行中按一下 GPIO3 → 进入 AP 配置模式
  if (config_button_pressed()) enter_config_mode("runtime button");

  screen_status_refresh();

#if PUBLISH_DEBUG_STATS
  if (millis() - lastDbgMs >= 5000)
  {
    lastDbgMs = millis();
    Serial.printf("[http] fps=%lu frames=%lu last=%u bytes, %s\n",
                  (unsigned long)MjpegServer_Fps(),
                  (unsigned long)MjpegServer_FrameCount(),
                  (unsigned)MjpegServer_LastFrameBytes(),
                  MjpegServer_IsRunning() ? "serving" : "stopped");
  }
#endif
  delay(50);
}

#else

// ------------------- 方案一：micro-ROS -------------------
void loop()
{
  // 运行中按一下 GPIO3 → 进入 AP 配置模式
  if (config_button_pressed()) enter_config_mode("runtime button");

  if (cameraOk)
  {
    camera_fb_t *fb = esp_camera_fb_get();
    if (fb)
    {
      if (fb->format == PIXFORMAT_JPEG)
      {
        if (publish_slot_available())
        {
          if (Telemetry_PublishFrame(fb->buf, fb->len))
          {
            if ((++publishedFrames % 20) == 0)
            {
              Serial.printf("published %lu frames, last %u bytes\n",
                            publishedFrames, (unsigned)fb->len);
            }
          }
#if PUBLISH_DEBUG_STATS
          else
          {
            dbgPublishFail++;
          }
#endif
        }
#if PUBLISH_DEBUG_STATS
        else
        {
          dbgThrottled++;
        }
#endif
      }
#if PUBLISH_DEBUG_STATS
      else
      {
        dbgNonJpegFrames++;
      }
#endif
      esp_camera_fb_return(fb);
    }
#if PUBLISH_DEBUG_STATS
    else
    {
      dbgNullFrames++;
    }
#endif
  }
  else
  {
    delay(5);
  }

  Telemetry_Spin();

#if PUBLISH_DEBUG_STATS
  if (millis() - lastDbgMs >= 5000)
  {
    lastDbgMs = millis();
    Serial.printf("[dbg] fb_null=%lu non_jpeg=%lu throttled=%lu pub_fail=%lu pub_ok=%lu connected=%d\n",
                  dbgNullFrames, dbgNonJpegFrames, dbgThrottled, dbgPublishFail,
                  publishedFrames, RosLink_Connected() ? 1 : 0);
  }
#endif
}

#endif // VIDEO_BACKEND

