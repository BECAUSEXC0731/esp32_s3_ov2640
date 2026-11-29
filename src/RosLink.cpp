#include "RosLink.h"
#include "Config.h"
#include "DeviceConfig.h"
#include <WiFi.h>
#include <micro_ros_platformio.h>
#include <rmw_microros/rmw_microros.h>
#include <rmw_microros/custom_transport.h>
#if defined(__has_include)
#  if __has_include(<rmw_microros/ping.h>)
#    include <rmw_microros/ping.h>
#  endif
#endif
#include <lwip/sockets.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>

typedef enum
{
  ROS_WAITING_AGENT = 0,
  ROS_AGENT_AVAILABLE,
  ROS_AGENT_CONNECTED,
  ROS_AGENT_DISCONNECTED
} RosLinkState;

static rcl_allocator_t allocator;
static rclc_support_t support;
static rcl_node_t node;
static rclc_executor_t executor;

static RosLinkState state = ROS_WAITING_AGENT;
static RosLink_SetupFn setup_fn = nullptr;
static RosLink_TeardownFn teardown_fn = nullptr;
static const char *node_name = ROS_NODE_NAME;
static const char *node_namespace = ROS_NAMESPACE;

static unsigned long lastPingMs = 0;
static IPAddress agentIP;
static bool transportDirty = true;
static bool entitiesReady = false;

static bool parse_ip(const char *text, IPAddress &out)
{
  int a, b, c, d;
  if (sscanf(text, "%d.%d.%d.%d", &a, &b, &c, &d) != 4) return false;
  out = IPAddress(a, b, c, d);
  return true;
}

// ---------------------------------------------------------------------------
// 自定义 UDP 传输（原始 lwIP socket）
//
// 不用 Arduino 的 WiFiUDP：其 write() 内部缓冲只有 1460 字节，超长数据会被
// 静默拆成多个 UDP 数据报（tx_buffer_len == 1460 时自动 endPacket），
// 导致 micro-ROS 的一个 XRCE 帧被拆散，agent 侧解析必然失败并崩溃。
// 这里用 sendto() 一次发出整帧，从而允许 MTU 大于 1460。
// ---------------------------------------------------------------------------
extern "C"
{
  static int udpSock = -1;
  static struct sockaddr_in agentAddr;

  static bool transport_open(struct uxrCustomTransport *transport)
  {
    (void)transport;
    if (udpSock >= 0)
    {
      close(udpSock);
      udpSock = -1;
    }
    udpSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udpSock < 0) return false;

    int rcvbuf = 16 * 1024;
    setsockopt(udpSock, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
    fcntl(udpSock, F_SETFL, O_NONBLOCK);

    memset(&agentAddr, 0, sizeof(agentAddr));
    agentAddr.sin_family = AF_INET;
    agentAddr.sin_port = htons(g_deviceConfig.agentPort);
    agentAddr.sin_addr.s_addr = (uint32_t)agentIP;
    return true;
  }

  static bool transport_close(struct uxrCustomTransport *transport)
  {
    (void)transport;
    if (udpSock >= 0)
    {
      close(udpSock);
      udpSock = -1;
    }
    return true;
  }

  static size_t transport_write(struct uxrCustomTransport *transport, const uint8_t *buf, size_t len, uint8_t *errcode)
  {
    (void)transport;
    if (udpSock < 0)
    {
      if (errcode) *errcode = 1;
      return 0;
    }
    int sent = sendto(udpSock, buf, len, 0, (struct sockaddr *)&agentAddr, sizeof(agentAddr));
    if (sent < 0)
    {
      if (errcode) *errcode = 2;
      return 0;
    }
    return (size_t)sent;
  }

  static size_t transport_read(struct uxrCustomTransport *transport, uint8_t *buf, size_t len, int timeout, uint8_t *errcode)
  {
    (void)transport;
    (void)errcode;
    if (udpSock < 0) return 0;

    int64_t start = (int64_t)millis();
    do
    {
      int n = recvfrom(udpSock, buf, len, 0, NULL, NULL);
      if (n > 0) return (size_t)n;
      if (n < 0 && errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) return 0;
      delay(1);
    } while (((int64_t)millis() - start) < (int64_t)timeout);

    return 0;
  }
}

