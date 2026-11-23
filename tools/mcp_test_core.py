import json
import os
import platform
import sys
import time
from typing import Any

SERVER_VERSION = "1.0.0"
PROTOCOL_VERSION = "2025-06-18"


class RpcError(Exception):
    def __init__(self, code: int, message: str):
        super().__init__(message)
        self.code = code
        self.message = message


def _object_schema(properties: dict[str, Any], required: list[str] | None = None) -> dict[str, Any]:
    schema: dict[str, Any] = {"type": "object", "properties": properties}
    if required:
        schema["required"] = required
    schema["additionalProperties"] = False
    return schema


TOOLS = [
    {
        "name": "benben_test_echo",
        "description": "Echo the supplied text and verify basic MCP string arguments.",
        "inputSchema": _object_schema(
            {
                "text": {
                    "type": "string",
                    "description": "Text to echo back.",
                }
            },
            ["text"],
        ),
    },
    {
        "name": "benben_test_add",
        "description": "Add two numbers and verify numeric MCP arguments.",
        "inputSchema": _object_schema(
            {
                "a": {"type": "number", "description": "First number."},
                "b": {"type": "number", "description": "Second number."},
            },
            ["a", "b"],
        ),
    },
    {
        "name": "benben_test_info",
        "description": "Return server transport, process, cwd, Python and time information.",
        "inputSchema": _object_schema({}),
    },
    {
        "name": "benben_test_env",
        "description": "Return one environment variable from the MCP server process.",
        "inputSchema": _object_schema(
            {
                "name": {
                    "type": "string",
                    "description": "Environment variable name.",
                }
            },
            ["name"],
        ),
    },
    {
        "name": "benben_test_fail",
        "description": "Return an intentional MCP tool error for error-path testing.",
        "inputSchema": _object_schema(
            {
                "message": {
                    "type": "string",
                    "description": "Error message.",
                }
            }
        ),
    },
]

TOOL_MAP = {tool["name"]: tool for tool in TOOLS}


def _content(text: str, is_error: bool = False) -> dict[str, Any]:
    result: dict[str, Any] = {
        "content": [{"type": "text", "text": text}],
    }
    if is_error:
        result["isError"] = True
    return result


def _require_string(arguments: dict[str, Any], name: str) -> str:
    value = arguments.get(name)
    if not isinstance(value, str):
        raise ValueError(f"{name} must be a string")
    return value


def _require_number(arguments: dict[str, Any], name: str) -> float:
    value = arguments.get(name)
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{name} must be a number")
    return float(value)


def _call_tool(name: str, arguments: dict[str, Any], transport: str) -> dict[str, Any]:
    if name not in TOOL_MAP:
        raise RpcError(-32602, f"unknown tool: {name}")
    try:
        if name == "benben_test_echo":
            return _content("echo:" + _require_string(arguments, "text"))
        if name == "benben_test_add":
            a = _require_number(arguments, "a")
            b = _require_number(arguments, "b")
            total = a + b
            if total.is_integer():
                text = f"{a:g} + {b:g} = {int(total)}"
            else:
                text = f"{a:g} + {b:g} = {total:g}"
            return _content(text)
        if name == "benben_test_info":
            info = {
                "server": f"benben-test-{transport}",
                "transport": transport,
                "pid": os.getpid(),
                "cwd": os.getcwd(),
                "python": platform.python_version(),
                "executable": sys.executable,
                "time": time.strftime("%Y-%m-%d %H:%M:%S"),
                "BENBEN_MCP_TEST": os.environ.get("BENBEN_MCP_TEST", ""),
            }
            return _content(json.dumps(info, ensure_ascii=False, indent=2))
        if name == "benben_test_env":
            env_name = arguments.get("name") or "BENBEN_MCP_TEST"
            if not isinstance(env_name, str):
                raise ValueError("name must be a string")
            value = os.environ.get(env_name)
            return _content(f"{env_name}={value if value is not None else '(not set)'}")
        if name == "benben_test_fail":
            message = arguments.get("message") or "intentional MCP test failure"
            if not isinstance(message, str):
                raise ValueError("message must be a string")
            return _content(message, is_error=True)
    except ValueError as error:
        return _content(str(error), is_error=True)
    raise RpcError(-32602, f"unknown tool: {name}")


