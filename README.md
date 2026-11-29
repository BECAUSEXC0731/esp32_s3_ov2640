# ESP32-S3 OV2640 → ROS 2 图像话题
**一块 ESP32-S3** 采集 OV2640 的 JPEG，通过 **micro-ROS（WiFi）** 直接发布成 **ROS 2 图像话题**，
上位机用自己的节点订阅即可看图、做识别——不需要任何自定义 UDP 协议。

```
上位机 PC
 ├─ micro_ros_agent (udp4 :8888)   ◀── micro-ROS / XRCE-DDS（可同时服务多块板）
 └─ rqt_image_view / rviz2 / 识别节点 ◀── ROS 2 话题（DDS）

ESP32-S3（camera_node_a @ cam_a）
 ├─ OV2640 ──JPEG 320×240 q35──▶ Telemetry ──publish──▶ /cam_a/image/compressed  (sensor_msgs/CompressedImage)
 │                                    └──────────────▶ /cam_a/status (Float32MultiArray)
 └─ ST7735 TFT：状态台（主机名 / IP / 推流状态 / FPS / 分辨率 / RSSI / 运行时长）
〔预留，未接入主流程〕NetLink(4210 收坐标) → Gimbal(速度式 PID) → 舵机 GPIO 38/39
```

## 话题

话题名由 `ROS_NAMESPACE`（默认 `cam_a`）决定前缀；下表以 `cam_a` 为例。

| 话题 | 类型 | 内容 | 频率 |
|---|---|---|---|
| `/cam_a/image/compressed` | `sensor_msgs/msg/CompressedImage` | `format = "jpeg"`，`data` = 整帧 JPEG | 最高 `IMAGE_MAX_FPS`（默认 15） |
| `/cam_a/status` | `std_msgs/msg/Float32MultiArray` | `[fps, last_frame_age_ms, online, last_frame_bytes]` | 1 Hz |

节点名：`camera_node_a`。图像话题使用 **best_effort**（丢帧不重传）。前提是**单帧必须能装进一个 XRCE 块**：
传输 MTU 已通过 `custom.meta` 提到 **4096**，当前约 3.4 KB 的 JPEG 一条消息即可发完，不触发分片
（best_effort 流不支持分片）。

> 传输层**没有**使用 `set_microros_wifi_transports()`：Arduino `WiFiUDP` 的发送缓冲只有 1460 字节，
> 超过就会把一帧 XRCE 拆成多个 UDP 包，导致 agent 解析失败并崩溃。`src/RosLink.cpp` 改用
> 原始 lwIP `sendto()` 整帧发送。细节见 [docs/项目描述.md §4.1.0](docs/项目描述.md)。

> 图像话题遵循 **image_transport 约定**：base topic 是 `/cam_a/image`，压缩数据发布在其下的
> `/compressed` 子话题上。这个后缀**不能省**——`rqt_image_view` / `image_transport republish`
> 会把话题名最后一段当作 transport 名，少了它就会报 `image_transport/image_sub` 插件不存在。

## 多块板共存

两块板可以**同时**向 PC 的 `8888` 端口发数据，**只开一个 `micro_ros_agent`** 即可——agent 按「源 IP + 端口」为每块板建立独立的 XRCE 会话。

只需在第二块板上改三个宏（`include/Config.h`）：

| 宏 | 板 A | 板 B |
|---|---|---|
| `ROS_NODE_NAME` | `camera_node_a` | `camera_node_b` |
| `ROS_NAMESPACE` | `cam_a` | `cam_b` |
| `CAM_JPEG_QUALITY` / `IMAGE_MAX_FPS` | 按需 | 建议降低，见下 |

话题会自动变成 `/cam_a/image/compressed`、`/cam_b/image/compressed`，互不干扰。

```bash
ros2 run micro_ros_agent micro_ros_agent udp4 --port 8888 -v4
# 日志中应出现两条 session established（来自两个不同 IP）
ros2 node list            # camera_node_a、camera_node_b
ros2 topic list | grep image
```

