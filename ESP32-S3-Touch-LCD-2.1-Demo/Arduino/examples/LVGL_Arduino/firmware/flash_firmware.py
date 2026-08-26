#!/usr/bin/env python3
"""Interactively flash the merged ESP32-S3 firmware image."""

import argparse
import glob
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path
from typing import List, Optional


FLASH_SIZE = 16 * 1024 * 1024
DEFAULT_FIRMWARE = Path(__file__).with_name("LVGL_Arduino_full.bin")
MIN_PYTHON = (3, 8)
MIN_ESPTOOL = (4, 0)


def python_install_hint() -> str:
    if sys.platform == "win32":
        return "安装命令：\n  winget install Python.Python.3.12"
    if sys.platform == "darwin":
        return "安装命令：\n  brew install python"
    return "安装命令（Ubuntu/Debian）：\n  sudo apt update && sudo apt install -y python3 python3-pip"


def esptool_install_hint() -> str:
    python = f'"{sys.executable}"' if " " in sys.executable else sys.executable
    hint = f"安装命令：\n  {python} -m pip install --user --upgrade esptool"
    if sys.platform.startswith("linux"):
        hint += "\n如果提示没有 pip：\n  sudo apt update && sudo apt install -y python3-pip"
    return hint


def validate_firmware(path: Path) -> None:
    if not path.is_file():
        raise SystemExit(f"找不到固件：{path}")
    if path.stat().st_size != FLASH_SIZE:
        raise SystemExit("固件不是 16 MB 的完整合并镜像")
    with path.open("rb") as firmware:
        bootloader = firmware.read(1)
        firmware.seek(0x8000)
        partition_table = firmware.read(2)
        firmware.seek(0x10000)
        application = firmware.read(1)
    if bootloader != b"\xe9" or partition_table != b"\xaa\x50" or application != b"\xe9":
        raise SystemExit("固件结构校验失败，请重新导出 merged.bin")


def find_esptool() -> List[str]:
    executable = shutil.which("esptool") or shutil.which("esptool.py")
    if executable:
        return [executable]
    if subprocess.run(
        [sys.executable, "-c", "import esptool"],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    ).returncode == 0:
        return [sys.executable, "-m", "esptool"]
    arduino_roots = [
        Path.home() / ".arduino15",
        Path.home() / "Library/Arduino15",
    ]
    if os.environ.get("LOCALAPPDATA"):
        arduino_roots.append(Path(os.environ["LOCALAPPDATA"]) / "Arduino15")
    bundled = []
    for root in arduino_roots:
        bundled.extend(root.glob("packages/esp32/tools/esptool_py/*/esptool.py"))
        bundled.extend(root.glob("packages/esp32/tools/esptool_py/*/esptool.exe"))
    if bundled:
        selected = max(bundled, key=lambda path: path.stat().st_mtime)
        return [sys.executable, str(selected)] if selected.suffix == ".py" else [str(selected)]
    raise SystemExit("未找到 esptool。\n" + esptool_install_hint())


def check_software(firmware: Path) -> List[str]:
    if sys.version_info < MIN_PYTHON:
        raise SystemExit("需要 Python 3.8 或更高版本。\n" + python_install_hint())
    print(f"[通过] Python {sys.version.split()[0]}")

    esptool = find_esptool()
    try:
        result = subprocess.run(
            esptool + ["version"], capture_output=True, text=True, check=False
        )
    except OSError as error:
        raise SystemExit(f"esptool 无法启动：{error}\n" + esptool_install_hint())
    output = (result.stdout + result.stderr).strip()
    version = re.search(r"\b(\d+)\.(\d+)(?:\.\d+)?\b", output)
    if result.returncode or not version:
        raise SystemExit(f"esptool 无法正常运行：\n{output}\n" + esptool_install_hint())
    if tuple(map(int, version.groups())) < MIN_ESPTOOL:
        raise SystemExit("需要 esptool 4.0 或更高版本。\n" + esptool_install_hint())
    print(f"[通过] esptool {version.group(0)}")

    validate_firmware(firmware)
    print(f"[通过] 完整固件结构正确：{firmware}（16 MB）")
    return esptool


def choose_port(given_port: Optional[str]) -> str:
    if given_port:
        return given_port
    detected = sorted(
        {
            *glob.glob("/dev/ttyACM*"),
            *glob.glob("/dev/ttyUSB*"),
            *glob.glob("/dev/cu.usbmodem*"),
            *glob.glob("/dev/cu.wchusbserial*"),
        }
    )
    if detected:
        print("检测到串口：" + ", ".join(detected))
    default = detected[0] if len(detected) == 1 else ""
    prompt = f"请输入串口[{default}]：" if default else "请输入串口（如 /dev/ttyACM0 或 COM3）："
    port = input(prompt).strip() or default
    if not port:
        raise SystemExit("没有选择串口")
    return port


