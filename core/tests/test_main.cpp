// Shard detection subsystem unit tests. No OBS, no Electron — pure logic.
// Build: cmake --build build_x64 --config Debug --target shard_tests
// Run:   build_x64/Debug/shard_tests.exe
#include "detector.h"
#include "game_registry.h"
#include "game_session.h"
#include "game_util.h"
#include "hotkey_combo.h"
#include "launchers.h"
#include "runtime_roles.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                                                       \
  do {                                                                                                    \
    g_checks++;                                                                                           \
    if (!(cond)) {                                                                                        \
      g_failures++;                                                                                       \
      std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                         \
    }                                                                                                     \
  } while (0)

#define CHECK_EQ(a, b)                                                                                    \
  do {                                                                                                    \
    g_checks++;                                                                                           \
    if (!((a) == (b))) {                                                                                  \
      g_failures++;                                                                                       \
      std::printf("FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);                                  \
    }                                                                                                     \
  } while (0)

using namespace shard;

// ------------------------------------------------------------ test fixtures

struct TestDir {
  fs::path root;
  TestDir(const std::string& name)
  {
    using namespace std::chrono;
    const auto stamp = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    root = fs::temp_directory_path() / ("shard-tests-" + name + "-" + std::to_string(stamp) + "-" +
                                        std::to_string(rand()));
    fs::create_directories(root);
  }
  ~TestDir() { std::error_code ec; fs::remove_all(root, ec); }
};

// Backslashes must be doubled inside JSON strings.
static std::string jsonEscape(const std::string& s)
{
  std::string out = s;
  for (size_t i = 0; i < out.size(); i++) {
    if (out[i] == '\\') {
      out.insert(i, "\\");
      i++;
    }
  }
  return out;
}

ProcessInfo proc(const std::string& exe, uint32_t pid, uint32_t parent = 0, const std::string& path = "",
                 int64_t startMs = 1000, const std::string& commandLine = "")
{
  ProcessInfo p;
  p.exe = exe;
  p.pid = pid;
  p.parentPid = parent;
  p.path = path;
  p.commandLine = commandLine;
  p.startMs = startMs;
  return p;
}

DetectionResult detectWith(const GameRegistry& reg, const ProcessInfo& p,
                           std::function<std::vector<uint32_t>(uint32_t)> chain = {},
                           std::function<ProcessInfo(uint32_t)> lookup = {}, WindowFacts wf = {},
                           int64_t nowMs = 60000, RuntimeFacts runtime = {},
                           int64_t foregroundIntentMs = 0, const GameDefinition* productHint = nullptr,
                           int64_t visibleWindowMs = 0)
{
  DetectContext ctx;
  ctx.registry = &reg;
  ctx.productHint = productHint;
  ctx.chain = chain ? chain : std::function<std::vector<uint32_t>(uint32_t)>([](uint32_t id) {
    return std::vector<uint32_t>{id};
  });
  ctx.lookup = lookup ? lookup : std::function<ProcessInfo(uint32_t)>([](uint32_t) { return ProcessInfo{}; });
  ctx.window = wf;
  ctx.runtime = runtime;
  ctx.nowMs = nowMs;
  ctx.recentProcess = p.startMs > 0 && nowMs >= p.startMs && nowMs - p.startMs <= 15000;
  ctx.foregroundIntentMs = foregroundIntentMs;
  ctx.visibleWindowMs = visibleWindowMs;
  return GameDetector::detect(p, ctx);
}

WindowFacts gameWindow(bool foreground = true, const std::string& title = "")
{
  WindowFacts facts;
  facts.hasVisibleWindow = true;
  facts.title = title;
  facts.captureable = true;
  facts.foreground = foreground;
  facts.area = (int64_t)1280 * 720;
  return facts;
}

RuntimeFacts graphicsRuntime(bool gameRuntime = false)
{
  RuntimeFacts facts;
  facts.probeSucceeded = true;
  facts.graphicsApi = true;
  facts.gameRuntime = gameRuntime;
  return facts;
}

RuntimeFacts gameInputRuntime()
{
  RuntimeFacts facts = graphicsRuntime();
  facts.gameInput = true;
  return facts;
}

DetectionResult detected(const std::string& id, const std::string& name, int score = 80, bool emu = false)
{
  DetectionResult r;
  r.decision = DetectionResult::Decision::Detected;
  r.gameId = id;
  r.gameName = name;
  r.score = score;
  r.emulator = emu;
  return r;
}

// ------------------------------------------------------------- registry ----

static void testNoBuiltinLayer()
{
  GameRegistry reg;
  reg.setPath((fs::temp_directory_path() / "shard-tests-nobuiltin.json").string());
  reg.load();
  // Nothing is known out of the box — detection is entirely discovered/user.
  CHECK(reg.findByExe("eldenring.exe") == nullptr);
  CHECK_EQ(reg.all().size(), (size_t)0);
}

static void testV1Migration()
{
  TestDir dir("v1");
  const fs::path p = dir.root / "games.json";
  {
    std::ofstream out(p);
    out << R"([{"exe":"eldenring.exe","name":"Elden Ring"},{"exe":"mygame.exe","name":"My Custom Game"}])";
  }
  GameRegistry reg;
  reg.setPath(p.string());
  reg.load();
  CHECK_EQ(reg.migratedV1Count(), (size_t)2); // everything migrates to the user layer
  const GameDefinition* custom = reg.findByExe("mygame.exe");
  CHECK(custom != nullptr);
  if (custom)
    CHECK_EQ(custom->source, GameSource::User);
  const GameDefinition* elden = reg.findByExe("eldenring.exe");
  CHECK(elden != nullptr);
  if (elden)
    CHECK_EQ(elden->source, GameSource::User);
}

static void testPersistenceRoundTrip()
{
  TestDir dir("persist");
  const fs::path p = dir.root / "games.json";
  {
    GameRegistry reg;
    reg.setPath(p.string());
    reg.load();
    GameDefinition g;
    g.name = "Persisted Game";
    g.executables = {"pg.exe"};
    g.installPaths = {"c:\\games\\pg\\"};
    const std::string id = reg.upsertUserGame(g);
    CHECK(!id.empty());
    reg.addIgnoredExe("discord.exe");
  }
  {
    GameRegistry reg;
    reg.setPath(p.string());
    reg.load();
    const GameDefinition* g = reg.findByExe("pg.exe");
    CHECK(g != nullptr);
    if (g) {
      CHECK_EQ(g->name, std::string("Persisted Game"));
      CHECK_EQ(g->source, GameSource::User);
      CHECK(g->installPaths.size() == 1);
    }
    CHECK(reg.isIgnoredExe("discord.exe"));
  }
}

static void testV9RegistryMigration()
{
  TestDir dir("v9-migration");
  const fs::path path = dir.root / "games.json";
  {
    std::ofstream out(path);
    out << R"({"version":9,"user":[{"id":"u:kept","name":"Kept","executables":["kept.exe"]}],)"
           R"("discovered":[{"id":"d:runtime:web-host","name":"Old Hosted App False Positive",)"
           R"("executables":["chat-host.exe"],"installPaths":["c:\\tools\\"],)"
           R"("launchers":[{"type":"runtime","id":"web-host"}]},)"
           R"({"id":"d:steam:365670","name":"Unqualified Launcher Product","executables":[],)"
           R"("installPaths":["c:\\steam\\blender\\"],"launchers":[{"type":"steam","id":"365670"}]}],)"
           R"("customFolders":[{"id":"c:old","name":"Old","path":"c:\\games"}],)"
           R"("launchers":{"steam":false},"hiddenDiscoveredIds":["d:steam:438100"],)"
           R"("ignoredExes":["snippingtool.exe"]})";
  }
  GameRegistry registry;
  registry.setPath(path.string());
  registry.load();
  CHECK(registry.findByExe("kept.exe") != nullptr);
  CHECK(registry.findByExe("player.exe") == nullptr);
  CHECK(registry.discoveredGames().empty());
  CHECK(registry.isIgnoredExe("snippingtool.exe"));
  {
    std::ifstream persistedFile(path);
    nlohmann::json persisted;
    persistedFile >> persisted;
    CHECK_EQ(persisted.value("version", 0), 10);
    CHECK(!persisted.contains("customFolders"));
    CHECK(!persisted.contains("launchers"));
  }

  GameDefinition vrchat;
  vrchat.id = "d:steam:438100";
  vrchat.name = "VRChat";
  vrchat.installPaths = {"c:\\games\\vrchat\\"};
  vrchat.launchers = {{"steam", "438100"}};
  vrchat.productType = "game";
  registry.mergeDiscovered(vrchat);
  CHECK(registry.findById("d:steam:438100") != nullptr);
}

static void testUserPrecedence()
{
  TestDir dir("precedence");
  GameRegistry reg;
  reg.setPath((dir.root / "games.json").string());
  reg.load();
  // A discovered entry claims eldenring.exe...
  GameDefinition d;
  d.id = "d:steam:1245620";
  d.name = "Elden Ring";
  d.executables = {"eldenring.exe"};
  d.launchers = {{"steam", "1245620"}};
  reg.mergeDiscovered(d);
  CHECK(reg.findByExe("eldenring.exe") != nullptr);
  // ...and a user entry overrides it.
  GameDefinition u;
  u.name = "My Renamed Elden Ring";
  u.executables = {"eldenring.exe"};
  reg.upsertUserGame(u);
  const GameDefinition* hit = reg.findByExe("eldenring.exe");
  CHECK(hit != nullptr);
  if (hit) {
    CHECK_EQ(hit->name, std::string("My Renamed Elden Ring"));
    CHECK_EQ(hit->source, GameSource::User);
  }
}

static void testDiscoveredMergeByName()
{
  TestDir dir("merge");
  GameRegistry reg;
  reg.setPath((dir.root / "games.json").string());
  reg.load();

  GameDefinition userGame;
  userGame.name = "Elden Ring";
  userGame.executables = {"eldenring.exe"};
  reg.upsertUserGame(userGame);

  // Discovered metadata for the same name merges into the user row instead of
  // duplicating.
  GameDefinition steamElden;
  steamElden.id = "d:steam:1245620";
  steamElden.name = "Elden Ring";
  steamElden.executables = {"eldenring_launcher.exe"};
  steamElden.installPaths = {"c:\\steam\\elden ring\\"};
  steamElden.launchers = {{"steam", "1245620"}};
  steamElden.source = GameSource::Discovered;
  reg.mergeDiscovered(steamElden);

  const GameDefinition* hit = reg.findByExe("eldenring.exe");
  CHECK(hit != nullptr);
  if (hit) {
    CHECK(hit->id.rfind("u:", 0) == 0); // merged into the user row
    CHECK(hit->launchers.size() >= 1);
    CHECK(hit->launchers[0].type == "steam");
    CHECK(hit->executables.size() >= 2);
  }
  const GameDefinition* launcherExe = reg.findByExe("eldenring_launcher.exe");
  CHECK(launcherExe != nullptr);

  // A standalone discovered game (no user match) becomes its own entry.
  GameDefinition standalone;
  standalone.id = "d:steam:999";
  standalone.name = "Some Obscure Indie";
  standalone.executables = {"obscure.exe"};
  standalone.launchers = {{"steam", "999"}};
  reg.mergeDiscovered(standalone);
  CHECK(reg.findByExe("obscure.exe") != nullptr);
  CHECK(reg.findById("d:steam:999") != nullptr);
  CHECK_EQ(reg.all().size(), (size_t)2); // one user row + one discovered row

  // Merged metadata persists across a restart.
  {
    GameRegistry reg2;
    reg2.setPath((dir.root / "games.json").string());
    reg2.load();
    const GameDefinition* hit2 = reg2.findByExe("eldenring_launcher.exe");
    CHECK(hit2 != nullptr);
    if (hit2)
      CHECK_EQ(hit2->name, std::string("Elden Ring"));
  }
}

static void testRemoveUserAndDiscovered()
{
  TestDir dir("remove");
  GameRegistry reg;
  reg.setPath((dir.root / "games.json").string());
  reg.load();
  GameDefinition g;
  g.name = "Temp Game";
  g.executables = {"temp.exe"};
  const std::string id = reg.upsertUserGame(g);
  CHECK(!id.empty());
  CHECK(reg.findByExe("temp.exe") != nullptr);
  CHECK(reg.removeUserGame(id));
  CHECK(reg.findByExe("temp.exe") == nullptr);

  GameDefinition d;
  d.id = "d:steam:5";
  d.name = "Disc";
  d.executables = {"disc.exe"};
  reg.mergeDiscovered(d);
  CHECK(reg.removeDiscoveredGame("d:steam:5"));
  CHECK(reg.findByExe("disc.exe") == nullptr);
  CHECK(reg.isIgnoredExe("disc.exe"));
  reg.mergeDiscovered(d);
  CHECK(reg.findByExe("disc.exe") == nullptr);
  CHECK(reg.removeIgnoredExe("disc.exe"));
  CHECK(!reg.isIgnoredExe("disc.exe"));
  reg.mergeDiscovered(d);
  CHECK(reg.findByExe("disc.exe") != nullptr);
}

// --------------------------------------------------------------- detector --

static void testDetectorUserGame()
{
  GameRegistry reg;
  reg.setPath((fs::temp_directory_path() / "shard-tests-det.json").string());
  reg.load();
  GameDefinition game;
  game.name = "User Game";
  game.executables = {"ugame.exe"};
  reg.upsertUserGame(game);

  const auto explicitResult = detectWith(reg, proc("ugame.exe", 100), {}, {}, gameWindow(false));
  CHECK_EQ((int)explicitResult.decision, (int)DetectionResult::Decision::Detected);
  CHECK_EQ(explicitResult.gameName, std::string("User Game"));

  const auto loading = detectWith(reg, proc("new-game.exe", 101), {}, {}, gameWindow());
  CHECK_EQ((int)loading.decision, (int)DetectionResult::Decision::Candidate);

  const auto liveUnknown =
      detectWith(reg, proc("new-game.exe", 101, 0, "", 59000), {}, {}, gameWindow(), 60000,
                 graphicsRuntime(true));
  CHECK_EQ((int)liveUnknown.decision, (int)DetectionResult::Decision::Detected);
  CHECK(liveUnknown.gameId.empty());
  CHECK_EQ(liveUnknown.gameName, std::string("new-game"));

  CHECK(!GameDetector::canOwnQualifiedDescendant("d:runtime:curseforge"));
  CHECK(GameDetector::canOwnQualifiedDescendant("d:steam:438100"));
  CHECK(GameDetector::canOwnQualifiedDescendant("u:minecraft"));
}

static void testMinecraftJavaClientIdentity()
{
  TestDir dir("minecraft-client");
  GameRegistry reg;
  reg.setPath((dir.root / "games.json").string());
  reg.load();
  const std::string java = "\"C:\\Program Files\\Java\\bin\\javaw.exe\" ";
  const std::string vanilla = java +
      "-Xmx4G -Djava.library.path=\"C:\\Games\\Minecraft\\natives\" "
      "-cp \"C:\\Games\\Minecraft\\client.jar;C:\\Games\\Minecraft\\libraries.jar\" "
      "net.minecraft.client.main.Main --version 1.21.4 --gameDir \"C:\\Games\\Minecraft\"";
  auto client = [&](const std::string& command, WindowFacts window = gameWindow(false, "Minecraft 1.21.4"),
                    RuntimeFacts runtime = graphicsRuntime(), const std::string& exe = "javaw.exe") {
    return detectWith(reg, proc(exe, 102, 50, "c:\\java\\bin\\" + exe, 1000, command),
                      {}, {}, window, 60000, runtime);
  };
  // No engine DLL, paired controller APIs, recent launch, foreground focus, or
  // title-based identity is needed once a Minecraft client owns a GPU window.
  const auto detectedClient = client(vanilla);
  CHECK_EQ((int)detectedClient.decision, (int)DetectionResult::Decision::Detected);
  CHECK_EQ(detectedClient.gameName, std::string("Minecraft"));
  CHECK_EQ(client(vanilla, gameWindow(false, "Java")).gameName, std::string("Minecraft"));
  CHECK_EQ((int)client("java.exe net.minecraft.client.main.Main", gameWindow(), graphicsRuntime(),
                      "java.exe").decision, (int)DetectionResult::Decision::Detected);
  // Linux JVMs have no extension; argv0 is an absolute path.
  CHECK_EQ((int)client("/app/jdk/bin/java -xmx2g -cp /mc/client.jar net.minecraft.client.main.main", gameWindow(),
                       graphicsRuntime(), "java").decision, (int)DetectionResult::Decision::Detected);
  for (const auto& command : {
      java + "net.fabricmc.loader.impl.launch.knot.KnotClient --gameDir C:\\Games\\Pack",
      java + "net.fabricmc.loader.launch.knot.KnotClient",
      java + "org.quiltmc.loader.impl.launch.knot.KnotClient",
      java + "--module-path \"C:\\Games\\Pack\\libraries\" --add-opens java.base/java.lang=ALL-UNNAMED "
             "cpw.mods.bootstraplauncher.BootstrapLauncher --launchTarget forgeclient",
      java + "--module-path=C:\\Games\\Pack\\libraries cpw.mods.bootstraplauncher.BootstrapLauncher "
             "--launchTarget=neoforgeclient",
      java + "cpw.mods.modlauncher.Launcher --launchTarget forgeclient",
      java + "net.minecraft.launchwrapper.Launch --tweakClass net.minecraftforge.fml.common.launcher.FMLTweaker",
      java + "net.minecraft.launchwrapper.Launch --tweakClass cpw.mods.fml.common.launcher.FMLTweaker",
  }) {
    CHECK_EQ((int)client(command).decision, (int)DetectionResult::Decision::Detected);
  }
  CHECK_EQ((int)client(vanilla, gameWindow(), {}).decision, (int)DetectionResult::Decision::Candidate);
  WindowFacts small = gameWindow();
  small.area = 320 * 180;
  CHECK_EQ((int)client(vanilla, small).decision, (int)DetectionResult::Decision::Candidate);
  WindowFacts noCapture = gameWindow();
  noCapture.captureable = false;
  CHECK((int)client(vanilla, noCapture).decision != (int)DetectionResult::Decision::Detected);
  RuntimeFacts editor = graphicsRuntime();
  editor.editorRuntime = true;
  CHECK_EQ((int)client(vanilla, gameWindow(), editor).decision, (int)DetectionResult::Decision::Ignored);

  // Persisting javaw.exe is not a Java-wide allow rule. Every later process
  // must still present client identity; launcher ancestry and titles cannot.
  GameDefinition saved;
  saved.id = "d:runtime:minecraft";
  saved.name = "Minecraft";
  saved.executables = {"javaw.exe"};
  saved.installPaths = {"c:\\java\\bin\\"};
  saved.productType = "game";
  reg.mergeDiscovered(saved);
  CHECK_EQ(client(vanilla).gameId, saved.id);
  for (const auto& command : {
      java + "com.example.DesktopApplication",
      java + "com.example.Launcher net.minecraft.client.main.Main",
      java + "-DmainClass=net.minecraft.client.main.Main com.example.Launcher",
      java + "-cp net.minecraft.client.main.Main com.example.Launcher",
      java + "-cp \"C:\\net.minecraft.client.main.Main\\client.jar\" com.example.Launcher",
      java + "net.minecraft.client.main.MainWrapper",
      java + "net.minecraft.server.Main",
      java + "net.fabricmc.loader.impl.launch.knot.KnotServer",
      java + "org.quiltmc.loader.impl.launch.knot.KnotServer",
      java + "cpw.mods.bootstraplauncher.BootstrapLauncher --launchTarget forgeserver",
      java + "cpw.mods.bootstraplauncher.BootstrapLauncher --launchTarget neoforgeserver",
      java + "cpw.mods.modlauncher.Launcher --launchTarget forgeclientdev",
      java + "cpw.mods.modlauncher.Launcher -DlaunchTarget=forgeclient",
      java + "cpw.mods.modlauncher.Launcher --launchTarget forgeclient --launchTarget forgeserver",
      java + "net.minecraft.launchwrapper.Launch --tweakClass net.minecraftforge.fml.common.launcher.FMLServerTweaker",
      java + "-jar MinecraftLauncher.jar net.minecraft.client.main.Main",
      java + "@client-args.txt net.minecraft.client.main.Main",
      java + "--module com.example.Launcher net.minecraft.client.main.Main",
      java + "\"net.minecraft.client.main.Main",
      std::string(),
  }) {
    CHECK((int)client(command).decision != (int)DetectionResult::Decision::Detected);
  }
  auto chain = [](uint32_t) { return std::vector<uint32_t>{102, 50}; };
  auto launcher = [](uint32_t) { return proc("curseforge.exe", 50); };
  CHECK_EQ((int)detectWith(reg, proc("javaw.exe", 102, 50, "c:\\java\\bin\\javaw.exe", 1000, vanilla),
                           chain, launcher, gameWindow(), 60000, graphicsRuntime()).decision,
           (int)DetectionResult::Decision::Detected);
  CHECK((int)detectWith(reg, proc("javaw.exe", 102, 50, "c:\\java\\bin\\javaw.exe", 1000),
                        chain, launcher, gameWindow(true, "Minecraft"), 60000, graphicsRuntime(),
                        10000, nullptr, 10000).decision != (int)DetectionResult::Decision::Detected);
  CHECK((int)client(vanilla, gameWindow(true, "Minecraft"), graphicsRuntime(), "curseforge.exe").decision !=
        (int)DetectionResult::Decision::Detected);
  CHECK((int)client(vanilla, gameWindow(true, "Minecraft"), graphicsRuntime(), "windowsterminal.exe").decision !=
        (int)DetectionResult::Decision::Detected);
  reg.addIgnoredExe("javaw.exe");
  CHECK_EQ((int)client(vanilla).decision, (int)DetectionResult::Decision::Ignored);
}

static void testLeagueOfLegendsClientIdentity()
{
  TestDir dir("league-client");
  GameRegistry reg;
  reg.setPath((dir.root / "games.json").string());
  reg.load();
  auto window = [](const std::string& cls, const std::string& title) {
    WindowFacts facts = gameWindow(false, title);
    facts.windowClass = cls;
    return facts;
  };
  const std::string gameDir = "c:\\riot games\\league of legends\\game\\";
  // Vanguard may deny module enumeration, so no runtime facts are required.
  const auto game = detectWith(reg, proc("league of legends.exe", 110, 0, gameDir + "league of legends.exe", 1000),
                               {}, {}, window("RiotWindowClass", "League of Legends (TM) Client"), 60000, {});
  CHECK_EQ((int)game.decision, (int)DetectionResult::Decision::Detected);
  CHECK_EQ(game.gameName, std::string("League of Legends"));

  // The lobby/launcher UI never qualifies through this identity.
  const std::string clientDir = "c:\\riot games\\league of legends\\";
  for (const auto& exe : {"leagueclient.exe", "leagueclientux.exe"}) {
    CHECK((int)detectWith(reg, proc(exe, 111, 0, clientDir + exe, 1000), {}, {},
                          window("RiotWindowClass", "League of Legends"), 60000, {}).decision !=
          (int)DetectionResult::Decision::Detected);
  }
  CHECK((int)detectWith(reg, proc("riotclientservices.exe", 112), {}, {},
                        window("RiotWindowClass", "Riot Client"), 60000, {}).decision !=
        (int)DetectionResult::Decision::Detected);
  // The executable name alone, or a small window, is not enough.
  CHECK((int)detectWith(reg, proc("league of legends.exe", 113), {}, {},
                        window("Chrome_WidgetWin_1", "League of Legends"), 60000, {}).decision !=
        (int)DetectionResult::Decision::Detected);
  WindowFacts small = window("RiotWindowClass", "League of Legends (TM) Client");
  small.area = 320 * 180;
  CHECK((int)detectWith(reg, proc("league of legends.exe", 114), {}, {}, small, 60000, {}).decision !=
        (int)DetectionResult::Decision::Detected);
}

static void testDetectorNonGames()
{
  GameRegistry reg;
  reg.setPath((fs::temp_directory_path() / "shard-tests-det2.json").string());
  reg.load();

  CHECK_EQ((int)detectWith(reg, proc("steam.exe", 201), {}, {}, gameWindow(), 60000,
                           graphicsRuntime(true)).decision,
           (int)DetectionResult::Decision::Ignored);
  CHECK_EQ((int)detectWith(reg, proc("svchost.exe", 202), {}, {}, gameWindow(), 60000,
                           graphicsRuntime(true)).decision,
           (int)DetectionResult::Decision::Ignored);

  // A generic D3D renderer is not semantic game evidence. Long foreground
  // dwell must never turn an unknown application into a game.
  const ProcessInfo renderer =
      proc("arbitrary-renderer.exe", 203, 0, "d:\\tools\\arbitrary-renderer.exe",
           59000);
  CHECK_EQ((int)detectWith(reg, renderer, {}, {}, gameWindow(), 60000,
                           graphicsRuntime()).decision,
           (int)DetectionResult::Decision::Candidate);
  CHECK_EQ((int)detectWith(reg, renderer, {}, {}, gameWindow(), 60000,
                           graphicsRuntime(), 10000).decision,
           (int)DetectionResult::Decision::Candidate);
  WindowFacts fullscreenGui = gameWindow(true, "Python GUI");
  fullscreenGui.fullscreen = true;
  CHECK((int)detectWith(reg,
                        proc("pythonw.exe", 210, 0, "c:\\python\\pythonw.exe", 59000),
                        {}, {}, fullscreenGui, 60000, graphicsRuntime(), 10000).decision !=
        (int)DetectionResult::Decision::Detected);
  // Dolphin exposes D3D/OpenGL plus Windows.Gaming.Input and XInput/DirectInput,
  // but no engine DLL or launcher metadata. Independent gaming-input evidence
  // restores it after a dwell without restoring generic GPU-window detection.
  const ProcessInfo dolphin =
      proc("dolphin.exe", 213, 0, "e:\\games\\dolphin\\dolphin.exe", 1000);
  CHECK_EQ((int)detectWith(reg, dolphin, {}, {}, gameWindow(true, "Dolphin 2512"), 60000,
                           gameInputRuntime()).decision,
           (int)DetectionResult::Decision::Candidate);
  const auto dolphinDetected =
      detectWith(reg, dolphin, {}, {}, gameWindow(true, "Dolphin 2512"), 60000,
                 gameInputRuntime(), 2600);
  CHECK_EQ((int)dolphinDetected.decision, (int)DetectionResult::Decision::Detected);
  CHECK_EQ(dolphinDetected.gameName, std::string("Dolphin 2512"));
  GameDefinition packagedTool;
  packagedTool.id = "d:msstore:screensketch";
  packagedTool.name = "Snipping Tool";
  packagedTool.installPaths = {"c:\\program files\\windowsapps\\microsoft.screensketch_11.0\\"};
  packagedTool.launchers = {{"msstore", "screensketch"}};
  packagedTool.productType = "game"; // provider metadata must not bypass the OS-app guard
  reg.mergeDiscovered(packagedTool);
  WindowFacts screenshotWindow = gameWindow();
  screenshotWindow.fullscreen = true;
  const auto snippingTool = detectWith(
      reg,
      proc("snippingtool.exe", 206, 0,
           "c:\\program files\\windowsapps\\microsoft.screensketch_11.0\\snippingtool.exe", 59000),
      {}, {}, screenshotWindow, 60000, graphicsRuntime(), 3000);
  CHECK_EQ((int)snippingTool.decision, (int)DetectionResult::Decision::Ignored);
  RuntimeFacts webRuntime = graphicsRuntime();
  webRuntime.webRuntime = true;
  CHECK((int)detectWith(reg, proc("chat-app.exe", 205, 0, "", 59000), {}, {}, gameWindow(), 60000,
                        webRuntime).decision != (int)DetectionResult::Decision::Detected);
  GameDefinition oldHostedApp;
  oldHostedApp.id = "d:runtime:web-host";
  oldHostedApp.name = "Hosted App";
  oldHostedApp.executables = {"hosted-app.exe"};
  oldHostedApp.installPaths = {"c:\\apps\\hosted\\"};
  oldHostedApp.launchers = {{"runtime", "web-host"}};
  oldHostedApp.productType = "game";
  reg.mergeDiscovered(oldHostedApp);
  CHECK_EQ((int)detectWith(reg, proc("hosted-app.exe", 209, 0, "c:\\apps\\hosted\\hosted-app.exe", 59000),
                           {}, {}, gameWindow(), 60000, webRuntime, 3000).decision,
           (int)DetectionResult::Decision::Ignored);
  GameDefinition staleRuntimeProduct;
  staleRuntimeProduct.id = "d:runtime:old-gui";
  staleRuntimeProduct.name = "Old GUI False Positive";
  staleRuntimeProduct.executables = {"old-gui.exe"};
  staleRuntimeProduct.installPaths = {"c:\\apps\\old-gui\\"};
  staleRuntimeProduct.launchers = {{"runtime", "old-gui"}};
  staleRuntimeProduct.productType = "game";
  reg.mergeDiscovered(staleRuntimeProduct);
  CHECK((int)detectWith(reg,
                        proc("old-gui.exe", 211, 0, "c:\\apps\\old-gui\\old-gui.exe", 59000),
                        {}, {}, gameWindow(), 60000, graphicsRuntime(), 10000).decision !=
        (int)DetectionResult::Decision::Detected);
  CHECK_EQ((int)detectWith(reg, proc("explorer.exe", 212), {}, {}, fullscreenGui, 60000,
                           graphicsRuntime(true), 10000).decision,
           (int)DetectionResult::Decision::Ignored);
  const ProcessInfo mediaPlayer =
      proc("player.exe", 207, 0, "c:\\tools\\player.exe", 59000,
           "player.exe c:\\videos\\movie.mkv --fullscreen");
  CHECK_EQ((int)detectWith(reg, mediaPlayer, {}, {}, gameWindow(true, "movie.mkv"), 60000,
                           graphicsRuntime(), 3000).decision,
           (int)DetectionResult::Decision::Ignored);
  RuntimeFacts mediaFramework = graphicsRuntime();
  mediaFramework.mediaRuntime = true;
  CHECK_EQ((int)detectWith(reg, proc("player.exe", 208, 0, "c:\\tools\\player.exe", 59000),
                           {}, {}, gameWindow(), 60000, mediaFramework, 3000).decision,
           (int)DetectionResult::Decision::Ignored);
  CHECK_EQ((int)detectWith(reg, proc("background.exe", 204)).decision,
           (int)DetectionResult::Decision::Ignored);
}

static void testDetectorLauncherChain()
{
  TestDir dir("detector-hint");
  GameRegistry reg;
  reg.setPath((dir.root / "games.json").string());
  reg.load();
  GameDefinition game;
  game.id = "d:steam:1001";
  game.name = "Launcher Game";
  game.installPaths = {"c:\\steam\\lgame\\"};
  game.launchers = {{"steam", "1001"}};
  game.productType = "game";

  auto chain = [](uint32_t id) {
    if (id == 300 || id == 303 || id == 304)
      return std::vector<uint32_t>{id, 301, 302};
    return std::vector<uint32_t>{id};
  };
  auto lookup = [](uint32_t id) {
    ProcessInfo p;
    p.pid = id;
    if (id == 301)
      p.exe = "steam.exe";
    return p;
  };

  const ProcessInfo renderer = proc("real-renderer.exe", 300, 301, "c:\\steam\\lgame\\bin\\real-renderer.exe");
  const auto detectedResult =
      detectWith(reg, renderer, chain, lookup, gameWindow(), 60000, graphicsRuntime(), 0, &game);
  CHECK_EQ((int)detectedResult.decision, (int)DetectionResult::Decision::Detected);
  CHECK_EQ(detectedResult.gameId, std::string("d:steam:1001"));
  CHECK_EQ(detectedResult.launcher, std::string("steam"));
  CHECK(reg.discoveredGames().empty());
  GameDefinition qualified = game;
  qualified.executables = {renderer.exe};
  reg.mergeDiscovered(qualified);
  CHECK_EQ(reg.discoveredGames().size(), (size_t)1);

  // Launcher ancestry and directory containment cannot admit a helper without
  // renderer evidence.
  const ProcessInfo helper = proc("helper.exe", 303, 301, "c:\\steam\\lgame\\helper.exe");
  const auto helperResult =
      detectWith(reg, helper, chain, lookup, gameWindow(), 60000, RuntimeFacts{}, 0, &game);
  CHECK((int)helperResult.decision != (int)DetectionResult::Decision::Detected);

  const ProcessInfo arbitrary = proc("arbitrary.exe", 304, 301, "c:\\other\\arbitrary.exe");
  const auto arbitraryResult = detectWith(reg, arbitrary, chain, lookup, gameWindow());
  CHECK((int)arbitraryResult.decision != (int)DetectionResult::Decision::Detected);
}

static void testDetectorUserIgnoreWins()
{
  GameRegistry reg;
  reg.setPath((fs::temp_directory_path() / "shard-tests-det4.json").string());
  reg.load();
  GameDefinition game;
  game.name = "Ignored Game";
  game.executables = {"igame.exe"};
  reg.upsertUserGame(game);
  reg.addIgnoredExe("igame.exe");
  WindowFacts window = gameWindow();
  window.fullscreen = true;
  const auto result = detectWith(reg, proc("igame.exe", 400), {}, {}, window, 60000, graphicsRuntime(true));
  CHECK_EQ((int)result.decision, (int)DetectionResult::Decision::Ignored);
}

static void testDetectorMultiExeIdentity()
{
  GameRegistry reg;
  reg.setPath((fs::temp_directory_path() / "shard-tests-det5.json").string());
  reg.load();
  GameDefinition game;
  game.name = "Multi Exe Game";
  game.executables = {"main.exe", "win64-shipping.exe"};
  reg.upsertUserGame(game);
  const auto a = detectWith(reg, proc("main.exe", 500), {}, {}, gameWindow(false));
  const auto b = detectWith(reg, proc("win64-shipping.exe", 501), {}, {}, gameWindow(false));
  CHECK_EQ((int)a.decision, (int)DetectionResult::Decision::Detected);
  CHECK_EQ((int)b.decision, (int)DetectionResult::Decision::Detected);
  CHECK_EQ(a.gameId, b.gameId);
}

static void testDetectorEmulatorFlag()
{
  GameRegistry reg;
  reg.setPath((fs::temp_directory_path() / "shard-tests-det7.json").string());
  reg.load();
  GameDefinition game;
  game.id = "d:custom:emu:dolphin";
  game.name = "Dolphin";
  game.executables = {"dolphin.exe"};
  game.productType = "game";
  game.emulator = true;
  reg.mergeDiscovered(game);
  const auto result =
      detectWith(reg, proc("dolphin.exe", 600), {}, {}, gameWindow(), 60000, graphicsRuntime());
  CHECK_EQ((int)result.decision, (int)DetectionResult::Decision::Detected);
  CHECK(result.emulator);
}

// ---------------------------------------------------------------- sessions --

static void testSessionLifecycle()
{
  GameSessionManager mgr;
  std::vector<std::pair<std::string, nlohmann::json>> events;
  mgr.setSink([&](const char* type, const nlohmann::json& params) {
    events.push_back({type, params});
  });

  mgr.onDetected(detected("u:test", "Test Game", 85), proc("test.exe", 700, 0, "", 1000));
  CHECK_EQ(mgr.count(), (size_t)1);
  CHECK(mgr.primary().primary);
  CHECK_EQ(events.size(), (size_t)1);
  CHECK_EQ(events[0].second["state"], std::string("started"));

  // Alt-tab / minimize: window metadata changes, the session survives.
  mgr.updateWindow(700, "Test Game", "GAME", true, true);
  mgr.updateWindow(700, "", "GAME", false, false);
  CHECK_EQ(mgr.count(), (size_t)1);
  const GameSession s = mgr.primary();
  CHECK(!s.hasWindow); // window state is metadata, not the source of truth

  // Re-detection refreshes, never duplicates or re-emits.
  mgr.onDetected(detected("u:test", "Test Game", 90), proc("test.exe", 700, 0, "", 1000));
  CHECK_EQ(mgr.count(), (size_t)1);
  CHECK_EQ(events.size(), (size_t)1);

  // Process exit ends the session.
  mgr.onProcessExited(700);
  CHECK_EQ(mgr.count(), (size_t)0);
  CHECK_EQ(events.size(), (size_t)2);
  CHECK_EQ(events[1].second["state"], std::string("ended"));
}

static void testSessionMultiPidDedupe()
{
  // A game that spawns several processes produces ONE session (no duplicate
  // detection popups) and survives when the tracked process exits.
  GameSessionManager mgr;
  std::vector<std::string> states;
  mgr.setSink([&](const char* type, const nlohmann::json& params) {
    if (std::strcmp(type, "game.session") == 0)
      states.push_back(params["state"]);
  });

  mgr.onDetected(detected("u:multi", "Multi Game", 85), proc("main.exe", 800, 0, "", 1000));
  mgr.onDetected(detected("u:multi", "Multi Game", 85), proc("helper.exe", 801, 0, "", 2000));
  mgr.onDetected(detected("u:multi", "Multi Game", 85), proc("launcher.exe", 802, 0, "", 3000));
  CHECK_EQ(mgr.count(), (size_t)1); // one session for the whole family
  CHECK_EQ(states.size(), (size_t)1);
  CHECK_EQ(states[0], std::string("started"));

  const GameSession s = mgr.primary();
  CHECK_EQ(s.pids.size(), (size_t)3);
  CHECK_EQ(s.pid, (uint32_t)802); // newest process is active

  // The active process dies but the game lives on: session survives, active
  // pid moves to the newest survivor.
  mgr.onProcessExited(802);
  CHECK_EQ(mgr.count(), (size_t)1);
  CHECK_EQ(mgr.primary().pid, (uint32_t)801);
  CHECK_EQ(states.size(), (size_t)1); // no spurious events

  // sessionForPid resolves any family member.
  CHECK(mgr.sessionForPid(800) != nullptr);
  CHECK(mgr.sessionForPid(801) != nullptr);

  // Last pid exits: session ends.
  mgr.onProcessExited(801);
  mgr.onProcessExited(800);
  CHECK_EQ(mgr.count(), (size_t)0);
  CHECK_EQ(states.size(), (size_t)2);
  CHECK_EQ(states[1], std::string("ended"));
}

static void testSessionPrimarySwitchAndFocus()
{
  GameSessionManager mgr;
  std::vector<std::string> states;
  mgr.setSink([&](const char* type, const nlohmann::json& params) {
    if (std::strcmp(type, "game.session") == 0)
      states.push_back(params["state"]);
  });

  mgr.onDetected(detected("u:game-a", "Game A", 80), proc("a.exe", 900, 0, "", 1000));
  mgr.onDetected(detected("u:game-b", "Game B", 85), proc("b.exe", 901, 0, "", 2000));
  CHECK_EQ(mgr.count(), (size_t)2);
  // A newly started game, even a focused one, waits for the owner loop's
  // focus debounce instead of taking over capture on detection.
  CHECK_EQ(mgr.primary().gameId, std::string("u:game-a"));

  // The user keeps game B focused: the owner loop debounces and then switches.
  CHECK(mgr.sessionForPid(901) != nullptr);
  mgr.setPrimaryByGameId("u:game-b");
  CHECK_EQ(mgr.primary().gameId, std::string("u:game-b"));
  bool sawPrimary = false;
  for (const auto& st : states)
    if (st == "primary")
      sawPrimary = true;
  CHECK(sawPrimary);

  // B exits -> A takes over immediately.
  mgr.onProcessExited(901);
  CHECK_EQ(mgr.count(), (size_t)1);
  CHECK_EQ(mgr.primary().gameId, std::string("u:game-a"));
}

// ---------------------------------------------------------------- launchers

static void writeFile(const fs::path& p, const std::string& content)
{
  fs::create_directories(p.parent_path());
  std::ofstream out(p);
  out << content;
}

static void appendU32(std::string& out, uint32_t value)
{
  for (int shift = 0; shift < 32; shift += 8)
    out.push_back(static_cast<char>((value >> shift) & 0xff));
}

static void appendU64(std::string& out, uint64_t value)
{
  appendU32(out, static_cast<uint32_t>(value));
  appendU32(out, static_cast<uint32_t>(value >> 32));
}

static void writeSteamAppInfo(const fs::path& path,
                              const std::vector<std::pair<uint32_t, std::string>>& products)
{
  std::string bytes;
  appendU32(bytes, 0x07564429); // appinfo v41
  appendU32(bytes, 1);          // public universe
  appendU64(bytes, 0);          // patched with string-table offset below

  for (const auto& [appid, type] : products) {
    std::string kv;
    kv.push_back(0); appendU32(kv, 0); // appinfo
    kv.push_back(0); appendU32(kv, 1); // common
    kv.push_back(1); appendU32(kv, 2); // type
    kv.append(type);
    kv.push_back('\0');
    kv.push_back(8); // end common
    kv.push_back(8); // end appinfo

    appendU32(bytes, appid);
    appendU32(bytes, static_cast<uint32_t>(60 + kv.size()));
    appendU32(bytes, 2); // info state
    appendU32(bytes, 0); // last updated
    appendU64(bytes, 0); // PICS token
    bytes.append(20, '\0');
    appendU32(bytes, 0); // change number
    bytes.append(20, '\0');
    bytes.append(kv);
  }
  appendU32(bytes, 0); // app-entry terminator

  const uint64_t tableOffset = bytes.size();
  for (int i = 0; i < 8; i++)
    bytes[8 + i] = static_cast<char>((tableOffset >> (i * 8)) & 0xff);
  appendU32(bytes, 3);
  for (const char* value : {"appinfo", "common", "type"}) {
    bytes.append(value);
    bytes.push_back('\0');
  }

  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

static void testSteamDiscovery()
{
  TestDir dir("steam");
  const fs::path steamRoot = dir.root / "Steam";
  writeFile(steamRoot / "steamapps" / "libraryfolders.vdf",
            "\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"" + dir.root.string() +
                "\\\\Steam\"\n\t}\n}\n");
  writeFile(steamRoot / "steamapps" / "appmanifest_730.acf",
            "\"AppState\"\n{\n\t\"appid\"\t\t\"730\"\n\t\"name\"\t\t\"Counter-Strike 2\"\n\t\"installdir\"\t\t"
            "\"cs2\"\n}\n");
  writeFile(steamRoot / "steamapps" / "common" / "cs2" / "cs2.exe", "x");
  writeFile(steamRoot / "steamapps" / "common" / "cs2" / "setup.exe", "x");
  // Tool apps (redistributables) are skipped.
  writeFile(steamRoot / "steamapps" / "appmanifest_228980.acf",
            "\"AppState\"\n{\n\t\"name\"\t\t\"Steamworks Common Redistributables\"\n\t\"installdir\"\t\t"
            "\"Steamworks Redist\"\n}\n");
  writeFile(steamRoot / "steamapps" / "common" / "Steamworks Redist" / "vcredist_x64.exe", "x");
  writeFile(steamRoot / "steamapps" / "appmanifest_431960.acf",
            "\"AppState\"\n{\n\t\"name\"\t\t\"Wallpaper Engine\"\n\t\"installdir\"\t\t"
            "\"wallpaper_engine\"\n}\n");
  writeFile(steamRoot / "steamapps" / "common" / "wallpaper_engine" / "wallpaper64.exe", "x");
  writeFile(steamRoot / "steamapps" / "appmanifest_4091970.acf",
            "\"AppState\"\n{\n\t\"name\"\t\t\"Baballonia\"\n\t\"installdir\"\t\t"
            "\"Baballonia\"\n}\n");
  writeFile(steamRoot / "steamapps" / "common" / "Baballonia" / "Baballonia.exe", "x");
  writeSteamAppInfo(steamRoot / "appcache" / "appinfo.vdf",
                    {{730, "Game"}, {228980, "Tool"}, {431960, "Application"}, {4091970, "Application"}});

  ScanContext ctx;
  ctx.steamLibraryFile = (steamRoot / "steamapps" / "libraryfolders.vdf").string();
  ctx.steamAppInfoFile = (steamRoot / "appcache" / "appinfo.vdf").string();
  const auto games = LauncherDiscovery::scanSteam(ctx);
  CHECK_EQ(games.size(), (size_t)4);
  const auto findProduct = [&](const std::string& id) -> const GameDefinition* {
    const auto it = std::find_if(games.begin(), games.end(),
                                 [&](const GameDefinition& game) { return game.id == id; });
    return it == games.end() ? nullptr : &*it;
  };
  const GameDefinition* cs2 = findProduct("d:steam:730");
  const GameDefinition* wallpaper = findProduct("d:steam:431960");
  const GameDefinition* baballonia = findProduct("d:steam:4091970");
  CHECK(cs2 != nullptr);
  CHECK(wallpaper != nullptr);
  CHECK(baballonia != nullptr);
  if (cs2) {
    CHECK_EQ(cs2->productType, std::string("game"));
    CHECK(cs2->executables.empty()); // Steam ACF never recursively claims an install tree.
  }
  if (wallpaper) CHECK_EQ(wallpaper->productType, std::string("software"));
  if (baballonia) CHECK_EQ(baballonia->productType, std::string("software"));

  GameRegistry registry;
  registry.setPath((dir.root / "games.json").string());
  registry.load();
  LauncherDiscovery discovery;
  GameDefinition contaminated;
  contaminated.id = "d:steam:431960";
  contaminated.name = "Wallpaper Engine";
  contaminated.executables = {"wallpaperui.exe"};
  contaminated.productType = "game";
  registry.mergeDiscovered(contaminated);
  CHECK(registry.findByExe("wallpaperui.exe") != nullptr);
  CHECK(registry.discardNonGameProduct("d:steam:431960"));
  CHECK(registry.findByExe("wallpaperui.exe") == nullptr);
  CHECK(!registry.isIgnoredExe("wallpaperui.exe"));
  discovery.setContext(ctx);
  const auto scan = discovery.scanAll();
  CHECK_EQ(scan.products.size(), (size_t)4);
  CHECK(registry.discoveredGames().empty());
}

// Real libraryfolders.vdf nests an "apps" block inside every library. The
// closing braces must not re-parent later libraries, or every game outside
// the first library loses its launcher identity and is never detected.
static void testSteamSecondaryLibraries()
{
  TestDir dir("steam-libraries");
  const fs::path steamRoot = dir.root / "Steam";
  const fs::path secondRoot = dir.root / "SteamLibrary";
  const std::string escapedSteam = jsonEscape(steamRoot.string());
  const std::string escapedSecond = jsonEscape(secondRoot.string());
  writeFile(steamRoot / "steamapps" / "libraryfolders.vdf",
            "\"libraryfolders\"\n{\n"
            "\t\"0\"\n\t{\n\t\t\"path\"\t\t\"" + escapedSteam + "\"\n\t\t\"label\"\t\t\"\"\n"
            "\t\t\"apps\"\n\t\t{\n\t\t\t\"730\"\t\t\"1\"\n\t\t}\n\t}\n"
            "\t\"1\"\n\t{\n\t\t\"path\"\t\t\"" + escapedSecond + "\"\n\t\t\"label\"\t\t\"}\"\n"
            "\t\t\"apps\"\n\t\t{\n\t\t\t\"1091500\"\t\t\"1\"\n\t\t\t\"270880\"\t\t\"1\"\n\t\t}\n\t}\n"
            "}\n");
  writeFile(steamRoot / "steamapps" / "appmanifest_730.acf",
            "\"AppState\"\n{\n\t\"appid\"\t\t\"730\"\n\t\"name\"\t\t\"Counter-Strike 2\"\n\t\"installdir\"\t\t"
            "\"cs2\"\n}\n");
  writeFile(steamRoot / "steamapps" / "common" / "cs2" / "cs2.exe", "x");
  // Nested manifest sections must not hide later scalar keys either.
  writeFile(secondRoot / "steamapps" / "appmanifest_1091500.acf",
            "\"AppState\"\n{\n\t\"appid\"\t\t\"1091500\"\n\t\"InstalledDepots\"\n\t{\n\t\t\"1091501\"\n\t\t{\n"
            "\t\t\t\"manifest\"\t\t\"1\"\n\t\t}\n\t}\n\t\"name\"\t\t\"Cyberpunk 2077\"\n"
            "\t\"installdir\"\t\t\"Cyberpunk 2077\"\n}\n");
  writeFile(secondRoot / "steamapps" / "common" / "Cyberpunk 2077" / "bin" / "x64" / "Cyberpunk2077.exe", "x");
  writeFile(secondRoot / "steamapps" / "appmanifest_270880.acf",
            "\"AppState\"\n{\n\t\"appid\"\t\t\"270880\"\n\t\"name\"\t\t\"American Truck Simulator\"\n"
            "\t\"installdir\"\t\t\"American Truck Simulator\"\n}\n");
  writeFile(secondRoot / "steamapps" / "common" / "American Truck Simulator" / "bin" / "win_x64" / "amtrucks.exe", "x");
  writeFile(secondRoot / "steamapps" / "appmanifest_3329480.acf",
            "\"AppState\"\n{\n\t\"appid\"\t\t\"3329480\"\n\t\"name\"\t\t\"Face Tracking Tool\"\n"
            "\t\"installdir\"\t\t\"facetracking\"\n}\n");
  writeFile(secondRoot / "steamapps" / "common" / "facetracking" / "facetracking.exe", "x");
  writeSteamAppInfo(steamRoot / "appcache" / "appinfo.vdf",
                    {{730, "Game"}, {1091500, "Game"}, {270880, "Game"}, {3329480, "Application"}});

  ScanContext ctx;
  ctx.steamLibraryFile = (steamRoot / "steamapps" / "libraryfolders.vdf").string();
  ctx.steamAppInfoFile = (steamRoot / "appcache" / "appinfo.vdf").string();
  const auto games = LauncherDiscovery::scanSteam(ctx);
  CHECK_EQ(games.size(), (size_t)4);
  const auto findProduct = [&](const std::string& id) -> const GameDefinition* {
    const auto it = std::find_if(games.begin(), games.end(),
                                 [&](const GameDefinition& game) { return game.id == id; });
    return it == games.end() ? nullptr : &*it;
  };
  const GameDefinition* cyberpunk = findProduct("d:steam:1091500");
  const GameDefinition* trucks = findProduct("d:steam:270880");
  const GameDefinition* tool = findProduct("d:steam:3329480");
  CHECK(findProduct("d:steam:730") != nullptr);
  CHECK(cyberpunk != nullptr);
  CHECK(trucks != nullptr);
  CHECK(tool != nullptr);
  if (tool)
    CHECK_EQ(tool->productType, std::string("software"));
  if (!cyberpunk || !trucks)
    return;
  CHECK_EQ(cyberpunk->productType, std::string("game"));
  CHECK_EQ(trucks->name, std::string("American Truck Simulator"));

  // The secondary-library product identifies the real engine process (no
  // Unity runtime, no paired gaming input) once it renders a capture window.
  GameRegistry reg;
  reg.setPath((dir.root / "games.json").string());
  reg.load();
  const std::string gamePath =
      toLower((secondRoot / "steamapps" / "common" / "Cyberpunk 2077" / "bin" / "x64" / "Cyberpunk2077.exe").string());
  const auto game = detectWith(reg, proc("cyberpunk2077.exe", 1200, 0, gamePath), {}, {},
                               gameWindow(false, "Cyberpunk 2077 (C) 2020 by CD Projekt RED"), 60000,
                               graphicsRuntime(), 0, cyberpunk);
  CHECK_EQ((int)game.decision, (int)DetectionResult::Decision::Detected);
  CHECK_EQ(game.gameId, std::string("d:steam:1091500"));

  // Application-class products in the same library remain non-games.
  const std::string toolPath =
      toLower((secondRoot / "steamapps" / "common" / "facetracking" / "facetracking.exe").string());
  const auto app = detectWith(reg, proc("facetracking.exe", 1201, 0, toolPath), {}, {}, gameWindow(),
                              60000, gameInputRuntime(), 5000, tool, 5000);
  CHECK_EQ((int)app.decision, (int)DetectionResult::Decision::Ignored);
}

static void testEpicDiscovery()
{
  TestDir dir("epic");
  const fs::path manifests = dir.root / "Manifests";
  writeFile(manifests / "Game.item",
            R"({"AppName":"Fortnite","DisplayName":"Fortnite","InstallLocation":")" +
                jsonEscape(dir.root.string()) + R"(\\Fortnite","LaunchExecutable":"FortniteLauncher.exe"})");
  writeFile(manifests / "ThirdParty.item",
            R"({"AppName":"xyz","DisplayName":"Redirector","InstallLocation":")" +
                jsonEscape(dir.root.string()) + R"(\\x","LaunchExecutable":"x.exe","AppCategories":["third-party"]})");
  writeFile(dir.root / "Fortnite" / "FortniteClient-Win64-Shipping.exe", "x");

  ScanContext ctx;
  ctx.epicManifestsDir = manifests.string();
  const auto games = LauncherDiscovery::scanEpic(ctx);
  CHECK_EQ(games.size(), (size_t)1);
  if (!games.empty()) {
    CHECK_EQ(games[0].name, std::string("Fortnite"));
    CHECK(games[0].executables.empty());
  }
}

