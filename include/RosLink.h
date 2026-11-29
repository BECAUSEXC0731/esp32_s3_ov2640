#ifndef ROSLINK_H
#define ROSLINK_H

#include <Arduino.h>
#include <IPAddress.h>
#include <rcl/rcl.h>
#include <rclc/rclc.h>
#include <rclc/executor.h>

// 连接成功后创建发布者/定时器；连接断开前销毁
typedef void (*RosLink_SetupFn)(rcl_node_t *node, rclc_support_t *support, rclc_executor_t *executor);
typedef void (*RosLink_TeardownFn)(rcl_node_t *node);

// 初始化 micro-ROS 链路（不阻塞，连接在 RosLink_Spin 中完成）
// ns 为 ROS 命名空间，话题名会解析成 /<ns>/<topic>；多块板共存时必须各不相同
void RosLink_Init(const char *node_name, const char *ns, RosLink_SetupFn setup, RosLink_TeardownFn teardown);

// 需要在 loop() 中持续调用
void RosLink_Spin();

bool RosLink_Connected();

// 学习到的上位机地址变化时调用，触发重新连接
void RosLink_SetAgentIP(IPAddress ip);

#endif
