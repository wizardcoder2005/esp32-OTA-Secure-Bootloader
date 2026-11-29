import functools
import http.server
import os
import socketserver
import sys

PORT = 8070
SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
BUILD_DIR = os.path.abspath(os.path.join(SCRIPT_DIR, "..", "build"))


class OTARequestHandler(http.server.SimpleHTTPRequestHandler):
    """HTTP request handler that serves compiled ESP-IDF OTA binaries."""

    def log_message(self, format: str, *args) -> None:
        sys.stdout.write(f"[OTA-SERVER] {self.address_string()} - {format % args}\n")
        sys.stdout.flush()


class ReusableTCPServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True


def main() -> None:
    if not os.path.isdir(BUILD_DIR):
        os.makedirs(BUILD_DIR, exist_ok=True)
        print(f"[OTA-SERVER] Warning: '{BUILD_DIR}' did not exist and was created.")

    handler = functools.partial(OTARequestHandler, directory=BUILD_DIR)

    with ReusableTCPServer(("0.0.0.0", PORT), handler) as httpd:
        print(f"[OTA-SERVER] Serving firmware binaries from: {BUILD_DIR}")
        print(f"[OTA-SERVER] Listening on http://0.0.0.0:{PORT}")
        print(f"[OTA-SERVER] QEMU Guest URL: http://10.0.2.2:{PORT}/ota_update.bin")
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print("\n[OTA-SERVER] Shutting down server...")


if __name__ == "__main__":
    main()