static void testHeroicDiscovery()
{
  TestDir dir("heroic");
  const fs::path cfg = dir.root / ".config" / "heroic" / "games_config";
  writeFile(cfg / "Hades.json",
            R"({"app_name":"Hades","title":"Hades","install":{"path":")" +
                jsonEscape((dir.root / "Hades").string()) + R"(","platform":"windows"}})");
  writeFile(cfg / "NotInstalled.json",
            R"({"app_name":"Ghost","title":"Ghost","install":{"path":"Z:\\nowhere","platform":"windows"}})");
  writeFile(dir.root / "Hades" / "Hades.exe", "x");

  ScanContext ctx;
  ctx.heroicConfigDir = (dir.root / ".config" / "heroic").string();
  const auto games = LauncherDiscovery::scanHeroic(ctx);
  CHECK_EQ(games.size(), (size_t)1); // only installed entries
  if (!games.empty()) {
    CHECK_EQ(games[0].name, std::string("Hades"));
    CHECK_EQ(games[0].launchers[0].type, std::string("heroic"));
    CHECK(games[0].executables.empty());
  }
}


// Small fake registry helper (map-backed; must match the std::function shape).
struct FakeRegistryHelper {
  std::map<std::string, std::string> values;
  std::map<std::string, std::vector<std::string>> keys;
  std::string read(const std::string& hive, const std::string& keyPath, const std::string& valueName)
  {
    auto it = values.find(hive + "\\" + keyPath + "\\" + valueName);
    return it == values.end() ? std::string() : it->second;
  }
  std::vector<std::string> list(const std::string& hive, const std::string& keyPath)
  {
    auto it = keys.find(hive + "\\" + keyPath);
    return it == keys.end() ? std::vector<std::string>() : it->second;
  }
  void set(const std::string& hive, const std::string& keyPath, const std::string& valueName,
           const std::string& value)
  {
    values[hive + "\\" + keyPath + "\\" + valueName] = value;
  }
  void addSubKey(const std::string& hive, const std::string& keyPath, const std::string& sub)
  {
    keys[hive + "\\" + keyPath].push_back(sub);
  }
};

