#pragma once

// USB serial control console: reads at most one "CMD:" line per call from the log
// serial and carries it out (grammar in util/SerialCommand.h). Every command
// except SCREENSHOT and the input hooks answers with one line, "CMD_OK <NAME> ..."
// or "CMD_ERR <NAME> <reason>", so a host script can drive the reader for tests
// and measurements. Call from the main loop between
// mappedInputManager.update() and activityManager.loop(), so an injected click
// reaches the screen in the same frame.
//
// Everything but SCREENSHOT needs CROSSPOINT_SERIAL_TEST_HOOKS, which only
// development environments set; release builds ignore the other commands. The input
// hooks KEY, TAP and LIGHT answer KEY_OK, KEY_ERR and so on, and
// WIFI:<ssid>:<password> reports only in the log.
// GRAY16 has its own build flag and replies: see util/Gray16Tuning.h.
class GfxRenderer;
class MappedInputManager;

// Returns true when it ran a command in a development build, which the main
// loop counts as activity, like a button press. Release builds return false.
bool pollSerialConsole(GfxRenderer& renderer, MappedInputManager& mappedInput);

// True while the WIFI hook is joining a network or serving the web server, so
// the main loop keeps the reader awake.
bool serialConsoleKeepsAwake();
