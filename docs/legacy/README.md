# 历史版本归档（不参与编译）

本目录保存重构前的历史源码快照与已废弃代码，**内容保持原样**，仅作版本存档。
PlatformIO 只编译 `src/` 下的 `.c/.cpp/.ino`，因此这里的任何文件都不会进入固件。

| 文件 | 原位置 | 内容 | 通信 |
|---|---|---|---|
| `1、只完成接受数据` | `src/` | 仅解析并串口打印 4 个坐标，用于验证链路 | 接收 UDP 4210 |
| `舵机控制加上PID` | `src/` | **位置式** PID：`angle = 90 + PID(error)`，Kp=0.3/Ki=0.2 | 接收 UDP 4210 |
| `不是wifi的稳定版` | `src/` | OV2640 RGB565 → 预计算映射表完成旋转+缩放+字节交换 → `drawRGBBitmap` | 本地显示，WiFi 仅初始化 |
| `是wifi图传的稳定版` | `src/` | **TCP 服务器 8080**，QQVGA RGB565 + 2 字节长度头 + 双缓冲 | TCP 8080 |
| `UD图传高帧率` | `src/` | **UDP 图传**，QVGA JPEG（quality 14），帧分包发送 | UDP → PC:8888 |
| `Servo.cpp` | `src/` | 指数滤波 + 死区 + 50 ms 最小更新间隔的旧舵机方案（整文件注释） | — |
| `Pidcontrol.cpp` | `src/` | 基于 `PIDController` 数组与 `PID_run` 类的旧 PID 封装（整文件注释） | — |
| `Servo.h` / `Pidcontrol.h` / `main.h` | `include/` | 与实现不匹配的旧头文件 | — |

> `UD图传高帧率`（UDP 直发，约 90 fps）是当前固件的**前身**：现版本已删除 UDP 图传，改为直接发布 ROS 2 图像话题
> `camera/image`（`sensor_msgs/CompressedImage`），代价是帧率下降到个位数到十几 fps。
> 需要回退到高帧率方案时，可据此文件恢复。