static void testMsStoreDiscovery()
{
  TestDir dir("msstore");
  const fs::path pkgRoot = dir.root / "Microsoft.TestGame_8wekyb3d8bbwe";
  writeFile(pkgRoot / "AppxManifest.xml",
            R"(<?xml version="1.0"?><Package xmlns="http://schemas.microsoft.com/appx/manifest/foundation/windows10">
<Identity Name="Microsoft.TestGame_8wekyb3d8bbwe" Publisher="CN=Test" Version="1.0.0.0"/>
<Properties><DisplayName>ms-resource:AppName</DisplayName></Properties>
<Applications><Application Id="App" Executable="TestGame.exe" /></Applications>
<Extensions><Extension Category="windows.fullTrustProcess" /></Extensions>
</Package>)");
  // Bloat package (Store app) must be skipped.
  writeFile(dir.root / "Microsoft.StorePurchaseApp_8wekyb3d8bbwe" / "AppxManifest.xml",
            R"(<Package><Identity Name="Microsoft.StorePurchaseApp_8wekyb3d8bbwe" Publisher="CN=X" Version="1.0"/>
<Applications><Application Id="App" Executable="spa.exe" /></Applications>
<Extensions><Extension Category="windows.fullTrustProcess" /></Extensions></Package>)");

  FakeRegistryHelper fr;
  fr.addSubKey("HKCU", "SOFTWARE\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\"
                       "AppModel\\Repository\\Packages",
               "Microsoft.TestGame_8wekyb3d8bbwe");
  fr.addSubKey("HKCU", "SOFTWARE\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\"
                       "AppModel\\Repository\\Packages",
               "Microsoft.StorePurchaseApp_8wekyb3d8bbwe");
  fr.set("HKCU", "SOFTWARE\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\"
                 "AppModel\\Repository\\Packages\\Microsoft.TestGame_8wekyb3d8bbwe",
         "PackageRootFolder", pkgRoot.string());
  fr.set("HKCU", "SOFTWARE\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\"
                 "AppModel\\Repository\\Packages\\Microsoft.StorePurchaseApp_8wekyb3d8bbwe",
         "PackageRootFolder", (dir.root / "Microsoft.StorePurchaseApp_8wekyb3d8bbwe").string());

  ScanContext ctx;
  ctx.readRegistry = [&](const std::string& h, const std::string& k, const std::string& v) {
    return fr.read(h, k, v);
  };
  ctx.listRegistryKeys = [&](const std::string& h, const std::string& k) { return fr.list(h, k); };
  ctx.msStorePackagesKey = "SOFTWARE\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\"
                           "AppModel\\Repository\\Packages";
  const auto games = LauncherDiscovery::scanMsStore(ctx);
  CHECK_EQ(games.size(), (size_t)1); // bloat filtered out
  if (!games.empty())
    CHECK_EQ(games[0].id, std::string("d:msstore:Microsoft.TestGame_8wekyb3d8bbwe"));
}