> ⚠️ 若两块板**使用相同话题名**，订阅端会收到两块板交替插入的帧，画面来回跳且无法分辨来源。
> ⚠️ 两块板同时推图会争抢 WiFi 空口，单板帧率大约打对折，必要时降分辨率或调大 `CAM_JPEG_QUALITY`。


## 功能特性

- OV2640 JPEG 采集：320×240、quality 20、双缓冲、PSRAM、XCLK 20 MHz
- 图像直接走 ROS 2 话题，上位机 **无需自写接收/拼包代码**
- 发布限流可配（`IMAGE_MAX_FPS`），防止把 XRCE 通道喂爆
- 连接状态机：Agent 探测、断线重连、WiFi 重连
- `last_frame_bytes` 可用来判断单帧大小（当前 QVGA q35 约 3.4 KB，帧率约 11~12 fps）

## 硬件组成

| 外设 | 引脚 | 现状 |
|---|---|---|
| OV2640 D0–D7 | 17,16,15,14,13,12,11,10 | 使用中 |
| OV2640 PCLK / VSYNC / HREF | 47 / 2 / 1 | 使用中 |
| OV2640 SIOD / SIOC / RESET | 42 / 41 / 40 | 使用中，XCLK 外部晶振（-1） |
| ST7735（软件 SPI） | SCLK 46, MOSI 18, CS 6, DC 8, RST 7 | 1 Hz 状态台 |
| 水平舵机（Pan） | GPIO 38 | **预留**，当前不驱动 |
| 垂直舵机（Tilt） | GPIO 39 | **预留**，当前不驱动 |

> GPIO38/39 是 JTAG 的 MTCK/MTDO，接舵机后 **JTAG 调试不可用**，烧录与串口不受影响。

## 目录结构

```
.
├── platformio.ini          # 两个环境：env:camera（默认）/ env:camera_http
├── custom.meta             # micro-ROS MTU 覆盖配置（需 clean_microros + 重建库才生效）
├── include/                # Config.h / CameraControl.h / MjpegServer.h / Telemetry.h / RosLink.h / St7735.h
├── src/
│   ├── main.cpp            # 入口：WiFi → 摄像头 → 按后端发布
│   ├── CameraControl.cpp   # 摄像头初始化 + 运行时调参
│   ├── MjpegServer.cpp     # 方案二：/stream /capture /control /status
│   ├── Telemetry.cpp       # 方案一：/<ns>/image/compressed + /<ns>/status
│   ├── RosLink.cpp         # 方案一：micro-ROS 传输与重连状态机
│   ├── St7735.cpp          # 屏幕驱动
│   ├── Gimbal.cpp          # 〔预留〕速度式 PID + 双舵机
│   └── NetLink.cpp         # 〔预留〕UDP 4210 接收与链路统计
├── tools/ros2_ws/src/mjpeg_bridge/   # 方案二的主机端 ROS 2 节点
└── docs/
```

## 快速开始

### 1. 编译烧录

```bash
pio run                 # 编译（默认环境 camera）
pio run -t upload       # 烧录
pio device monitor      # 串口 115200

pio run -e camera_http -t upload   # 方案二：MJPEG HTTP（见下方「方案二」）
```

| 环境 | 图传后端 | 说明 |
|---|---|---|
| `camera` | micro-ROS 话题 | 默认、保底方案 |
| `camera_http` | MJPEG HTTP | 高画质/高帧率路线，不链接 micro-ROS |

> **首次编译必须先处理 MTU**：改了 `custom.meta` 后旧库无效，需要
> `pio run -t clean_microros`，再在 **WSL/Linux** 里编译一次生成 `libmicroros.a`
> （micro-ROS 构建脚本用 POSIX shell 语法，Windows 原生会报 `'.' 不是内部或外部命令`）。
> 详见 [docs/项目描述.md](docs/项目描述.md) §4.1。
>
> 校验当前库的真实 MTU：
> `grep UXR_CONFIG_CUSTOM_TRANSPORT_MTU .pio/libdeps/camera/micro_ros_platformio/libmicroros/include/uxr/client/config.h`
> 必须是 **4096**。若仍是 `1024`，说明 `custom.meta` 没生效——此时单帧装不进一个 XRCE 块，
> best_effort 发布会直接失败，必须 `pio run -t clean_microros` 后重新构建。

