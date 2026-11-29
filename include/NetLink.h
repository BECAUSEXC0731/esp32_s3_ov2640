#ifndef NETLINK_H
#define NETLINK_H

#include <Arduino.h>
#include <IPAddress.h>

struct Coordinates
{
  float palmX;
  float palmY;
  float centerX;
  float centerY;
};

void NetLink_Init();

// 有新数据包时返回 true 并填充 out
bool NetLink_Poll(Coordinates &out);

// 最近一次收到数据包的来源 IP（用于自动指向上位机）
IPAddress NetLink_PeerIP();
bool NetLink_HasPeer();

// 链路统计
float NetLink_RxFps();
float NetLink_LossRatio();
uint32_t NetLink_AgeMs();
bool NetLink_Online();

#endif