static void testGogDiscovery()
{
  FakeRegistryHelper fr;
  fr.addSubKey("HKLM", "SOFTWARE\\WOW6432Node\\GOG.com\\Games", "1207658910");
  fr.set("HKLM", "SOFTWARE\\WOW6432Node\\GOG.com\\Games\\1207658910", "gameName", "The Witcher 3");
  fr.set("HKLM", "SOFTWARE\\WOW6432Node\\GOG.com\\Games\\1207658910", "gameExe",
         "games\\The Witcher 3\\bin\\x64\\witcher3.exe");
  fr.set("HKLM", "SOFTWARE\\WOW6432Node\\GOG.com\\Games\\1207658910", "path", "C:\\GOG Games\\The Witcher 3");

  ScanContext ctx;
  ctx.readRegistry = [&](const std::string& h, const std::string& k, const std::string& v) {
    return fr.read(h, k, v);
  };
  ctx.listRegistryKeys = [&](const std::string& h, const std::string& k) { return fr.list(h, k); };
  const auto games = LauncherDiscovery::scanGog(ctx);
  CHECK_EQ(games.size(), (size_t)1);
  if (!games.empty())
    CHECK_EQ(games[0].name, std::string("The Witcher 3"));
}

static void testRiotDiscovery()
{
  TestDir dir("riot");
  writeFile(dir.root / "RiotClientInstalls.json",
            R"({"associated_game_clients":{"valorant_live":{"product_install_full_path":")" +
                jsonEscape((dir.root / "VALORANT").string()) + R"(","product_name":"VALORANT"}}})");
  writeFile(dir.root / "VALORANT" / "VALORANT.exe", "x");

  ScanContext ctx;
  ctx.riotInstallsFile = (dir.root / "RiotClientInstalls.json").string();
  const auto games = LauncherDiscovery::scanRiot(ctx);
  CHECK_EQ(games.size(), (size_t)1);
  if (!games.empty()) {
    CHECK_EQ(games[0].name, std::string("VALORANT"));
    CHECK(games[0].executables.empty());
  }
}


