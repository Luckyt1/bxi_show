# BXI Show · ESP32-S3 圆屏信息终端

基于 **ESP32-S3-Touch-LCD-2.1（480×480 圆形触控屏、16 MB Flash）** 的 LVGL 展示项目。设备可在屏幕上配置 Wi-Fi，接收 ROS 2 文本，浏览 TF 卡图片/GIF，通过局域网页面上传媒体和升级固件，并展示简单双眼眨眼动画。

## 已实现功能

- 三功能主菜单：`Machine Info`、`Photo Album`、`Blinking Eyes`。
- 屏幕扫描 Wi-Fi、输入密码并保存到 NVS，后续自动重连。
- 监听 UDP `4210`，显示 ROS 2 `/display` 话题的最新 UTF-8 文本。
- 从 TF 卡 `/images` 读取最多 64 个 JPG/JPEG/GIF，按文件名排序。
- 图片单击切换，双击进入/退出 480×480 全屏覆盖模式。
- 局域网页面上传 JPG/JPEG/GIF，并保存到 TF 卡。
- 带 Digest 登录认证的 Web OTA，上传应用 `.bin` 后自动重启。
- 两个固定瞳孔的眼睛按随机间隔同步眨眼。
- 提供 16 MB 完整合并固件和交互式 Python 烧录脚本。

## 目录结构

```text
.
├── README.md
├── img/                                  # 原项目截图
└── ESP32-S3-Touch-LCD-2.1-Demo/
    ├── Arduino/
    │   ├── examples/LVGL_Arduino/
    │   │   ├── LVGL_Arduino.ino          # 主程序
    │   │   ├── Slideshow.cpp             # TF 卡相册与 GIF
    │   │   ├── DISPLAY_SETUP.md          # 详细配置说明
    │   │   ├── display_bridge.py         # ROS 2 → ESP32 UDP 桥
    │   │   ├── display_publisher.py      # 交互式测试发布者
    │   │   ├── partitions.csv            # 16 MB 双 OTA 分区
    │   │   └── firmware/
    │   │       ├── LVGL_Arduino_full.bin # 16 MB 完整镜像
    │   │       └── flash_firmware.py     # 环境检查与串口烧录
    │   └── libraries/                    # Arduino/LVGL 依赖
    └── ESP-IDF/                          # 原厂 ESP-IDF 示例
```

## 最快使用：烧录完整固件

适用于同型号、同为 **16 MB Flash** 的 `ESP32-S3-Touch-LCD-2.1`。准备 Python 3.8+、USB 数据线，然后运行：

```bash
cd ESP32-S3-Touch-LCD-2.1-Demo/Arduino/examples/LVGL_Arduino/firmware
python3 flash_firmware.py --check-only
python3 flash_firmware.py
```

脚本会自动检查 Python、esptool、完整镜像、串口、ESP32-S3 型号和 Flash 容量。若缺少环境，会显示安装命令。

Linux 串口无权限时可临时授权并继续：

```bash
python3 flash_firmware.py --port /dev/ttyACM0 --fix-port-permission
```

长期权限修复：

```bash
sudo usermod -aG dialout $(whoami)
```

执行后注销并重新登录。完整镜像会覆盖板载 Flash，但不会修改可移除 TF 卡。

## Arduino 编译

已验证环境：

- Arduino ESP32 Core `3.0.2`
- Board：`ESP32S3 Dev Module`
- Flash Size：`16MB`
- PSRAM：`OPI PSRAM`
- USB Mode：`Hardware CDC and JTAG`
- CDC On Boot：`Enabled`
- Partition Scheme：`Custom`

Arduino IDE 打开：

```text
ESP32-S3-Touch-LCD-2.1-Demo/Arduino/examples/LVGL_Arduino/LVGL_Arduino.ino
```

Arduino CLI 编译：

