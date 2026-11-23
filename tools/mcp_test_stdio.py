import json
import sys

from mcp_test_core import dump_message, handle_message, run_self_test


def _configure_streams() -> None:
    sys.stdin.reconfigure(encoding="utf-8", errors="replace", newline="\n")
    sys.stdout.reconfigure(encoding="utf-8", newline="\n")
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")


def _write(message: object) -> None:
    sys.stdout.write(dump_message(message) + "\n")
    sys.stdout.flush()


def main() -> int:
    if "--self-test" in sys.argv[1:]:
        return run_self_test()
    _configure_streams()
    for raw_line in sys.stdin:
        line = raw_line.strip()
        if not line:
            continue
        try:
            message = json.loads(line)
        except json.JSONDecodeError as error:
            _write(
                {
                    "jsonrpc": "2.0",
                    "id": None,
                    "error": {"code": -32700, "message": f"parse error: {error.msg}"},
                }
            )
            continue
        response = handle_message(message, "stdio")
        if response is not None:
            _write(response)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