### 2. 上位机

```bash
ros2 run micro_ros_agent micro_ros_agent udp4 --port 8888
```

```bash
ros2 run rqt_image_view rqt_image_view      # 在话题下拉里选 /cam_a/image/compressed
ros2 topic echo /cam_a/status               # 帧率 / 帧大小 / 在线状态
ros2 topic hz   /cam_a/image/compressed     # 实际发布帧率
```

> 话题下拉里只有 `/cam_a/image/compressed` 这一项（base topic `/cam_a/image` 本身不发布数据）。
> **不要手敲** `/cam_a/image`——那会按 raw 传输去订阅 `sensor_msgs/Image`，类型不匹配、画面空白且不报错。

`rviz2` 的 Image 显示只接受 `sensor_msgs/Image`。理论上可用 `image_transport republish` 解压转发，
但本机实测有**两个坑**：

1. **QoS 不兼容**：本项目压缩话题是 `best_effort`，而 `republish` 默认用 `reliable` 订阅。
   实测 `reliable` 订阅 **0 帧**、`best_effort` 订阅 **99 帧/6 s**。
2. 本机 `image_transport republish` 静默失效（节点起来了，但订阅/发布都是空的），
   把发布端改成 `reliable` 也救不回来。

需要 rviz2 时，建议改用**方案二 + `publish_raw`**，直接产出 `sensor_msgs/Image`（见下方「在 rviz2 里看」）。

> 不要用 `ros2 topic echo /cam_a/image/compressed` 看图像——会刷屏 base64 并拖垮终端。

### 3. 在识别节点里使用

```python
from rclpy.node import Node
from sensor_msgs.msg import CompressedImage
import numpy as np, cv2

class Detector(Node):
    def __init__(self):
        super().__init__('detector')
        self.create_subscription(CompressedImage, '/cam_a/image/compressed', self.cb, 1)

    def cb(self, msg):
        img = cv2.imdecode(np.frombuffer(msg.data, np.uint8), cv2.IMREAD_COLOR)
        # img 就是 BGR 的 cv::Mat，直接跑你的识别逻辑
```

## 配置模式（AP 配网）

换 WiFi、改分辨率/质量/后端，**不用重烧**。三种方式进入：

| 触发 | 说明 |
|---|---|
| 开机时按住 **GPIO3** | 按键接地 = 按下 |
| 运行中按一下 **GPIO3** | 推流会停止，进配置模式 |
| 连 WiFi **超时 20 s** | 换网络/拔路由时的保底 |

进入后 TFT 显示 `Config mode` + 热点名 + `192.168.4.1`：

1. 手机/电脑连热点 **`ESP32-CAM-XXXX`**（开放网络，无密码）
2. 浏览器打开 **http://192.168.4.1**
3. 改参数 → **保存并重启**（约 0.7 s 后自动重启生效）

可配置：WiFi（带扫描）、图传后端、Agent IP/端口、ROS 命名空间/节点名、
分辨率、quality、帧率、镜像/翻转、亮度/对比度/饱和度、恢复出厂、重启。

> 参数存在 NVS（`camcfg`）。`/control` 改的是运行时值，重启失效；网页保存的才持久化。
> 详见 [docs/开发指南.md §13](docs/开发指南.md)。

## 方案二：MJPEG HTTP（高画质路线）

不经过 micro-ROS，板子直接跑 HTTP 服务，PC 端节点把流转成**同一个话题**，
下游 `rqt_image_view` / 识别节点无需任何改动。

