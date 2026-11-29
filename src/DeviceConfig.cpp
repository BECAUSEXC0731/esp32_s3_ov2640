#include "DeviceConfig.h"
#include "Config.h"
#include "esp_camera.h"
#include <Preferences.h>
#include <string.h>

DeviceConfig g_deviceConfig;

static Preferences s_prefs;
static const char *kNvsNamespace = "camcfg";
static const char *kNvsKey = "cfg";

static void copy_str(char *dst, size_t dstSize, const char *src)
{
  if (dstSize == 0) return;
  if (src == nullptr) src = "";
  strncpy(dst, src, dstSize - 1);
  dst[dstSize - 1] = '\0';
}

void DeviceConfig_ApplyDefaults()
{
  memset(&g_deviceConfig, 0, sizeof(g_deviceConfig));
  g_deviceConfig.magic = DEVICE_CONFIG_MAGIC;
  g_deviceConfig.version = DEVICE_CONFIG_VERSION;

#if VIDEO_BACKEND == BACKEND_HTTP_MJPEG
  g_deviceConfig.backend = BACKEND_HTTP_MJPEG;
#else
  g_deviceConfig.backend = BACKEND_MICROROS;
#endif

  copy_str(g_deviceConfig.wifiSsid, sizeof(g_deviceConfig.wifiSsid), WIFI_SSID);
  copy_str(g_deviceConfig.wifiPass, sizeof(g_deviceConfig.wifiPass), WIFI_PASSWORD);

  copy_str(g_deviceConfig.agentIp, sizeof(g_deviceConfig.agentIp), ROS_AGENT_DEFAULT_IP);
  g_deviceConfig.agentPort = ROS_AGENT_PORT;

#if VIDEO_BACKEND == BACKEND_HTTP_MJPEG
  g_deviceConfig.framesize = (uint8_t)MJPEG_FRAMESIZE;
  g_deviceConfig.quality = MJPEG_JPEG_QUALITY;
  g_deviceConfig.fpsLimit = MJPEG_DEFAULT_FPS;
#else
  g_deviceConfig.framesize = (uint8_t)CAM_FRAME_SIZE;
  g_deviceConfig.quality = CAM_JPEG_QUALITY;
  g_deviceConfig.fpsLimit = IMAGE_MAX_FPS;
#endif

  g_deviceConfig.vflip = 1;
  g_deviceConfig.hmirror = 0;
  g_deviceConfig.brightness = 0;
  g_deviceConfig.contrast = 0;
  g_deviceConfig.saturation = 0;

  copy_str(g_deviceConfig.rosNamespace, sizeof(g_deviceConfig.rosNamespace), ROS_NAMESPACE);
  copy_str(g_deviceConfig.rosNodeName, sizeof(g_deviceConfig.rosNodeName), ROS_NODE_NAME);
}

void DeviceConfig_Load()
{
  DeviceConfig_ApplyDefaults();

  if (!s_prefs.begin(kNvsNamespace, true))
  {
    Serial.println("[cfg] NVS open(read) failed, using defaults");
    return;
  }

  size_t len = s_prefs.getBytesLength(kNvsKey);
  if (len == sizeof(DeviceConfig))
  {
    DeviceConfig tmp;
    size_t read = s_prefs.getBytes(kNvsKey, &tmp, sizeof(tmp));
    if (read == sizeof(tmp) && tmp.magic == DEVICE_CONFIG_MAGIC && tmp.version == DEVICE_CONFIG_VERSION)
    {
      g_deviceConfig = tmp;
      // 防御：字符串必须以 \0 结尾
      g_deviceConfig.wifiSsid[sizeof(g_deviceConfig.wifiSsid) - 1] = '\0';
      g_deviceConfig.wifiPass[sizeof(g_deviceConfig.wifiPass) - 1] = '\0';
      g_deviceConfig.agentIp[sizeof(g_deviceConfig.agentIp) - 1] = '\0';
      g_deviceConfig.rosNamespace[sizeof(g_deviceConfig.rosNamespace) - 1] = '\0';
      g_deviceConfig.rosNodeName[sizeof(g_deviceConfig.rosNodeName) - 1] = '\0';
      Serial.printf("[cfg] loaded: ssid=%s fs=%d q=%d fps=%d backend=%d\n",
                    g_deviceConfig.wifiSsid, g_deviceConfig.framesize,
                    g_deviceConfig.quality, g_deviceConfig.fpsLimit, g_deviceConfig.backend);
    }
    else
    {
      Serial.println("[cfg] NVS data invalid, using defaults");
    }
  }
  else if (len != 0)
  {
    Serial.printf("[cfg] NVS size mismatch (%u vs %u), using defaults\n",
                  (unsigned)len, (unsigned)sizeof(DeviceConfig));
  }

  s_prefs.end();
}

bool DeviceConfig_Save()
{
  g_deviceConfig.magic = DEVICE_CONFIG_MAGIC;
  g_deviceConfig.version = DEVICE_CONFIG_VERSION;

  if (!s_prefs.begin(kNvsNamespace, false))
  {
    Serial.println("[cfg] NVS open(write) failed");
    return false;
  }
  size_t written = s_prefs.putBytes(kNvsKey, &g_deviceConfig, sizeof(g_deviceConfig));
  s_prefs.end();
  Serial.printf("[cfg] saved %u bytes\n", (unsigned)written);
  return written == sizeof(g_deviceConfig);
}

void DeviceConfig_Reset()
{
  if (s_prefs.begin(kNvsNamespace, false))
  {
    s_prefs.clear();
    s_prefs.end();
  }
  DeviceConfig_ApplyDefaults();
  Serial.println("[cfg] reset to defaults");
}

const char *DeviceConfig_FramesizeName(uint8_t fs)
{
  switch ((framesize_t)fs)
  {
    case FRAMESIZE_QQVGA: return "qqvga";
    case FRAMESIZE_QVGA: return "qvga";
    case FRAMESIZE_VGA: return "vga";
    case FRAMESIZE_SVGA: return "svga";
    case FRAMESIZE_XGA: return "xga";
    case FRAMESIZE_UXGA: return "uxga";
    default: return "unknown";
  }
}
