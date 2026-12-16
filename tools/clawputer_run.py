"""Run a local JavaScript file on a USB-connected Clawputer ADV."""
import argparse
import base64
import json
from pathlib import Path
import sys
import time

MAX_SOURCE_BYTES = 4095


def read_source(path):
    with path.open("rb") as source:
        data = source.read(MAX_SOURCE_BYTES + 4)
    if data.startswith(b"\xef\xbb\xbf"):
        data = data[3:]
    if not data or len(data) > MAX_SOURCE_BYTES or b"\0" in data:
        raise ValueError(f"Expected 1–{MAX_SOURCE_BYTES} UTF-8 bytes without NUL")
    data.decode("utf-8")
    return data


def exchange(port, command, tag, timeout):
    packet = command + b"\n"
    if port.write(packet) != len(packet):
        raise OSError("Incomplete serial write")
    limit = time.monotonic() + timeout
    pending = bytearray()
    while time.monotonic() < limit:
        fragment = port.read_until(b"\n", 8192)
        if not fragment:
            continue
        pending.extend(fragment)
        if len(pending) > 8192:
            raise OSError("Unexpectedly long serial response; closed connection")
        if not pending.endswith(b"\n"):
            continue
        line = bytes(pending)
        pending.clear()
        if not line.startswith(b"CPJSON:"):
            continue
        try:
            record = json.loads(line[7:])
        except (ValueError, UnicodeError):
            continue
        if isinstance(record, dict) and record.get("tag") == tag:
            return record
    raise TimeoutError(f"No {tag} response; execution may have occurred; not retried")


def run(port, data, timeout):
    state = exchange(port, b"\nSTATE", "state", min(timeout, 5))
    if (
        state.get("applied") is not True
        or state.get("safety") is not True
        or state.get("screen") not in ("home", "note")
        or state.get("qjs") != 0
        or state.get("tls") is not False
        or state.get("notes_shelf") is not False
        or state.get("wifi_menu") is not False
        or state.get("endpoint_text") is not False
    ):
        raise ValueError("Device is not idle in HOME/Notes; no script was sent")
    return exchange(port, b"EVAL_B64 " + base64.b64encode(data), "EVAL_B64", timeout)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", type=Path, help="local UTF-8 JavaScript file")
    parser.add_argument("--port", required=True, help="e.g. COM3")
    parser.add_argument("--timeout", type=int, default=8, choices=range(1, 61),
                        metavar="SECONDS")
    args = parser.parse_args()
    try:
        data = read_source(args.file)
        import serial  # pyserial; no dependency for --help
        port = serial.Serial(port=None, baudrate=115200, timeout=0.15, write_timeout=2)
        port.dtr = False
        port.rts = False
        port.port = args.port
        with port:
            port.reset_input_buffer()
            result = run(port, data, args.timeout)
        if result.get("stdout"):
            print(result["stdout"].rstrip("\n"))
        if result.get("applied") is not True or result.get("ok") is not True:
            print(result.get("output") or "Evaluation failed", file=sys.stderr)
            return 1
        print(result.get("output", ""))
        return 0
    except (ImportError, OSError, ValueError) as exc:
        print(f"Clawputer: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