def dispatch(method: str, params: dict[str, Any], transport: str) -> dict[str, Any]:
    if method == "initialize":
        requested = params.get("protocolVersion")
        version = requested if isinstance(requested, str) and requested else PROTOCOL_VERSION
        return {
            "protocolVersion": version,
            "capabilities": {"tools": {}},
            "serverInfo": {
                "name": f"benben-test-{transport}",
                "version": SERVER_VERSION,
            },
        }
    if method == "ping":
        return {}
    if method == "tools/list":
        return {"tools": TOOLS}
    if method == "tools/call":
        name = params.get("name")
        if not isinstance(name, str):
            raise RpcError(-32602, "tools/call requires a string name")
        arguments = params.get("arguments")
        if arguments is None:
            arguments = {}
        if not isinstance(arguments, dict):
            raise RpcError(-32602, "tools/call arguments must be an object")
        return _call_tool(name, arguments, transport)
    raise RpcError(-32601, f"method not found: {method}")


def handle_message(message: Any, transport: str) -> dict[str, Any] | None:
    if not isinstance(message, dict):
        return {
            "jsonrpc": "2.0",
            "id": None,
            "error": {"code": -32600, "message": "invalid request"},
        }
    method = message.get("method")
    if not isinstance(method, str):
        response_id = message.get("id")
        return {
            "jsonrpc": "2.0",
            "id": response_id,
            "error": {"code": -32600, "message": "method must be a string"},
        }
    response_id = message.get("id")
    params = message.get("params")
    if params is None:
        params = {}
    if not isinstance(params, dict):
        params = {}
    if method.startswith("notifications/") and response_id is None:
        return None
    try:
        result = dispatch(method, params, transport)
    except RpcError as error:
        if response_id is None:
            return None
        return {
            "jsonrpc": "2.0",
            "id": response_id,
            "error": {"code": error.code, "message": error.message},
        }
    if response_id is None:
        return None
    return {"jsonrpc": "2.0", "id": response_id, "result": result}


def dump_message(message: Any) -> str:
    return json.dumps(message, ensure_ascii=False, separators=(",", ":"))


def run_self_test() -> int:
    initialize = handle_message(
        {
            "jsonrpc": "2.0",
            "id": 1,
            "method": "initialize",
            "params": {"protocolVersion": PROTOCOL_VERSION},
        },
        "self-test",
    )
    assert initialize is not None
    assert initialize["result"]["serverInfo"]["name"] == "benben-test-self-test"

    tools = handle_message({"jsonrpc": "2.0", "id": 2, "method": "tools/list"}, "self-test")
    assert tools is not None
    assert len(tools["result"]["tools"]) == len(TOOLS)

    echo = handle_message(
        {
            "jsonrpc": "2.0",
            "id": 3,
            "method": "tools/call",
            "params": {
                "name": "benben_test_echo",
                "arguments": {"text": "hello"},
            },
        },
        "self-test",
    )
    assert echo is not None
    assert echo["result"]["content"][0]["text"] == "echo:hello"

    add = handle_message(
        {
            "jsonrpc": "2.0",
            "id": 4,
            "method": "tools/call",
            "params": {
                "name": "benben_test_add",
                "arguments": {"a": 2, "b": 3},
            },
        },
        "self-test",
    )
    assert add is not None
    assert add["result"]["content"][0]["text"] == "2 + 3 = 5"

    info = handle_message(
        {
            "jsonrpc": "2.0",
            "id": 5,
            "method": "tools/call",
            "params": {"name": "benben_test_info", "arguments": {}},
        },
        "self-test",
    )
    assert info is not None
    assert '"transport": "self-test"' in info["result"]["content"][0]["text"]

    failure = handle_message(
        {
            "jsonrpc": "2.0",
            "id": 6,
            "method": "tools/call",
            "params": {
                "name": "benben_test_fail",
                "arguments": {"message": "expected failure"},
            },
        },
        "self-test",
    )
    assert failure is not None
    assert failure["result"]["isError"] is True

    print(json.dumps({"ok": True, "tools": len(TOOLS)}, ensure_ascii=False))
    return 0


def main() -> int:
    if "--self-test" in sys.argv[1:]:
        return run_self_test()
    print("usage: mcp_test_core.py --self-test", file=sys.stderr)
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
