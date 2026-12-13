"""Serve the Krypton-KV console on localhost. All record I/O uses the C++ engine."""
import argparse
import json
import mimetypes
import shutil
import struct
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, unquote, urlsplit


ROOT = Path(__file__).resolve().parent
STATIC = ROOT / "frontend"
ENGINE = ROOT / "krypton.exe"
KEY_LIMIT = 1024
VALUE_LIMIT = 65536
BODY_LIMIT = 512 * 1024


class ApiError(Exception):
    def __init__(self, status, message):
        self.status = status
        super().__init__(message)


def field(value, name, limit):
    if not isinstance(value, str):
        raise ApiError(400, f"{name} must be text")
    try:
        encoded = value.encode("utf-8")
    except UnicodeEncodeError:
        raise ApiError(400, f"{name} must be valid Unicode") from None
    if len(encoded) > limit:
        raise ApiError(413, f"{name} exceeds {limit:,} UTF-8 bytes")
    return struct.pack("<I", len(encoded)) + encoded


class Console(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, port, database):
        self.database = database
        self.io_lock = threading.Lock()
        super().__init__(("127.0.0.1", port), Handler)

    def engine(self, command, payload):
        with self.io_lock:
            try:
                result = subprocess.run([str(ENGINE), command, "."], cwd=self.database,
                                        input=payload, capture_output=True, timeout=30)
            except subprocess.TimeoutExpired:
                raise ApiError(504, "Engine timed out. Look up the key before retrying.") from None
            except OSError as exc:
                print(f"Engine launch failed: {exc}", file=sys.stderr)
                raise ApiError(503, "The storage engine is unavailable") from None
        if command == "get-stdio" and result.returncode == 2:
            raise ApiError(404, "Record not found")
        if result.returncode:
            print(result.stderr.decode("utf-8", errors="replace"), file=sys.stderr)
            raise ApiError(503, "Storage operation failed. Check the server console.")
        return result.stdout


class Handler(BaseHTTPRequestHandler):
    server_version = "Krypton-KV"

    def setup(self):
        super().setup()
        self.connection.settimeout(15)

    def json_response(self, status, value):
        body = json.dumps(value, ensure_ascii=True).encode("ascii")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def handle_request(self):
        try:
            host = self.headers.get("Host", "").lower()
            port = self.server.server_port
            allowed = {f"127.0.0.1:{port}", f"localhost:{port}"}
            if port == 80:
                allowed.update(("127.0.0.1", "localhost"))
            origin = self.headers.get("Origin")
            if host not in allowed or (origin and origin != f"http://{host}"):
                raise ApiError(403, "Open the console on its local server address")
            target = urlsplit(self.path)
            if self.command == "GET" and target.path == "/api/record":
                keys = parse_qs(target.query, keep_blank_values=True, errors="strict").get("key", [])
                if len(keys) != 1:
                    raise ApiError(400, "Provide one key")
                raw = self.server.engine("get-stdio", field(keys[0], "Key", KEY_LIMIT))
                try:
                    value = raw.decode("utf-8")
                except UnicodeDecodeError:
                    raise ApiError(422, "This record contains binary data and cannot be displayed as text")
                self.json_response(200, {"key": keys[0], "value": value})
            elif self.command == "POST" and target.path == "/api/record":
                self.put_record()
            elif self.command == "GET" and not target.path.startswith("/api/"):
                self.serve_static(target.path)
            else:
                raise ApiError(404, "Route not found")
        except ApiError as exc:
            self.json_response(exc.status, {"error": str(exc)})
        except (UnicodeError, ValueError, RecursionError):
            self.json_response(400, {"error": "Malformed request"})

    do_GET = do_POST = handle_request

    def put_record(self):
        if self.headers.get_content_type() != "application/json":
            raise ApiError(415, "Send application/json")
        try:
            size = int(self.headers["Content-Length"])
        except (TypeError, ValueError):
            raise ApiError(411, "Content-Length required")
        if size < 0 or size > BODY_LIMIT:
            raise ApiError(413, "Request body too large")
        data = json.loads(self.rfile.read(size).decode("utf-8"))
        if not isinstance(data, dict):
            raise ApiError(400, "Expected a JSON object")
        key, value = data.get("key"), data.get("value")
        payload = field(key, "Key", KEY_LIMIT) + field(value, "Value", VALUE_LIMIT)
        self.server.engine("put-stdio", payload)
        self.json_response(200, {"key": key, "value": value})

    def serve_static(self, path):
        name = unquote(path, errors="strict").lstrip("/") or "index.html"
        if any(c in name for c in ("\\", ":", "\0")) or ".." in name.split("/"):
            raise ApiError(404, "File not found")
        asset = (STATIC / name).resolve()
        if not asset.is_relative_to(STATIC) or not asset.is_file():
            raise ApiError(404, "File not found")
        with asset.open("rb") as content:
            self.send_response(200)
            mime = mimetypes.guess_type(asset.name)[0] or "application/octet-stream"
            self.send_header("Content-Type", mime)
            self.send_header("Content-Length", str(asset.stat().st_size))
            self.send_header("X-Content-Type-Options", "nosniff")
            self.end_headers()
            shutil.copyfileobj(content, self.wfile)

    def log_message(self, fmt, *args):
        # Keys can contain sensitive data, so omit the request URL from access logs.
        if fmt.startswith('"%s"') and len(args) >= 2:
            print(f"{self.command} {args[1]}", file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--db", type=Path, default=ROOT / "studio-data")
    args = parser.parse_args()
    if not ENGINE.is_file():
        parser.error("krypton.exe must be next to serve.py")
    args.db.mkdir(parents=True, exist_ok=True)
    with Console(args.port, args.db.resolve()) as server:
        print(f"Krypton-KV console: http://127.0.0.1:{server.server_port}/", flush=True)
        print(f"Database: {server.database}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
