#ifndef GIMBAL_H
#define GIMBAL_H

#include <Arduino.h>

void Gimbal_Init();

// 误差单位：像素（errorX = palmX - centerX，errorY = -(palmY - centerY)）
void Gimbal_Update(float errorX, float errorY);

float Gimbal_AngleX();
float Gimbal_AngleY();

// 最近一次计算的角速度（度/秒），仅用于调试输出
float Gimbal_VelX();
float Gimbal_VelY();

#endif
