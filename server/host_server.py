import argparse
import functools
import http.server
import json
import os
import socketserver
import ssl
import sys

DEFAULT_PORT = 8070
SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
DEFAULT_BUILD_DIR = os.path.abspath(os.path.join(SCRIPT_DIR, "..", "build"))


def load_allowed_devices(allow_file: str | None) -> set[str] | None:
    """Loads an optional JSON allowlist of authorized ESP32 device IDs."""
    if not allow_file:
        return None
    with open(allow_file, "r", encoding="utf-8") as fh:
        data = json.load(fh)
    if isinstance(data, list):
        return {str(item).upper() for item in data}
    if isinstance(data, dict) and "allowed_devices" in data:
        return {str(item).upper() for item in data["allowed_devices"]}
    raise ValueError(f"Invalid allowlist format in {allow_file}")


class OTARequestHandler(http.server.SimpleHTTPRequestHandler):
    """HTTP/HTTPS request handler that validates and logs ESP32 identity headers."""

    def __init__(self, *args, directory: str, allowed_devices: set[str] | None = None, **kwargs):
        self.allowed_devices = allowed_devices
        super().__init__(*args, directory=directory, **kwargs)

    def _device_summary(self) -> str:
        dev_id = self.headers.get("X-Device-Id", "unknown")
        mac = self.headers.get("X-Device-MAC", "-")
        group = self.headers.get("X-Device-Group", "-")
        cur_ver = self.headers.get("X-Current-Version", "-")
        slot = self.headers.get("X-Running-Partition", "-")
        return f"id={dev_id} mac={mac} group={group} ver={cur_ver} slot={slot}"

    def do_GET(self) -> None:
        dev_id = self.headers.get("X-Device-Id", "").strip().upper()
        if self.allowed_devices is not None:
            if not dev_id or dev_id not in self.allowed_devices:
                print(
                    f"[OTA-SERVER] REJECTED {self.address_string()} "
                    f"({self._device_summary()}) -> {self.path}",
                    flush=True,
                )
                self.send_error(403, "Forbidden: device ID not authorized")
                return

        print(
            f"[OTA-SERVER] REQUEST {self.address_string()} "
            f"({self._device_summary()}) -> {self.path}",
            flush=True,
        )
        try:
            super().do_GET()
        except (ConnectionResetError, BrokenPipeError):
            print(
                f"[OTA-SERVER] CLIENT ABORTED {self.address_string()} "
                f"({self._device_summary()}) -> {self.path}",
                flush=True,
            )

    def log_message(self, format: str, *args) -> None:
        sys.stdout.write(f"[OTA-SERVER] {self.address_string()} - {format % args}\n")
        sys.stdout.flush()


class ReusableTCPServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="ESP32 OTA Firmware Server with Device Identification & Optional HTTPS"
    )
    parser.add_argument("--host", default="0.0.0.0", help="Bind address (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help="Listen port (default: 8070)")
    parser.add_argument("--dir", default=DEFAULT_BUILD_DIR, help="Directory containing .bin files")
    parser.add_argument("--cert", default=None, help="Path to TLS certificate PEM for HTTPS")
    parser.add_argument("--key", default=None, help="Path to TLS private key PEM for HTTPS")
    parser.add_argument(
        "--allow-file",
        default=None,
        help="Optional JSON file listing allowed X-Device-Id values",
    )
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    serve_dir = os.path.abspath(args.dir)
    if not os.path.isdir(serve_dir):
        os.makedirs(serve_dir, exist_ok=True)
        print(f"[OTA-SERVER] Warning: '{serve_dir}' did not exist and was created.")

    allowed_devices = load_allowed_devices(args.allow_file)
    handler = functools.partial(
        OTARequestHandler,
        directory=serve_dir,
        allowed_devices=allowed_devices,
    )

    use_https = bool(args.cert and args.key)
    if (args.cert and not args.key) or (args.key and not args.cert):
        raise SystemExit("Both --cert and --key must be provided together to enable HTTPS.")

    with ReusableTCPServer((args.host, args.port), handler) as httpd:
        if use_https:
            ssl_ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ssl_ctx.load_cert_chain(certfile=args.cert, keyfile=args.key)
            httpd.socket = ssl_ctx.wrap_socket(httpd.socket, server_side=True)

        scheme = "https" if use_https else "http"
        print(f"[OTA-SERVER] Serving firmware binaries from: {serve_dir}")
        print(f"[OTA-SERVER] Listening on {scheme}://{args.host}:{args.port}")
        if allowed_devices is not None:
            print(f"[OTA-SERVER] Device allowlist active ({len(allowed_devices)} device(s))")
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print("\n[OTA-SERVER] Shutting down server...")


if __name__ == "__main__":
    main()