static void apply_transport()
{
  rmw_uros_set_custom_transport(false, NULL,
                                transport_open, transport_close,
                                transport_write, transport_read);
  transportDirty = false;
  Serial.printf("[ros] agent %u.%u.%u.%u:%d\n", agentIP[0], agentIP[1], agentIP[2], agentIP[3], g_deviceConfig.agentPort);
}

static bool create_entities()
{
  allocator = rcl_get_default_allocator();

  if (rclc_support_init(&support, 0, NULL, &allocator) != RCL_RET_OK) return false;
  if (rclc_node_init_default(&node, node_name, node_namespace, &support) != RCL_RET_OK)
  {
    rclc_support_fini(&support);
    return false;
  }
  if (rclc_executor_init(&executor, &support.context, ROS_EXECUTOR_HANDLES, &allocator) != RCL_RET_OK)
  {
    rcl_node_fini(&node);
    rclc_support_fini(&support);
    return false;
  }

  if (setup_fn) setup_fn(&node, &support, &executor);
  entitiesReady = true;
  return true;
}

static void destroy_entities()
{
  if (!entitiesReady) return;
  if (teardown_fn) teardown_fn(&node);
  rclc_executor_fini(&executor);
  rcl_node_fini(&node);
  rclc_support_fini(&support);
  entitiesReady = false;
}

void RosLink_Init(const char *name, const char *ns, RosLink_SetupFn setup, RosLink_TeardownFn teardown)
{
  node_name = name;
  node_namespace = (ns != NULL && ns[0] != '\0') ? ns : "";
  setup_fn = setup;
  teardown_fn = teardown;
  if (!parse_ip(g_deviceConfig.agentIp, agentIP))
  {
    agentIP = IPAddress(192, 168, 1, 100);
  }
  transportDirty = true;
  state = ROS_WAITING_AGENT;
  lastPingMs = millis();
}

void RosLink_Spin()
{
  unsigned long now = millis();

  switch (state)
  {
    case ROS_WAITING_AGENT:
      if (WiFi.status() != WL_CONNECTED)
      {
        static unsigned long lastReconnectMs = 0;
        if (now - lastReconnectMs > 1000)
        {
          lastReconnectMs = now;
          WiFi.reconnect();
        }
        return;
      }
      if (transportDirty) apply_transport();
      if (now - lastPingMs < 200) return;
      lastPingMs = now;
      // 100 ms 超时 + 1 次尝试：WiFi RTT 通常 2~20 ms，10 ms 会频繁误判
      if (rmw_uros_ping_agent(100, 1) == RMW_RET_OK) state = ROS_AGENT_AVAILABLE;
      break;

    case ROS_AGENT_AVAILABLE:
      if (create_entities())
      {
        state = ROS_AGENT_CONNECTED;
        Serial.println("[ros] connected");
      }
      else
      {
        destroy_entities();
        state = ROS_WAITING_AGENT;
        lastPingMs = now;
      }
      break;

    case ROS_AGENT_CONNECTED:
      // 超时取 1 ms：图传板每帧都会调用一次，避免拖慢帧率
      rclc_executor_spin_some(&executor, RCL_MS_TO_NS(1));
      if (now - lastPingMs >= 1000)
      {
        lastPingMs = now;
        // 图传时 XRCE 通道正处于大数据发送中，ping 应答会被排队，
        // 超时太小会把正常会话误判断开（表现为每秒 connected/disconnected 抖动）
        if (rmw_uros_ping_agent(100, 3) != RMW_RET_OK) state = ROS_AGENT_DISCONNECTED;
      }
      break;

    case ROS_AGENT_DISCONNECTED:
      destroy_entities();
      state = ROS_WAITING_AGENT;
      lastPingMs = now;
      Serial.println("[ros] disconnected, reconnecting...");
      break;
  }
}

bool RosLink_Connected() { return state == ROS_AGENT_CONNECTED && entitiesReady; }

void RosLink_SetAgentIP(IPAddress ip)
{
  if (ip == agentIP || ip == IPAddress(0, 0, 0, 0)) return;
  agentIP = ip;
  transportDirty = true;
  if (entitiesReady) destroy_entities();
  state = ROS_WAITING_AGENT;
  lastPingMs = millis();
}
