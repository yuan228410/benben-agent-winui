import argparse
import json
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse
from urllib.request import Request, urlopen

from mcp_test_core import dump_message, handle_message


class McpHttpServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


class McpHttpHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "BenbenMcpTestHttp/1.0"

    def log_message(self, fmt: str, *args: object) -> None:
        sys.stderr.write("mcp-http: " + (fmt % args) + "\n")
        sys.stderr.flush()

    def _send_json(self, status: int, payload: object) -> None:
        body = dump_message(payload).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _send_empty(self, status: int) -> None:
        self.send_response(status)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_GET(self) -> None:
        path = urlparse(self.path).path
        if path == "/health":
            self._send_json(200, {"ok": True, "server": "benben-test-http"})
            return
        self._send_json(404, {"error": "not found"})

    def do_POST(self) -> None:
        path = urlparse(self.path).path
        if path != "/mcp":
            self._send_json(404, {"error": "not found"})
            return
        try:
            length = int(self.headers.get("Content-Length", "0"))
        except ValueError:
            self._send_json(400, {"error": "invalid content length"})
            return
        if length <= 0 or length > 8 * 1024 * 1024:
            self._send_json(400, {"error": "invalid body size"})
            return
        raw = self.rfile.read(length)
        try:
            message = json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as error:
            self._send_json(
                200,
                {
                    "jsonrpc": "2.0",
                    "id": None,
                    "error": {"code": -32700, "message": f"parse error: {error}"},
                },
            )
            return
        response = handle_message(message, "http")
        if response is None:
            self._send_empty(202)
            return
        self._send_json(200, response)


def _post(url: str, message: object) -> dict:
    data = dump_message(message).encode("utf-8")
    request = Request(
        url,
        data=data,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urlopen(request, timeout=5) as response:
        raw = response.read()
    if not raw:
        return {}
    return json.loads(raw.decode("utf-8"))


def run_self_test() -> int:
    server = McpHttpServer(("127.0.0.1", 0), McpHttpHandler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    port = server.server_address[1]
    url = f"http://127.0.0.1:{port}/mcp"
    try:
        initialize = _post(
            url,
            {
                "jsonrpc": "2.0",
                "id": 1,
                "method": "initialize",
                "params": {"protocolVersion": "2025-06-18"},
            },
        )
        assert initialize["result"]["serverInfo"]["name"] == "benben-test-http"
        tools = _post(url, {"jsonrpc": "2.0", "id": 2, "method": "tools/list"})
        assert len(tools["result"]["tools"]) == 5
        echo = _post(
            url,
            {
                "jsonrpc": "2.0",
                "id": 3,
                "method": "tools/call",
                "params": {
                    "name": "benben_test_echo",
                    "arguments": {"text": "http"},
                },
            },
        )
        assert echo["result"]["content"][0]["text"] == "echo:http"
        print(json.dumps({"ok": True, "transport": "http", "port": port}))
        return 0
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)


def main() -> int:
    parser = argparse.ArgumentParser(description="Benben MCP HTTP test server")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return run_self_test()
    server = McpHttpServer((args.host, args.port), McpHttpHandler)
    port = server.server_address[1]
    print(f"MCP HTTP test server: http://{args.host}:{port}/mcp", file=sys.stderr)
    print("Press Ctrl+C to stop.", file=sys.stderr)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
