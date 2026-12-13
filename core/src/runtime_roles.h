#pragma once

#include "game_util.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

namespace shard {

// Java and LWJGL/OpenGL are shared by launchers, servers, and desktop tools.
// Recognize the invoked Minecraft client entry point, never a class name merely
// mentioned inside a classpath, JVM property, window title, or launcher argument.
inline bool isMinecraftClientProcess(const std::string& exe, const std::string& commandLine)
{
  const std::string name = toLower(exe);
  // Linux JVM launchers have no extension.
  if (name != "java.exe" && name != "javaw.exe" && name != "java")
    return false;

  std::vector<std::string> args;
  std::string token;
  bool quoted = false;
  const std::string command = toLower(commandLine);
  for (size_t i = 0; i < command.size(); i++) {
    const char c = command[i];
    if (c == '\\') {
      size_t end = i;
      while (end < command.size() && command[end] == '\\')
        end++;
      const size_t count = end - i;
      if (end < command.size() && command[end] == '"') {
        token.append(count / 2, '\\');
        if (count % 2)
          token.push_back('"');
        else
          quoted = !quoted;
        i = end;
      } else {
        token.append(count, '\\');
        i = end - 1;
      }
    } else if (c == '"') {
      quoted = !quoted;
    } else if (std::isspace((unsigned char)c) && !quoted) {
      if (!token.empty()) {
        args.push_back(std::move(token));
        token.clear();
      }
    } else {
      token.push_back(c);
    }
  }
  if (quoted)
    return false;
  if (!token.empty())
    args.push_back(std::move(token));
  if (args.empty() || baseName(args[0]) != name)
    return false;

  size_t main = 1;
  for (; main < args.size(); main++) {
    const auto& arg = args[main];
    // Do not infer the entry point hidden in a jar, module, or response file.
    if (arg[0] == '@' || arg == "-jar" || arg == "-m" || arg == "--module" ||
        arg.rfind("--module=", 0) == 0)
      return false;
    if (arg[0] != '-')
      break;
    static const char* const kValueOptions[] = {
        "-cp", "-classpath", "--class-path", "-p", "--module-path",
        "--upgrade-module-path", "--add-modules", "--add-exports", "--add-opens",
        "--add-reads", "--patch-module", "--limit-modules", "--enable-native-access", "--source",
    };
    for (const char* option : kValueOptions) {
      if (arg == option) {
        main++; // JVM option's value is not the application main class.
        break;
      }
    }
  }
  if (main >= args.size())
    return false;
  const auto& entry = args[main];
  if (entry == "net.minecraft.client.main.main" ||
      entry == "net.fabricmc.loader.impl.launch.knot.knotclient" ||
      entry == "net.fabricmc.loader.launch.knot.knotclient" ||
      entry == "org.quiltmc.loader.impl.launch.knot.knotclient")
    return true;

  const bool modLauncher = entry == "cpw.mods.bootstraplauncher.bootstraplauncher" ||
                           entry == "cpw.mods.modlauncher.launcher";
  const bool launchWrapper = entry == "net.minecraft.launchwrapper.launch";
  if (!modLauncher && !launchWrapper)
    return false;
  bool client = false;
  for (size_t i = main + 1; i < args.size(); i++) {
    std::string value;
    const std::string key = modLauncher ? "--launchtarget" : "--tweakclass";
    if (args[i] == key && i + 1 < args.size())
      value = args[++i];
    else if (args[i].rfind(key + "=", 0) == 0)
      value = args[i].substr(key.size() + 1);
    else
      continue;
    if (modLauncher) {
      // Server/data/dev targets are deliberately excluded.
      if (value != "forgeclient" && value != "neoforgeclient")
        return false;
      client = true;
    } else if (value == "net.minecraftforge.fml.common.launcher.fmltweaker" ||
               value == "cpw.mods.fml.common.launcher.fmltweaker") {
      client = true;
    } else if (value.find("server") != std::string::npos) {
      return false;
    }
  }
  return client;
}

// League of Legends runs on Riot's in-house engine (no recognized engine DLL),
// and Vanguard can deny module enumeration. The in-game client is identified by
// its executable together with Riot's game window class. The lobby/launcher
// processes (LeagueClient.exe, LeagueClientUx.exe, RiotClientServices.exe) never
// match.
inline bool isLeagueOfLegendsGameProcess(const std::string& exe, const std::string& windowClass)
{
  return toLower(exe) == "league of legends.exe" && toLower(windowClass) == "riotwindowclass";
}

// Editor identity is separate from engine identity: Play mode and preview
// surfaces can load the same graphics/input/runtime libraries as shipped games.
// Never reject a game merely because its title or parent mentions an editor.
inline bool isEditorProcess(const std::string& exe, const std::string& commandLine,
                            const std::string& windowClass = {})
{
  const std::string name = toLower(exe);
  const std::string command = toLower(commandLine);
  const std::string cls = toLower(windowClass);
  if (name == "unity.exe" || cls == "unitycontainerwndclass")
    return true;
  if (name == "unrealeditor.exe" || name == "unrealeditor-cmd.exe" ||
      name == "ue4editor.exe" || name == "ue4editor-cmd.exe")
    return true;
  // Godot ships an editor/player in one executable. Only its explicit editor
  // invocation is negative evidence; exported players remain eligible.
  if (name.rfind("godot", 0) == 0) {
    const std::string args = " " + command + " ";
    return args.find(" --editor ") != std::string::npos ||
           args.find(" -e ") != std::string::npos ||
           args.find(" --project-manager ") != std::string::npos;
  }
  return false;
}

// Godot links its engine statically, so an exported game has no engine DLL.
// Its export layout is the identity instead: a data pack beside the player
// (game.exe + game.pck, game.x86_64 + game.pck), a pack embedded at the end of
// the executable (followed by its size and the "GDPC" magic), or the "pck" PE
// section every Windows export template reserves for embedding. The editor
// binary has none of these, so editor runs stay out like Unity Play mode.
inline bool isGodotExport(const std::filesystem::path& exe)
{
  if (exe.empty() || exe.extension() == ".pck")
    return false;
  std::error_code error;
  std::filesystem::path pack = exe;
  pack.replace_extension(".pck");
  if (std::filesystem::is_regular_file(pack, error))
    return true;

  std::ifstream in(exe, std::ios::binary);
  if (!in)
    return false;
  unsigned char bytes[40] = {};
  const auto readAt = [&](std::streamoff offset, std::ios::seekdir from, size_t count) {
    in.clear();
    in.seekg(offset, from);
    return static_cast<bool>(in.read(reinterpret_cast<char*>(bytes), static_cast<std::streamsize>(count)));
  };
  if (readAt(-4, std::ios::end, 4) && std::memcmp(bytes, "GDPC", 4) == 0)
    return true;

  const auto u16 = [&](size_t at) { return static_cast<uint32_t>(bytes[at] | (bytes[at + 1] << 8)); };
  const auto u32 = [&](size_t at) { return u16(at) | (u16(at + 2) << 16); };
  if (!readAt(0, std::ios::beg, 2) || bytes[0] != 'M' || bytes[1] != 'Z' || !readAt(0x3c, std::ios::beg, 4))
    return false;
  const std::streamoff header = u32(0);
  // "PE\0\0", then the COFF header: section count at +6, optional header size at +20.
  if (!readAt(header, std::ios::beg, 24) || std::memcmp(bytes, "PE\0\0", 4) != 0)
    return false;
  const uint32_t sections = u16(6);
  std::streamoff section = header + 24 + u16(20);
  for (uint32_t i = 0; i < sections && i < 96; i++, section += 40) {
    if (!readAt(section, std::ios::beg, 40))
      return false;
    if (std::memcmp(bytes, "pck\0\0\0\0\0", 8) == 0)
      return true;
  }
  return false;
}

} // namespace shard
