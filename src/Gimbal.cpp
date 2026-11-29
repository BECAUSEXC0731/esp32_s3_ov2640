#include "Gimbal.h"
#include "Config.h"
#include <ESP32Servo.h>

// ==================== 速度模式PID控制器 ====================
class VelocityPID
{
public:
  float Kp, Ki, Kd;
  float integral;
  float prevError;
  unsigned long lastTime;
  float outputMin, outputMax; // 输出限幅（角速度，度/秒）
  float integralMin, integralMax;
  float maxVelocity; // 最大允许角速度（度/秒）

  VelocityPID(float kp, float ki, float kd, float maxVel = 180.0)
    : Kp(kp), Ki(ki), Kd(kd), maxVelocity(maxVel)
  {
    integral = 0;
    prevError = 0;
    lastTime = 0;
    outputMin = -maxVelocity;
    outputMax = maxVelocity;
    integralMin = -PID_INTEGRAL_LIMIT;
    integralMax = PID_INTEGRAL_LIMIT;
  }

  void setOutputLimits(float min, float max)
  {
    outputMin = min;
    outputMax = max;
  }

  // 计算期望的角速度（度/秒）
  float compute(float error)
  {
    unsigned long now = millis();
    float dt = (lastTime == 0) ? 0 : (now - lastTime) / 1000.0;
    lastTime = now;

    // 比例项
    float P = Kp * error;

    // 积分项（带时间因子）
    integral += error * dt;
    if (integral > integralMax) integral = integralMax;
    if (integral < integralMin) integral = integralMin;
    float I = Ki * integral;

    // 微分项
    float D = 0;
    if (dt > 0)
    {
      D = Kd * (error - prevError) / dt;
    }

    // 总输出 = 期望角速度（度/秒）
    float output = P + I + D;

    // 输出限幅
    if (output > outputMax) output = outputMax;
    if (output < outputMin) output = outputMin;

    prevError = error;
    return output;
  }

  void reset()
  {
    integral = 0;
    prevError = 0;
    lastTime = 0;
  }
};

static Servo servoHoriz; // 水平舵机
static Servo servoVert;  // 垂直舵机

static float currentAngleX = SERVO_CENTER_ANGLE;
static float currentAngleY = SERVO_CENTER_ANGLE;
static float lastVelX = 0;
static float lastVelY = 0;
static unsigned long lastLoopTime = 0;

// 创建两个PID实例（分别控制X和Y）
static VelocityPID pidX(PID_KP, PID_KI, PID_KD, PID_MAX_VELOCITY);
static VelocityPID pidY(PID_KP, PID_KI, PID_KD, PID_MAX_VELOCITY);

void Gimbal_Init()
{
  servoHoriz.attach(SERVO_HORIZ_PIN);
  servoVert.attach(SERVO_VERT_PIN);
  servoHoriz.write(SERVO_CENTER_ANGLE);
  servoVert.write(SERVO_CENTER_ANGLE);
  delay(500);
  Serial.println("Servos initialized");
}

void Gimbal_Update(float errorX, float errorY)
{
  // 获取期望角速度（度/秒）
  float velX = pidX.compute(errorX);
  float velY = pidY.compute(errorY);
  lastVelX = velX;
  lastVelY = velY;

  unsigned long now = millis();
  float dt = (lastLoopTime == 0) ? 0 : (now - lastLoopTime) / 1000.0;
  lastLoopTime = now;
  if (dt > PID_MAX_DT) dt = PID_MAX_DT;

  // 将角速度转换为本次应转动的角度增量
  float deltaX = velX * dt;
  float deltaY = velY * dt;

  currentAngleX += deltaX;
  currentAngleY += deltaY;

  // 角度限幅
  currentAngleX = constrain(currentAngleX, SERVO_MIN_ANGLE, SERVO_MAX_ANGLE);
  currentAngleY = constrain(currentAngleY, SERVO_MIN_ANGLE, SERVO_MAX_ANGLE);

  servoHoriz.write((int)currentAngleX);
  servoVert.write((int)currentAngleY);
}

float Gimbal_AngleX() { return currentAngleX; }
float Gimbal_AngleY() { return currentAngleY; }
float Gimbal_VelX() { return lastVelX; }
float Gimbal_VelY() { return lastVelY; }
