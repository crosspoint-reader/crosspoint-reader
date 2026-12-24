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

Development builds (`pio run -e default`, or another environment without `gh_release`
in its name) take commands over the USB serial port, so a script can press buttons,
open books, restart and take screenshots. Release builds keep only `SCREENSHOT` and
ignore the rest. Send one line per command, `CMD:<NAME> ...`; it is answered with
`CMD_OK <NAME> ...` or `CMD_ERR <NAME> <reason>`. The grammar is in
`src/util/SerialCommand.h`. The input hooks `KEY`, `TAP`, `LIGHT` and
`WIFI:<ssid>:<password>` are parsed in `src/SerialConsole.cpp`. `KEY`, `TAP` and
`LIGHT` answer `KEY_OK`, `TAP_ERR` and so on. `WIFI` joins the network, starts the
web server and reports only in the log; the SSID ends at the first `:`, and the join
gives up after 30 seconds.

## Useful bug report contents

- Firmware version and build environment
- Exact steps to reproduce
- Expected vs actual behavior
- Serial logs from boot through failure
- Whether issue reproduces after clearing `.crosspoint/` cache on SD card

## Common troubleshooting references

- [User Guide troubleshooting section](../../USER_GUIDE.md#7-troubleshooting-issues--escaping-bootloop)
- [Webserver troubleshooting](../troubleshooting.md)