| | 方案一 micro-ROS | 方案二 MJPEG HTTP |
|---|---|---|
| 默认分辨率/质量 | QVGA / q35 | **VGA / q15** |
| 单帧上限 | MTU 4096 | 无限制 |
| DRAM 占用 | 49.9% | 15.3% |
| 主机依赖 | `micro_ros_agent` | `mjpeg_bridge` 节点 |

### 1. 烧录

```bash
pio run -e camera_http -t upload
pio device monitor        # 串口会打印板子 IP；TFT 屏幕也会显示 IP:81/stream
```

### 2. 浏览器直接验证

```bash
http://<板子IP>:81/stream      # 实时画面
http://<板子IP>:80/capture     # 单帧
http://<板子IP>:80/status      # JSON 统计
http://<板子IP>:80/control?framesize=qvga&quality=30&fps=25   # 在线调参
```

> **为什么是两个端口**：`esp_http_server` 的所有会话在同一个任务里串行执行，`/stream`
> 是长连接会一直占着任务，导致 `/status`、`/control`、`/capture` 全部超时。
> 所以拆成 **80 控制 + 81 推流** 两个 httpd（官方 CameraWebServer 同样如此）。

### 画质 / 带宽实测（VGA 640×480）

用 `tools/mjpeg_probe.sh <IP> vga` 扫描所得：

| quality | 单帧字节 | 实测帧率 |
|---|---|---|
| 8 | 19,691 | 15~19 |
| 10 | 17,371 | 15~19 |
| **12（当前默认）** | **16,141** | **16~19** |
| 15 | 14,171 | 16~18 |
| 20 | 12,503 | — |
| 40 | 9,751 | — |

**VGA 的帧率天花板约 19 fps**（不限流实测也是 19，QVGA 同样 19，说明瓶颈在采集/编码而非带宽）。
此时带宽仅约 **0.3 MB/s**，WiFi 绰绰有余。

对比方案一：QVGA q35 → 3.4 KB / 11 fps。所以方案二在**分辨率提升 4 倍、画质等级从 35 提到 12** 的同时，
帧率还从 11 提到了 16~19。

> `/control` 的修改只在本次运行内有效，重启回到 `Config.h` 默认值（当前 VGA + q12）。
> 想永久改就改 `include/Config.h` 的 `MJPEG_FRAMESIZE` / `MJPEG_JPEG_QUALITY` 后重烧。

### 3. 起 ROS 2 节点

```bash
cd tools/ros2_ws
source /opt/ros/humble/setup.bash
colcon build --packages-select mjpeg_bridge
source install/setup.bash

ros2 run mjpeg_bridge mjpeg_bridge --ros-args -p url:=http://esp32cam.local:81/stream
```

或 `ros2 launch mjpeg_bridge mjpeg_bridge.launch.py url:=http://esp32cam.local:81/stream`

> 板子广播 mDNS 主机名 `esp32cam.local`，**DHCP 换了 IP 也不用改这条命令**。
> 解析不了就退回直连 IP（`http://<板子IP>:81/stream`，屏幕第二行就是它）；
> 主机名由 `include/Config.h` 的 `MDNS_HOSTNAME` 定义，多块板必须逐块改名。
> Docker bridge 网络里解析不到 `.local`，容器中运行请用 IP。

```bash
ros2 topic hz /cam_a/image/compressed
ros2 run rqt_image_view rqt_image_view      # 选 /cam_a/image/compressed
```

> 压缩话题**不解码**：JPEG 字节原样填进 `CompressedImage.data`，画质与板端完全一致。
> 断流会自动指数退避重连。HTTP 模式下没有 `/cam_a/status` 话题，监控看 `GET /status`。
>
> ⚠️ 如果你改过 `bridge_node.py` 的读取循环：**必须用 `resp.read1()` 而不是 `resp.read()`**。
> `read(n)` 在 chunked 响应上会阻塞到攒满 n 字节，VGA 下等于一次攒 4~5 帧再一起发，
> 帧间隔中位 0 ms、p90 266 ms，画面很卡（平均帧率却看不出问题）。用了 `read1()` 后
> 中位 56 ms / p90 94 ms。

