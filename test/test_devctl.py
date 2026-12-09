"""scripts/devctl.py against a scripted port: reconnects, reply matching and reply timeouts."""

import contextlib
import importlib.util
import io
from pathlib import Path
import sys
import time
import types
import unittest
from unittest.mock import patch


class SerialException(OSError):
    pass


# devctl uses only these names of pyserial, which the test runners need not have. The stand-in is in
# sys.modules only while devctl is loaded; devctl keeps its own reference to it.
serial = types.ModuleType("serial")
serial.SerialException = SerialException
_previous_serial = sys.modules.get("serial")
sys.modules["serial"] = serial
try:
    spec = importlib.util.spec_from_file_location(
        "devctl", Path(__file__).resolve().parents[1] / "scripts/devctl.py"
    )
    devctl = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(devctl)
finally:
    if _previous_serial is None:
        del sys.modules["serial"]
    else:
        sys.modules["serial"] = _previous_serial


class FakePort:
    """Bytes arrive at their scheduled time. `replies` maps a written line to (bytes, delay)."""

    def __init__(self, replies=None, fail_writes=0, fail_reads=0, fail_next_read=False, fail_after_bytes=None,
                 fail_open_write=False):
        self.replies = replies or {}
        self.fail_writes = fail_writes  # commands whose write raises, as on a port that went away
        self.fail_reads = fail_reads  # reads after a command that raise, likewise
        self.fail_next_read = fail_next_read  # the very next read raises
        self.fail_after_bytes = fail_after_bytes  # a read raises once this many bytes went out
        self.fail_open_write = fail_open_write  # the "\r\n" written on opening raises
        self.delivered = 0
        self.incoming = []  # (time, bytes)
        self.written = []
        self.is_open = True
        self.rts = self.dtr = True

    def arrive(self, data, after=0.0):
        self.incoming.append((time.time() + after, data))

    def _due(self):
        now = time.time()
        data = b"".join(data for at, data in self.incoming if at <= now)
        self.incoming = [(at, data) for at, data in self.incoming if at > now]
        return now, data

    @property
    def in_waiting(self):
        return sum(len(data) for at, data in self.incoming if at <= time.time())

    def reset_input_buffer(self):
        self._due()

    def read(self, size):
        failing = self.fail_next_read or (self.fail_reads and len(self.written) > 1)
        if self.fail_after_bytes is not None and self.delivered >= self.fail_after_bytes:
            self.fail_after_bytes = None
            failing = True
        if failing:
            if self.fail_next_read:
                self.fail_next_read = False
            elif self.fail_reads and len(self.written) > 1:
                self.fail_reads -= 1
            raise SerialException("read failed: device reports readiness to read but returned no data")
        now, data = self._due()
        if len(data) > size:
            self.incoming.insert(0, (now, data[size:]))
        elif not data:
            time.sleep(0.005)
        self.delivered += min(len(data), size)
        return data[:size]

    def write(self, data):
        if data == b"\r\n" and self.fail_open_write:
            self.fail_open_write = False
            raise SerialException("write failed: [Errno 5] Input/output error")
        if data != b"\r\n" and self.fail_writes:
            self.fail_writes -= 1
            raise SerialException("write failed: [Errno 5] Input/output error")
        self.written.append(data)
        if data in self.replies:
            reply = self.replies[data]
            if isinstance(reply, list):  # one per write, the last one kept
                reply = reply.pop(0) if len(reply) > 1 else reply[0]
            self.arrive(*reply)
        return len(data)

    def close(self):
        self.is_open = False


def open_device(*ports):
    queue = list(ports)
    serial.Serial = lambda *args, **kwargs: queue.pop(0)
    return devctl.Device("/dev/fake")


def run(device, steps, rotate=0):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        ok = devctl.run(device, steps, rotate=rotate, keep_going=True)
    return ok, out.getvalue()


