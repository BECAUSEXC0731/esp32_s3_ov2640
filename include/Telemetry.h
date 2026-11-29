#ifndef TELEMETRY_H
#define TELEMETRY_H

#include <Arduino.h>

void Telemetry_Init();

// 需要在 loop() 中持续调用：micro-ROS 连接/重连 + executor 调度
void Telemetry_Spin();

// 发布一帧 JPEG 到 IMAGE_TOPIC（未连接时直接返回 false，不阻塞）
bool Telemetry_PublishFrame(const uint8_t *jpeg, size_t len);

#endif