static void testExplicitOverridesAndInfrastructure()
{
  TestDir dir("explicit-overrides");
  GameRegistry reg;
  reg.setPath((dir.root / "games.json").string());
  reg.load();

  // Generic helper names do not need a maintained deny list. Without positive
  // identity, even a game-oriented runtime is insufficient once the process
  // is outside the current launch episode.
  const auto helper = detectWith(reg, proc("launch.exe", 700), {}, {}, gameWindow(), 60000,
                                 graphicsRuntime(true));
  CHECK((int)helper.decision != (int)DetectionResult::Decision::Detected);

  GameDefinition explicitHelper;
  explicitHelper.name = "Launch Game";
  explicitHelper.executables = {"launch.exe"};
  reg.upsertUserGame(explicitHelper);
  const auto userOverride = detectWith(reg, proc("launch.exe", 701), {}, {}, gameWindow(false));
  CHECK_EQ((int)userOverride.decision, (int)DetectionResult::Decision::Detected);

  // Ordinary application names are not hard-coded. An explicit user mapping
  // remains authoritative.
  GameDefinition explicitOrdinary;
  explicitOrdinary.name = "Custom App Game";
  explicitOrdinary.executables = {"custom-app.exe"};
  reg.upsertUserGame(explicitOrdinary);
  const auto ordinary = detectWith(reg, proc("custom-app.exe", 702), {}, {}, gameWindow(false));
  CHECK_EQ((int)ordinary.decision, (int)DetectionResult::Decision::Detected);
}
static void testInstallPathFallbackStrongEvidence()
{
  GameRegistry reg;
  reg.setPath((fs::temp_directory_path() / "shard-tests-fallback.json").string());
  reg.load();
  GameDefinition game;
  game.id = "d:steam:999";
  game.name = "MyGame";
  game.installPaths = {"c:\\games\\mygame\\"};
  game.productType = "game";
  game.source = GameSource::Discovered;
  reg.mergeDiscovered(game);

  const ProcessInfo helper = proc("helper.exe", 800, 0, "c:\\games\\mygame\\helper.exe");
  const auto noRenderer = detectWith(reg, helper, {}, {}, gameWindow());
  CHECK((int)noRenderer.decision != (int)DetectionResult::Decision::Detected);

  // Anti-cheat/protected games may deny module enumeration. A known installed
  // product must leave Candidate after a short stable foreground dwell.
  const auto protectedCandidate =
      detectWith(reg, helper, {}, {}, gameWindow(), 60000, RuntimeFacts{}, 1000);
  CHECK((int)protectedCandidate.decision != (int)DetectionResult::Decision::Detected);
  const auto protectedGame =
      detectWith(reg, helper, {}, {}, gameWindow(), 60000, RuntimeFacts{}, 1600);
  CHECK_EQ((int)protectedGame.decision, (int)DetectionResult::Decision::Detected);
  CHECK_EQ(protectedGame.gameId, std::string("d:steam:999"));

  const auto renderer =
      detectWith(reg, helper, {}, {}, gameWindow(), 60000, graphicsRuntime());
  CHECK_EQ((int)renderer.decision, (int)DetectionResult::Decision::Detected);
  CHECK_EQ(renderer.gameId, std::string("d:steam:999"));

  const auto backgroundRenderer =
      detectWith(reg, helper, {}, {}, gameWindow(false), 60000, graphicsRuntime());
  CHECK_EQ((int)backgroundRenderer.decision, (int)DetectionResult::Decision::Detected);
}

