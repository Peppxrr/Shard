// Windows hotkeys for games that run as administrator.
//
// The app observes hotkeys with its own low-level keyboard hook (uiohook) at
// normal rights. Windows does not pass input aimed at an elevated window to a
// hook of a lower integrity level, so those hotkeys go dead while a game that
// runs as administrator has focus. An elevated core (Recording priority)
// therefore runs the same kind of hook itself: it sees input for every window
// at or below its own level. Like the app's hook it only observes, so keys are
// never swallowed, and nothing is injected into any game (low-level hooks run
// in the hooking process).
//
// A core without administrator rights would see no more than the app, so it
// reports hotkeys.bind as unsupported and the app keeps its own hook.
#include "platform/global_shortcuts.h"

#include "hotkey_combo.h"
#include "log.h"
#include "system_info.h"

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace shard::platform {

namespace {

struct Bound {
  std::string id;
  HotkeyCombo combo;
};

struct Service {
  std::mutex mutex; // everything below except the thread objects
  std::condition_variable changed;
  std::vector<Bound> bindings;
  std::deque<std::string> pressed;
  std::function<void(const std::string&)> onPressed;
  bool hookReady = false;   // hook installed and its thread pumping messages
  bool hookStarted = false; // hook thread finished setup (successfully or not)
  bool stopping = false;
  DWORD hookThreadId = 0;
  std::thread hookThread;
  std::thread dispatchThread;
};

Service& service()
{
  static Service instance;
  return instance;
}

bool isModifier(DWORD vk)
{
  switch (vk) {
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
    case VK_MENU: case VK_LMENU: case VK_RMENU:
    case VK_LWIN: case VK_RWIN:
      return true;
    default:
      return false;
  }
}

bool down(int vk)
{
  return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

// Runs on the hook thread for every key event on the desktop: keep it short.
// Windows calls it before it updates the asynchronous key state, so
// GetAsyncKeyState still shows the state before this event: a key that is
// already down is auto-repeat, and the modifiers are the ones held with it.
LRESULT CALLBACK keyboardProc(int code, WPARAM message, LPARAM data)
{
  if (code == HC_ACTION && (message == WM_KEYDOWN || message == WM_SYSKEYDOWN)) {
    const DWORD vk = reinterpret_cast<const KBDLLHOOKSTRUCT*>(data)->vkCode;
    if (!isModifier(vk) && !down(static_cast<int>(vk))) {
      const HotkeyCombo held{vk, down(VK_CONTROL), down(VK_MENU), down(VK_SHIFT), down(VK_LWIN) || down(VK_RWIN)};
      Service& s = service();
      std::lock_guard<std::mutex> lock(s.mutex);
      for (const auto& binding : s.bindings) {
        if (binding.combo == held) {
          s.pressed.push_back(binding.id);
          s.changed.notify_all();
          break; // one hotkey per key press, as in the app
        }
      }
    }
  }
  return CallNextHookEx(nullptr, code, message, data);
}

void hookThreadMain()
{
  Service& s = service();
  // A message queue must exist before the id is published for WM_QUIT.
  MSG msg;
  PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
  HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardProc, GetModuleHandleW(nullptr), 0);
  const DWORD error = hook ? 0 : GetLastError();
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    s.hookThreadId = GetCurrentThreadId();
    s.hookReady = hook != nullptr;
    s.hookStarted = true;
  }
  s.changed.notify_all();
  if (!hook) {
    logFormat("[hotkeys] keyboard hook failed (error %lu); the app observes hotkeys", error);
    return;
  }
  logLine("[hotkeys] elevated core keyboard hook installed");
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  UnhookWindowsHookEx(hook);
}

// Delivers presses off the hook thread, so a slow event sink never delays
// keyboard input for the whole desktop.
void dispatchThreadMain()
{
  Service& s = service();
  std::unique_lock<std::mutex> lock(s.mutex);
  for (;;) {
    s.changed.wait(lock, [&] { return s.stopping || !s.pressed.empty(); });
    if (s.stopping)
      return;
    const std::string id = std::move(s.pressed.front());
    s.pressed.pop_front();
    const auto onPressed = s.onPressed;
    lock.unlock();
    if (onPressed)
      onPressed(id);
    lock.lock();
  }
}

uint32_t layoutVirtualKey(char32_t point)
{
  if (point > 0xffff)
    return 0;
  const SHORT scan = VkKeyScanW(static_cast<WCHAR>(point));
  // Low byte: the key; the high byte (shift state) is ignored because the
  // accelerator lists its modifiers itself ("Ctrl+Shift+!").
  return scan == -1 ? 0 : static_cast<uint32_t>(LOBYTE(scan));
}

} // namespace

void startGlobalShortcuts(std::function<void(const std::string&)> onPressed)
{
  if (!processElevated())
    return;
  Service& s = service();
  std::unique_lock<std::mutex> lock(s.mutex);
  if (s.hookThread.joinable())
    return;
  s.onPressed = std::move(onPressed);
  s.stopping = false;
  s.hookStarted = false;
  s.dispatchThread = std::thread(dispatchThreadMain);
  s.hookThread = std::thread(hookThreadMain);
  s.changed.wait_for(lock, std::chrono::seconds(5), [&] { return s.hookStarted; });
}

void stopGlobalShortcuts()
{
  Service& s = service();
  DWORD hookThread = 0;
  {
    std::lock_guard<std::mutex> lock(s.mutex);
    s.stopping = true;
    s.hookReady = false;
    s.bindings.clear();
    s.pressed.clear();
    hookThread = s.hookThreadId;
  }
  s.changed.notify_all();
  if (hookThread)
    PostThreadMessageW(hookThread, WM_QUIT, 0, 0);
  if (s.hookThread.joinable())
    s.hookThread.join();
  if (s.dispatchThread.joinable())
    s.dispatchThread.join();
  std::lock_guard<std::mutex> lock(s.mutex);
  s.hookThreadId = 0;
  s.onPressed = nullptr;
}

ShortcutBindResult bindGlobalShortcuts(const std::vector<ShortcutBinding>& bindings)
{
  ShortcutBindResult result;
  Service& s = service();
  std::lock_guard<std::mutex> lock(s.mutex);
  if (!s.hookReady)
    return result; // supported = false: not elevated, or the hook failed
  result.supported = true;
  std::vector<Bound> next;
  for (const auto& binding : bindings) {
    ShortcutBindResult::Item item;
    item.id = binding.id;
    if (binding.accelerator.empty()) {
      item.ok = true;
    } else {
      HotkeyCombo combo;
      item.ok = parseHotkeyCombo(binding.accelerator, combo, item.error, layoutVirtualKey);
      if (item.ok)
        next.push_back({binding.id, combo});
      logFormat("[hotkeys] %s=\"%s\" %s%s", binding.id.c_str(), binding.accelerator.c_str(),
                item.ok ? "bound in the elevated core" : "failed: ", item.error.c_str());
    }
    result.results.push_back(std::move(item));
  }
  s.bindings = std::move(next);
  return result;
}

} // namespace shard::platform