#### 在 rviz2 里看

rviz2 只认 `sensor_msgs/Image`，让桥接节点额外解出 raw 图像即可：

```bash
ros2 run mjpeg_bridge mjpeg_bridge --ros-args \
  -p url:=http://esp32cam.local:81/stream \
  -p publish_raw:=true -p raw_fps:=10.0 -p raw_scale:=0.5
```

然后 rviz2 → Add → Image → Topic 选 **`/cam_a/image_raw`**。

> ⚠️ **一定要缩放**。VGA rgb8 单帧是 640×480×3 = **921,600 字节**，12 fps 需 10.8 MB/s，
> 实测 DDS 只送到 **4.2 fps**；改成 `raw_scale:=0.5`（320×240，230 KB）+ `raw_fps:=10`
> 实测稳定 **8 fps**，rviz2 足够用。
>
> **更精确的实测（单实例、无其它客户端）**：raw 实际只能跑 **5~7 fps**，
> 且与消息大小无关（57 KB 与 900 KB 结果一样）。分解为：`publish` 调用仅 **0.3 ms**
> （DDS 不是瓶颈，跨进程 230 KB 可达 2000 msg/s）、解码单独谷 **1.16 ms**、
> 但桥接内实测 **22 ms** —— 瓶颈在 Python 线程/GIL 争用，进程 CPU 仅占单核 22%。
> 需要更高 raw 帧率只能用 C++ 节点（cv_bridge）。
>
> 只看图推荐直接用 `rqt_image_view`（走压缩话题，16~22 fps，无需解码）。
>
> `publish_raw` 用 **Pillow** 解码（不是 OpenCV）：本机 `cv2` 与用户目录 numpy 2.2 冲突不可用。
> `raw` 话题用 **reliable** 发布，因为 rviz2 用 reliable 订阅。

#### 桥接节点参数

| 参数 | 默认 | 说明 |
|---|---|---|
| `url` | `http://10.161.35.51:81/stream` | 板子流地址 |
| `namespace` / `topic` | `cam_a` / `image/compressed` | 压缩话题（相对名拼接） |
| `qos` / `depth` | `best_effort` / 5 | 压缩话题 QoS；`reliable` 便于配合其它工具 |
| `publish_raw` | `false` | 是否额外发 `sensor_msgs/Image` |
| `raw_topic` | `image_raw` | raw 话题（相对名拼接） |
| `raw_fps` | 5.0 | raw 独立限流，0 = 不限 |
| `raw_scale` | 1.0 | raw 缩放比例（0.1–1.0） |
| `reconnect_delay` / `max_reconnect_delay` | 1.0 / 10.0 | 断流重连退避 |
| `read_timeout` | 10.0 | HTTP 读超时 |

切换后端只改一处：`platformio.ini` 的两个环境，或 `Config.h` 里的 `VIDEO_BACKEND`。
详见 [docs/项目描述.md §11](docs/项目描述.md)。

## 关键参数（`include/Config.h`）

