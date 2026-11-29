#include "St7735.h"
#include <stdio.h>
#include <string.h>
#include <Adafruit_GFX.h> 
#include <Adafruit_ST7735.h>


// 引脚
#define TFT_SCLK  46   // SCL → 时钟
#define TFT_MOSI  18   // SDA → 数据 (MOSI)
#define TFT_CS   6   // Chip Select
#define TFT_DC   8   // Data/Command
#define TFT_RST  7  // Reset
//#define TFT_BL  5
// 使用软件 SPI 构造函数：(cs, dc, mosi, sclk, rst)
St7735Panel tft = St7735Panel(TFT_CS, TFT_DC, TFT_MOSI, TFT_SCLK, TFT_RST);


void St7735_Init() {
  Serial.println("Initializing ST7735 via Software SPI...");

  // 初始化屏幕（根据你的模块 PCB 颜色选择）
  // 常见选项：
  //   INITR_BLACKTAB   → 黑色 PCB（最常见）
  //   INITR_REDTAB     → 红色 PCB
  //   INITR_GREENTAB   → 绿色 PCB（部分需偏移）
  tft.initR(INITR_BLACKTAB);

  // BLACKTAB 的列/行起始偏移是 0，但模组可见区通常从显存 (2,1) 开始，
  // 不补偏移就会出现「左上被裁、右下花白」。必须在 setRotation() 之前设置。
  tft.setOffsets(ST7735_COL_OFFSET, ST7735_ROW_OFFSET);

  // 设置旋转方向（0~3）
  // 1 = 横屏；3 = 横屏再旋转 180°（宽高仍是 160x128），用于把屏幕装反的情况
  tft.setRotation(3);

  tft.setTextSize(1);
  tft.fillScreen(ST7735_BLACK);

  Serial.println("Init OK!");
}

// ---------------------------------------------------------------------------
// 运行状态页
//
// 刷屏走软件 SPI，满屏约 40KB 位流，很慢。因此：
//   1) 静态部分只在 StatusBegin() 画一次（标题 / IP / 两条分隔线）；
//   2) 动态行按「文本 + 颜色」做脏值比较，只有变化时才 fillRect + 重绘；
//   3) 调用方按 1Hz 调用即可。
// camera_http 模式下抓帧在 httpd 任务里，主循环这点耗时不影响推流。
// ---------------------------------------------------------------------------
namespace {

const int      kScreenW  = 160;
const uint16_t kSepColor = 0x4208; // 暗灰，库里的 ST7735_* 没有这个色
const uint16_t kDimColor = 0x8410; // 中灰，给次要信息（直连 IP）用
const uint16_t kBarColor = 0x0213; // 深蓝，标题条底色

// 标题条：0..17，右边留出状态圆点
const int16_t kBarH = 18;
const int16_t kDotX = 150;
const int16_t kDotY = 9;
const int8_t  kDotR = 4;

// 一行 = 26 字符（size1），右对齐靠补空格实现
const int kLineChars = 26;

enum StatusRow : uint8_t {
  ROW_STATE = 0, // size2：STREAMING / IDLE / STOPPED
  ROW_FPS,
  ROW_FRAMES,
  ROW_MODE,
  ROW_NET,
  ROW_COUNT
};

struct RowLayout {
  int16_t y;
  uint8_t size;
};

const RowLayout kRows[ROW_COUNT] = {
    {51, 2},  // ROW_STATE  51..66
    {71, 1},  // ROW_FPS
    {81, 1},  // ROW_FRAMES
    {91, 1},  // ROW_MODE
    {111, 1}, // ROW_NET
};

char     s_prevText[ROW_COUNT][40];
uint16_t s_prevColor[ROW_COUNT];
uint16_t s_dotColor = kSepColor; // 标题条圆点当前颜色

void draw_row(uint8_t row, uint16_t color, const char *text) {
  const RowLayout &l = kRows[row];
  if (strcmp(text, s_prevText[row]) == 0 && color == s_prevColor[row]) {
    return;
  }

  // 只擦「旧文本和新文本的较长者」所占宽度，避免整行 fillRect 造成的闪烁
  size_t prevLen = strlen(s_prevText[row]);
  size_t newLen = strlen(text);
  size_t clearLen = (prevLen > newLen) ? prevLen : newLen;
  int clearW = (int)clearLen * 6 * l.size;
  if (clearW > kScreenW) clearW = kScreenW;

  strncpy(s_prevText[row], text, sizeof(s_prevText[row]) - 1);
  s_prevText[row][sizeof(s_prevText[row]) - 1] = '\0';
  s_prevColor[row] = color;

  if (clearW > 0) {
    tft.fillRect(0, l.y, clearW, 8 * l.size, ST7735_BLACK);
  }
  tft.setTextSize(l.size);
  tft.setTextColor(color);
  tft.setCursor(0, l.y);
  tft.print(text);
  tft.setTextSize(1);
}

// 标签左、数值右对齐：补齐到整行 26 字符
void format_kv(char *dst, size_t n, const char *label, const char *value) {
  int pad = kLineChars - (int)strlen(label) - (int)strlen(value);
  if (pad < 1) pad = 1;
  snprintf(dst, n, "%s%*s%s", label, pad, "", value);
}

void draw_separator(int16_t y) {
  tft.setTextSize(1);
  tft.setTextColor(kSepColor);
  tft.setCursor(0, y);
  tft.print("--------------------------"); // 26 字符，撑满满宽 156px
}

} // namespace

