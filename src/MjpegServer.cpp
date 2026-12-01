#include "MjpegServer.h"
#include "Config.h"
#include "DeviceConfig.h"

#if VIDEO_BACKEND == BACKEND_HTTP_MJPEG

#include "CameraControl.h"
#include <WiFi.h>
#include <esp_camera.h>
#include <esp_http_server.h>
#include <lwip/sockets.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// /stream（81 端口）和 /capture、/control（80 端口）运行在不同 httpd 任务里，
// 都可能在访问摄像头。用一把互斥锁保证 esp_camera_fb_get() 只有一个消费者，
// 同时避免 /control 改分辨率时和抓帧并发。
static SemaphoreHandle_t s_camLock = nullptr;

struct CameraLockGuard
{
  CameraLockGuard()
  {
    if (s_camLock) xSemaphoreTake(s_camLock, portMAX_DELAY);
  }
  ~CameraLockGuard()
  {
    if (s_camLock) xSemaphoreGive(s_camLock);
  }
};

// ---------------------------------------------------------------------------
// 方案二：MJPEG over HTTP
//
// /stream   multipart/x-mixed-replace，逐帧推 JPEG（浏览器 / PC 节点拉流）
// /capture  单帧 JPEG，方便浏览器直接存图
// /control  运行时改分辨率 / 质量 / 帧率 / 镜像等，不必重烧固件
// /status   JSON 统计
//
// 帧由 httpd 任务自己抓：本模式下主循环不再调用 esp_camera_fb_get()，
// 避免与 HTTP 任务争抢 PSRAM 帧缓冲。
// ---------------------------------------------------------------------------

#define PART_BOUNDARY "frameboundary"
static const char *STREAM_CONTENT_TYPE = "multipart/x-mixed-replace; boundary=" PART_BOUNDARY;
static const char *STREAM_BOUNDARY = "\r\n--" PART_BOUNDARY "\r\n";

static httpd_handle_t s_streamServer = nullptr;
static httpd_handle_t s_ctrlServer = nullptr;
static volatile bool s_running = false;

static volatile uint32_t s_frames = 0;
static volatile uint32_t s_drop = 0;
static volatile uint32_t s_lastBytes = 0;
static volatile uint32_t s_fps = 0;
static volatile int s_fpsLimit = MJPEG_DEFAULT_FPS;

static uint32_t s_windowFrames = 0;
static uint32_t s_windowStartMs = 0;
static uint32_t s_lastFrameMs = 0;

static uint32_t nowMs() { return (uint32_t)millis(); }

static void stats_on_frame(size_t bytes)
{
  uint32_t now = nowMs();
  s_frames++;
  s_lastBytes = (uint32_t)bytes;
  s_lastFrameMs = now;
  s_windowFrames++;

  uint32_t elapsed = now - s_windowStartMs;
  if (elapsed >= 1000)
  {
    s_fps = (uint32_t)((uint64_t)s_windowFrames * 1000ULL / elapsed);
    s_windowFrames = 0;
    s_windowStartMs = now;
  }
}

// 限流：返回 true 表示本帧可以发出
static bool stream_slot()
{
  int limit = s_fpsLimit;
  if (limit <= 0) return true;

  static uint32_t lastSendMs = 0;
  uint32_t now = nowMs();
  if (lastSendMs != 0 && (now - lastSendMs) < (1000UL / (uint32_t)limit)) return false;
  lastSendMs = now;
  return true;
}

