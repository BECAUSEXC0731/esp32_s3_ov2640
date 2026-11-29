#include "Telemetry.h"
#include "Config.h"
#include "DeviceConfig.h"
#include "RosLink.h"
#include <string.h>
#include <rcl/rcl.h>
#include <rclc/rclc.h>
#include <std_msgs/msg/float32_multi_array.h>
#include <sensor_msgs/msg/compressed_image.h>

static rcl_publisher_t imagePub;
static rcl_publisher_t statusPub;
static rcl_timer_t statusTimer;

static sensor_msgs__msg__CompressedImage imageMsg;
static std_msgs__msg__Float32MultiArray statusMsg;
static char imageFormat[] = "jpeg";
static float statusData[4];

static uint32_t framesInWindow = 0;
static unsigned long lastFrameMs = 0;
static unsigned long lastRateMs = 0;
static size_t lastFrameBytes = 0;

static void status_timer_cb(rcl_timer_t *timer, int64_t lastCallTime)
{
  (void)timer;
  (void)lastCallTime;

  unsigned long now = millis();
  float fps = framesInWindow * 1000.0f / (now - lastRateMs);
  framesInWindow = 0;
  lastRateMs = now;

  bool online = (lastFrameMs != 0) && (now - lastFrameMs < 3000);

  statusData[0] = fps;
  statusData[1] = (lastFrameMs == 0) ? 999999.0f : (float)(now - lastFrameMs);
  statusData[2] = online ? 1.0f : 0.0f;
  statusData[3] = (float)lastFrameBytes;

  rcl_publish(&statusPub, &statusMsg, NULL);
}

static void telemetry_setup(rcl_node_t *node, rclc_support_t *support, rclc_executor_t *executor)
{
  memset(&imageMsg, 0, sizeof(imageMsg));
  imageMsg.format.data = imageFormat;
  imageMsg.format.size = 4; // "jpeg"
  imageMsg.format.capacity = sizeof(imageFormat);

  memset(&statusMsg, 0, sizeof(statusMsg));
  statusMsg.data.data = statusData;
  statusMsg.data.size = 4;
  statusMsg.data.capacity = 4;

  // 视频流用 best_effort：丢帧不重传，避免 RELIABLE 的 ACK 往返把帧率拖死。
  // 前提是单帧必须能装进一个 XRCE 块（MTU），否则 best_effort 无法分片会发布失败；
  // 这里依赖 custom.meta 把传输 MTU 提到 4096（见 docs/项目描述.md §4.1）。
  rclc_publisher_init_best_effort(&imagePub, node,
                                  ROSIDL_GET_MSG_TYPE_SUPPORT(sensor_msgs, msg, CompressedImage),
                                  IMAGE_TOPIC);

  rclc_publisher_init_default(&statusPub, node,
                              ROSIDL_GET_MSG_TYPE_SUPPORT(std_msgs, msg, Float32MultiArray),
                              STATUS_TOPIC);

  rclc_timer_init_default(&statusTimer, support, RCL_MS_TO_NS(CAMERA_TELEMETRY_PERIOD_MS), status_timer_cb);
  rclc_executor_add_timer(executor, &statusTimer);

  lastRateMs = millis();
}

static void telemetry_teardown(rcl_node_t *node)
{
  rcl_timer_fini(&statusTimer);
  rcl_publisher_fini(&imagePub, node);
  rcl_publisher_fini(&statusPub, node);
}

void Telemetry_Init()
{
  // 节点名/命名空间来自 NVS 配置（多板共存时必改）
  const char *ns = g_deviceConfig.rosNamespace[0] ? g_deviceConfig.rosNamespace : "";
  const char *name = g_deviceConfig.rosNodeName[0] ? g_deviceConfig.rosNodeName : ROS_NODE_NAME;
  RosLink_Init(name, ns, telemetry_setup, telemetry_teardown);
}

void Telemetry_Spin()
{
  RosLink_Spin();
}

bool Telemetry_PublishFrame(const uint8_t *jpeg, size_t len)
{
  if (!RosLink_Connected() || jpeg == NULL || len == 0)
  {
    return false;
  }

  // 直接引用摄像头帧缓冲，避免额外一次大块内存拷贝
  imageMsg.data.data = (uint8_t *)jpeg;
  imageMsg.data.size = len;
  imageMsg.data.capacity = len;

  if (rcl_publish(&imagePub, &imageMsg, NULL) != RCL_RET_OK)
  {
    return false;
  }

  framesInWindow++;
  lastFrameMs = millis();
  lastFrameBytes = len;
  return true;
}
