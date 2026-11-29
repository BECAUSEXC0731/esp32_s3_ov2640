#!/usr/bin/env python3
"""ESP32-S3 MJPEG over HTTP -> sensor_msgs/CompressedImage bridge.

关键点：**不解码、不重编码**。
从 multipart/x-mixed-replace 流里切出 JPEG 字节后直接塞进
CompressedImage.data，因此画质与板子输出完全一致，
CPU 开销只有内存拷贝（OpenCV VideoCapture 会解码再编码，画质二次损失）。

用法：
  ros2 run mjpeg_bridge mjpeg_bridge
  ros2 run mjpeg_bridge mjpeg_bridge --ros-args -p url:=http://esp32cam.local:81/stream
  ros2 launch mjpeg_bridge mjpeg_bridge.launch.py url:=http://192.168.1.50:81/stream

默认 url 用板子广播的 mDNS 主机名（esp32cam.local），DHCP 重新分配 IP 后无需改命令：
每次重连都会重新解析主机名，因此板子换 IP 也能自动接上。
解析不到时（缺 libnss-mdns / 跑在 Docker bridge 网络里）改传直连 IP。
"""

import io
import re
import socket
import threading
import time
import urllib.request
from urllib.parse import urlsplit

import rclpy
from rclpy.node import Node
from rclpy.qos import HistoryPolicy, QoSProfile, ReliabilityPolicy
from sensor_msgs.msg import CompressedImage
from sensor_msgs.msg import Image as RosImage


