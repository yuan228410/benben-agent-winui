import argparse
import json
import sys
import threading
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from queue import Empty, Queue
from urllib.parse import parse_qs, urlparse
from urllib.request import Request, urlopen

from mcp_test_core import dump_message, handle_message


class McpSseServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, address, handler, bind_and_activate=True):
        super().__init__(address, handler, bind_and_activate)
        self.sessions: dict[str, Queue[str]] = {}
        self.session_lock = threading.Lock()

    def add_session(self, session_id: str) -> Queue[str]:
        queue: Queue[str] = Queue()
        with self.session_lock:
            self.sessions[session_id] = queue
        return queue

    def get_session(self, session_id: str) -> Queue[str] | None:
        with self.session_lock:
            return self.sessions.get(session_id)

    def remove_session(self, session_id: str) -> None:
        with self.session_lock:
            self.sessions.pop(session_id, None)


class McpSseHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "BenbenMcpTestSse/1.0"

    def log_message(self, fmt: str, *args: object) -> None:
        sys.stderr.write("mcp-sse: " + (fmt % args) + "\n")
        sys.stderr.flush()

    def _server(self) -> McpSseServer:
        return self.server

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

    def _write_sse(self, block: str) -> None:
        self.wfile.write(block.encode("utf-8"))
        self.wfile.flush()

    def do_GET(self) -> None:
        parsed = urlparse(self.path)
        if parsed.path == "/health":
            self._send_json(200, {"ok": True, "server": "benben-test-sse"})
            return
        if parsed.path != "/sse":
            self._send_json(404, {"error": "not found"})
            return
        session_id = uuid.uuid4().hex
        queue = self._server().add_session(session_id)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Connection", "keep-alive")
        self.end_headers()
        try:
            self._write_sse(
                f"event: endpoint\ndata: /messages?sessionId={session_id}\n\n"
            )
            while True:
                try:
                    payload = queue.get(timeout=15)
                except Empty:
                    self._write_sse(": ping\n\n")
                    continue
                if payload is None:
                    break
                self._write_sse(f"data: {payload}\n\n")
        except (BrokenPipeError, ConnectionResetError, OSError):
            pass
        finally:
            self._server().remove_session(session_id)

    def do_POST(self) -> None:
        parsed = urlparse(self.path)
        if parsed.path != "/messages":
            self._send_json(404, {"error": "not found"})
            return
        session_id = parse_qs(parsed.query).get("sessionId", [""])[0]
        queue = self._server().get_session(session_id)
        if queue is None:
            self._send_json(404, {"error": "unknown SSE session"})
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
            self._send_empty(202)
            queue.put(
                dump_message(
                    {
                        "jsonrpc": "2.0",
                        "id": None,
                        "error": {"code": -32700, "message": f"parse error: {error}"},
                    }
                )
            )
            return
        response = handle_message(message, "sse")
        if response is not None:
            queue.put(dump_message(response))
        self._send_empty(202)


def _read_event(stream) -> tuple[str, str] | None:
    event = ""
    data: list[str] = []
    while True:
        raw = stream.readline()
        if not raw:
            return None
        line = raw.decode("utf-8", errors="replace").rstrip("\r\n")
        if line == "":
            if data:
                return event, "\n".join(data)
            event = ""
            continue
        if line.startswith(":"):
            continue
        field, _, value = line.partition(":")
        if value.startswith(" "):
            value = value[1:]
        if field == "event":
            event = value
        elif field == "data":
            data.append(value)


def _post(url: str, message: object) -> None:
    data = dump_message(message).encode("utf-8")
    request = Request(
        url,
        data=data,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urlopen(request, timeout=5) as response:
        response.read()


def run_self_test() -> int:
    server = McpSseServer(("127.0.0.1", 0), McpSseHandler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    port = server.server_address[1]
    stream = None
    try:
        stream = urlopen(f"http://127.0.0.1:{port}/sse", timeout=5)
        endpoint_event = _read_event(stream)
        assert endpoint_event is not None
        assert endpoint_event[0] == "endpoint"
        endpoint = f"http://127.0.0.1:{port}{endpoint_event[1]}"

        _post(
            endpoint,
            {
                "jsonrpc": "2.0",
                "id": 1,
                "method": "initialize",
                "params": {"protocolVersion": "2025-06-18"},
            },
        )
        initialize = _read_event(stream)
        assert initialize is not None
        payload = json.loads(initialize[1])
        assert payload["result"]["serverInfo"]["name"] == "benben-test-sse"

        _post(endpoint, {"jsonrpc": "2.0", "id": 2, "method": "tools/list"})
        tools = _read_event(stream)
        assert tools is not None
        payload = json.loads(tools[1])
        assert len(payload["result"]["tools"]) == 5

        _post(
            endpoint,
            {
                "jsonrpc": "2.0",
                "id": 3,
                "method": "tools/call",
                "params": {
                    "name": "benben_test_echo",
                    "arguments": {"text": "sse"},
                },
            },
        )
        echo = _read_event(stream)
        assert echo is not None
        payload = json.loads(echo[1])
        assert payload["result"]["content"][0]["text"] == "echo:sse"

        print(json.dumps({"ok": True, "transport": "sse", "port": port}))
        return 0
    finally:
        if stream is not None:
            stream.close()
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)


def main() -> int:
    parser = argparse.ArgumentParser(description="Benben MCP SSE test server")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8766)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        return run_self_test()
    server = McpSseServer((args.host, args.port), McpSseHandler)
    port = server.server_address[1]
    print(f"MCP SSE test server: http://{args.host}:{port}/sse", file=sys.stderr)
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
