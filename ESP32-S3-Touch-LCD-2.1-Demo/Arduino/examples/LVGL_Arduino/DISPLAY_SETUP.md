# ROS 2 machine information display

The ESP32 joins Wi-Fi, listens for UTF-8 text on UDP port `4210`, and displays
the latest message on its 480x480 LCD. The Python bridge subscribes to ROS 2
topic `/display` with message type `std_msgs/msg/String`.

## Function menu and TF-card photos

After startup, choose `Machine Info` to view ROS 2 text, `Photo Album` to
browse the TF card, or `Blinking Eyes` to show two animated eyes. Both eyes
blink together at random intervals; tap `Menu` to return.

Put up to 64 `.jpg` or `.jpeg` files (4 MB maximum each)
or `.gif` files in the card's `/images` directory (4 MB maximum each). GIFs
must use GIF89a and be no larger than 480x480. Filenames determine display
order. Tap once to show the next image. Double-tap to scale the current JPG or
GIF to cover the full 480x480 screen; double-tap again to leave full-screen
mode. Cover mode can crop the image edges. Tap `Menu` to return.

## 1. Configure Wi-Fi on the touchscreen

Build and upload the sketch with the same ESP32-S3 board and library settings
used by the original demo. On first boot:

1. Wait for the scan and tap the Wi-Fi network you want to use.
2. Enter its password and tap `Connect`.

Tap `Rescan` if the network is not listed. The setup controls and keyboard use
the central safe area so they remain usable on the round 480x480 panel.

After a successful connection, the credentials are saved in ESP32 NVS and
reused after restart. To change the network later, tap the `Wi-Fi` button at
the bottom of the screen. After connection, the LCD shows the current SSID,
ESP32 IP address, `UDP: 4210`, photo upload URL, and upload login PIN.

## 2. Upload photos over Wi-Fi

On a phone or computer connected to the same Wi-Fi:

1. Open the `Upload: http://.../` address shown on `Machine Info`.
2. Log in with username `admin` and the six-digit PIN shown on the LCD.
3. Choose a `.jpg`, `.jpeg`, or `.gif` file (4 MB maximum) and tap upload.

The image is saved in the TF card's `/images` directory. If the album is open,
it refreshes automatically after a successful upload. The upload page uses
HTTP on the local network, so use it only on a trusted Wi-Fi network. An
existing filename is preserved; a numeric suffix is added to the new upload.

## 3. Upgrade firmware over Wi-Fi

The first OTA setup still requires one complete USB upload. In Arduino IDE,
select:

- `Flash Size: 16MB`
- `Partition Scheme: Custom`

Do not use `Huge APP`: it has no spare OTA application slot. The sketch's
`partitions.csv` provides two 6.25 MB application slots. Changing partition
schemes erases or relocates flash data, so install this layout by USB before
using Web OTA.

For later upgrades:

1. In Arduino IDE, choose `Sketch -> Export Compiled Binary`.
2. Open `http://<ESP32 IP>/firmware` on the same trusted Wi-Fi network.
3. Log in as `admin` with the six-digit PIN shown on the LCD.
4. Upload the sketch's main `.bin` file. Do not upload the bootloader or
   partitions `.bin` files.
5. Keep the device powered until the success page appears and it restarts.

The new firmware is written to the inactive OTA slot. If upload or validation
fails, the currently running firmware remains selected.

### Clone the complete firmware to another board

The `firmware` directory contains a complete 16 MB merged image and one
interactive flashing script. Copy that directory to the computer connected to
another **ESP32-S3-Touch-LCD-2.1 with 16 MB Flash**, then run:

```bash
python3 flash_firmware.py
```

Enter the serial port when prompted. The script validates the bootloader,
partition table, application headers, Python and esptool versions, serial-port
permissions, target chip, and 16 MB Flash size before overwriting the complete
Flash. It uses `esptool` from PATH, Python, or the locally installed Arduino
ESP32 board package. If none is installed, follow the command printed by the
script; missing or outdated Python, esptool, pip, and Linux serial permissions
produce copyable installation or repair commands. To check only the local
software and firmware without flashing:

```bash
python3 flash_firmware.py --check-only
```

Add `--port /dev/ttyACM0` (or a Windows port such as `--port COM3`) to that
command to include the connected board in the check.

On Linux, if the serial port has no read/write permission, grant temporary
access and continue with:

```bash
python3 flash_firmware.py --port /dev/ttyACM0 --fix-port-permission
```

The script asks before running `sudo chmod a+rw` and also prints the `dialout`
group command for a persistent fix. Temporary permission is reset when the
USB device reconnects.

This factory-style image contains the program and partition layout, but not
files on the removable TF card. Wi-Fi credentials are intentionally blank, so
the cloned board asks for network setup on first boot. Do not flash this image
to a different ESP32 model or a board with a different Flash size.

## 4. Run the ROS 2 bridge

On a computer connected to the same Wi-Fi network:

```bash
source /opt/ros/humble/setup.bash
python3 display_bridge.py
```

Enter the ESP32 IP address shown on the LCD, then press Enter to accept the
default UDP port `4210`. For non-interactive startup, arguments are still
supported:

```bash
python3 display_bridge.py --esp-ip 192.168.1.123 --port 4210
```

## 5. Send test messages interactively

Keep the bridge running and open another ROS 2 terminal:

```bash
source /opt/ros/humble/setup.bash
python3 display_publisher.py
```

Enter each message after the `display>` prompt. Type `/quit` or press `Ctrl+C`
to exit. If the publisher reports that no subscriber exists, start
`display_bridge.py` first.

The LCD always displays the latest message. Each message is limited to 1024
UTF-8 bytes. For Chinese text, enable an LVGL font containing the required
Chinese glyphs; the demo's default Montserrat font only covers Latin text.