static void testEditorsAndVisibleGames()
{
  TestDir dir("editors-visible-games");
  GameRegistry reg;
  reg.setPath((dir.root / "games.json").string());
  reg.load();
  RuntimeFacts editor = gameInputRuntime();
  editor.gameRuntime = true;
  // VRChat avatar authoring: controller and engine DLLs are not game identity
  // when the process is Unity Editor, regardless of focus or dwell.
  const ProcessInfo unity = proc("unity.exe", 950, 0, "c:\\unity\\editor\\unity.exe", 59000,
                                 "unity.exe -projectPath c:\\avatars\\my-avatar");
  for (bool foreground : {false, true}) {
    CHECK_EQ((int)detectWith(reg, unity, {}, {}, gameWindow(foreground, "My Avatar - Unity"),
                            60000, editor, 10000, nullptr, 10000).decision,
             (int)DetectionResult::Decision::Ignored);
  }
  // Old learned false positives and even misleading launcher containment
  // must not overrule the editor role.
  GameDefinition learned;
  learned.id = "d:runtime:unity";
  learned.name = "My Avatar";
  learned.executables = {"unity.exe"};
  learned.productType = "game";
  reg.mergeDiscovered(learned);
  CHECK_EQ((int)detectWith(reg, unity, {}, {}, gameWindow(), 60000, editor, 5000).decision,
           (int)DetectionResult::Decision::Ignored);
  editor.editorRuntime = true;
  CHECK_EQ((int)detectWith(reg, proc("renamed-editor.exe", 951), {}, {}, gameWindow(),
                          60000, editor, 5000).decision, (int)DetectionResult::Decision::Ignored);
  WindowFacts editorWindow = gameWindow();
  editorWindow.windowClass = "UnityContainerWndClass";
  CHECK_EQ((int)detectWith(reg, proc("custom.exe", 952), {}, {}, editorWindow, 60000,
                          gameInputRuntime(), 5000).decision, (int)DetectionResult::Decision::Ignored);

  // Actual Unity games stay immediate, even before focus and with an editor
  // parent. Titles mentioning Unity/project/editor are never deny rules.
  for (const char* exe : {"vrchat.exe", "standalone.exe"}) {
    CHECK_EQ((int)detectWith(reg, proc(exe, 953, 950, "", 59000), {}, {},
                            gameWindow(false, "Unity Project Game"), 60000, graphicsRuntime(true)).decision,
             (int)DetectionResult::Decision::Detected);
  }
  // Already-running games on another monitor qualify after a visible dwell;
  // old processes need not be relaunched or clicked.
  const ProcessInfo oldGame = proc("old-game.exe", 954, 0, "", 1000);
  CHECK_EQ((int)detectWith(reg, oldGame, {}, {}, gameWindow(false), 60000,
                          graphicsRuntime(true), 0, nullptr, 1600).decision,
           (int)DetectionResult::Decision::Detected);
  CHECK_EQ((int)detectWith(reg, oldGame, {}, {}, gameWindow(false), 60000,
                          gameInputRuntime(), 0, nullptr, 2600).decision,
           (int)DetectionResult::Decision::Detected);
  CHECK_EQ((int)detectWith(reg, oldGame, {}, {}, gameWindow(false), 60000,
                          gameInputRuntime(), 0, nullptr, 500).decision,
           (int)DetectionResult::Decision::Candidate);
  CHECK_EQ((int)detectWith(reg, oldGame, {}, {}, gameWindow(false), 60000,
                          graphicsRuntime(), 0, nullptr, 60000).decision,
           (int)DetectionResult::Decision::Candidate);
  WindowFacts hidden = gameWindow(false);
  hidden.captureable = false;
  CHECK((int)detectWith(reg, oldGame, {}, {}, hidden, 60000,
                        graphicsRuntime(true), 0, nullptr, 60000).decision !=
        (int)DetectionResult::Decision::Detected);

  GameDefinition user;
  user.id = "u:editor";
  user.name = "Explicit editor recording";
  user.executables = {"unity.exe"};
  reg.upsertUserGame(user);
  CHECK_EQ((int)detectWith(reg, unity, {}, {}, gameWindow(false), 60000, editor).decision,
           (int)DetectionResult::Decision::Detected);
  reg.addIgnoredExe("unity.exe");
  CHECK_EQ((int)detectWith(reg, unity, {}, {}, gameWindow(false), 60000, editor).decision,
           (int)DetectionResult::Decision::Ignored);
}