void St7735_StatusBegin(const char *host, const char *addr) {
  memset(s_prevText, 0, sizeof(s_prevText));
  memset(s_prevColor, 0, sizeof(s_prevColor));

  tft.fillScreen(ST7735_BLACK);

  // 标题条：实心深蓝 + 白字，右侧圆点颜色随推流状态变化
  tft.fillRect(0, 0, kScreenW, kBarH, kBarColor);
  tft.setTextSize(2);
  tft.setTextColor(ST7735_WHITE);
  tft.setCursor(4, 1);
  tft.print("ESP32-CAM");
  s_dotColor = kSepColor;
  tft.fillCircle(kDotX, kDotY, kDotR, s_dotColor); // 灰色待命，StatusUpdate 会改

  tft.setTextSize(1);
  tft.setTextColor(ST7735_CYAN);
  tft.setCursor(0, 21);
  tft.print(host ? host : "-");

  tft.setTextColor(kDimColor);
  tft.setCursor(0, 31);
  tft.print(addr ? addr : "-");

  draw_separator(41);
  draw_separator(101);
}

void St7735_StatusUpdate(const St7735Status &st) {
  char buf[40];
  char value[24];

  // 状态行：区分「服务没起」「起了但没人拉流」「正在推」
  const char *state = "STOPPED";
  uint16_t stateColor = ST7735_RED;
  if (st.streamRunning) {
    if (st.fps10 > 0) {
      state = "STREAMING";
      stateColor = ST7735_GREEN;
    } else {
      state = "IDLE";
      stateColor = ST7735_YELLOW;
    }
  }
  draw_row(ROW_STATE, stateColor, state);

  // 标题条的圆点跟着状态变色（只在颜色变化时重绘）
  if (s_dotColor != stateColor) {
    s_dotColor = stateColor;
    tft.fillCircle(kDotX, kDotY, kDotR, stateColor);
  }

  snprintf(value, sizeof(value), "%d.%d / %d", st.fps10 / 10, st.fps10 % 10,
           st.fpsLimit);
  format_kv(buf, sizeof(buf), "FPS", value);
  draw_row(ROW_FPS, ST7735_YELLOW, buf);

  snprintf(value, sizeof(value), "%lu", (unsigned long)st.frames);
  format_kv(buf, sizeof(buf), "FRAME", value);
  draw_row(ROW_FRAMES, ST7735_WHITE, buf);

  format_kv(buf, sizeof(buf), "MODE", st.mode ? st.mode : "-");
  draw_row(ROW_MODE, ST7735_WHITE, buf);

  unsigned long up = st.uptimeSec;
  snprintf(value, sizeof(value), "UP %02lu:%02lu:%02lu", up / 3600,
           (up / 60) % 60, up % 60);
  char label[16];
  snprintf(label, sizeof(label), "RSSI %d", st.rssi);
  format_kv(buf, sizeof(buf), label, value);
  uint16_t netColor = (st.rssi > -70) ? ST7735_GREEN
                      : (st.rssi > -80) ? ST7735_YELLOW
                                        : ST7735_RED;
  draw_row(ROW_NET, netColor, buf);
}
