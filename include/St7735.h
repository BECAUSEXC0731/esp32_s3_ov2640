#ifndef St7735_h
#define St7735_h 
#include <Adafruit_GFX.h> 
#include <Adafruit_ST7735.h>

 
#ifndef ST7735_COL_OFFSET
#define ST7735_COL_OFFSET 2
#endif
#ifndef ST7735_ROW_OFFSET
#define ST7735_ROW_OFFSET 1
#endif

// Adafruit_ST7735::setColRowStart() 是 protected 的，这里开一个公开入口
class St7735Panel : public Adafruit_ST7735 {
public:
  St7735Panel(int16_t cs, int16_t dc, int16_t mosi, int16_t sclk, int16_t rst)
      : Adafruit_ST7735(cs, dc, mosi, sclk, rst) {}

  void setOffsets(int8_t col, int8_t row) { setColRowStart(col, row); }
};

void St7735_Init();

// 运行状态页（camera_http 后端）：160x128 横屏、ASCII、size1 = 6x8px
//
//   ████████ ESP32-CAM    ● ████████   ← 深蓝实心条 + 状态圆点
//   esp32cam.local:81/stream           ← 青，mDNS 主机名（IP 变了也不用改）
//   10.161.35.18:81                    ← 灰，直连 IP（mDNS 不通时用）
//   ━━━━━━━━━━━━━━━━━━━━━━━━━━
//   STREAMING                          ← size2，绿/黄/红
//   FPS              18.6 / 20         ← 标签左、数值右对齐
//   FRAME                 3421
//   MODE              VGA q12
//   ━━━━━━━━━━━━━━━━━━━━━━━━━━
//   RSSI -52        UP 00:05:12
struct St7735Status {
  bool streamRunning; // 推流服务是否已启动
  int fps10;          // 最近采样窗口的真实推流帧率 ×10（18.6 fps → 186，0 = 无客户端）
  int fpsLimit;       // 帧率上限
  uint32_t frames;    // 累计已推送帧数
  const char *mode;   // 例 "VGA q12"
  int rssi;           // WiFi RSSI (dBm)
  uint32_t uptimeSec; // 开机至今秒数
};

// 画静态部分（主机名、IP:端口、分隔线），清屏后调用一次
//   host 例 "esp32cam.local:81"；addr 例 "10.161.35.18:81"
void St7735_StatusBegin(const char *host, const char *addr);

// 更新动态值；内部做脏值比较，值没变不碰屏幕（软 SPI 刷屏很慢）
void St7735_StatusUpdate(const St7735Status &st);

extern St7735Panel tft;

#endif
