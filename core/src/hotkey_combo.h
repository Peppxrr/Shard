// Electron accelerator ("Ctrl+Shift+F8") -> Windows virtual-key combination,
// for the elevated core's keyboard hook
// (platform/windows/global_shortcuts_windows.cpp). Pure and portable so
// shard_tests covers it; the numbers are the Win32 VK_* codes. Characters
// other than A-Z and 0-9 depend on the keyboard layout, so they go through
// `charToVk` (VkKeyScanW in the core; returns 0 when the layout has no key).
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace shard {

struct HotkeyCombo {
  uint32_t vk = 0;
  bool ctrl = false;
  bool alt = false;
  bool shift = false;
  bool win = false;

  bool operator==(const HotkeyCombo&) const = default;
};

namespace hotkey_detail {

inline std::string lowerAscii(std::string text)
{
  for (char& c : text)
    if (c >= 'A' && c <= 'Z')
      c = static_cast<char>(c - 'A' + 'a');
  return text;
}

inline std::string trimSpaces(const std::string& text)
{
  const size_t start = text.find_first_not_of(" \t");
  if (start == std::string::npos)
    return {};
  return text.substr(start, text.find_last_not_of(" \t") - start + 1);
}

// The single code point a token spells, or 0 when it is not exactly one.
inline char32_t singleCodePoint(const std::string& token)
{
  if (token.empty())
    return 0;
  const auto byte = [&](size_t i) { return static_cast<unsigned char>(token[i]); };
  const unsigned char lead = byte(0);
  size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xe ? 3 : (lead >> 3) == 0x1e ? 4 : 0;
  if (!length || token.size() != length)
    return 0;
  char32_t point = length == 1 ? lead : length == 2 ? lead & 0x1f : length == 3 ? lead & 0x0f : lead & 0x07;
  for (size_t i = 1; i < length; i++) {
    if ((byte(i) & 0xc0) != 0x80)
      return 0;
    point = (point << 6) | (byte(i) & 0x3f);
  }
  return point;
}

} // namespace hotkey_detail

// Key part of an accelerator -> virtual-key code; 0 when unsupported.
inline uint32_t hotkeyVirtualKey(const std::string& token, const std::function<uint32_t(char32_t)>& charToVk)
{
  const std::string name = hotkey_detail::lowerAscii(token);
  if (const char32_t point = hotkey_detail::singleCodePoint(token)) {
    if (point >= 'a' && point <= 'z')
      return static_cast<uint32_t>(point - 'a' + 'A');
    if ((point >= 'A' && point <= 'Z') || (point >= '0' && point <= '9'))
      return static_cast<uint32_t>(point);
    return point > 0x20 && charToVk ? charToVk(point) : 0;
  }
  if (name.size() >= 2 && name.size() <= 3 && name[0] == 'f' &&
      name.find_first_not_of("0123456789", 1) == std::string::npos) {
    const int n = std::stoi(name.substr(1));
    return n >= 1 && n <= 24 ? 0x70u + static_cast<uint32_t>(n - 1) : 0; // VK_F1..VK_F24
  }
  if (name.size() == 4 && name.compare(0, 3, "num") == 0 && name[3] >= '0' && name[3] <= '9')
    return 0x60u + static_cast<uint32_t>(name[3] - '0'); // VK_NUMPAD0..9
  if (name == "plus")
    return charToVk ? charToVk(U'+') : 0;
  static const struct {
    const char* name;
    uint32_t vk;
  } kNamed[] = {
      {"backspace", 0x08}, {"tab", 0x09}, {"return", 0x0d}, {"enter", 0x0d}, {"pause", 0x13},
      {"capslock", 0x14}, {"escape", 0x1b}, {"esc", 0x1b}, {"space", 0x20}, {"pageup", 0x21},
      {"pagedown", 0x22}, {"end", 0x23}, {"home", 0x24}, {"left", 0x25}, {"up", 0x26},
      {"right", 0x27}, {"down", 0x28}, {"arrowleft", 0x25}, {"arrowup", 0x26}, {"arrowright", 0x27},
      {"arrowdown", 0x28}, {"printscreen", 0x2c}, {"insert", 0x2d}, {"delete", 0x2e},
      {"contextmenu", 0x5d}, {"nummult", 0x6a}, {"numadd", 0x6b}, {"numsub", 0x6d}, {"numdec", 0x6e},
      {"numdiv", 0x6f}, {"numlock", 0x90}, {"scrolllock", 0x91}, {"volumemute", 0xad},
      {"audiovolumemute", 0xad}, {"volumedown", 0xae}, {"audiovolumedown", 0xae}, {"volumeup", 0xaf},
      {"audiovolumeup", 0xaf}, {"medianexttrack", 0xb0}, {"mediatracknext", 0xb0},
      {"mediaprevioustrack", 0xb1}, {"mediatrackprevious", 0xb1}, {"mediastop", 0xb2},
      {"mediaplaypause", 0xb3},
  };
  for (const auto& entry : kNamed)
    if (name == entry.name)
      return entry.vk;
  return 0;
}

// False with `error` when the accelerator cannot be expressed.
inline bool parseHotkeyCombo(const std::string& accelerator, HotkeyCombo& out, std::string& error,
                             const std::function<uint32_t(char32_t)>& charToVk)
{
  std::vector<std::string> tokens;
  size_t start = 0;
  for (;;) {
    const size_t plus = accelerator.find('+', start);
    tokens.push_back(hotkey_detail::trimSpaces(accelerator.substr(start, plus - start)));
    if (plus == std::string::npos)
      break;
    start = plus + 1;
  }
  HotkeyCombo combo;
  for (size_t i = 0; i + 1 < tokens.size(); i++) {
    const std::string m = hotkey_detail::lowerAscii(tokens[i]);
    if (m == "ctrl" || m == "control" || m == "commandorcontrol" || m == "cmdorctrl")
      combo.ctrl = true;
    else if (m == "alt" || m == "option" || m == "altgr")
      combo.alt = true;
    else if (m == "shift")
      combo.shift = true;
    else if (m == "super" || m == "meta" || m == "cmd" || m == "command" || m == "win" || m == "windows")
      combo.win = true;
    else {
      error = "Unsupported modifier \"" + tokens[i] + "\"";
      return false;
    }
  }
  combo.vk = tokens.back().empty() ? 0 : hotkeyVirtualKey(tokens.back(), charToVk);
  if (!combo.vk) {
    error = "Unsupported key \"" + (tokens.back().empty() ? accelerator : tokens.back()) + "\"";
    return false;
  }
  out = combo;
  return true;
}

} // namespace shard