def fix_port_permission(port: str) -> None:
    if not sys.platform.startswith("linux"):
        raise SystemExit("--fix-port-permission 只适用于 Linux")
    if not re.fullmatch(r"/dev/(ttyACM|ttyUSB)\d+", port) or not Path(port).exists():
        raise SystemExit(f"不是可授权的 ESP32 串口：{port}")
    if os.access(port, os.R_OK | os.W_OK):
        print(f"[通过] 串口已有读写权限：{port}")
        return

    command = ["sudo", "chmod", "a+rw", port]
    print("即将执行临时授权命令：\n  " + " ".join(command))
    if input("确认继续？[y/N]：").strip().lower() not in {"y", "yes"}:
        raise SystemExit("已取消串口授权")
    try:
        result = subprocess.run(command, check=False)
    except OSError as error:
        raise SystemExit(f"无法执行 sudo：{error}")
    if result.returncode or not os.access(port, os.R_OK | os.W_OK):
        raise SystemExit("串口授权失败，请检查 sudo 权限")
    print(f"[通过] 已临时授予串口读写权限：{port}")
    print("长期修复命令：sudo usermod -aG dialout $(whoami)（执行后重新登录）")


def check_target(esptool: List[str], port: str, baud: int) -> None:
    if os.name != "nt" and port.startswith("/dev/"):
        if not Path(port).exists():
            raise SystemExit(f"串口不存在：{port}")
        if not os.access(port, os.R_OK | os.W_OK):
            raise SystemExit(
                f"没有串口读写权限：{port}\n"
                f"立即临时授权：\n  python3 flash_firmware.py --port {port} "
                "--fix-port-permission\n"
                "修复命令：\n  sudo usermod -aG dialout $(whoami)\n"
                "执行后请注销并重新登录。"
            )

    print("正在检测目标芯片和 Flash，请保持设备连接……")
    result = subprocess.run(
        esptool
        + [
            "--chip", "esp32s3",
            "--port", port,
            "--baud", str(baud),
            "--before", "default_reset",
            "--after", "hard_reset",
            "flash_id",
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    output = result.stdout + result.stderr
    if result.returncode:
        raise SystemExit(
            "无法连接 ESP32-S3：\n"
            + output.strip()
            + "\n请检查数据线和串口；必要时按住 BOOT、短按 RESET 后重试。"
        )
    if not re.search(r"Detected flash size:\s*16MB\b", output, re.IGNORECASE):
        detected = re.search(r"Detected flash size:\s*([^\r\n]+)", output)
        size = detected.group(1).strip() if detected else "无法识别"
        raise SystemExit(f"目标 Flash 容量不是 16 MB（检测结果：{size}），拒绝烧录")
    print(f"[通过] 目标芯片：ESP32-S3，Flash：16 MB，串口：{port}")


def main() -> None:
    parser = argparse.ArgumentParser(description="烧录 ESP32-S3 完整合并固件")
    parser.add_argument("firmware", nargs="?", type=Path, default=DEFAULT_FIRMWARE)
    parser.add_argument("--port", help="串口，例如 /dev/ttyACM0 或 COM3")
    parser.add_argument("--baud", type=int, default=460800, help="烧录波特率")
    parser.add_argument(
        "--fix-port-permission",
        action="store_true",
        help="Linux：通过 sudo 临时授予串口读写权限",
    )
    parser.add_argument(
        "--check-only",
        action="store_true",
        help="只检查环境和固件；同时指定 --port 可检查目标硬件",
    )
    args = parser.parse_args()

    firmware = args.firmware.expanduser().resolve()
    esptool = check_software(firmware)
    if args.check_only and not args.port and not args.fix_port_permission:
        print("软件环境检查通过；未指定 --port，未检测目标硬件。")
        return

    port = choose_port(args.port)
    if args.fix_port_permission:
        fix_port_permission(port)
    check_target(esptool, port, args.baud)
    if args.check_only:
        print("环境、固件和目标硬件检查全部通过。")
        return

    answer = input(f"将覆盖 {port} 上设备的全部 Flash，确认继续？[y/N]：").strip().lower()
    if answer not in {"y", "yes"}:
        raise SystemExit("已取消")

    command = esptool + [
        "--chip", "esp32s3",
        "--port", port,
        "--baud", str(args.baud),
        "--before", "default_reset",
        "--after", "hard_reset",
        "write_flash", "-z",
        "--flash_mode", "keep",
        "--flash_freq", "keep",
        "--flash_size", "keep",
        "0x0", str(firmware),
    ]
    subprocess.run(command, check=True)
    print("烧录完成，设备正在重启。")


if __name__ == "__main__":
    main()
