#include "NetLink.h"
#include "Config.h"
#include <WiFi.h>
#include <WiFiUdp.h>
#include <string.h>

static WiFiUDP udp;
static uint8_t packetBuffer[CMD_PACKET_SIZE];

static IPAddress peerIP;
static bool hasPeer = false;

static unsigned long lastPacketMs = 0;
static unsigned long lastRateMs = 0;
static uint32_t packetsInWindow = 0;
static float rxFps = 0;
static float lossRatio = 0;

// 将网络字节序（大端）的4字节转换为float（小端）
static float ntohf(uint32_t netLong)
{
  uint32_t hostLong = ntohl(netLong);
  float result;
  memcpy(&result, &hostLong, sizeof(float));
  return result;
}

void NetLink_Init()
{
  Serial.print("Connecting WiFi");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED)
  {
    delay(500);
    Serial.print(".");
  }
  Serial.println();
  Serial.print("WiFi connected, IP: ");
  Serial.println(WiFi.localIP());

  if (udp.begin(CMD_UDP_PORT))
  {
    Serial.printf("UDP listening on port %d\n", CMD_UDP_PORT);
  }
  else
  {
    Serial.println("UDP start failed!");
  }
  lastRateMs = millis();
}

bool NetLink_Poll(Coordinates &out)
{
  int packetLen = udp.parsePacket();
  if (!packetLen)
  {
    return false;
  }

  int len = udp.read(packetBuffer, CMD_PACKET_SIZE);
  if (len != CMD_PACKET_SIZE)
  {
    Serial.printf("Packet size error: expected %d, got %d\n", CMD_PACKET_SIZE, len);
    return false;
  }

  peerIP = udp.remoteIP();
  hasPeer = true;

  uint32_t *p = (uint32_t *)packetBuffer;
  out.palmX = ntohf(p[0]);
  out.palmY = ntohf(p[1]);
  out.centerX = ntohf(p[2]);
  out.centerY = ntohf(p[3]);

  lastPacketMs = millis();
  packetsInWindow++;

  unsigned long now = millis();
  if (now - lastRateMs >= 1000)
  {
    rxFps = packetsInWindow * 1000.0f / (now - lastRateMs);
    packetsInWindow = 0;
    lastRateMs = now;
    lossRatio = 1.0f - rxFps / CMD_EXPECTED_HZ;
    if (lossRatio < 0) lossRatio = 0;
    if (lossRatio > 1) lossRatio = 1;
  }

  return true;
}

IPAddress NetLink_PeerIP() { return peerIP; }
bool NetLink_HasPeer() { return hasPeer; }
float NetLink_RxFps() { return rxFps; }
float NetLink_LossRatio() { return lossRatio; }

uint32_t NetLink_AgeMs()
{
  if (!hasPeer) return UINT32_MAX;
  return millis() - lastPacketMs;
}

bool NetLink_Online()
{
  return hasPeer && NetLink_AgeMs() < CMD_TIMEOUT_MS;
}