class MjpegBridge(Node):
    def __init__(self):
        super().__init__('mjpeg_bridge')

        self.declare_parameter('url', 'http://esp32cam.local:81/stream')
        self.declare_parameter('namespace', 'cam_a')
        self.declare_parameter('topic', 'image/compressed')
        self.declare_parameter('frame_id', 'cam_a')
        self.declare_parameter('reconnect_delay', 1.0)
        self.declare_parameter('max_reconnect_delay', 10.0)
        self.declare_parameter('read_timeout', 10.0)
        # 压缩话题的 QoS：best_effort（默认，省带宽）/ reliable（便于配合 image_transport 等工具）
        self.declare_parameter('qos', 'best_effort')
        self.declare_parameter('depth', 5)
        # 额外发布解压后的 sensor_msgs/Image，给 rviz2 用（rviz2 只认 Image）
        self.declare_parameter('publish_raw', False)
        self.declare_parameter('raw_topic', 'image_raw')
        # VGA rgb8 单帧约 900 KB，12 fps 就要 10.8 MB/s，DDS 送不过来；
        # 所以 raw 默认单独限流 + 可选缩放，按 rviz2 的实际消费能力发。
        self.declare_parameter('raw_fps', 5.0)
        self.declare_parameter('raw_scale', 1.0)

        self._url = self.get_parameter('url').value
        self._host = urlsplit(self._url).hostname or ''
        ns = str(self.get_parameter('namespace').value or '').strip('/')
        topic = str(self.get_parameter('topic').value or 'image/compressed').strip('/')
        self._topic = f'/{ns}/{topic}' if ns else f'/{topic}'
        self._frame_id = self.get_parameter('frame_id').value
        self._reconnect_delay = float(self.get_parameter('reconnect_delay').value)
        self._max_reconnect_delay = float(self.get_parameter('max_reconnect_delay').value)
        self._read_timeout = float(self.get_parameter('read_timeout').value)

        qos_name = str(self.get_parameter('qos').value or 'best_effort').lower()
        depth = int(self.get_parameter('depth').value)
        if qos_name == 'reliable':
            self._qos = QoSProfile(
                depth=depth, history=HistoryPolicy.KEEP_LAST,
                reliability=ReliabilityPolicy.RELIABLE)
        else:
            self._qos = QoSProfile(
                depth=depth, history=HistoryPolicy.KEEP_LAST,
                reliability=ReliabilityPolicy.BEST_EFFORT)

        self._pub = self.create_publisher(CompressedImage, self._topic, self._qos)

        # ---- 可选的 raw Image 发布（rviz2 用）----
        self._pil = None
        self._raw_pub = None
        if bool(self.get_parameter('publish_raw').value):
            try:
                from PIL import Image as PilImage
                self._pil = PilImage
            except ImportError:
                self.get_logger().error(
                    'publish_raw 需要 Pillow，请先 pip install pillow（已忽略该选项）')
            if self._pil is not None:
                raw_topic = str(self.get_parameter('raw_topic').value or 'image_raw').strip('/')
                self._raw_topic = f'/{ns}/{raw_topic}' if ns else f'/{raw_topic}'
                self._raw_fps = float(self.get_parameter('raw_fps').value)
                self._raw_scale = float(self.get_parameter('raw_scale').value)
                if not (0.1 <= self._raw_scale <= 1.0):
                    self._raw_scale = 1.0
                self._raw_last_pub = 0.0
                # raw 的 DDS 发布（230 KB 级消息）会阻塞，必须从读取线程里拆出去，
                # 否则 TCP 背压会反过来把板子的推流帧率拖死。
                self._raw_lock = threading.Lock()
                self._raw_pending = None
                self._raw_thread = threading.Thread(
                    target=self._raw_worker, name='raw_publisher', daemon=True)
                self._raw_thread.start()
                # rviz2 的 Image 显示默认用 reliable 订阅，这里必须发 reliable 才能匹配
                self._raw_pub = self.create_publisher(
                    RosImage, self._raw_topic,
                    QoSProfile(depth=2, history=HistoryPolicy.KEEP_LAST,
                               reliability=ReliabilityPolicy.RELIABLE))
                self.get_logger().info(
                    f'raw: {self._raw_topic} scale={self._raw_scale} '
                    f'fps_limit={self._raw_fps if self._raw_fps > 0 else "none"}')

        self._frames = 0
        self._last_bytes = 0
        self._window_frames = 0
        self._window_start = time.monotonic()
        self._reconnects = 0
        self._raw_sent = 0
        self._raw_window = 0
        self._raw_decode_ms = 0.0
        self._raw_pub_ms = 0.0

        extra = f' + raw {self._raw_topic}' if self._raw_pub is not None else ''
        self.get_logger().info(
            f'bridge {self._url} -> {self._topic} (jpeg passthrough, no decode){extra}')

    # ------------------------------------------------------------------
    # multipart 解析
    # ------------------------------------------------------------------
    @staticmethod
    def _extract_jpeg(part: bytes):
        """从单个 multipart 片段里取出 JPEG 字节（含 SOI/EOI）。"""
        idx = part.find(b'\r\n\r\n')
        body = part[idx + 4:] if idx >= 0 else part

        start = body.find(b'\xff\xd8')
        if start < 0:
            return None
        # JPEG 熵编码数据里的 0xFF 一定是 FF00（填充），所以 EOI 用 rfind 定位是安全的
        end = body.rfind(b'\xff\xd9')
        if end < 0 or end <= start:
            return None
        return body[start:end + 2]

    def _iter_jpeg(self, resp):
        ctype = resp.headers.get('Content-Type', '') or ''
        match = re.search(r'boundary=([^;]+)', ctype)
        boundary = ('--' + (match.group(1).strip() if match else 'frameboundary')).encode()

        # 用 bytearray + 递增搜索位置，避免逐块重扫已解析内容（VGA 27 fps 时省不少 CPU）
        buf = bytearray()
        pos = 0
        blen = len(boundary)

        while rclpy.ok():
            # 必须用 read1()：chunked 响应上的 read(n) 会阻塞到攒满 n 字节才返回，
            # VGA 帧 14 KB 时等于一次攒 4~5 帧，导致 4 帧在同一瞬间发布，
            # 实测帧间隔中位 0 ms / p90 266 ms（视觉上很卡）。
            # read1() 有多少返回多少，间隔变成中位 56 ms / p90 94 ms。
            chunk = resp.read1(65536)
            if not chunk:
                break
            buf += chunk

            while True:
                start = buf.find(boundary, pos)
                if start < 0:
                    # 没找到新 boundary：只保留可能被截断的尾部
                    pos = max(0, len(buf) - blen)
                    if len(buf) > (1 << 20):
                        del buf[:len(buf) - 65536]
                        pos = 0
                    break

                nxt = buf.find(boundary, start + blen)
                if nxt < 0:
                    pos = start
                    break

                part = bytes(buf[start + blen:nxt])
                del buf[:nxt]
                pos = 0

                jpeg = self._extract_jpeg(part)
                if jpeg is not None:
                    yield jpeg

        # 流结束：把最后一个尚未被下个 boundary 闭合的片段也吐出来
        # （板子持续推流时不会走到这里，只在服务端断开 / 测试有限长度数据时有用）
        start = buf.find(boundary)
        if start >= 0:
            jpeg = self._extract_jpeg(bytes(buf[start + blen:]))
            if jpeg is not None:
                yield jpeg

    # ------------------------------------------------------------------
    def _raw_worker(self) -> None:
        """独立线程：只发最新一帧 raw，DDS 慢就丢中间帧，不拖累读取循环。"""
        while rclpy.ok():
            with self._raw_lock:
                item = self._raw_pending
                self._raw_pending = None
            if item is None:
                time.sleep(0.005)
                continue
            jpeg, stamp = item
            self._publish_raw_now(jpeg, stamp)

    def _publish_raw_now(self, jpeg: bytes, stamp) -> None:
        """把 JPEG 解成 RGB8 的 sensor_msgs/Image（给 rviz2 用）。"""
        t0 = time.perf_counter()
        try:
            with self._pil.open(io.BytesIO(jpeg)) as im:
                if self._raw_scale < 1.0:
                    width, height = im.size
                    target = (max(1, int(width * self._raw_scale)),
                              max(1, int(height * self._raw_scale)))
                    # draft() 让 libjpeg 直接按 DCT 尺度解码，比解全尺寸再 resize 快 5 倍
                    im.draft('RGB', target)
                    rgb = im.convert('RGB').resize(target)
                else:
                    rgb = im.convert('RGB')
                width, height = rgb.size
                payload = rgb.tobytes()
        except Exception as exc:  # noqa: BLE001
            self.get_logger().warn(
                f'decode jpeg failed: {exc}', throttle_duration_sec=5.0)
            return

        msg = RosImage()
        msg.header.stamp = stamp
        msg.header.frame_id = self._frame_id
        msg.height = height
        msg.width = width
        msg.encoding = 'rgb8'
        msg.is_bigendian = 0
        msg.step = width * 3
        msg.data = payload
        t1 = time.perf_counter()
        self._raw_pub.publish(msg)
        t2 = time.perf_counter()
        self._raw_decode_ms += (t1 - t0) * 1000.0
        self._raw_pub_ms += (t2 - t1) * 1000.0
        self._raw_sent += 1
        self._raw_window += 1

    def _publish(self, jpeg: bytes):
        stamp = self.get_clock().now().to_msg()

        msg = CompressedImage()
        msg.header.stamp = stamp
        msg.header.frame_id = self._frame_id
        msg.format = 'jpeg'
        msg.data = jpeg
        self._pub.publish(msg)

        # raw 只丢进槽位，由独立线程去发（限流在这里做，避免积压）
        if self._raw_pub is not None:
            now = time.monotonic()
            if self._raw_fps <= 0 or (now - self._raw_last_pub) >= (1.0 / self._raw_fps):
                self._raw_last_pub = now
                with self._raw_lock:
                    self._raw_pending = (jpeg, stamp)

        self._frames += 1
        self._last_bytes = len(jpeg)
        self._window_frames += 1

    def _log_stats(self):
        now = time.monotonic()
        elapsed = now - self._window_start
        if elapsed < 5.0:
            return
        fps = self._window_frames / elapsed
        raw_fps = self._raw_window / elapsed
        n_raw = max(1, self._raw_window)
        dec = self._raw_decode_ms / n_raw
        pub_ms = self._raw_pub_ms / n_raw
        self.get_logger().info(
            f'fps={fps:.1f} frames={self._frames} last={self._last_bytes}B '
            f'raw_pub={raw_fps:.1f}/s decode={dec:.1f}ms pub={pub_ms:.1f}ms '
            f'reconnects={self._reconnects}')
        self._window_frames = 0
        self._raw_window = 0
        self._raw_decode_ms = 0.0
        self._raw_pub_ms = 0.0
        self._window_start = now

    # ------------------------------------------------------------------
    def run(self):
        delay = self._reconnect_delay
        while rclpy.ok():
            try:
                request = urllib.request.Request(
                    self._url, headers={'User-Agent': 'mjpeg_bridge'})
                with urllib.request.urlopen(request, timeout=self._read_timeout) as resp:
                    # 打印解析结果：用 mDNS 主机名时这行能直观确认板子当前 IP
                    try:
                        ip = socket.gethostbyname(self._host)
                    except OSError:
                        ip = '?'
                    self.get_logger().info(f'stream opened: {self._host} -> {ip}')
                    delay = self._reconnect_delay
                    for jpeg in self._iter_jpeg(resp):
                        self._publish(jpeg)
                        self._log_stats()
                self.get_logger().warn('stream closed by server')
            except Exception as exc:  # noqa: BLE001 - 任何网络异常都走重连
                self._reconnects += 1
                self.get_logger().warn(
                    f'stream error: {exc} (reconnect in {delay:.1f}s)')

            if not rclpy.ok():
                break
            time.sleep(delay)
            delay = min(delay * 2.0, self._max_reconnect_delay)


def main(args=None):
    rclpy.init(args=args)
    node = MjpegBridge()
    try:
        node.run()
    except KeyboardInterrupt:
        pass
    finally:
        node.destroy_node()
        if rclpy.ok():
            rclpy.shutdown()


if __name__ == '__main__':
    main()
