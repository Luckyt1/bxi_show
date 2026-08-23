#!/usr/bin/env python3
"""Forward ROS 2 std_msgs/String messages from /display to the ESP32 screen."""

import argparse
import socket

import rclpy
from rclpy.executors import ExternalShutdownException
from rclpy.node import Node
from std_msgs.msg import String

TOPIC = "/display"
MAX_PAYLOAD_BYTES = 1024


def ipv4_address(value: str) -> str:
    try:
        socket.inet_aton(value)
    except OSError as error:
        raise argparse.ArgumentTypeError(f"invalid IPv4 address: {value}") from error
    return value


def udp_port(value: str) -> int:
    try:
        port = int(value)
    except ValueError as error:
        raise argparse.ArgumentTypeError("port must be a number") from error
    if not 1 <= port <= 65535:
        raise argparse.ArgumentTypeError("port must be between 1 and 65535")
    return port


def prompt_connection() -> tuple[str, int]:
    while True:
        try:
            esp_ip = ipv4_address(input("ESP32 IP address: ").strip())
            break
        except argparse.ArgumentTypeError as error:
            print(error)

    while True:
        try:
            port = udp_port(input("UDP port [4210]: ").strip() or "4210")
            return esp_ip, port
        except argparse.ArgumentTypeError as error:
            print(error)


def encode_payload(text: str) -> bytes:
    payload = text.encode("utf-8")
    if len(payload) <= MAX_PAYLOAD_BYTES:
        return payload
    return payload[:MAX_PAYLOAD_BYTES].decode("utf-8", "ignore").encode("utf-8")


class DisplayBridge(Node):
    def __init__(self, esp_ip: str, port: int) -> None:
        super().__init__("display_bridge")
        self._destination = (esp_ip, port)
        self._socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self._subscription = self.create_subscription(
            String, TOPIC, self._on_display_message, 10
        )
        self.get_logger().info(
            f"subscribed to {TOPIC}; forwarding text to {esp_ip}:{port}"
        )

    def _on_display_message(self, message: String) -> None:
        payload = encode_payload(message.data)
        try:
            self._socket.sendto(payload, self._destination)
        except OSError as error:
            self.get_logger().error(f"UDP send failed: {error}")
            return
        self.get_logger().info(f"display: {message.data}")

    def close(self) -> None:
        self._socket.close()


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Forward ROS 2 /display text messages to an ESP32 over UDP."
    )
    parser.add_argument(
        "--esp-ip",
        type=ipv4_address,
        help="ESP32 IPv4 address; omit to enter it interactively",
    )
    parser.add_argument("--port", type=udp_port, help="ESP32 UDP port")
    args, ros_args = parser.parse_known_args()

    if args.esp_ip is None:
        try:
            args.esp_ip, args.port = prompt_connection()
        except (EOFError, KeyboardInterrupt):
            parser.exit(130, "\nCancelled.\n")
    elif args.port is None:
        args.port = 4210

    rclpy.init(args=ros_args)
    node = DisplayBridge(args.esp_ip, args.port)
    try:
        rclpy.spin(node)
    except (KeyboardInterrupt, ExternalShutdownException):
        pass
    finally:
        node.close()
        node.destroy_node()
        if rclpy.ok():
            rclpy.shutdown()


if __name__ == "__main__":
    main()