static void writeBinary(const fs::path& p, const std::string& bytes)
{
  fs::create_directories(p.parent_path());
  std::ofstream out(p, std::ios::binary);
  out.write(bytes.data(), (std::streamsize)bytes.size());
}

// Minimal PE image: DOS header pointing at "PE\0\0" at 0x40, a COFF header with
// no optional header, then the named 40-byte section headers.
static std::string peWithSections(const std::vector<std::string>& names)
{
  std::string image(0x40, '\0');
  image[0] = 'M';
  image[1] = 'Z';
  image[0x3c] = 0x40;
  std::string coff(24, '\0');
  coff[0] = 'P';
  coff[1] = 'E';
  coff[6] = (char)names.size();
  image += coff;
  for (const auto& name : names) {
    std::string section(40, '\0');
    section.replace(0, name.size(), name);
    image += section;
  }
  return image + std::string(64, '\x90');
}

static void testGodotExportLayout()
{
  TestDir dir("godot-export");
  // Separate data pack next to the player, on Windows and Linux.
  writeBinary(dir.root / "split" / "MyGame.exe", peWithSections({".text"}));
  writeBinary(dir.root / "split" / "MyGame.pck", "GDPC");
  CHECK(isGodotExport(dir.root / "split" / "MyGame.exe"));
  writeBinary(dir.root / "linux" / "my_game.x86_64", "\x7f" "ELF");
  writeBinary(dir.root / "linux" / "my_game.pck", "GDPC");
  CHECK(isGodotExport(dir.root / "linux" / "my_game.x86_64"));
  // Pack embedded at the end of the executable.
  writeBinary(dir.root / "embedded" / "game.x86_64", std::string("\x7f" "ELF", 4) + std::string(32, '\0') + "GDPC");
  CHECK(isGodotExport(dir.root / "embedded" / "game.x86_64"));
  // Windows export templates reserve a "pck" section even when the pack is separate.
  writeBinary(dir.root / "template" / "game.exe", peWithSections({".text", ".rdata", "pck"}));
  CHECK(isGodotExport(dir.root / "template" / "game.exe"));

  // Ordinary executables, the editor binary, and unrelated packs are not Godot exports.
  writeBinary(dir.root / "plain" / "app.exe", peWithSections({".text", ".rdata", ".pckx"}));
  writeBinary(dir.root / "plain" / "other.pck", "GDPC");
  CHECK(!isGodotExport(dir.root / "plain" / "app.exe"));
  writeBinary(dir.root / "plain" / "godot_v4.3-stable_win64.exe", peWithSections({".text", ".rdata"}));
  CHECK(!isGodotExport(dir.root / "plain" / "godot_v4.3-stable_win64.exe"));
  writeBinary(dir.root / "plain" / "tiny.exe", "MZ");
  CHECK(!isGodotExport(dir.root / "plain" / "tiny.exe"));
  CHECK(!isGodotExport(dir.root / "plain" / "missing.exe"));
  CHECK(!isGodotExport(dir.root / "plain" / "other.pck"));
  CHECK(!isGodotExport(fs::path()));
}


static void testLiveUnknownEvidence()
{
  GameRegistry reg;
  reg.setPath((fs::temp_directory_path() / "shard-tests-live-unknown.json").string());
  reg.load();

  auto launcherChain = [](uint32_t id) { return std::vector<uint32_t>{id, 901}; };
  auto lookup = [](uint32_t id) {
    ProcessInfo process;
    process.pid = id;
    if (id == 901)
      process.exe = "steam.exe";
    return process;
  };

  const ProcessInfo child = proc("anything.exe", 900, 901, "c:\\other\\anything.exe");
  const auto ancestryOnly = detectWith(reg, child, launcherChain, lookup, gameWindow());
  CHECK((int)ancestryOnly.decision != (int)DetectionResult::Decision::Detected);

  // A recognized game runtime can still qualify on the first foreground tick.
  const auto immediate =
      detectWith(reg, child, launcherChain, lookup, gameWindow(), 1001, graphicsRuntime(true));
  CHECK_EQ((int)immediate.decision, (int)DetectionResult::Decision::Detected);
  CHECK(immediate.gameId.empty());

  const auto background =
      detectWith(reg, child, launcherChain, lookup, gameWindow(false), 1001, graphicsRuntime());
  CHECK((int)background.decision != (int)DetectionResult::Decision::Detected);
}

