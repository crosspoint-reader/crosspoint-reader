#pragma once

#include <cstdint>
#include <string>

namespace hidtext {

// USB HID keyboard-page usages shared by BLE boot keyboards.
inline std::string printable(uint8_t key, uint8_t mods, bool caps, bool turkish) {
  const bool shift = (mods & 0x22) != 0;
  const bool altGr = (mods & 0x40) != 0;
  if (mods & 0x9d) return {};  // Ctrl, left Alt or GUI shortcut.
  if (altGr) {
    if (!turkish) return {};
    switch (key) {
      case 0x14:
        return "@";
      case 0x08:
        return "€";
      case 0x17:
        return "₺";
      case 0x1f:
        return "£";
      case 0x20:
        return "#";
      case 0x21:
        return "$";
      case 0x22:
        return "½";
      case 0x24:
        return "{";
      case 0x25:
        return "[";
      case 0x26:
        return "]";
      case 0x27:
        return "}";
      case 0x2d:
        return "\\";
      case 0x2e:
        return "|";
      case 0x30:
        return "~";
      case 0x31:
      case 0x32:
        return "`";
      default:
        return {};
    }
  }
  const bool upper = caps != shift;
  if (key >= 0x04 && key <= 0x1d) {
    if (turkish && key == 0x0c) return upper ? "I" : "ı";
    return std::string(1, static_cast<char>((upper ? 'A' : 'a') + key - 4));
  }
  if (key >= 0x1e && key <= 0x27) {
    const char* row = !shift ? "1234567890" : (turkish ? "!'^+%&/()=" : "!@#$%^&*()");
    return std::string(1, row[key - 0x1e]);
  }
  if (key == 0x2c) return " ";
  // USB HID numeric keypad (0x54..0x63); 0x58 (KP Enter) is handled by the caller.
  if (key >= 0x59 && key <= 0x61) {
    return std::string(1, static_cast<char>('1' + (key - 0x59)));
  }
  switch (key) {
    case 0x54:
      return "/";
    case 0x55:
      return "*";
    case 0x56:
      return "-";
    case 0x57:
      return "+";
    case 0x62:
      return "0";
    case 0x63:
      return ".";
    case 0x2d:
      return turkish ? (shift ? "?" : "*") : (shift ? "_" : "-");
    case 0x2e:
      return turkish ? (shift ? "_" : "-") : (shift ? "+" : "=");
    case 0x2f:
      return turkish ? (upper ? "Ğ" : "ğ") : (shift ? "{" : "[");
    case 0x30:
      return turkish ? (upper ? "Ü" : "ü") : (shift ? "}" : "]");
    case 0x31:
    case 0x32:
      return turkish ? (shift ? ";" : ",") : (shift ? "|" : "\\");
    case 0x33:
      return turkish ? (upper ? "Ş" : "ş") : (shift ? ":" : ";");
    case 0x34:
      return turkish ? (upper ? "İ" : "i") : (shift ? "\"" : "'");
    case 0x35:
      return turkish ? (shift ? "é" : "\"") : (shift ? "~" : "`");
    case 0x36:
      return turkish ? (upper ? "Ö" : "ö") : (shift ? "<" : ",");
    case 0x37:
      return turkish ? (upper ? "Ç" : "ç") : (shift ? ">" : ".");
    case 0x38:
      return turkish ? (shift ? ":" : ".") : (shift ? "?" : "/");
    case 0x64:
      return turkish ? (shift ? ">" : "<") : (shift ? "|" : "\\");
    default:
      return {};
  }
}

}  // namespace hidtext