// --------------------------------------------------------------------------
// /stream
// --------------------------------------------------------------------------
static esp_err_t stream_handler(httpd_req_t *req)
{
  esp_err_t res = httpd_resp_set_type(req, STREAM_CONTENT_TYPE);
  if (res != ESP_OK) return res;
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");

  // 关键：关闭 Nagle。
  // 每帧分两次 write（part 头 + JPEG），Nagle 会等前一包的 ACK 才发下一包，
  // 叠加对端延迟 ACK 后表现为「几帧 1ms 内成批发完，然后卡 200-300ms」。
  // 实测帧间隔中位 1ms / p90 245ms，视觉上像 4~5 fps（平均却有 19 fps）。
  int fd = httpd_req_to_sockfd(req);
  if (fd >= 0)
  {
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  }

  // 每帧固定 128 字节头部缓冲：boundary + part 头合并成一次 TCP 写，
  // 把每帧的 httpd_resp_send_chunk 次数从 3 次降到 2 次。
  char head[128];

  while (s_running)
  {
    if (!stream_slot())
    {
      delay(2);
      continue;
    }

    // 锁覆盖 get → send → return，确保整帧处理期间没有第二个消费者
    CameraLockGuard camLock;

    camera_fb_t *fb = esp_camera_fb_get();
    if (fb == nullptr)
    {
      s_drop++;
      delay(5);
      continue;
    }

    if (fb->format != PIXFORMAT_JPEG)
    {
      esp_camera_fb_return(fb);
      s_drop++;
      break;
    }

    int hlen = snprintf(head, sizeof(head),
                        "%s"
                        "Content-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n",
                        STREAM_BOUNDARY, (unsigned)fb->len);

    res = httpd_resp_send_chunk(req, head, hlen);
    if (res == ESP_OK) res = httpd_resp_send_chunk(req, (const char *)fb->buf, fb->len);

    stats_on_frame(fb->len);
    esp_camera_fb_return(fb);

    // 客户端断开 / 发送超时都会让 res != ESP_OK，立刻退出释放资源
    if (res != ESP_OK) break;
  }

  return res;
}

// --------------------------------------------------------------------------
// /capture
// --------------------------------------------------------------------------
static esp_err_t capture_handler(httpd_req_t *req)
{
  CameraLockGuard camLock;
  camera_fb_t *fb = esp_camera_fb_get();
  if (fb == nullptr)
  {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "camera capture failed");
    return ESP_FAIL;
  }

  esp_err_t res = httpd_resp_set_type(req, "image/jpeg");
  if (res == ESP_OK) httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  if (res == ESP_OK) httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=capture.jpg");
  if (res == ESP_OK) res = httpd_resp_send(req, (const char *)fb->buf, fb->len);

  esp_camera_fb_return(fb);
  return res;
}

