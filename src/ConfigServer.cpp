#include "ConfigServer.h"
#include "Config.h"
#include "DeviceConfig.h"

#if defined(__has_include)
#  if __has_include(<esp_http_server.h>)
#    include <esp_http_server.h>
#    define HAS_HTTPD 1
#  endif
#endif
#ifndef HAS_HTTPD
#  define HAS_HTTPD 0
#endif

#include <WiFi.h>
#include <esp_camera.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------------------
// AP 配置模式
//
// 触发条件（任一）：
//   1) 开机时 GPIO3 被按下
//   2) 运行中按一下 GPIO3
//   3) 连 WiFi 超时 WIFI_CONNECT_TIMEOUT_MS
//
// 进入后：关掉摄像头推流，起一个开放 AP + 网页，所有参数写进 NVS 后重启生效。
// ---------------------------------------------------------------------------

static char s_apSsid[40] = {0};
static bool s_apUp = false;

static bool s_restartPending = false;
static uint32_t s_restartAtMs = 0;

const char *ConfigServer_Ssid() { return s_apSsid; }
bool ConfigServer_Active() { return s_apUp; }

static void schedule_restart(uint32_t delayMs)
{
  s_restartPending = true;
  s_restartAtMs = millis() + delayMs;
}

// ---------------------------------------------------------------------------
// 小工具
// ---------------------------------------------------------------------------
static void json_escape(char *dst, size_t dstSize, const char *src)
{
  size_t o = 0;
  if (dstSize == 0) return;
  for (const char *p = src ? src : ""; *p && o + 7 < dstSize; p++)
  {
    unsigned char c = (unsigned char)*p;
    if (c == '"' || c == '\\')
    {
      dst[o++] = '\\';
      dst[o++] = (char)c;
    }
    else if (c < 0x20)
    {
      o += (size_t)snprintf(dst + o, dstSize - o, "\\u%04x", c);
    }
    else
    {
      dst[o++] = (char)c;
    }
  }
  dst[o] = '\0';
}

static int hex_val(char h)
{
  if (h >= '0' && h <= '9') return h - '0';
  if (h >= 'a' && h <= 'f') return h - 'a' + 10;
  if (h >= 'A' && h <= 'F') return h - 'A' + 10;
  return -1;
}

static void url_decode(char *dst, size_t dstSize, const char *src, size_t srcLen)
{
  size_t o = 0;
  for (size_t i = 0; i < srcLen && o + 1 < dstSize; i++)
  {
    char c = src[i];
    if (c == '+')
    {
      c = ' ';
    }
    else if (c == '%' && i + 2 < srcLen)
    {
      int hi = hex_val(src[i + 1]);
      int lo = hex_val(src[i + 2]);
      if (hi >= 0 && lo >= 0)
      {
        c = (char)((hi << 4) | lo);
        i += 2;
      }
    }
    dst[o++] = c;
  }
  dst[o] = '\0';
}

// 从 "a=1&b=2" 里取某个键（URL 解码后写入 out）
static bool form_get(const char *body, const char *key, char *out, size_t outSize)
{
  size_t klen = strlen(key);
  const char *p = body;
  while (p && *p)
  {
    const char *amp = strchr(p, '&');
    size_t plen = amp ? (size_t)(amp - p) : strlen(p);
    const char *eq = (const char *)memchr(p, '=', plen);
    if (eq && (size_t)(eq - p) == klen && strncmp(p, key, klen) == 0)
    {
      url_decode(out, outSize, eq + 1, plen - (size_t)(eq - p) - 1);
      return true;
    }
    p = amp ? amp + 1 : nullptr;
  }
  return false;
}

static int form_int(const char *body, const char *key, int fallback)
{
  char buf[16];
  if (!form_get(body, key, buf, sizeof(buf)) || buf[0] == '\0') return fallback;
  return (int)strtol(buf, nullptr, 10);
}

