#ifndef MJPEG_SERVER_H
#define MJPEG_SERVER_H

#include <Arduino.h>

// 启动 / 停止 HTTP 服务（仅 BACKEND_HTTP_MJPEG 生效，其它后端为空实现）
bool MjpegServer_Start();
void MjpegServer_Stop();
bool MjpegServer_IsRunning();

// 供主循环打印 / status 端点使用
uint32_t MjpegServer_FrameCount();
uint32_t MjpegServer_Fps();
size_t MjpegServer_LastFrameBytes();
int MjpegServer_FpsLimit();
void MjpegServer_SetFpsLimit(int fps);

#endif
