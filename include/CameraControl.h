#ifndef CAMERA_CONTROL_H
#define CAMERA_CONTROL_H

#include <Arduino.h>
#include "esp_camera.h"

// 从 main.cpp 抽出的摄像头初始化（复位 / SCCB / 传感器调参）
bool Camera_Init();

// 初始化前统一摄像头相关引脚电平：RESET 拉低、SCCB 上拉、
// 并口数据/同步/时钟统一输入下拉，避免上电悬空或与传感器抢线
void Camera_PinsPreinit();

// 释放摄像头驱动（停止 DMA、释放帧缓冲）；不会复位传感器寄存器状态
void Camera_Deinit();

// 当前 sensor 句柄；未初始化时返回 nullptr
sensor_t *Camera_Handle();

// 运行时调整（供 HTTP /control，以及将来的 AP 配置模式调用）
bool Camera_SetFramesizeName(const char *name); // "qqvga" / "qvga" / "vga" / "svga"
bool Camera_SetQuality(int quality);            // 0..63，数值越小画质越好
bool Camera_SetVFlip(int on);
bool Camera_SetHMirror(int on);
bool Camera_SetBrightness(int v);               // -2..2
bool Camera_SetContrast(int v);                 // -2..2
bool Camera_SetSaturation(int v);               // -2..2

framesize_t Camera_GetFramesize();
int Camera_GetQuality();
const char *Camera_GetFramesizeName();
const char *Camera_GetFramesizeNameOf(framesize_t fs);

#endif
