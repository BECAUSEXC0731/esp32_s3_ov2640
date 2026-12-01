#ifndef CONFIG_H
#define CONFIG_H

// ==================== WiFi ====================
#define WIFI_SSID "doomsday"
#define WIFI_PASSWORD "123123123"

// ==================== 视频传输后端选择 ====================
// 方案一（保底）：micro-ROS 话题，/cam_a/image/compressed
// 方案二：MJPEG HTTP 流，板子跑 esp_http_server，PC 端 mjpeg_bridge 转成同一个话题
//
// 编译期默认值：platformio.ini 里可用 -DVIDEO_BACKEND=1 覆盖，无需改本文件。
// 运行时变量 g_videoBackend 初值取本宏，将来 AP 配置模式直接改变量即可。
#define BACKEND_MICROROS 0
#define BACKEND_HTTP_MJPEG 1
#ifndef VIDEO_BACKEND
#define VIDEO_BACKEND BACKEND_MICROROS
#endif

// ==================== 配置模式（AP 配网） ====================
// 按键：按下（拉低到 GND）即进入配置模式 —— 开机时按住，或运行中按一下。
// GPIO3 是 ESP32-S3 的 strapping 引脚（JTAG 信号源选择），内部已有上拉。
// 冷上电时电源/上拉还没稳，可能被误读成低电平；因此先等 BOOT_SETTLE_MS，
// 再连续采样，只有持续为低才认为按键真的按下。
#define CONFIG_BUTTON_PIN 3
#define CONFIG_BUTTON_DEBOUNCE_MS 200
#define CONFIG_BUTTON_BOOT_SAMPLES 5
#define CONFIG_BUTTON_BOOT_SAMPLE_MS 20

// 冷上电稳定时间（ms）。
// 实测“上电时按住复位、稍后再松开”成功率明显更高，说明 3.3V 和摄像头
// 外部晶振需要时间稳定。这里在 setup 最前面先等一段时间，等效一部分
// 硬件复位保持；如果仍然偶发误进配置模式/初始化失败，可加大到 2000~3000。
#define BOOT_SETTLE_MS 1500

// WiFi 刚连上时射频/电流还在波动，等一小段时间再初始化摄像头
#define CAMERA_WIFI_SETTLE_MS 500

// 若把 PWDN 从 GND 改接到 GPIO，把 CAM_PIN_PWDN 设成该 GPIO，
// 初始化前会先断电 CAMERA_PWDN_OFF_MS、再上电 CAMERA_PWDN_ON_MS。
// 当前 PCB 的 PWDN 已接地，CAM_PIN_PWDN = -1，这段是空操作。
#define CAMERA_PWDN_OFF_MS 200
#define CAMERA_PWDN_ON_MS 300

// WiFi 连接超时，超时即进入配置模式
#define WIFI_CONNECT_TIMEOUT_MS 20000
// AP 热点名前缀（实际 SSID = 前缀 + MAC 后 4 位），开放网络无密码
#define AP_SSID_PREFIX "ESP32-CAM-"
#define AP_STARTUP_DELAY_MS 300 // 保存配置后延时再重启

// ==================== mDNS ====================
// 板子以 <hostname>.local 广播，PC 端可以直接用主机名而不用追 DHCP 分配的 IP：
//   http://esp32cam.local:81/stream
// 多板共存时每块板必须改成不同的名字（跟 ROS_NODE_NAME 一样逐板改）。
// 注意：PC 侧需要 mDNS 解析能力（Linux: avahi-daemon + libnss-mdns），
// 且 Docker 默认的 bridge 网络里解析不到 .local。
#define MDNS_HOSTNAME "esp32cam"

// ==================== 摄像头采集 ====================
// XCLK：OV2640 支持 24 MHz，但本仓库实测 20 MHz 与 24 MHz 的 VGA 帧率
// 差异未能稳定复现（场景亮度会同时改变帧大小，跨时段不可比）。
// 为了可控，默认保持 20 MHz；要做 24 MHz 实验请连续两次烧录做严格 A/B。
#define CAM_XCLK_HZ 20000000

#define CAM_FRAME_SIZE FRAMESIZE_QVGA // 320x240；换成 FRAMESIZE_QQVGA 可提速
#define CAM_JPEG_QUALITY 35           // 数值越大压缩越狠、帧越小、越流畅

