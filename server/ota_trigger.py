import argparse
import json
import sys
import time


def build_mqtt_client(args: argparse.Namespace):
    try:
        import paho.mqtt.client as mqtt
    except ImportError:
        print(
            "Missing dependency: paho-mqtt. Install it with:\n"
            "  pip install paho-mqtt",
            file=sys.stderr,
        )
        sys.exit(1)

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    if args.username:
        client.username_pw_set(args.username, args.password)
    if args.tls:
        client.tls_set(ca_certs=args.ca_cert)
    return client


def cmd_monitor(args: argparse.Namespace) -> None:
    client = build_mqtt_client(args)

    def on_connect(cli, userdata, flags, reason_code, properties):
        print(f"[MONITOR] Connected to {args.broker}:{args.port} (rc={reason_code})")
        cli.subscribe("ota/device/+/status", qos=1)
        print("[MONITOR] Listening on ota/device/+/status ...")

    def on_message(cli, userdata, msg):
        print(f"[{time.strftime('%H:%M:%S')}] {msg.topic} -> {msg.payload.decode(errors='replace')}")

    client.on_connect = on_connect
    client.on_message = on_message
    try:
        client.connect(args.broker, args.port, keepalive=60)
    except OSError as exc:
        raise SystemExit(f"Failed to connect to MQTT broker {args.broker}:{args.port}: {exc}") from exc
    try:
        client.loop_forever()
    except KeyboardInterrupt:
        print("\n[MONITOR] Stopped.")


def cmd_trigger(args: argparse.Namespace) -> None:
    if not args.device and not args.group:
        raise SystemExit("Specify --device <MAC_ID> or --group <GROUP_NAME>.")
    if not (args.url.startswith("https://") or args.url.startswith("http://")):
        raise SystemExit("--url must start with https:// or http://")

    if args.device:
        topic = f"ota/device/{args.device.strip().upper()}/cmd"
    else:
        topic = f"ota/group/{args.group.strip()}/cmd"

    payload: dict[str, object] = {
        "url": args.url,
        "force": bool(args.force),
    }
    if args.version:
        payload["version"] = args.version
    if args.target:
        payload["target"] = args.target.strip().upper()

    client = build_mqtt_client(args)
    if args.wait_status:
        def on_message(cli, userdata, msg):
            print(f"[{time.strftime('%H:%M:%S')}] {msg.topic} -> {msg.payload.decode(errors='replace')}")

        client.on_message = on_message

    try:
        client.connect(args.broker, args.port, keepalive=30)
    except OSError as exc:
        raise SystemExit(f"Failed to connect to MQTT broker {args.broker}:{args.port}: {exc}") from exc

    client.loop_start()
    try:
        if args.wait_status:
            status_topic = (
                f"ota/device/{args.device.strip().upper()}/status"
                if args.device
                else "ota/device/+/status"
            )
            client.subscribe(status_topic, qos=1)
            print(f"[TRIGGER] Watching '{status_topic}' for {args.wait_status}s...")

        encoded = json.dumps(payload)
        info = client.publish(topic, encoded, qos=1, retain=False)
        info.wait_for_publish(timeout=10)
        print(f"[TRIGGER] Published to '{topic}': {encoded}")

        if args.wait_status:
            time.sleep(args.wait_status)
    finally:
        client.loop_stop()
        client.disconnect()


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="ESP32 Targeted MQTT OTA Controller")
    parser.add_argument("--broker", default="127.0.0.1", help="MQTT broker host")
    parser.add_argument("--port", type=int, default=1883, help="MQTT broker port")
    parser.add_argument("--tls", action="store_true", help="Enable TLS for MQTT broker")
    parser.add_argument("--ca-cert", default=None, help="CA cert PEM path for MQTTS")
    parser.add_argument("--username", default=None, help="MQTT username")
    parser.add_argument("--password", default=None, help="MQTT password")

    subparsers = parser.add_subparsers(dest="command", required=True)

    mon = subparsers.add_parser("monitor", help="Monitor live ESP32 device check-ins & OTA status")
    mon.set_defaults(func=cmd_monitor)

    trig = subparsers.add_parser("trigger", help="Send targeted OTA command to a device or group")
    trig.add_argument("--device", default=None, help="Target 12-char ESP32 device ID (e.g. 246F28ABCDEF)")
    trig.add_argument("--group", default=None, help="Target device group (e.g. default)")
    trig.add_argument("--target", default=None, help="Optional device ID filter inside a group message")
    trig.add_argument("--url", required=True, help="Firmware binary HTTPS/HTTP URL")
    trig.add_argument("--version", default=None, help="Expected firmware version string")
    trig.add_argument("--force", action="store_true", help="Flash even if version matches")
    trig.add_argument(
        "--wait-status",
        type=int,
        default=0,
        help="Seconds to stay subscribed to device status after publishing",
    )
    trig.set_defaults(func=cmd_trigger)

    return parser.parse_args()


def main() -> None:
    args = parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