| 宏 | 默认值 | 说明 |
|---|---|---|
| `WIFI_SSID` / `WIFI_PASSWORD` | `doomsday` / `123123123` | WiFi 凭据（硬编码） |
| `VIDEO_BACKEND` | `BACKEND_MICROROS` | 图传后端：`BACKEND_MICROROS` / `BACKEND_HTTP_MJPEG` |
| `CAM_FRAME_SIZE` | `FRAMESIZE_QVGA` | 方案一：320×240；换 `FRAMESIZE_QQVGA` 可提速 |
| `CAM_JPEG_QUALITY` | 35 | 方案一：数值越大越糊也越小越快；越小画质越好 |
| `MJPEG_HTTP_PORT` | 81 | 方案二：HTTP 端口 |
| `MJPEG_FRAMESIZE` / `MJPEG_JPEG_QUALITY` | `FRAMESIZE_VGA` / 15 | 方案二：默认分辨率与质量（可用 `/control` 在线改） |
| `MJPEG_DEFAULT_FPS` | 20 | 方案二：软限流，0 = 不限 |
| `AP_CONFIG_PIN` | 21 | 〔预留〕长按进 AP 配置模式，当前未实现 |
| `ROS_NODE_NAME` | `camera_node_a` | 节点名（多板共存时必须不同） |
| `ROS_NAMESPACE` | `cam_a` | 命名空间，决定话题前缀 |
| `IMAGE_BASE_TOPIC` / `IMAGE_TOPIC` | `image` / `image/compressed` | 图像 base topic / 实际发布话题（image_transport 约定，`/compressed` 后缀不可省） |
| `STATUS_TOPIC` | `status` | **相对名**，解析为 `/cam_a/status` |
| `IMAGE_MAX_FPS` | 15 | 发布限流，0 = 不限 |
| `ROS_AGENT_PORT` | 8888 | Agent 端口（多块板共用同一个） |
| `ROS_AGENT_DEFAULT_IP` | `10.161.35.51` | Agent 地址（硬编码） |
| `CAMERA_TELEMETRY_PERIOD_MS` | 1000 | `/<ns>/status` 周期 |
| `SERVO_HORIZ_PIN` / `SERVO_VERT_PIN` 等 | 38 / 39 … | 〔预留〕舵机与 PID 参数 |

## 性能预期

| 配置 | 单帧大小 | 实测帧率 |
|---|---|---|
| **QVGA q35 + MTU 4096（当前）** | **~3.4 KB** | **约 11–12 fps** |
| QVGA q20 + MTU 4096 | ~6–7 KB | 约 8 fps（需确认单帧 ≤ MTU） |
| QQVGA q35 + MTU 4096 | ~1.2 KB | 约 20–25 fps |

帧率受限于 XRCE-DDS 的序列化 + 转发开销，**达不到 UDP 直发的 90 fps**（这是协议栈决定的）。
若要 30 fps 以上，请改用「ESP32 UDP 直发 + PC 端桥接成话题」的方案（ROS 侧话题不变）。
参数如何调，见 [docs/项目描述.md §10](docs/项目描述.md)。

## 已知限制

- 走 ROS 2 话题后**帧率显著低于 UDP 直发**（见上表）。
- **best_effort 流不支持分片**：单帧必须小于传输 MTU（当前 4096）。若提高分辨率/质量导致单帧超限，`rcl_publish` 会直接失败，需要同步调大 MTU。
- **单帧还受 UDP 传输层约束**：Arduino `WiFiUDP` 一包最多 1460 字节，超出会被静默拆包、导致 agent
  报 `deserialization error` 并崩溃（`exit 250`）。本项目已用原始 `sendto()` 绕过，**不要改回 `set_microros_wifi_transports()`**。
- MTU 8192 实测会因 `rmw` 缓冲翻倍耗尽 DRAM 而重启，不要用。
- 单帧越大，XRCE 分片越多，丢包/重传概率越高；`/<ns>/status` 的 `last_frame_bytes` 可用来判断。
- 图像话题必须带 `/compressed` 后缀（image_transport 约定），缺失会导致 `rqt_image_view` 报插件不存在；改名属于破坏性变更，下游订阅方需同步修改。
- `rviz2` 不能直接显示压缩话题；本机 `image_transport republish` 实测失效，请用 `mjpeg_bridge -p publish_raw:=true`。
- WiFi 凭据、Agent IP 硬编码，换网段需重编重烧。
- 舵机与指令链路为预留模块，参与编译但未被调用。
- `publish` 在主线程序列化发送，期间不抓帧；将来接回控制逻辑需拆 FreeRTOS 任务。

## 文档

- [docs/项目描述.md](docs/项目描述.md) — 详细设计说明（硬件、协议、MTU、状态机、已知问题）
- [docs/legacy/README.md](docs/legacy/README.md) — 历史版本快照说明
