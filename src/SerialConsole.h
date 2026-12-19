#pragma once

// USB serial control console: reads one "CMD:" line per call from the log
// serial and carries it out (grammar in util/SerialCommand.h). Every command
// except SCREENSHOT and the input hooks answers with one line, "CMD_OK <NAME> ..."
// or "CMD_ERR <NAME> <reason>", so scripts/device_control.py can drive the reader
// for tests and measurements. Call from the main loop between
// mappedInputManager.update() and activityManager.loop(), so an injected click
// reaches the screen in the same frame.
//
// The other CMD: commands need ENABLE_SERIAL_CONTROL, which only development
// environments set; release builds answer them with CMD_ERR. The input hooks
// KEY, TAP, LIGHT and WIFI (in SerialConsole.cpp) need CROSSPOINT_SERIAL_TEST_HOOKS
// instead, also set only there; KEY, TAP and LIGHT answer KEY_OK, KEY_ERR and so on,
// and WIFI:<ssid>:<password> reports only in the log.
class GfxRenderer;
class MappedInputManager;

// Returns true when it ran a command in a development build, which the main
// loop counts as activity, like a button press. Release builds return false.
bool pollSerialConsole(GfxRenderer& renderer, MappedInputManager& mappedInput);

// True while the WIFI hook is joining a network or serving the web server, so
// the main loop keeps the reader awake.
bool serialConsoleKeepsAwake();