static int clamp_int(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static bool parse_framesize(const char *name, uint8_t *out)
{
  struct Entry { const char *name; framesize_t v; };
  static const Entry kTable[] = {
      {"qqvga", FRAMESIZE_QQVGA}, {"qvga", FRAMESIZE_QVGA}, {"vga", FRAMESIZE_VGA},
      {"svga", FRAMESIZE_SVGA},   {"xga", FRAMESIZE_XGA},   {"uxga", FRAMESIZE_UXGA},
  };
  for (const auto &e : kTable)
  {
    if (strcasecmp(e.name, name) == 0)
    {
      *out = (uint8_t)e.v;
      return true;
    }
  }
  return false;
}

#if HAS_HTTPD

static httpd_handle_t s_server = nullptr;

// ---------------------------------------------------------------------------
// 网页（PROGMEM，避免占用 DRAM）
// ---------------------------------------------------------------------------
static const char CONFIG_HTML[] PROGMEM = R"HTML(<!DOCTYPE html><html lang="zh"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32-CAM 配置</title>
<style>
body{font-family:system-ui,-apple-system,"Segoe UI",sans-serif;margin:0;padding:12px;background:#f4f5f7;color:#222}
h2{margin:0 0 8px;font-size:18px}
.card{background:#fff;border-radius:10px;padding:12px;margin-bottom:12px;box-shadow:0 1px 3px rgba(0,0,0,.1)}
legend{font-weight:600;font-size:14px;color:#444}
fieldset{border:0;padding:0;margin:0}
label{display:flex;align-items:center;gap:8px;margin:8px 0;font-size:14px}
label>span{width:92px;flex:0 0 92px;color:#555}
input,select{flex:1;min-width:0;padding:7px 8px;border:1px solid #ccd0d5;border-radius:6px;font-size:14px;box-sizing:border-box}
input[type=checkbox]{flex:0 0 auto;width:18px;height:18px}
button{padding:9px 14px;border:0;border-radius:8px;background:#0b6efd;color:#fff;font-size:14px;margin:6px 6px 0 0}
button.ghost{background:#e8eaed;color:#333}
#st{font-size:13px;color:#555;line-height:1.6;white-space:pre-wrap}
#list button{margin:4px 4px 0 0;padding:5px 9px;font-size:12px;background:#e8f0fe;color:#1454b8;border-radius:6px}
</style></head><body>
<h2>ESP32-S3 OV2640 配置</h2>
<div class="card"><div id="st">加载中…</div></div>
<form id="f">
<div class="card"><fieldset><legend>WiFi</legend>
<label><span>SSID</span><input name="ssid" autocomplete="off"></label>
<button type="button" class="ghost" onclick="scan()">扫描周围网络</button>
<div id="list"></div>
<label><span>密码</span><input name="pass" type="password" autocomplete="off" placeholder="留空表示不修改"></label>
</fieldset></div>
<div class="card"><fieldset><legend>图传</legend>
<label><span>后端</span><select name="backend">
<option value="0">micro-ROS 话题</option><option value="1">MJPEG HTTP</option></select></label>
<label><span>Agent IP</span><input name="agentIp" placeholder="10.161.35.51"></label>
<label><span>Agent 端口</span><input name="agentPort" type="number" min="1" max="65535"></label>
<label><span>命名空间</span><input name="ns" placeholder="cam_a"></label>
<label><span>节点名</span><input name="node" placeholder="camera_node_a"></label>
</fieldset></div>
<div class="card"><fieldset><legend>图像</legend>
<label><span>分辨率</span><select name="framesize">
<option value="qqvga">QQVGA 160×120</option>
<option value="qvga">QVGA 320×240</option>
<option value="vga">VGA 640×480</option>
<option value="svga">SVGA 800×600</option>
<option value="xga">XGA 1024×768</option>
<option value="uxga">UXGA 1600×1200</option></select></label>
<label><span>quality</span><input name="quality" type="number" min="0" max="63"></label>
<label><span>帧率上限</span><input name="fps" type="number" min="0" max="60"></label>
<label><span>垂直翻转</span><input name="vflip" type="checkbox"></label>
<label><span>水平镜像</span><input name="hmirror" type="checkbox"></label>
<label><span>亮度</span><input name="brightness" type="number" min="-2" max="2"></label>
<label><span>对比度</span><input name="contrast" type="number" min="-2" max="2"></label>
<label><span>饱和度</span><input name="saturation" type="number" min="-2" max="2"></label>
</fieldset></div>
<div class="card">
<button type="submit">保存并重启</button>
<button type="button" class="ghost" onclick="act('reboot')">重启</button>
<button type="button" class="ghost" onclick="act('reset')">恢复出厂</button>
</div>
</form>
<script>
var $=function(s){return document.querySelector(s)};
function pick(v){$('[name=ssid]').value=v}
function st(){fetch('/api/status').then(r=>r.json()).then(function(d){
 $('\#st').textContent='热点 '+d.ssid+'\u3000地址 http://'+d.ip+'\n'+
  '后端 '+(d.backend?'MJPEG HTTP':'micro-ROS')+'\u3000分辨率 '+d.framesize+
  '\u3000quality '+d.quality+'\u3000帧率上限 '+d.fps+'\n'+
  '剩余内存 '+d.heap+' B\u3000PSRAM '+d.psram+' B\u3000已运行 '+d.uptime+' s';
}).catch(function(){$('\#st').textContent='状态获取失败'})}
function load(){fetch('/api/config').then(r=>r.json()).then(function(c){
 $('[name=ssid]').value=c.ssid; $('[name=agentIp]').value=c.agentIp;
 $('[name=agentPort]').value=c.agentPort; $('[name=backend]').value=String(c.backend);
 $('[name=ns]').value=c.ns; $('[name=node]').value=c.node;
 $('[name=framesize]').value=c.framesize; $('[name=quality]').value=c.quality;
 $('[name=fps]').value=c.fps; $('[name=vflip]').checked=!!c.vflip;
 $('[name=hmirror]').checked=!!c.hmirror; $('[name=brightness]').value=c.brightness;
 $('[name=contrast]').value=c.contrast; $('[name=saturation]').value=c.saturation;
 st()})}
function scan(){var l=$('\#list'); l.textContent='扫描中…';
 fetch('/api/scan').then(r=>r.json()).then(function(a){
  if(!a.length){l.textContent='未发现网络';return}
  l.innerHTML=''; a.forEach(function(x){
   var b=document.createElement('button'); b.type='button';
   b.textContent=x.ssid+' ('+x.rssi+')';
   b.onclick=function(){pick(x.ssid)}; l.appendChild(b)})})
 .catch(function(){l.textContent='扫描失败'})}
function save(e){e.preventDefault();
 var fd=new FormData($('\#f')), p=new URLSearchParams();
 ['ssid','pass','agentIp','agentPort','ns','node','framesize','quality','fps',
  'brightness','contrast','saturation'].forEach(function(k){p.set(k,fd.get(k)||'')});
 p.set('backend',fd.get('backend')||'0');
 p.set('vflip',fd.get('vflip')?'1':'0');
 p.set('hmirror',fd.get('hmirror')?'1':'0');
 fetch('/api/save',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
  body:p.toString()}).then(r=>r.text()).then(function(t){
   $('\#st').textContent=t+'\n\n板子正在重启，请稍候重新连接。'})
  .catch(function(){$('\#st').textContent='保存请求失败'})}
function act(a){if(a==='reset'&&!confirm('确定恢复出厂设置？'))return;
 if(a==='reboot'&&!confirm('确定重启？'))return;
 fetch('/api/'+a).then(r=>r.text()).then(function(t){$('\#st').textContent=t})}
load(); setInterval(st,3000);
</script></body></html>)HTML";

// ---------------------------------------------------------------------------
// 接口
// ---------------------------------------------------------------------------
static esp_err_t index_handler(httpd_req_t *req)
{
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  return httpd_resp_send(req, CONFIG_HTML, sizeof(CONFIG_HTML) - 1);
}

static esp_err_t api_config_handler(httpd_req_t *req)
{
  char ssid[96], ip[24], ns[64], node[64], json[512];
  json_escape(ssid, sizeof(ssid), g_deviceConfig.wifiSsid);
  json_escape(ip, sizeof(ip), g_deviceConfig.agentIp);
  json_escape(ns, sizeof(ns), g_deviceConfig.rosNamespace);
  json_escape(node, sizeof(node), g_deviceConfig.rosNodeName);

  int n = snprintf(json, sizeof(json),
                   "{\"ssid\":\"%s\",\"agentIp\":\"%s\",\"agentPort\":%u,\"backend\":%u,"
                   "\"ns\":\"%s\",\"node\":\"%s\",\"framesize\":\"%s\",\"quality\":%u,"
                   "\"fps\":%u,\"vflip\":%d,\"hmirror\":%d,\"brightness\":%d,"
                   "\"contrast\":%d,\"saturation\":%d}",
                   ssid, ip, (unsigned)g_deviceConfig.agentPort, (unsigned)g_deviceConfig.backend,
                   ns, node, DeviceConfig_FramesizeName(g_deviceConfig.framesize),
                   (unsigned)g_deviceConfig.quality, (unsigned)g_deviceConfig.fpsLimit,
                   g_deviceConfig.vflip, g_deviceConfig.hmirror, g_deviceConfig.brightness,
                   g_deviceConfig.contrast, g_deviceConfig.saturation);

  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, json, n);
}

static esp_err_t api_status_handler(httpd_req_t *req)
{
  char json[320];
  char ssid[64];
  json_escape(ssid, sizeof(ssid), s_apSsid);
  int n = snprintf(json, sizeof(json),
                   "{\"ssid\":\"%s\",\"ip\":\"%s\",\"backend\":%u,\"framesize\":\"%s\","
                   "\"quality\":%u,\"fps\":%u,\"heap\":%u,\"psram\":%u,\"uptime\":%lu}",
                   ssid, WiFi.softAPIP().toString().c_str(), (unsigned)g_deviceConfig.backend,
                   DeviceConfig_FramesizeName(g_deviceConfig.framesize),
                   (unsigned)g_deviceConfig.quality, (unsigned)g_deviceConfig.fpsLimit,
                   (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(),
                   (unsigned long)(millis() / 1000));
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, json, n);
}

static esp_err_t api_scan_handler(httpd_req_t *req)
{
  int found = WiFi.scanNetworks(false, true);
  static char json[1200];
  int n = 0;
  n += snprintf(json + n, sizeof(json) - n, "[");
  for (int i = 0; i < found && n < (int)sizeof(json) - 80; i++)
  {
    char name[80];
    json_escape(name, sizeof(name), WiFi.SSID(i).c_str());
    if (name[0] == '\0') continue;
    n += snprintf(json + n, sizeof(json) - n, "%s{\"ssid\":\"%s\",\"rssi\":%d}",
                  (n > 1) ? "," : "", name, WiFi.RSSI(i));
  }
  n += snprintf(json + n, sizeof(json) - n, "]");
  WiFi.scanDelete();

  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  return httpd_resp_send(req, json, n);
}

static esp_err_t api_save_handler(httpd_req_t *req)
{
  char body[512];
  size_t want = req->content_len;
  if (want >= sizeof(body)) want = sizeof(body) - 1;
  size_t got = 0;
  while (got < want)
  {
    int r = httpd_req_recv(req, body + got, want - got);
    if (r <= 0)
    {
      if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "read body failed");
      return ESP_FAIL;
    }
    got += (size_t)r;
  }
  body[got] = '\0';

  char buf[72];

  if (form_get(body, "ssid", buf, sizeof(buf)) && buf[0] != '\0')
  {
    strncpy(g_deviceConfig.wifiSsid, buf, sizeof(g_deviceConfig.wifiSsid) - 1);
    g_deviceConfig.wifiSsid[sizeof(g_deviceConfig.wifiSsid) - 1] = '\0';
  }
  // 密码留空表示不修改，避免网页回显明文
  if (form_get(body, "pass", buf, sizeof(buf)) && buf[0] != '\0')
  {
    strncpy(g_deviceConfig.wifiPass, buf, sizeof(g_deviceConfig.wifiPass) - 1);
    g_deviceConfig.wifiPass[sizeof(g_deviceConfig.wifiPass) - 1] = '\0';
  }
  if (form_get(body, "agentIp", buf, sizeof(buf)) && buf[0] != '\0')
  {
    strncpy(g_deviceConfig.agentIp, buf, sizeof(g_deviceConfig.agentIp) - 1);
    g_deviceConfig.agentIp[sizeof(g_deviceConfig.agentIp) - 1] = '\0';
  }
  if (form_get(body, "ns", buf, sizeof(buf)))
  {
    strncpy(g_deviceConfig.rosNamespace, buf, sizeof(g_deviceConfig.rosNamespace) - 1);
    g_deviceConfig.rosNamespace[sizeof(g_deviceConfig.rosNamespace) - 1] = '\0';
  }
  if (form_get(body, "node", buf, sizeof(buf)) && buf[0] != '\0')
  {
    strncpy(g_deviceConfig.rosNodeName, buf, sizeof(g_deviceConfig.rosNodeName) - 1);
    g_deviceConfig.rosNodeName[sizeof(g_deviceConfig.rosNodeName) - 1] = '\0';
  }
  if (form_get(body, "framesize", buf, sizeof(buf)))
  {
    uint8_t fs;
    if (parse_framesize(buf, &fs)) g_deviceConfig.framesize = fs;
  }

  g_deviceConfig.agentPort = (uint16_t)clamp_int(form_int(body, "agentPort", g_deviceConfig.agentPort), 1, 65535);
  g_deviceConfig.backend = (uint8_t)clamp_int(form_int(body, "backend", g_deviceConfig.backend), 0, 1);
  g_deviceConfig.quality = (uint8_t)clamp_int(form_int(body, "quality", g_deviceConfig.quality), 0, 63);
  g_deviceConfig.fpsLimit = (uint8_t)clamp_int(form_int(body, "fps", g_deviceConfig.fpsLimit), 0, 60);
  g_deviceConfig.vflip = (int8_t)clamp_int(form_int(body, "vflip", g_deviceConfig.vflip), 0, 1);
  g_deviceConfig.hmirror = (int8_t)clamp_int(form_int(body, "hmirror", g_deviceConfig.hmirror), 0, 1);
  g_deviceConfig.brightness = (int8_t)clamp_int(form_int(body, "brightness", g_deviceConfig.brightness), -2, 2);
  g_deviceConfig.contrast = (int8_t)clamp_int(form_int(body, "contrast", g_deviceConfig.contrast), -2, 2);
  g_deviceConfig.saturation = (int8_t)clamp_int(form_int(body, "saturation", g_deviceConfig.saturation), -2, 2);

  bool ok = DeviceConfig_Save();

  const char *msg = ok ? "配置已保存，即将重启" : "保存失败（NVS 写入错误）";
  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  httpd_resp_send(req, msg, strlen(msg));

  if (ok) schedule_restart(AP_STARTUP_DELAY_MS + 400);
  return ESP_OK;
}

static esp_err_t api_reset_handler(httpd_req_t *req)
{
  DeviceConfig_Reset();
  bool ok = DeviceConfig_Save();
  const char *msg = ok ? "已恢复出厂设置，即将重启" : "恢复失败";
  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  httpd_resp_send(req, msg, strlen(msg));
  if (ok) schedule_restart(AP_STARTUP_DELAY_MS + 400);
  return ESP_OK;
}

static esp_err_t api_reboot_handler(httpd_req_t *req)
{
  const char *msg = "正在重启…";
  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  httpd_resp_send(req, msg, strlen(msg));
  schedule_restart(AP_STARTUP_DELAY_MS);
  return ESP_OK;
}

#endif // HAS_HTTPD

// ---------------------------------------------------------------------------
// 启动 / 停止
// ---------------------------------------------------------------------------
bool ConfigServer_Start()
{
  if (s_apUp) return true;

#if !HAS_HTTPD
  Serial.println("[cfg] esp_http_server 不可用");
  return false;
#else
  uint8_t mac[6] = {0};
  WiFi.macAddress(mac);
  snprintf(s_apSsid, sizeof(s_apSsid), "%s%02X%02X", AP_SSID_PREFIX, mac[4], mac[5]);

  WiFi.persistent(false);
  // AP_STA：扫描要 STA 接口参与；本模式不会去连 AP
  WiFi.mode(WIFI_AP_STA);
  delay(100);
  if (!WiFi.softAP(s_apSsid)) // 开放网络（无密码）
  {
    Serial.println("[cfg] softAP failed");
    return false;
  }
  delay(200);

  httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
  cfg.server_port = 80;
  cfg.ctrl_port = 32768;
  cfg.max_open_sockets = 4;
  cfg.stack_size = 8192;
  cfg.lru_purge_enable = true;

  if (httpd_start(&s_server, &cfg) != ESP_OK)
  {
    Serial.println("[cfg] httpd_start failed");
    s_server = nullptr;
    return false;
  }

  httpd_uri_t uriIndex = {};
  uriIndex.uri = "/";
  uriIndex.method = HTTP_GET;
  uriIndex.handler = index_handler;
  httpd_register_uri_handler(s_server, &uriIndex);

  httpd_uri_t uriConfig = {};
  uriConfig.uri = "/api/config";
  uriConfig.method = HTTP_GET;
  uriConfig.handler = api_config_handler;
  httpd_register_uri_handler(s_server, &uriConfig);

  httpd_uri_t uriStatus = {};
  uriStatus.uri = "/api/status";
  uriStatus.method = HTTP_GET;
  uriStatus.handler = api_status_handler;
  httpd_register_uri_handler(s_server, &uriStatus);

  httpd_uri_t uriScan = {};
  uriScan.uri = "/api/scan";
  uriScan.method = HTTP_GET;
  uriScan.handler = api_scan_handler;
  httpd_register_uri_handler(s_server, &uriScan);

  httpd_uri_t uriSave = {};
  uriSave.uri = "/api/save";
  uriSave.method = HTTP_POST;
  uriSave.handler = api_save_handler;
  httpd_register_uri_handler(s_server, &uriSave);

  httpd_uri_t uriReset = {};
  uriReset.uri = "/api/reset";
  uriReset.method = HTTP_GET;
  uriReset.handler = api_reset_handler;
  httpd_register_uri_handler(s_server, &uriReset);

  httpd_uri_t uriReboot = {};
  uriReboot.uri = "/api/reboot";
  uriReboot.method = HTTP_GET;
  uriReboot.handler = api_reboot_handler;
  httpd_register_uri_handler(s_server, &uriReboot);

  s_apUp = true;
  Serial.printf("[cfg] AP \"%s\" open, http://%s/\n", s_apSsid,
                WiFi.softAPIP().toString().c_str());
  return true;
#endif
}

void ConfigServer_Stop()
{
#if HAS_HTTPD
  if (s_server != nullptr)
  {
    httpd_stop(s_server);
    s_server = nullptr;
  }
#endif
  if (s_apUp)
  {
    WiFi.softAPdisconnect(true);
    s_apUp = false;
  }
}

void ConfigServer_Poll()
{
  if (s_restartPending && (int32_t)(millis() - s_restartAtMs) >= 0)
  {
    Serial.println("[cfg] restarting...");
    delay(120);
    ESP.restart();
  }
}
