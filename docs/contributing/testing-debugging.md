# Testing and Debugging

CrossPoint runs on real hardware, so debugging usually combines local build checks and on-device logs.

## Local checks

Make sure `clang-format` 21+ is installed and available in `PATH` before running the formatting step.
If needed, see [Getting Started](./getting-started.md).

```sh
./bin/clang-format-fix
pio check --fail-on-defect low --fail-on-defect medium --fail-on-defect high
pio run
```

## Flash and monitor

Flash firmware:

```sh
pio run --target upload
```

Open serial monitor:

```sh
pio device monitor
```

Optional enhanced monitor:

```sh
python3 -m pip install pyserial colorama matplotlib
python3 scripts/debugging_monitor.py
```

## Serial console

Development builds (`pio run -e default`, or any environment that sets
`CROSSPOINT_SERIAL_TEST_HOOKS` in `platformio.ini`) take commands over the USB serial
port, so a script can press buttons, open books, restart and take screenshots. Release
builds keep only `SCREENSHOT` and ignore the rest. Sticky is not reachable this way: its
USB port goes through a UART bridge.

Send one line per command, `CMD:<NAME> ...`, and wait for its reply before the next one.
In `debugging_monitor.py`, type the command without `CMD:`. The commands and their
arguments are listed in `src/util/SerialCommand.h`.

- Most commands answer `CMD_OK <NAME> ...` or `CMD_ERR <NAME> <reason>`. When the reason
  starts with `busy`, retry for a few seconds; it can also mean that there is no such page
  or no EPUB in front.
- `BTN CONFIRM` presses a key the way a finger does: it passes debounce, hold timing and the
  user's button mapping. `:LONG` holds it for 1.1 seconds, `:350` for 350 ms, and `:DOUBLE`
  presses it twice. `CMD_OK` means that the press is queued, not that the screen has changed.
  A board whose own keys use the SDK's button hook (LilyGo T5S3) answers `not supported`.
- `IDLE` answers late: `CMD_OK IDLE <ms>` once the input so far is handled and its frame is
  drawn, or `CMD_ERR IDLE timeout <reason>`. Send it after `BTN`, `KEY`, `TAP` or `TURN`, before
  you check anything. `CMD_ERR IDLE press dropped` means that a press never got through,
  for example because someone held the real key.
- `STATE` answers `key=value` fields. Ignore keys you do not know. `book` is always last and
  runs to the end of the line, because a path can contain spaces. `page` and `pages` appear
  only with a book in front; in an EPUB they count within the chapter `spine`. `STATE` waits
  for a frame in progress.
- `OPEN` answers when opening starts; check `STATE` afterwards. `HOME` answers once Home is
  shown, or fails after 10 seconds. Leaving a network screen can restart the device instead,
  and then no `HOME` reply comes.
- `SCREENSHOT` sends `SCREENSHOT_START:<bytes>:<width>:<height>`, the raw framebuffer in the
  panel's own orientation, then `SCREENSHOT_END`.
  If the transfer stalls, fewer bytes arrive, then `SCREENSHOT_ERROR:<reason>` if the host
  still reads. Use a read timeout.
- `KEY`, `TAP` and `LIGHT` answer `KEY_OK`, `TAP_ERR` and so on. `KEY` clicks at once.
- `WIFI:<ssid>:<password>` joins the network, starts the web server and reports only in the
  log. The SSID ends at the first `:`, and the join gives up after 30 seconds.

## Useful bug report contents

- Firmware version and build environment
- Exact steps to reproduce
- Expected vs actual behavior
- Serial logs from boot through failure
- Whether issue reproduces after clearing `.crosspoint/` cache on SD card

## Common troubleshooting references

- [User Guide troubleshooting section](../../USER_GUIDE.md#7-troubleshooting-issues--escaping-bootloop)
- [Webserver troubleshooting](../troubleshooting.md)