static void testRuntimeExecutablePersistence()
{
  TestDir dir("runtime-executable");
  const fs::path path = dir.root / "games.json";
  {
    GameRegistry registry;
    registry.setPath(path.string());
    registry.load();
    GameDefinition product;
    product.id = "d:steam:42";
    product.name = "Runtime Product";
    product.installPaths = {"c:\\games\\runtime\\"};
    product.launchers = {{"steam", "42"}};
    product.productType = "game";
    registry.mergeDiscovered(product);
    CHECK(registry.findByExe("qualified.exe") == nullptr);
    CHECK(registry.addRuntimeExecutable(product.id, "qualified.exe"));
  }
  {
    GameRegistry registry;
    registry.setPath(path.string());
    registry.load();
    const GameDefinition* qualified = registry.findByExe("qualified.exe");
    CHECK(qualified != nullptr);
    if (qualified)
      CHECK_EQ(qualified->id, std::string("d:steam:42"));
  }
}


static void testMinimizedKnownGames()
{
  TestDir dir("minimized-known-games");
  GameRegistry reg;
  reg.setPath((dir.root / "games.json").string());
  reg.load();
  GameDefinition shooter;
  shooter.id = "d:steam:4242";
  shooter.name = "Big Shooter";
  shooter.executables = {"bigshooter.exe"};
  shooter.installPaths = {"c:\\games\\bigshooter\\"};
  shooter.productType = "game";
  shooter.source = GameSource::Discovered;
  reg.mergeDiscovered(shooter);
  GameDefinition learned;
  learned.id = "d:runtime:indie";
  learned.name = "Indie";
  learned.executables = {"indie.exe"};
  learned.productType = "game";
  reg.mergeDiscovered(learned);
  GameDefinition user;
  user.name = "User Pick";
  user.executables = {"userpick.exe"};
  reg.upsertUserGame(user);

  // A game launched while another window had focus minimized itself: no
  // captureable surface and no client area, only a minimized top-level window.
  WindowFacts minimized;
  minimized.hasVisibleWindow = true;
  minimized.minimized = true;
  const auto detect = [&](const ProcessInfo& p, WindowFacts wf, RuntimeFacts runtime) {
    return detectWith(reg, p, {}, {}, wf, 60000, runtime);
  };
  const auto isDetected = [](const DetectionResult& r) {
    return r.decision == DetectionResult::Decision::Detected;
  };
  const ProcessInfo shooterProc = proc("bigshooter.exe", 1500, 0, "c:\\games\\bigshooter\\bigshooter.exe");
  const auto known = detect(shooterProc, minimized, graphicsRuntime());
  CHECK(isDetected(known));
  CHECK_EQ(known.gameId, std::string("d:steam:4242"));
  bool reason = false;
  for (const auto& r : known.reasons) reason = reason || r.signal == "minimized known game window";
  CHECK(reason);
  // Identity alone is not enough for a launcher product: it needs a renderer.
  CHECK(!isDetected(detect(shooterProc, minimized, RuntimeFacts{})));
  // Only exact executables qualify; install containment or unknown processes
  // still need a captureable window, whatever their runtime.
  CHECK(!isDetected(detect(proc("helper.exe", 1501, 0, "c:\\games\\bigshooter\\helper.exe"), minimized,
                           graphicsRuntime(true))));
  CHECK(!isDetected(detect(proc("unknown.exe", 1502, 0, "", 59000), minimized, graphicsRuntime(true))));
  // Learned runtime products keep their engine-evidence requirement.
  CHECK(!isDetected(detect(proc("indie.exe", 1503), minimized, graphicsRuntime())));
  CHECK(isDetected(detect(proc("indie.exe", 1504), minimized, graphicsRuntime(true))));
  // Explicit user mappings still need a real (here minimized) window.
  CHECK(isDetected(detect(proc("userpick.exe", 1505), minimized, RuntimeFacts{})));
  WindowFacts hidden = minimized;
  hidden.hasVisibleWindow = false;
  CHECK(!isDetected(detect(proc("userpick.exe", 1506), hidden, RuntimeFacts{})));
  CHECK(!isDetected(detect(shooterProc, hidden, graphicsRuntime(true))));
  // Hosted web runtimes and editors keep their exclusions.
  RuntimeFacts web = graphicsRuntime();
  web.webRuntime = true;
  CHECK(!isDetected(detect(shooterProc, minimized, web)));
  RuntimeFacts editor = graphicsRuntime(true);
  editor.editorRuntime = true;
  CHECK(!isDetected(detect(proc("indie.exe", 1507), minimized, editor)));
}

// Electron accelerators as the hotkey editor writes them -> the virtual keys
// the elevated core's keyboard hook matches (global_shortcuts_windows.cpp).
static void testHotkeyCombos()
{
  // Fake US layout: '!' is Shift+1, '-' is VK_OEM_MINUS, '+' is VK_OEM_PLUS.
  const auto layout = [](char32_t c) -> uint32_t {
    if (c == U'!') return '1';
    if (c == U'-') return 0xbd;
    if (c == U'+' || c == U'=') return 0xbb;
    return 0;
  };
  const auto parse = [&](const std::string& accelerator, HotkeyCombo& combo, std::string& error) {
    return parseHotkeyCombo(accelerator, combo, error, layout);
  };
  HotkeyCombo combo;
  std::string error;
  CHECK(parse("Ctrl+Shift+F8", combo, error));
  CHECK((combo == HotkeyCombo{0x77, true, false, true, false}));
  CHECK(parse("Alt+F10", combo, error));
  CHECK((combo == HotkeyCombo{0x79, false, true, false, false}));
  CHECK(parse("F24", combo, error));
  CHECK(combo.vk == 0x87 && !combo.ctrl && !combo.alt && !combo.shift && !combo.win);
  CHECK(parse("CommandOrControl+k", combo, error)); // lower-case letter
  CHECK((combo == HotkeyCombo{'K', true, false, false, false}));
  CHECK(parse("Ctrl+7", combo, error));
  CHECK(combo.vk == '7');
  CHECK(parse("Ctrl+Shift+!", combo, error)); // Shift+1 as the editor records it on Windows
  CHECK((combo == HotkeyCombo{'1', true, false, true, false}));
  CHECK(parse("Alt+-", combo, error));
  CHECK(combo.vk == 0xbd && combo.alt);
  CHECK(parse("Ctrl+Plus", combo, error));
  CHECK(combo.vk == 0xbb && combo.ctrl);
  CHECK(parse("Ctrl+Space", combo, error) && combo.vk == 0x20);
  CHECK(parse("Alt+Up", combo, error) && combo.vk == 0x26);
  CHECK(parse("Ctrl+PageDown", combo, error) && combo.vk == 0x22);
  CHECK(parse("Ctrl+Delete", combo, error) && combo.vk == 0x2e);
  CHECK(parse("Shift+PrintScreen", combo, error) && combo.vk == 0x2c && combo.shift);
  CHECK(parse("Ctrl+num5", combo, error) && combo.vk == 0x65);
  CHECK(parse("MediaPlayPause", combo, error) && combo.vk == 0xb3);
  CHECK(parse("Super+F1", combo, error) && combo.win);

  error.clear();
  CHECK(!parse("Hyper+F8", combo, error));
  CHECK(error == "Unsupported modifier \"Hyper\"");
  error.clear();
  CHECK(!parse("Ctrl+F25", combo, error));
  CHECK(error == "Unsupported key \"F25\"");
  error.clear();
  CHECK(!parse("Ctrl+", combo, error)); // trailing plus: no key
  CHECK(!error.empty());
  error.clear();
  CHECK(!parse("Ctrl+@", combo, error)); // the layout has no key for it
  CHECK(error == "Unsupported key \"@\"");
  CHECK(!parse("", combo, error));
}

int main()
{
  try {
    // Registry
    testNoBuiltinLayer();
    std::printf("ok: registry/no-builtin\n");
    testV1Migration();
    std::printf("ok: registry/v1-migration\n");
    testPersistenceRoundTrip();
    std::printf("ok: registry/persistence\n");
    testV9RegistryMigration();
    std::printf("ok: registry/v9-migration\n");
    testUserPrecedence();
    std::printf("ok: registry/precedence\n");
    testDiscoveredMergeByName();
    std::printf("ok: registry/merge\n");
    testRemoveUserAndDiscovered();
    std::printf("ok: registry/remove\n");
    // Detector
    testDetectorUserGame();
    std::printf("ok: detector/user\n");
    testMinecraftJavaClientIdentity();
    std::printf("ok: detector/minecraft-java\n");
    testLeagueOfLegendsClientIdentity();
    std::printf("ok: detector/league-of-legends\n");
    testDetectorNonGames();
    testEditorsAndVisibleGames();
    std::printf("ok: detector/non-games\n");
    testGodotExportLayout();
    std::printf("ok: detector/godot-export\n");
    testHotkeyCombos();
    std::printf("ok: hotkeys/combos\n");
    testMinimizedKnownGames();
    std::printf("ok: detector/minimized-known\n");
    testDetectorLauncherChain();
    std::printf("ok: detector/launcher-chain\n");
    testDetectorUserIgnoreWins();
    std::printf("ok: detector/ignore\n");
    testDetectorMultiExeIdentity();
    std::printf("ok: detector/multi-exe\n");
    testDetectorEmulatorFlag();
    std::printf("ok: detector/emulator\n");
    // Sessions
    testSessionLifecycle();
    std::printf("ok: session/lifecycle\n");
    testSessionMultiPidDedupe();
    std::printf("ok: session/multi-pid\n");
    testSessionPrimarySwitchAndFocus();
    std::printf("ok: session/primary-focus\n");
    // Launchers
    testSteamDiscovery();
    testSteamSecondaryLibraries();
    std::printf("ok: launcher/steam\n");
    testEpicDiscovery();
    std::printf("ok: launcher/epic\n");
    testHeroicDiscovery();
    std::printf("ok: launcher/heroic\n");
    testMsStoreDiscovery();
    std::printf("ok: launcher/msstore\n");
    testRiotDiscovery();
    std::printf("ok: launcher/riot\n");
    testExplicitOverridesAndInfrastructure();
    std::printf("ok: detector/explicit-overrides\n");
    testInstallPathFallbackStrongEvidence();
    std::printf("ok: detector/fallback-strong\n");
    testLiveUnknownEvidence();
    std::printf("ok: system/live-unknown\n");
    testRuntimeExecutablePersistence();
    std::printf("ok: system/runtime-executable\n");
  } catch (const std::exception& e) {
    std::printf("EXCEPTION: %s\n", e.what());
    return 3;
  } catch (...) {
    std::printf("UNKNOWN EXCEPTION\n");
    return 3;
  }

  std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