// --------------------------------------------------------------------------
// /status
// --------------------------------------------------------------------------
static esp_err_t status_handler(httpd_req_t *req)
{
  char json[384];
  uint32_t now = nowMs();

  uint32_t fps = s_fps;
  // 2 秒没有新帧就认为没有客户端在拉流
  if (s_lastFrameMs == 0 || (now - s_lastFrameMs) > 2000) fps = 0;

  int len = snprintf(json, sizeof(json),
                     "{\"backend\":\"http_mjpeg\",\"ip\":\"%s\",\"rssi\":%d,"
                     "\"uptime_ms\":%lu,\"fps\":%lu,\"fps_limit\":%d,"
                     "\"frames\":%lu,\"drop\":%lu,\"last_bytes\":%lu,"
                     "\"framesize\":\"%s\",\"quality\":%d,"
                     "\"free_heap\":%u,\"psram_free\":%u}",
                     WiFi.localIP().toString().c_str(), WiFi.RSSI(),
                     (unsigned long)now, (unsigned long)fps, s_fpsLimit,
                     (unsigned long)s_frames, (unsigned long)s_drop,
                     (unsigned long)s_lastBytes,
                     Camera_GetFramesizeName(), Camera_GetQuality(),
                     (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());

  esp_err_t res = httpd_resp_set_type(req, "application/json");
  if (res == ESP_OK) httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  if (res == ESP_OK) res = httpd_resp_send(req, json, len);
  return res;
}

// --------------------------------------------------------------------------
// /control
// --------------------------------------------------------------------------
static bool query_int(httpd_req_t *req, const char *query, const char *key, int *out)
{
  char value[24];
  if (httpd_query_key_value(query, key, value, sizeof(value)) != ESP_OK) return false;
  *out = (int)strtol(value, nullptr, 10);
  return true;
}

static esp_err_t control_handler(httpd_req_t *req)
{
  char query[192];
  bool hasQuery = httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK;

  char applied[160] = {0};

  if (hasQuery)
  {
    // 改分辨率/质量等操作也要和抓帧互斥
    CameraLockGuard camLock;
    char value[24];
    int v = 0;

    if (httpd_query_key_value(query, "framesize", value, sizeof(value)) == ESP_OK)
    {
      if (Camera_SetFramesizeName(value)) snprintf(applied + strlen(applied), sizeof(applied) - strlen(applied), "framesize=%s,", Camera_GetFramesizeName());
    }
    if (query_int(req, query, "quality", &v))
    {
      if (Camera_SetQuality(v)) snprintf(applied + strlen(applied), sizeof(applied) - strlen(applied), "quality=%d,", Camera_GetQuality());
    }
    if (query_int(req, query, "fps", &v))
    {
      MjpegServer_SetFpsLimit(v);
      snprintf(applied + strlen(applied), sizeof(applied) - strlen(applied), "fps=%d,", s_fpsLimit);
    }
    if (query_int(req, query, "vflip", &v))
    {
      if (Camera_SetVFlip(v ? 1 : 0)) snprintf(applied + strlen(applied), sizeof(applied) - strlen(applied), "vflip=%d,", v ? 1 : 0);
    }
    if (query_int(req, query, "hmirror", &v))
    {
      if (Camera_SetHMirror(v ? 1 : 0)) snprintf(applied + strlen(applied), sizeof(applied) - strlen(applied), "hmirror=%d,", v ? 1 : 0);
    }
    if (query_int(req, query, "brightness", &v)) Camera_SetBrightness(v);
    if (query_int(req, query, "contrast", &v)) Camera_SetContrast(v);
    if (query_int(req, query, "saturation", &v)) Camera_SetSaturation(v);
  }

  char json[288];
  sensor_t *s = Camera_Handle();
  int len = snprintf(json, sizeof(json),
                     "{\"ok\":true,\"applied\":\"%s\","
                     "\"framesize\":\"%s\",\"quality\":%d,\"fps_limit\":%d,"
                     "\"vflip\":%d,\"hmirror\":%d,"
                     "\"brightness\":%d,\"contrast\":%d,\"saturation\":%d}",
                     applied, Camera_GetFramesizeName(), Camera_GetQuality(), s_fpsLimit,
                     s ? s->status.vflip : 0, s ? s->status.hmirror : 0,
                     s ? s->status.brightness : 0, s ? s->status.contrast : 0,
                     s ? s->status.saturation : 0);

  esp_err_t res = httpd_resp_set_type(req, "application/json");
  if (res == ESP_OK) httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  if (res == ESP_OK) res = httpd_resp_send(req, json, len);
  return res;
}

// --------------------------------------------------------------------------
// 启动 / 停止
//
// 为什么用两个 httpd 实例：
// esp_http_server 的所有会话都在**同一个任务**里串行执行，/stream 的 handler
// 会一直占着任务不放，导致 /status、/control、/capture 全部超时。
// 官方 CameraWebServer 也是拆成两个 server（80 控制 / 81 推流）。
// --------------------------------------------------------------------------
static bool start_stream_server()
{
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = MJPEG_HTTP_PORT;
  config.ctrl_port = MJPEG_HTTP_PORT + 30001;
  config.max_open_sockets = 2; // 本方案只需一个流客户端
  config.stack_size = 8192;
  config.lru_purge_enable = true; // 慢客户端被自动踢掉，避免拖死任务

  if (httpd_start(&s_streamServer, &config) != ESP_OK)
  {
    Serial.println("[http] stream server start failed");
    s_streamServer = nullptr;
    return false;
  }

  httpd_uri_t uri = {};
  uri.uri = "/stream";
  uri.method = HTTP_GET;
  uri.handler = stream_handler;
  uri.user_ctx = nullptr;
  httpd_register_uri_handler(s_streamServer, &uri);
  return true;
}

static bool start_ctrl_server()
{
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.server_port = MJPEG_CTRL_PORT;
  config.ctrl_port = MJPEG_CTRL_PORT + 30001;
  config.max_open_sockets = 3;
  config.stack_size = 6144;
  config.lru_purge_enable = true;

  if (httpd_start(&s_ctrlServer, &config) != ESP_OK)
  {
    Serial.println("[http] control server start failed");
    s_ctrlServer = nullptr;
    return false;
  }

  httpd_uri_t uriCapture = {};
  uriCapture.uri = "/capture";
  uriCapture.method = HTTP_GET;
  uriCapture.handler = capture_handler;
  httpd_register_uri_handler(s_ctrlServer, &uriCapture);

  httpd_uri_t uriStatus = {};
  uriStatus.uri = "/status";
  uriStatus.method = HTTP_GET;
  uriStatus.handler = status_handler;
  httpd_register_uri_handler(s_ctrlServer, &uriStatus);

  httpd_uri_t uriControl = {};
  uriControl.uri = "/control";
  uriControl.method = HTTP_GET;
  uriControl.handler = control_handler;
  httpd_register_uri_handler(s_ctrlServer, &uriControl);

  return true;
}

bool MjpegServer_Start()
{
  if (s_running) return true;

  if (s_camLock == nullptr)
  {
    s_camLock = xSemaphoreCreateMutex();
    if (s_camLock == nullptr) Serial.println("[http] camera lock create failed");
  }

  // 帧率上限来自 NVS 配置（网页或 /control 改过之后以运行时值为准）
  s_fpsLimit = g_deviceConfig.fpsLimit;

  if (!start_ctrl_server()) return false;
  if (!start_stream_server())
  {
    httpd_stop(s_ctrlServer);
    s_ctrlServer = nullptr;
    return false;
  }

  s_running = true;
  s_windowStartMs = nowMs();

  Serial.printf("[http] stream  http://%s:%d/stream   (%s, q%d, %d fps)\n",
                WiFi.localIP().toString().c_str(), MJPEG_HTTP_PORT,
                Camera_GetFramesizeName(), Camera_GetQuality(), s_fpsLimit);
  Serial.printf("[http] control http://%s:%d/status | /capture | /control\n",
                WiFi.localIP().toString().c_str(), MJPEG_CTRL_PORT);
  return true;
}

void MjpegServer_Stop()
{
  if (!s_running) return;
  s_running = false;

  if (s_streamServer != nullptr)
  {
    httpd_stop(s_streamServer);
    s_streamServer = nullptr;
  }
  if (s_ctrlServer != nullptr)
  {
    httpd_stop(s_ctrlServer);
    s_ctrlServer = nullptr;
  }
}

bool MjpegServer_IsRunning() { return s_running; }
uint32_t MjpegServer_FrameCount() { return s_frames; }
uint32_t MjpegServer_Fps() { return s_fps; }
size_t MjpegServer_LastFrameBytes() { return s_lastBytes; }
int MjpegServer_FpsLimit() { return s_fpsLimit; }
void MjpegServer_SetFpsLimit(int fps)
{
  if (fps < 0) fps = 0;
  if (fps > 60) fps = 60;
  s_fpsLimit = fps;
}

#else // 非 HTTP 后端：空实现，micro-ROS 固件行为完全不变

bool MjpegServer_Start() { return false; }
void MjpegServer_Stop() {}
bool MjpegServer_IsRunning() { return false; }
uint32_t MjpegServer_FrameCount() { return 0; }
uint32_t MjpegServer_Fps() { return 0; }
size_t MjpegServer_LastFrameBytes() { return 0; }
int MjpegServer_FpsLimit() { return 0; }
void MjpegServer_SetFpsLimit(int) {}

#endif
