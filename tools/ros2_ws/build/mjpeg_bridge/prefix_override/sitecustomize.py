import sys
if sys.prefix == '/usr':
    sys.real_prefix = sys.prefix
    sys.prefix = sys.exec_prefix = '/home/xuchang/桌面/esp32_s3_ov2640-main/tools/ros2_ws/install/mjpeg_bridge'
