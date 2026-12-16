#!/usr/bin/env python3
"""Zero-dependency Serial-to-SSE bridge and web server for the ESP32 GY-521 3D Cockpit."""

import http.server
import json
import os
import queue
import socketserver
import sys
import termios
import threading
import time
import tty

PORT = int(os.environ.get("COCKPIT_PORT", "8765"))
SERIAL_DEV = os.environ.get("ESP32_PORT", "/dev/ttyUSB1")
BAUD = termios.B115200
STATIC_DIR = os.path.dirname(os.path.abspath(__file__))

clients_lock = threading.Lock()
clients: set[queue.Queue[str]] = set()
serial_lock = threading.Lock()
serial_fd: int | None = None
latest_payload = json.dumps({"status": "connecting", "port": SERIAL_DEV})


def open_serial(dev: str) -> int:
    fd = os.open(dev, os.O_RDWR | os.O_NOCTTY)
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0  # iflag
    attrs[1] = 0  # oflag
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0  # lflag (raw)
    attrs[4] = BAUD
    attrs[5] = BAUD
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 1  # 0.1s read timeout
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


def broadcast(line: str) -> None:
    global latest_payload
    latest_payload = line
    with clients_lock:
        dead = []
        for q in clients:
            try:
                if q.full():
                    q.get_nowait()
                q.put_nowait(line)
            except Exception:
                dead.append(q)
        for q in dead:
            clients.discard(q)


def serial_reader() -> None:
    global serial_fd
    buf = b""
    while True:
        try:
            fd = open_serial(SERIAL_DEV)
            with serial_lock:
                serial_fd = fd
            broadcast(json.dumps({"status": "connected", "port": SERIAL_DEV}))
            while True:
                chunk = os.read(fd, 512)
                if not chunk:
                    continue
                buf += chunk
                while b"\n" in buf:
                    raw, buf = buf.split(b"\n", 1)
                    line = raw.decode("utf-8", errors="ignore").strip()
                    if line.startswith("{") and line.endswith("}"):
                        broadcast(line)
        except Exception as exc:
            with serial_lock:
                if serial_fd is not None:
                    try:
                        os.close(serial_fd)
                    except OSError:
                        pass
                    serial_fd = None
            broadcast(json.dumps({"err": f"Serial disconnected: {exc}", "port": SERIAL_DEV}))
            time.sleep(1.0)


def send_serial_cmd(cmd: bytes) -> bool:
    with serial_lock:
        if serial_fd is None:
            return False
        try:
            os.write(serial_fd, cmd)
            return True
        except OSError:
            return False


class CockpitHandler(http.server.BaseHTTPRequestHandler):
    def log_message(self, format: str, *args) -> None:
        return  # Keep terminal clean

    def do_GET(self) -> None:
        if self.path in ("/", "/index.html"):
            index_path = os.path.join(STATIC_DIR, "index.html")
            with open(index_path, "rb") as f:
                data = f.read()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return

        if self.path == "/events":
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Cache-Control", "no-cache")
            self.send_header("Connection", "keep-alive")
            self.end_headers()
            q: queue.Queue[str] = queue.Queue(maxsize=16)
            with clients_lock:
                clients.add(q)
            try:
                self.wfile.write(f"data: {latest_payload}\n\n".encode("utf-8"))
                self.wfile.flush()
                while True:
                    try:
                        msg = q.get(timeout=5.0)
                        self.wfile.write(f"data: {msg}\n\n".encode("utf-8"))
                        self.wfile.flush()
                    except queue.Empty:
                        self.wfile.write(b": keepalive\n\n")
                        self.wfile.flush()
            except (BrokenPipeError, ConnectionResetError, OSError):
                pass
            finally:
                with clients_lock:
                    clients.discard(q)
            return

        if self.path == "/api/latest":
            data = latest_payload.encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
            return

        self.send_error(404)

    def do_POST(self) -> None:
        if self.path == "/api/calibrate":
            ok = send_serial_cmd(b"c")
            body = json.dumps({"ok": ok}).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/api/zero-yaw":
            ok = send_serial_cmd(b"r")
            body = json.dumps({"ok": ok}).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        self.send_error(404)


class ThreadingHTTPServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def main() -> None:
    t = threading.Thread(target=serial_reader, daemon=True)
    t.start()
    server = ThreadingHTTPServer(("127.0.0.1", PORT), CockpitHandler)
    print(f"ESP32 GY-521 3D Cockpit running at http://127.0.0.1:{PORT} (serial: {SERIAL_DEV})", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
