from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument
from launch.substitutions import LaunchConfiguration
from launch_ros.actions import Node
from launch_ros.parameter_descriptions import ParameterValue


def generate_launch_description():
    return LaunchDescription([
        DeclareLaunchArgument(
            'url',
            default_value='http://esp32cam.local:81/stream',
            description='ESP32 MJPEG stream URL (mDNS 主机名，解析不到时传直连 IP)'),
        DeclareLaunchArgument(
            'namespace', default_value='cam_a',
            description='ROS namespace for the published topic'),
        DeclareLaunchArgument(
            'topic', default_value='image/compressed',
            description='Topic name relative to the namespace'),
        DeclareLaunchArgument(
            'frame_id', default_value='cam_a',
            description='header.frame_id of the published images'),
        # rviz2 需要 sensor_msgs/Image：打开后额外发布 <namespace>/image_raw
        DeclareLaunchArgument(
            'publish_raw', default_value='false',
            description='Also publish sensor_msgs/Image (for rviz2)'),
        DeclareLaunchArgument(
            'raw_scale', default_value='0.5',
            description='Raw image scale (0.1-1.0); 0.5 => 320x240 for VGA'),
        DeclareLaunchArgument(
            'raw_fps', default_value='10.0',
            description='Raw publish rate limit, 0 = unlimited'),
        Node(
            package='mjpeg_bridge',
            executable='mjpeg_bridge',
            name='mjpeg_bridge',
            output='screen',
            parameters=[{
                'url': LaunchConfiguration('url'),
                'namespace': LaunchConfiguration('namespace'),
                'topic': LaunchConfiguration('topic'),
                'frame_id': LaunchConfiguration('frame_id'),
                'publish_raw': ParameterValue(
                    LaunchConfiguration('publish_raw'), value_type=bool),
                'raw_scale': ParameterValue(
                    LaunchConfiguration('raw_scale'), value_type=float),
                'raw_fps': ParameterValue(
                    LaunchConfiguration('raw_fps'), value_type=float),
            }],
        ),
    ])