class DevctlTest(unittest.TestCase):
    def test_a_failed_write_reopens_the_port_and_is_not_sent_again(self):
        old = FakePort(fail_writes=1)
        new = FakePort(replies={b"CMD:HELP\n": (b"HELP: BTN ACT STATE IDLE SCREENSHOT HELP\n", 0)})
        device = open_device(old, new)
        ok, out = run(device, ["cmd:ACT:HOME", "cmd:HELP"])
        self.assertFalse(ok)
        self.assertIn("DELIVERY UNCERTAIN: CMD:ACT:HOME", out)
        self.assertIn("HELP: BTN", out)
        self.assertEqual(new.written, [b"\r\n", b"CMD:HELP\n"], "ACT:HOME is not sent again")

    @patch.object(devctl, "REPLY_TIMEOUT_S", 0.5)
    def test_a_port_lost_while_waiting_fails_the_step_and_the_run_goes_on(self):
        old = FakePort(fail_reads=1)
        new = FakePort(replies={b"CMD:HELP\n": (b"HELP: BTN ACT STATE IDLE SCREENSHOT HELP\n", 0)})
        device = open_device(old, new)
        ok, out = run(device, ["state", "cmd:HELP"])
        self.assertFalse(ok)
        self.assertIn("NO REPLY to STATE: the port was reopened", out)
        self.assertIn("HELP: BTN", out)
        self.assertNotIn("OUT OF STEP", out)

    def test_a_reply_to_another_command_is_skipped(self):
        late = b"IDLE:1234\nI (500) a log line\n"
        port = FakePort(replies={b"CMD:ACT:HOME\n": (late + b"ACT_OK\n", 0)})
        device = open_device(port)
        self.assertEqual(device.command("ACT:HOME"), "ACT_OK")

    def test_cmd_error_answers_any_command(self):
        port = FakePort(replies={b"CMD:NOPE\n": (b"CMD_ERROR:unknown command NOPE\n", 0)})
        device = open_device(port)
        self.assertEqual(device.command("NOPE"), "CMD_ERROR:unknown command NOPE")

    def test_a_command_with_spaces_around_it_gets_its_reply(self):
        port = FakePort(replies={b"CMD: STATE \n": (b"STATE: activity=Home\n", 0)})
        device = open_device(port)
        self.assertEqual(device.command(" STATE "), "STATE: activity=Home")

    # The bench commands write their name with a space (KEY NEXT) and answer a bare KEY_OK, or KEY_ERR for a failure.
    def test_a_bench_command_gets_its_reply_and_err_fails_it(self):
        port = FakePort(replies={b"CMD:KEY NEXT\n": (b"KEY_OK\n", 0), b"CMD:TAP 0.5 0.5\n": (b"TAP_ERR\n", 0)})
        device = open_device(port)
        ok, out = run(device, ["cmd:KEY NEXT", "cmd:TAP 0.5 0.5"])
        self.assertFalse(ok)
        self.assertIn("KEY_OK", out)
        self.assertIn("TAP_ERR", out)
        self.assertNotIn("OUT OF STEP", out)
        self.assertTrue(devctl.is_failure("TAP_ERR"))
        self.assertFalse(devctl.is_failure("TAP_OK"))

    # The reply comes, but late: long after any quiet wait. It must not pass for the next STATE's.
    @patch.object(devctl, "REPLY_TIMEOUT_S", 0.2)
    def test_a_reply_timeout_stops_the_run_even_with_keep_going(self):
        port = FakePort()
        device = open_device(port)
        port.arrive(b"STATE: activity=Old\n", after=1.5)
        ok, out = run(device, ["state", "state"])
        self.assertFalse(ok)
        self.assertIn("OUT OF STEP: no reply to CMD:STATE within 0.2 s", out)
        self.assertEqual(port.written, [b"\r\n", b"CMD:STATE\n"], "the second STATE is not sent")

    def test_a_busy_idle_stops_the_run(self):
        port = FakePort(replies={b"CMD:IDLE\n": (b"IDLE_ERROR:busy\n", 0)})
        device = open_device(port)
        ok, out = run(device, ["idle", "state"])
        self.assertFalse(ok)
        self.assertIn("OUT OF STEP: CMD:IDLE answered IDLE_ERROR:busy", out)
        self.assertEqual(port.written, [b"\r\n", b"CMD:IDLE\n"])

    @patch.object(devctl, "FRAME_STALL_S", 0.2)
    def test_a_frame_cut_short_stops_the_run(self):
        frame = (b"SCREENSHOT_START:100:8:100\n" + bytes(40), 0)
        port = FakePort(replies={b"CMD:SCREENSHOT\n": frame})
        device = open_device(port)
        ok, out = run(device, ["shot:unused.png", "state"])
        self.assertFalse(ok)
        self.assertIn("OUT OF STEP: the frame stopped after 40 of 100 bytes", out)
        self.assertEqual(port.written, [b"\r\n", b"CMD:SCREENSHOT\n"])

    # Its size unreadable, the frame that follows cannot be skipped: the link is out of step.
    def test_a_frame_without_a_size_stops_the_run(self):
        port = FakePort(replies={b"CMD:SCREENSHOT\n": (b"SCREENSHOT_START:x:8:100\n" + bytes(100), 0)})
        device = open_device(port)
        ok, out = run(device, ["shot:unused.png", "state"])
        self.assertFalse(ok)
        self.assertIn("OUT OF STEP: 'SCREENSHOT_START:x:8:100' gives no frame size", out)
        self.assertEqual(port.written, [b"\r\n", b"CMD:SCREENSHOT\n"])

    # Steps that cannot be run as written fail on their own; --keep-going still runs the next.
    def test_a_step_that_does_not_parse_fails_and_the_run_goes_on(self):
        port = FakePort(replies={b"CMD:STATE\n": (b"STATE: activity=Home\n", 0)})
        device = open_device(port)
        # check: compiles its pattern only once a STATE has given it a field to match.
        ok, out = run(device, ["state", "check:activity=(", "wait:abc", "cmd:" + "A" * 300, "state"])
        self.assertFalse(ok)
        self.assertIn("missing ), unterminated subpattern", out)
        self.assertEqual(out.count("step failed:"), 3)
        self.assertEqual(port.written, [b"\r\n", b"CMD:STATE\n", b"CMD:STATE\n"])

    def test_a_held_press_waits_its_hold_on_top_of_the_default_idle(self):
        port = FakePort(replies={
            b"CMD:BTN:DOWN:10000\n": (b"BTN_OK\n", 0),
            b"CMD:IDLE:20000\n": (b"IDLE:10400\n", 0),
        })
        device = open_device(port)
        ok, out = run(device, ["btn:DOWN:10000"])
        self.assertTrue(ok, out)
        self.assertEqual(devctl.press_ms("BACK:LONG"), 1100)
        self.assertEqual(devctl.press_ms("POWER:DOUBLE"), 120)
        self.assertEqual(devctl.press_ms("CONFIRM"), 60)

    # The reopened port stays silent: the wait ends with the reopen, not at the reply deadline.
    @patch.object(devctl, "REPLY_TIMEOUT_S", 5)
    def test_a_reopen_ends_the_wait_for_a_reply_at_once(self):
        device = open_device(FakePort(fail_reads=1), FakePort())
        start = time.time()
        self.assertIsNone(device.command("STATE"))
        self.assertLess(time.time() - start, 3)

    @patch.object(devctl, "SCREENSHOT_START_S", 5)
    def test_a_reopen_ends_the_wait_for_a_frame_at_once(self):
        device = open_device(FakePort(fail_reads=1), FakePort())
        start = time.time()
        self.assertEqual(device.screenshot("unused.png", 0), "no reply: the port was reopened")
        self.assertLess(time.time() - start, 3)

    @patch.object(devctl, "SCREENSHOT_START_S", 1)
    def test_auto_rotation_without_an_orientation_fails_the_shot(self):
        port = FakePort(replies={b"CMD:STATE\n": (b"STATE_ERROR:reply too long\n", 0)})
        device = open_device(port)
        ok, out = run(device, ["shot:unused.png"], rotate="auto")
        self.assertFalse(ok)
        self.assertIn("SCREENSHOT FAILED: no orientation to turn it by", out)
        self.assertEqual(port.written, [b"\r\n", b"CMD:STATE\n"], "no frame is asked for")

    def test_an_error_word_in_a_reply_body_is_no_failure(self):
        state = b'STATE: activity=EpubReader title="NETWORK_ERROR and IDLE_TIMEOUT"\n'
        port = FakePort(replies={b"CMD:STATE\n": (state, 0)})
        device = open_device(port)
        ok, out = run(device, ["cmd:STATE"])
        self.assertTrue(ok, out)
        self.assertTrue(devctl.is_failure("IDLE_TIMEOUT:render"))
        self.assertTrue(devctl.is_failure("CMD_ERROR:unknown command X"))
        self.assertFalse(devctl.is_failure("IDLE:250"))

    def test_a_failed_state_leaves_no_fields_for_check(self):
        replies = [(b"STATE: activity=Home\n", 0), (b"STATE_ERROR:reply too long\n", 0)]
        port = FakePort(replies={b"CMD:STATE\n": replies})
        device = open_device(port)
        ok, out = run(device, ["state", "state", "check:activity=Home"])
        self.assertFalse(ok)
        self.assertIn("check activity=None ~ /Home/: FAILED", out)

    # send()'s drain finds the old port gone and reopens it; the command goes to the new port, whose
    # reply is the one to take.
    def test_a_reopen_before_the_write_still_takes_the_reply(self):
        old = FakePort(fail_next_read=True)
        new = FakePort(replies={b"CMD:STATE\n": (b"STATE: activity=Home\n", 0)})
        device = open_device(old, new)
        old.arrive(b"I (100) a log line\n")  # after the open, which drops what came before
        self.assertEqual(device.command("STATE"), "STATE: activity=Home")
        self.assertEqual(new.written, [b"\r\n", b"CMD:STATE\n"])

    # Opened, then the first write fails: that handle must be closed before the next try.
    def test_a_port_that_fails_while_opening_is_closed(self):
        first = FakePort(fail_open_write=True)
        second = FakePort()
        device = open_device(first, second)
        self.assertFalse(first.is_open)
        self.assertIs(device.ser, second)

    @patch.object(devctl, "FRAME_STALL_S", 5)
    def test_a_reopen_in_the_middle_of_a_frame_ends_it_at_once(self):
        head = b"SCREENSHOT_START:100:8:100\n"
        old = FakePort(replies={b"CMD:SCREENSHOT\n": (head + bytes(40), 0)}, fail_after_bytes=len(head) + 40)
        device = open_device(old, FakePort())
        start = time.monotonic()
        self.assertEqual(device.screenshot("unused.png", 0), "the port was reopened during the frame")
        self.assertLess(time.monotonic() - start, 3)

    def test_durations_must_be_finite_and_not_negative(self):
        port = FakePort(replies={b"CMD:STATE\n": (b"STATE: activity=Home\n", 0)})
        device = open_device(port)
        ok, out = run(device, ["wait:nan", "wait:-1", "expect:x:nan", "state"])
        self.assertFalse(ok)
        self.assertEqual(out.count("step failed:"), 3)
        self.assertIn("STATE: activity=Home", out)
        self.assertRaises(ValueError, devctl.seconds, "inf")

    def test_cmd_screenshot_reads_the_frame_off_the_line(self):
        frame = (b"SCREENSHOT_START:8:8:8\n" + bytes(8) + b"SCREENSHOT_END\n", 0)
        port = FakePort(replies={
            b"CMD:SCREENSHOT\n": frame,
            b"CMD:STATE\n": (b"STATE: activity=Home\n", 0),
        })
        device = open_device(port)
        ok, out = run(device, ["cmd:SCREENSHOT", "state"])
        self.assertTrue(ok, out)
        self.assertIn("frame read, not saved", out)

    @unittest.skipUnless(importlib.util.find_spec("PIL"), "needs Pillow")
    def test_a_screenshot_that_cannot_be_saved_fails_its_step(self):
        frame = (b"SCREENSHOT_START:8:8:8\n" + bytes(8) + b"SCREENSHOT_END\n", 0)
        port = FakePort(replies={
            b"CMD:SCREENSHOT\n": frame,
            b"CMD:STATE\n": (b"STATE: activity=Home\n", 0),
        })
        device = open_device(port)
        ok, out = run(device, ["shot:/nonexistent-folder/x.png", "state"])
        self.assertFalse(ok)
        self.assertIn("SCREENSHOT FAILED: cannot save /nonexistent-folder/x.png", out)
        self.assertIn("STATE: activity=Home", out)

    def test_only_ascii_digits_are_numbers(self):
        self.assertEqual(devctl.press_ms("DOWN:١٠٠٠"), 60)
        self.assertEqual(devctl.reply_timeout("IDLE:٣٠٠٠٠"), 15)
        head = "SCREENSHOT_START:١٠:8:10\n".encode()
        port = FakePort(replies={b"CMD:SCREENSHOT\n": (head + bytes(10), 0)})
        device = open_device(port)
        with self.assertRaisesRegex(devctl.OutOfStep, "gives no frame size"):
            device.screenshot("unused.png", 0)

    def test_the_idle_reply_timeout_follows_the_device_timeout(self):
        self.assertEqual(devctl.reply_timeout("IDLE"), 15)
        self.assertEqual(devctl.reply_timeout("IDLE:30000"), 35)
        self.assertEqual(devctl.reply_timeout(" IDLE:30000 "), 35)
        self.assertEqual(devctl.reply_timeout("IDLE:+30000"), 35)
        self.assertEqual(devctl.reply_timeout("IDLE:900000"), 605, "the device caps it at 600 s")
        self.assertEqual(devctl.reply_timeout("IDLE 30000"), 35, "the device ends a name at a space too")
        self.assertEqual(devctl.reply_timeout("STATE"), 20)

    # A step's text goes to the device as written, so the wait must come from that text: a
    # `cmd: IDLE:300` step waits the device's 300 ms and the margin, not the 20 ms of other commands.
    @patch.object(devctl, "REPLY_TIMEOUT_S", 0.02)
    @patch.object(devctl, "IDLE_MARGIN_S", 0.1)
    def test_a_cmd_idle_step_waits_as_long_as_the_device(self):
        port = FakePort()
        device = open_device(port)
        start = time.time()
        ok, out = run(device, ["cmd: IDLE:300"])
        self.assertFalse(ok)
        self.assertIn("OUT OF STEP: no reply to CMD: IDLE:300 within 0.4 s", out)
        self.assertGreaterEqual(time.time() - start, 0.4)


if __name__ == "__main__":
    unittest.main()