```bash
arduino-cli compile \
  --fqbn 'esp32:esp32:esp32s3:FlashSize=16M,PSRAM=opi,USBMode=hwcdc,CDCOnBoot=cdc,PartitionScheme=custom' \
  --libraries "$PWD/ESP32-S3-Touch-LCD-2.1-Demo/Arduino/libraries" \
  "$PWD/ESP32-S3-Touch-LCD-2.1-Demo/Arduino/examples/LVGL_Arduino"
```

首次从旧版 `Huge APP` 切换到 `Custom` 双 OTA 分区时，必须通过 USB 完整烧录一次。之后才可使用网页 OTA。

## 屏幕与网络操作

首次启动时：

1. 在圆屏上选择 Wi-Fi。
2. 输入密码并点击 `Connect`。
3. 连接成功后进入 `Machine Info` 查看设备 IP、UDP 端口、上传地址和六位 PIN。

后续可从 `Machine Info` 点击 `Wi-Fi` 更换网络。

### 上传图片或 GIF

手机或电脑连接同一局域网，在浏览器打开：

```text
http://<设备 IP>/
```

- 用户名：`admin`
- 密码：屏幕显示的六位 PIN
- 支持：JPG、JPEG、GIF
- 单文件上限：4 MB
- GIF：必须为 GIF89a，最大 480×480

文件保存到 TF 卡 `/images`。同名文件不会覆盖，系统会自动增加数字后缀。

### Web OTA 升级

Arduino IDE 使用 `Sketch → Export Compiled Binary` 导出主程序，然后打开：

```text
http://<设备 IP>/firmware
```

上传草图主 `.bin`，不要上传 bootloader、partitions 或 16 MB 完整镜像。升级过程中保持供电和 Wi-Fi 连接，成功后设备自动重启。

## TF 卡相册

TF 卡目录示例：

```text
/images/001.jpg
/images/002.jpeg
/images/003.gif
```

进入 `Photo Album` 后：

- 单击：下一张。
- 双击：进入或退出全屏覆盖模式。
- `Menu`：返回主菜单。

全屏覆盖可能裁剪图片边缘，这是保持圆屏无黑边的预期行为。

## ROS 2 文本显示

电脑与设备连接同一网络，并安装 ROS 2 与 `std_msgs`。

启动桥接：

```bash
source /opt/ros/humble/setup.bash
cd ESP32-S3-Touch-LCD-2.1-Demo/Arduino/examples/LVGL_Arduino
python3 display_bridge.py
```

按提示输入屏幕显示的 ESP32 IP。另开终端发送测试文本：

```bash
source /opt/ros/humble/setup.bash
python3 display_publisher.py
```

输入 `/quit` 或按 `Ctrl+C` 退出。默认 LVGL Montserrat 字体不包含中文字形；如需显示中文，需要启用包含相应字形的 LVGL 字体。

## 常见问题

### 烧录出现 `StopIteration` 或中途断开

- 使用可靠的 USB 数据线并避免 USB Hub。
- 降低波特率：`python3 flash_firmware.py --baud 115200`。
- 必要时按住 `BOOT`，短按 `RESET`，松开 `BOOT` 后重试。
- 关闭 Arduino 串口监视器及其他占用串口的程序。

### 找不到 TF 卡图片

- 确认目录是 TF 卡根目录下的 `/images`，不是 `/image`。
- 确认扩展名为 `.jpg`、`.jpeg` 或 `.gif`。
- 查看串口日志中的 `Slideshow:` 和 SD_MMC 错误信息。

### Web OTA 无法开始

- 确认设备首次已经使用 `16MB + Custom` 分区通过 USB 烧录。
- 不要使用 `Huge APP`，它没有备用 OTA 应用槽。
- 上传草图应用 BIN，而不是完整 16 MB BIN。

更多细节见 [`DISPLAY_SETUP.md`](ESP32-S3-Touch-LCD-2.1-Demo/Arduino/examples/LVGL_Arduino/DISPLAY_SETUP.md)。
