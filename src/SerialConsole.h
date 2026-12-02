#pragma once

// USB serial control console: reads one "CMD:" line per call from the log
// serial and carries it out (grammar in util/SerialCommand.h). Every command
// except SCREENSHOT and the input hooks answers with one line, "CMD_OK <NAME> ..."
// or "CMD_ERR <NAME> <reason>", so scripts/device_control.py can drive the reader
// for tests and measurements. GET's data follows its CMD_OK, PUT's comes
// before it; see util/SerialTransfer.h. Call from the main loop between
// mappedInputManager.update() and activityManager.loop(), so an injected click
// reaches the screen in the same frame.
//
// SCREENSHOT and the input hooks KEY, TAP and LIGHT (in SerialConsole.cpp) are
// always there; the hooks answer KEY_OK, KEY_ERR and so on. The file commands
// (LS, GET, PUT, MKDIR, RM, MV) need ENABLE_SERIAL_FILES, which every build
// with a serial log sets, releases included, so books and fonts can be copied
// over the cable. The rest needs ENABLE_SERIAL_CONTROL, which only development
// environments set; a build answers a command it lacks with CMD_ERR.

class GfxRenderer;
class MappedInputManager;

// Returns true when it ran a command a build has, which the main loop counts as
// activity, like a button press.
bool pollSerialConsole(GfxRenderer& renderer, MappedInputManager& mappedInput);

struct SerialCommand;

namespace serialconsole {
// The answer line of every command, "CMD_OK <NAME> [detail]" or "CMD_ERR <NAME> <reason>".
void replyOk(const SerialCommand& cmd, const char* detail = "");
void replyErr(const SerialCommand& cmd, const char* reason);
// One protocol line, sent again if HWCDC refused it because another task held the port.
void sendLine(const char* format, ...) __attribute__((format(printf, 1, 2)));
}  // namespace serialconsole
