from setuptools import setup

package_name = 'mjpeg_bridge'

setup(
    name=package_name,
    version='0.1.0',
    packages=[package_name],
    data_files=[
        ('share/ament_index/resource_index/packages', ['resource/' + package_name]),
        ('share/' + package_name, ['package.xml']),
        ('share/' + package_name + '/launch', ['launch/mjpeg_bridge.launch.py']),
    ],
    install_requires=['setuptools'],
    zip_safe=True,
    maintainer='xuchang',
    maintainer_email='xuchang@example.com',
    description='ESP32-S3 MJPEG HTTP stream -> sensor_msgs/CompressedImage',
    license='Apache-2.0',
    tests_require=['pytest'],
    entry_points={
        'console_scripts': [
            'mjpeg_bridge = mjpeg_bridge.bridge_node:main',
        ],
    },
)
