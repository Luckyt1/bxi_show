#!/usr/bin/env python3
"""Interactively publish terminal input to the ROS 2 /display topic."""

import rclpy
from rclpy.node import Node
from std_msgs.msg import String

TOPIC = "/display"


def main() -> None:
    rclpy.init()
    node = Node("display_test_publisher")
    publisher = node.create_publisher(String, TOPIC, 10)
    print("Enter text to display. Type /quit or press Ctrl+C to exit.")

    try:
        while rclpy.ok():
            try:
                text = input("display> ")
            except EOFError:
                break

            if text.strip() == "/quit":
                break
            if not text:
                continue

            rclpy.spin_once(node, timeout_sec=0.1)
            if publisher.get_subscription_count() == 0:
                node.get_logger().warning(
                    "no /display subscriber; start display_bridge.py first"
                )

            publisher.publish(String(data=text))
            node.get_logger().info(f"published: {text}")
    except KeyboardInterrupt:
        pass
    finally:
        node.destroy_node()
        if rclpy.ok():
            rclpy.shutdown()


if __name__ == "__main__":
    main()
