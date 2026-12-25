#pragma once

#include <string_view>

#include "RemoteButtonInput.h"

// The grammar of the USB serial console: one line after its "CMD:" prefix is a
// command name in capitals, then its argument, if any. Pure, so it is host-tested;
// SerialConsole.cpp holds the command table and carries the commands out.
//
//   PING                          uptime, to check the link
//   STATE                         screen in front, whether a reader is open, heap, last opened book
//   SCREENSHOT                    raw framebuffer (scripts/debugging_monitor.py)
//   CLICK CONFIRM|BACK|NEXT|PREV  one click, on any screen; busy until the screen can take it
//                                 (temporary: do not build on it, BTN with raw presses will replace it)
//   TURN NEXT|PREV [CHAPTER]      a page or chapter turn in the reader
//   MENU                          the reader menu (EPUB only)
//   HOME                          back to Home; answered once Home is shown
//   OPEN [COLD] /path             open a book; COLD (EPUB only) first drops its laid-out chapters
//   RESTART [HOME|READER]         reboot normally, or silently into Home or the last opened book
//   KEY CONFIRM|BACK|HOME|NEXT|PREV, TAP <fx> <fy> [ms], LIGHT <percent>, WIFI:<ssid>:<password>
struct SerialCommand {
  std::string_view name;
  std::string_view arg;
};

enum class SerialRestartTarget { Boot, Home, Reader };

namespace serial_command {

constexpr std::string_view trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
    s.remove_suffix(1);
  }
  return s;
}

// The name ends at the first space or ':'. After a space the argument is trimmed;
// after ':' its leading spaces are kept, as an SSID may start with one.
constexpr SerialCommand split(std::string_view line) {
  line = trim(line);
  const size_t end = line.find_first_of(" :");
  if (end == std::string_view::npos) return {line, line.substr(line.size())};
  const std::string_view rest = line.substr(end + 1);
  return {line.substr(0, end), line[end] == ' ' ? trim(rest) : rest};
}

// The parsers below return false for a malformed argument.

constexpr bool parseClick(const std::string_view arg, RemoteButton& button) {
  if (arg == "CONFIRM")
    button = RemoteButton::Confirm;
  else if (arg == "BACK")
    button = RemoteButton::Back;
  else if (arg == "NEXT")
    button = RemoteButton::Next;
  else if (arg == "PREV")
    button = RemoteButton::Previous;
  else
    return false;
  return true;
}

constexpr bool parseTurn(std::string_view arg, bool& forward, bool& chapter) {
  constexpr std::string_view chapterSuffix = " CHAPTER";
  chapter = arg.size() > chapterSuffix.size() && arg.substr(arg.size() - chapterSuffix.size()) == chapterSuffix;
  if (chapter) arg = trim(arg.substr(0, arg.size() - chapterSuffix.size()));
  forward = arg == "NEXT";
  return forward || arg == "PREV";
}

constexpr bool parseOpen(std::string_view arg, std::string_view& path, bool& cold) {
  constexpr std::string_view coldPrefix = "COLD ";
  cold = arg.substr(0, coldPrefix.size()) == coldPrefix;
  path = cold ? trim(arg.substr(coldPrefix.size())) : arg;
  return !path.empty() && path.front() == '/';
}

constexpr bool parseRestart(const std::string_view arg, SerialRestartTarget& target) {
  if (arg.empty())
    target = SerialRestartTarget::Boot;
  else if (arg == "HOME")
    target = SerialRestartTarget::Home;
  else if (arg == "READER")
    target = SerialRestartTarget::Reader;
  else
    return false;
  return true;
}

}  // namespace serial_command
