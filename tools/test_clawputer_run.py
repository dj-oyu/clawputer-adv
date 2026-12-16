import io
import json
import unittest
from types import SimpleNamespace

import clawputer_run as cli


def record(tag, **fields):
    return b"CPJSON:" + json.dumps(dict(tag=tag, **fields)).encode() + b"\n"


def idle(**overrides):
    return dict(dict(applied=True, safety=True, screen="home", qjs=0, tls=False,
                     notes_shelf=False, wifi_menu=False, endpoint_text=False), **overrides)


class Fake:
    def __init__(self, lines):
        self.lines = iter(lines)
        self.sent = []

    def write(self, packet):
        self.sent.append(packet)
        return len(packet)

    def read_until(self, _separator, _size):
        return next(self.lines, b"")


class TrialTests(unittest.TestCase):
    def test_source_bom_and_limit(self):
        file = lambda data: SimpleNamespace(open=lambda _: io.BytesIO(data))
        self.assertEqual(cli.read_source(file(b"\xef\xbb\xbf" + b"a"*4095)), b"a"*4095)
        for data in (b"", b"\0", b"a"*4096, b"\xff"):
            with self.subTest(data=data[:10]), self.assertRaises(ValueError):
                cli.read_source(file(data))

    def test_utf8_and_split_reply(self):
        reply = record("EVAL_B64", ok=True, output="ok")
        port = Fake([b"boot log\n", b"CPJSON:42\n", record("state", **idle()),
                     record("WATCH_NOTIFY"), reply[:12], reply[12:]])
        self.assertEqual(cli.run(port, "雪".encode(), 1)["output"], "ok")
        self.assertEqual(port.sent, [b"\nSTATE\n", b"EVAL_B64 6Zuq\n"])

    def test_busy_does_not_send(self):
        for overrides in (dict(qjs=2), dict(tls=True), dict(screen="epub"),
                          dict(notes_shelf=True), dict(safety=False)):
            port = Fake([record("state", **idle(**overrides))])
            with self.assertRaises(ValueError):
                cli.run(port, b"1", 1)
            self.assertEqual(port.sent, [b"\nSTATE\n"])

    def test_error_returned_without_retry(self):
        port = Fake([record("state", **idle()), record("EVAL_B64", ok=False)])
        self.assertFalse(cli.run(port, b"const =", 1)["ok"])
        self.assertEqual(len(port.sent), 2)


if __name__ == "__main__":
    unittest.main()