// ==================== MJPEG HTTP（方案二） ====================
// HTTP/TCP 不受 XRCE MTU 与 1460 字节限制，可以放心用 VGA + 低质量等级。
// 运行时可经 GET /control?framesize=qvga&quality=30&fps=25 修改，不必重烧。
#define MJPEG_HTTP_PORT 81            // /stream 推流服务器
#define MJPEG_CTRL_PORT 80            // /status /capture /control 控制服务器
// 两个 server 必须分开：esp_http_server 所有会话在同一个任务里串行执行，
// /stream 的长连接会把 /status、/control 一起堵死（官方 CameraWebServer 同样分两个）。
#define MJPEG_FRAMESIZE FRAMESIZE_VGA // 640x480
// 实测（VGA，本机 WiFi）：q8=19.7KB / q10=17.4KB / q12=16.1KB / q15=14.2KB /
// q20=12.5KB / q40=9.8KB；帧率都在 16~19 fps，天花板约 19 fps。
// esp32-camera 的 quality 是「0-63，越小越清晰」，q12 是清晰度与带宽的档位选择。
#define MJPEG_JPEG_QUALITY 12         // 数值越小越清晰、帧越大（0-63）
#define MJPEG_DEFAULT_FPS 20          // 软限流，0 = 不限（实测真实上限约 19 fps）

#define CAM_PIN_PWDN -1
#define CAM_PIN_RESET 40
#define CAM_PIN_XCLK -1
#define CAM_PIN_SIOD 42
#define CAM_PIN_SIOC 41
#define CAM_PIN_D7 10
#define CAM_PIN_D6 11
#define CAM_PIN_D5 12
#define CAM_PIN_D4 13
#define CAM_PIN_D3 14
#define CAM_PIN_D2 15
#define CAM_PIN_D1 16
#define CAM_PIN_D0 17
#define CAM_PIN_VSYNC 2
#define CAM_PIN_HREF 1
#define CAM_PIN_PCLK 47

// ==================== 图像话题（micro-ROS） ====================
// sensor_msgs/msg/CompressedImage，format = "jpeg"
// 话题名写「相对名」，最终由 ROS_NAMESPACE 决定完整路径。
//
// 压缩图像必须发布在「base topic + /compressed」上（image_transport 约定）：
//   base topic     = /cam_a/image
//   实际发布话题   = /cam_a/image/compressed
// rqt_image_view、image_transport republish 等工具会把话题名的最后一段当作
// transport 名（compressed）；若直接发布在 /cam_a/image 上，它们会误判
// transport = "image"，报 image_transport/image_sub 插件不存在。切勿去掉该后缀。
#define IMAGE_BASE_TOPIC "image"
#define IMAGE_TOPIC IMAGE_BASE_TOPIC "/compressed"
#define STATUS_TOPIC "status"
#define IMAGE_MAX_FPS 15 // 发布限流；0 = 不限（受 XRCE 传输能力约束）

// ==================== micro-ROS ====================
// 多块板共存时：每块板改自己的 ROS_NODE_NAME 与 ROS_NAMESPACE
#define ROS_NODE_NAME "camera_node_a"
#define ROS_NAMESPACE "cam_a"
// 两块板都发往 PC 的同一端口，agent 按源 IP 区分会话
#define ROS_AGENT_PORT 8888
#define ROS_AGENT_DEFAULT_IP "10.161.35.51"
#define ROS_EXECUTOR_HANDLES 4
#define CAMERA_TELEMETRY_PERIOD_MS 1000 // 1 Hz：status 话题

// ==================== 调试 ====================
// 1 = 每 5 秒串口打印采集/发布统计（fb_null / non_jpeg / throttled / pub_fail / pub_ok）
// 排障时打开，确认工作正常后可置 0
#define PUBLISH_DEBUG_STATS 1

// ==================== 以下为预留（当前主流程未使用） ====================
// 指令链路：由 NetLink.cpp 使用，重新启用云台控制时打开
#define CMD_UDP_PORT 4210
#define CMD_PACKET_SIZE 16    // 4 个 float = 16 字节
#define CMD_TIMEOUT_MS 500    // 超过该时长未收到指令即判定失联
#define CMD_EXPECTED_HZ 30.0f // 上位机标称发包频率，仅用于估算丢包率
#define TELEMETRY_PERIOD_MS 100 // 10 Hz：链路状态

// 舵机：由 Gimbal.cpp 使用（与摄像头/TFT 无引脚冲突）
#define SERVO_HORIZ_PIN 38
#define SERVO_VERT_PIN 39
#define SERVO_CENTER_ANGLE 90
#define SERVO_MIN_ANGLE 0
#define SERVO_MAX_ANGLE 180

// 速度式 PID 参数
#define PID_KP 1.2f
#define PID_KI 0.8f
#define PID_KD 0.02f
#define PID_MAX_VELOCITY 180.0f   // 最大角速度（度/秒）
#define PID_INTEGRAL_LIMIT 100.0f // 积分限幅
#define PID_MAX_DT 0.1f           // 积分步长上限（秒），防止丢包后跳变

#endif
