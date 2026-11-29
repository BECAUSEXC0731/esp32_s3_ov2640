#!/usr/bin/env bash
# 扫描不同 JPEG quality 下的实际帧大小（用于画质/带宽权衡）
#
# 用法:
#   ./mjpeg_probe.sh 10.161.35.18                       # VGA, quality 8..30
#   ./mjpeg_probe.sh 10.161.35.18 qvga                  # 指定分辨率
#
# 依赖: 板子已在跑 camera_http 固件（控制端点在 80，推流在 81）。
#       /capture 与 /control 在独立 httpd 任务里，推流时也能正常访问。

set -u

IP=${1:?用法: $0 <板子IP> [framesize]}
FS=${2:-vga}
CTRL="http://${IP}/control"
CAP="http://${IP}/capture"

echo "target=$IP framesize=$FS"
curl -s --max-time 3 "${CTRL}?framesize=${FS}" >/dev/null || { echo "控制端口不可达"; exit 1; }

printf '%8s %12s %10s\n' "quality" "avg_bytes" "note"
for q in 8 10 12 15 20 25 30 40; do
  curl -s --max-time 3 "${CTRL}?quality=${q}" >/dev/null
  sleep 1

  total=0
  n=0
  for _ in 1 2 3; do
    sz=$(curl -s --max-time 5 -o /tmp/_probe.jpg -w '%{size_download}' "$CAP" || echo 0)
    if [ "${sz:-0}" -gt 0 ] 2>/dev/null; then
      total=$((total + sz))
      n=$((n + 1))
    fi
    sleep 0.3
  done

  if [ "$n" -eq 0 ]; then
    printf '%8s %12s %10s\n' "$q" "-" "capture failed"
  else
    printf '%8s %12s\n' "$q" "$((total / n))"
  fi
done

echo
echo "当前状态:"
curl -s --max-time 3 "http://${IP}/status"
echo
