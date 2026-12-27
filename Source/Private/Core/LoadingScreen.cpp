// The game's multiplayer loading screen for levels Auric loads (see LoadingScreen.h).
//
// Reverse engineered on build 1.0.16.9045 (notes: "Loading screen" in docs/launcher.md):
// - LoadingScreenControlEntity's event handler (vtable slot 4, exe+0x133DBA0) on its event reads
//   LevelToLoad / GameModeToLoad from its data and calls UIDataManager::setLevel (exe+0x12B55E0), then
//   setTips (exe+0x12B5B00) with the screen's LoadingScreenTips and LoadingScreenManager::activate
//   (exe+0x12C1200) with the screen's WSUILevelLoadData and its PlayUntilEntityCall flag.
// - UIDataManager (*exe+0x2CEA590): +0x08 LevelInformationAsset, +0x10 GameModeInformationAsset,
//   +0x18 challenge, +0x20 challenge play mode, +0x28 TipsBundle. The loading screen's Lua gets its
//   level / gameMode tables from there (exe+0x120CE90): map picture and name, planet, mode texts, team.
// - LoadingScreenManager (*exe+0x2CEA6E0): +0x10 state (6 idle, 1 loading the screen, 2/3 active, 3 shown),
//   +0x14 PlayUntilEntityCall, +0x30 the WSUILevelLoadData of the next loading screen. Activating while
//   idle posts the message that loads and shows the screen at once (the lobby does that on "start").
// - The level and mode assets: WSUISettings.GameModeStatsSettings (+0x68) is UI/Data/GameModes/GameModes,
//   the 15 modes of the Private Match menu; GameModeInformationAsset +0x20 GameModeId, +0x38 Levels;
//   LevelInformationAsset +0x18 Key, +0x28 LevelId. The lobby matches the level's Key within the mode.
// - UI/LoadingScreens/DefaultLoadingScreenAsset (WSUILoadingScreenAsset, +0x18 WSUILevelLoadData:
//   +0x38 LoadingScreenTips, +0x40 PlayUntilEntityCall) is referenced only by the lobby screen, so it is
//   found once by a heap scan for its type.

#include <Core/LoadingScreen.h>

#include <Core/Console.h>
#include <Core/Inspect.h>
#include <Core/Program.h>
#include <Core/Client.h>
#include <Core/Server.h>
#include <Hook/HookManager.h>
#include <Base/Log.h>

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace Kyber
{
namespace
{
constexpr uintptr_t kUIDataManager = 0x142CEA590;        // UIDataManager*
constexpr uintptr_t kLoadingScreenManager = 0x142CEA6E0; // LoadingScreenManager*
constexpr uintptr_t kUISettings = 0x142CEA6A8;           // WSUISettings*, cached by the UI (exe+0x12AF290)
constexpr uintptr_t kSettingsManager = 0x142A4DA00;      // SettingsManager*
constexpr uintptr_t kWSUISettingsType = 0x14303D200;     // TypeInfo of WSUISettings

using GetSettings_t = void* (*)(void* settingsManager, const void* typeInfo);
using SetLevel_t = void (*)(void* uiData, void* levelInfo, void* modeInfo);
using SetTips_t = void (*)(void* uiData, void* tips);
using Activate_t = void (*)(void* manager, void* levelLoadData, bool playUntilEntityCall, void* entityData);
using Hide_t = void (*)(void* manager); // posts the hide message, state 4 (-> 5 -> 6 idle)
const auto GetSettings = reinterpret_cast<GetSettings_t>(0x1402025A0);
const auto SetLevel = reinterpret_cast<SetLevel_t>(0x1412B55E0);
const auto SetTips = reinterpret_cast<SetTips_t>(0x1412B5B00);
const auto Activate = reinterpret_cast<Activate_t>(0x1412C1200);
const auto Hide = reinterpret_cast<Hide_t>(0x1412BC9E0);

const char* kAssetName = "UI/LoadingScreens/DefaultLoadingScreenAsset";

std::atomic<uintptr_t> g_asset{0};     // the WSUILoadingScreenAsset, once found
const char* kFrontendAssetName = "UI/LoadingScreens/FrontendLoadingScreenAsset";
std::atomic<uintptr_t> g_frontendAsset{0}; // the game's start-up screen (no map), to cover the menu before a join
std::atomic<bool> g_frontendCover{false};  // that cover is up (switch it to the map's screen on the join)
std::atomic<bool> g_workerRunning{false};
std::mutex g_pendingLock;
std::string g_pending; // "<level> <mode>" to show once the scan is done

template <typename T>
bool Read(uintptr_t a, T& out)
{
    __try
    {
        out = *reinterpret_cast<const T*>(a);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

uintptr_t Ptr(uintptr_t a)
{
    uintptr_t v = 0;
    return a != 0 && Read(a, v) ? v : 0;
}

std::string Str(uintptr_t a)
{
    std::string s;
    char c = 0;
    for (int i = 0; a != 0 && i < 256 && Read(a + i, c) && c != 0; ++i)
    {
        s.push_back(c);
    }
    return s;
}

// A Frostbite array field: pointer to element 0, element count in the 4 bytes before it.
std::vector<uintptr_t> Array(uintptr_t field)
{
    std::vector<uintptr_t> out;
    uintptr_t p = Ptr(field);
    uint32_t n = 0;
    if (p == 0 || !Read(p - 4, n) || n > 4096)
    {
        return out;
    }
    for (uint32_t i = 0; i < n; ++i)
    {
        out.push_back(Ptr(p + 8ull * i));
    }
    return out;
}

// The local player's team in the lobby info: the loading screen draws that faction's symbol (see SDK.h).
void SetLobbyTeam(int team)
{
    ClientLobbyInformation* lobby = ClientLobbyInformation::Get();
    if (lobby == nullptr)
    {
        return;
    }
    __try
    {
        lobby->LocalTeam() = team;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

std::string BaseName(const std::string& path)
{
    size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// The mode's and the level's UI information assets, as the lobby finds them.
bool FindInfo(const std::string& level, const std::string& mode, uintptr_t& levelInfo, uintptr_t& modeInfo)
{
    levelInfo = modeInfo = 0;
    // the UI's own WSUISettings (the settings manager holds several copies; only the UI's is complete)
    uintptr_t settings = Ptr(kUISettings);
    if (settings == 0)
    {
        void* manager = *reinterpret_cast<void**>(kSettingsManager);
        settings = manager ? reinterpret_cast<uintptr_t>(GetSettings(manager, reinterpret_cast<const void*>(kWSUISettingsType))) : 0;
    }
    uintptr_t modes = settings ? Ptr(settings + 0x68) : 0; // GameModeStatsSettings: UI/Data/GameModes/GameModes
    std::vector<uintptr_t> list = modes ? Array(modes + 0x18) : std::vector<uintptr_t>();
    if (list.empty())
    {
        KYBER_LOG(LogLevel::Warning, "[LoadingScreen] no mode list (WSUISettings 0x" << std::hex << settings << ", modes 0x" << modes << std::dec << ")");
        return false;
    }
    std::string name = BaseName(level);
    for (uintptr_t m : list)
    {
        if (_stricmp(Str(Ptr(m + 0x20)).c_str(), mode.c_str()) != 0)
        {
            continue;
        }
        modeInfo = m;
        for (uintptr_t l : Array(m + 0x38))
        {
            if (_stricmp(Str(Ptr(l + 0x18)).c_str(), name.c_str()) == 0 ||
                _stricmp(BaseName(Str(Ptr(l + 0x28))).c_str(), name.c_str()) == 0)
            {
                levelInfo = l;
                return true;
            }
        }
        return false;
    }
    return false;
}

// The menu is up and no loading screen is active: the moment a screen activated now shows at once.
bool MenuIdle()
{
    void* manager = *reinterpret_cast<void**>(kLoadingScreenManager);
    int state = -1;
    return g_program != nullptr && g_program->m_client != nullptr && g_program->m_server != nullptr &&
           !g_program->m_server->m_running && g_program->m_client->m_clientState == ClientState_Ingame && manager != nullptr &&
           Read(reinterpret_cast<uintptr_t>(manager) + 0x10, state) && state == 6;
}

// Finds the asset (retrying until its bundle is loaded), then hands a pending request to the game thread
// the moment the menu is up, so the menu shows for a frame or two at most.
void Worker()
{
    DWORD t0 = GetTickCount();
    int attempts = 0;
    while (g_asset == 0)
    {
        ++attempts;
        std::vector<uintptr_t> found = FindObjectsOfType("WSUILoadingScreenAsset", kAssetName);
        if (g_frontendAsset == 0)
        {
            std::vector<uintptr_t> frontend = FindObjectsOfType("WSUILoadingScreenAsset", kFrontendAssetName);
            if (!frontend.empty())
            {
                g_frontendAsset = frontend[0];
            }
        }
        if (!found.empty())
        {
            g_asset = found[0];
            KYBER_LOG(LogLevel::Info, "[LoadingScreen] found " << kAssetName << " after " << (GetTickCount() - t0) << " ms ("
                      << attempts << (attempts == 1 ? " scan)" : " scans)"));
            break;
        }
        if (attempts >= 60)
        {
            KYBER_LOG(LogLevel::Warning, "[LoadingScreen] " << kAssetName << " not found");
            g_workerRunning = false;
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1000)); // its bundle is not loaded yet
    }
    // timing trace (ms since the menu came up): when the loading screen manager changes state
    LARGE_INTEGER freq, t;
    QueryPerformanceFrequency(&freq);
    auto now = [&]() {
        QueryPerformanceCounter(&t);
        return static_cast<long long>(t.QuadPart * 1000 / freq.QuadPart);
    };
    long long menuAt = 0, shownAt = 0, queuedAt = 0;
    int lastState = -2;
    std::ostringstream trace;
    for (DWORD until = GetTickCount() + 120000; GetTickCount() < until;)
    {
        void* manager = *reinterpret_cast<void**>(kLoadingScreenManager);
        int state = -1;
        if (manager != nullptr)
        {
            Read(reinterpret_cast<uintptr_t>(manager) + 0x10, state);
        }
        bool menu = g_program != nullptr && g_program->m_client != nullptr && g_program->m_client->m_clientState == ClientState_Ingame;
        if (menu && menuAt == 0)
        {
            menuAt = now();
            trace << " menu up (manager state " << state << ")";
            lastState = state;
        }
        if (menuAt != 0 && state != lastState)
        {
            trace << ", +" << (now() - menuAt) << " ms state " << state;
            lastState = state;
        }
        if (shownAt != 0 && now() - shownAt > 3000)
        {
            break; // trace a few seconds after showing
        }
        std::string pending;
        {
            std::lock_guard<std::mutex> lock(g_pendingLock);
            pending = g_pending;
        }
        if (pending.empty())
        {
            if (shownAt == 0 && menuAt != 0)
            {
                shownAt = now();
                trace << ", +" << (shownAt - menuAt) << " ms shown";
            }
            else if (menuAt == 0)
            {
                break;
            }
        }
        else if ((queuedAt == 0 || now() - queuedAt > 300) && MenuIdle() && g_program->m_console != nullptr)
        {
            g_program->m_console->EnqueueCommand(("Auric.LoadingScreen " + pending).c_str()); // onto the game thread
            queuedAt = now();
            trace << ", +" << (queuedAt - menuAt) << " ms idle, request queued";
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (menuAt != 0)
    {
        KYBER_LOG(LogLevel::Info, "[LoadingScreen] timing:" << trace.str());
    }
    g_workerRunning = false;
}
} // namespace

namespace LoadingScreen
{
void Prepare()
{
    bool expected = false;
    if (g_workerRunning.compare_exchange_strong(expected, true))
    {
        std::thread(Worker).detach();
    }
}

bool Show(const std::string& level, const std::string& mode, bool queueIfNotReady, int team)
{
    bool frontend = _stricmp(level.c_str(), "frontend") == 0; // the start-up screen, no map (before a join)
    uintptr_t asset = frontend ? g_frontendAsset.load() : g_asset.load();
    bool inMenu = g_program != nullptr && g_program->m_server != nullptr && !g_program->m_server->m_running;
    // from the menu side, wait for the moment it shows at once (asset found, menu up, no screen active)
    if (asset == 0 || (queueIfNotReady && inMenu && !MenuIdle()))
    {
        if (queueIfNotReady)
        {
            std::lock_guard<std::mutex> lock(g_pendingLock);
            g_pending = level + " " + mode + " team=" + std::to_string(team);
        }
        Prepare();
        if (queueIfNotReady)
        {
            KYBER_LOG(LogLevel::Info, "[LoadingScreen] " << BaseName(level) << " / " << mode << ": shows as soon as the menu is up");
        }
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(g_pendingLock);
        g_pending.clear();
    }
    if (frontend)
    {
        uintptr_t loadData = Ptr(asset + 0x18);
        void* manager = *reinterpret_cast<void**>(kLoadingScreenManager);
        bool playUntilEntityCall = false;
        if (loadData == 0 || manager == nullptr || !Read(loadData + 0x40, playUntilEntityCall))
        {
            KYBER_LOG(LogLevel::Warning, "[LoadingScreen] UI not ready");
            return false;
        }
        int state = -1;
        Read(reinterpret_cast<uintptr_t>(manager) + 0x10, state);
        Activate(manager, reinterpret_cast<void*>(loadData), playUntilEntityCall, nullptr);
        g_frontendCover = true;
        KYBER_LOG(LogLevel::Info, "[LoadingScreen] start-up screen over the menu (manager state " << state << ")");
        return true;
    }
    uintptr_t levelInfo = 0, modeInfo = 0;
    if (!FindInfo(level, mode, levelInfo, modeInfo))
    {
        KYBER_LOG(LogLevel::Warning, "[LoadingScreen] " << BaseName(level) << " / " << mode << " is not in the game's mode list ("
                  << (modeInfo ? "level" : "mode") << " not found)");
        return false;
    }
    uintptr_t loadData = Ptr(asset + 0x18); // WSUILevelLoadData
    void* uiData = *reinterpret_cast<void**>(kUIDataManager);
    void* manager = *reinterpret_cast<void**>(kLoadingScreenManager);
    bool playUntilEntityCall = false;
    if (loadData == 0 || uiData == nullptr || manager == nullptr || !Read(loadData + 0x40, playUntilEntityCall))
    {
        KYBER_LOG(LogLevel::Warning, "[LoadingScreen] UI not ready");
        return false;
    }
    int state = -1;
    Read(reinterpret_cast<uintptr_t>(manager) + 0x10, state);
    // before the screen's Lua fills its tables (once, as it shows)
    SetLobbyTeam(team == 1 || team == 2 ? team : 0);
    SetLevel(uiData, reinterpret_cast<void*>(levelInfo), reinterpret_cast<void*>(modeInfo));
    SetTips(uiData, reinterpret_cast<void*>(Ptr(loadData + 0x38)));
    Activate(manager, reinterpret_cast<void*>(loadData), playUntilEntityCall, nullptr);
    KYBER_LOG(LogLevel::Info, "[LoadingScreen] " << Str(Ptr(levelInfo + 0x18)) << " / " << Str(Ptr(modeInfo + 0x20))
              << (team == 1 ? ", Rebels" : team == 2 ? ", Empire" : "") << " (manager state " << state << (state == 6 ? ": shown now" : ": used by the next level load") << ")");
    return true;
}
} // namespace LoadingScreen

namespace LoadingScreen
{
void OnServerLevel(const char* level, const char* mode)
{
    bool server = g_program != nullptr && g_program->m_server != nullptr && g_program->m_server->m_running;
    if (server || level == nullptr || mode == nullptr || _stricmp(BaseName(level).c_str(), "FrontEnd") == 0)
    {
        return;
    }
    KYBER_LOG(LogLevel::Info, "[LoadingScreen] joining a server on " << BaseName(level) << " / " << mode);
    void* manager = *reinterpret_cast<void**>(kLoadingScreenManager);
    int state = -1;
    if (manager != nullptr)
    {
        Read(reinterpret_cast<uintptr_t>(manager) + 0x10, state);
    }
    if (g_frontendCover.exchange(false) && (state == 2 || state == 3))
    {
        // our start-up cover is still up: an active screen is kept until the level is in (a new one would only
        // be stored as the next, and hiding clears that). Hide it, and show the map's screen once idle (~0.1 s).
        Hide(manager);
        std::string request = std::string("Auric.LoadingScreen ") + level + " " + mode + " now";
        std::thread([request]() {
            DWORD t0 = GetTickCount();
            while (GetTickCount() - t0 < 5000)
            {
                void* m = *reinterpret_cast<void**>(kLoadingScreenManager);
                int st = -1;
                if (m != nullptr && Read(reinterpret_cast<uintptr_t>(m) + 0x10, st) && st == 6)
                {
                    if (g_program != nullptr && g_program->m_console != nullptr)
                    {
                        g_program->m_console->EnqueueCommand(request.c_str()); // onto the game thread
                    }
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            KYBER_LOG(LogLevel::Warning, "[LoadingScreen] the start-up screen did not go away");
        }).detach();
    }
    else
    {
        Show(level, mode, false);
    }
    // diagnostics: how the manager goes on from here (switches from a covering screen or not)
    std::thread([]() {
        int last = -2;
        std::ostringstream trace;
        DWORD t0 = GetTickCount();
        while (GetTickCount() - t0 < 30000)
        {
            void* manager = *reinterpret_cast<void**>(kLoadingScreenManager);
            int state = -1;
            if (manager != nullptr)
            {
                Read(reinterpret_cast<uintptr_t>(manager) + 0x10, state);
            }
            if (state != last)
            {
                trace << " +" << (GetTickCount() - t0) << " ms state " << state;
                last = state;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        KYBER_LOG(LogLevel::Info, "[LoadingScreen] join timing:" << trace.str());
    }).detach();
}
} // namespace LoadingScreen

// EndOfRoundControlEntity's event handler. The stats screen after the scoreboard is a loading screen too
// (UI/InGame/EndOfRound/EndOfRoundAnimationAsset), shown ~2 s before the level completes and kept until the next one is
// in. Its values come from EA's servers (all 0 here), so the host sees the next map's screen instead. Its second event
// (0x6e805b14) works on whatever screen is up and goes through.
constexpr uint32_t kShowEndOfRound = 0x13AD4937;

void EndOfRoundControlEventHk(void* entity, void* event)
{
    static const auto trampoline = HookManager::Call(EndOfRoundControlEventHk);
    Server* server = g_program != nullptr ? g_program->m_server : nullptr;
    uint32_t id = 0;
    if (server != nullptr && server->m_running && Read(reinterpret_cast<uintptr_t>(event) + 8, id) && id == kShowEndOfRound)
    {
        Server::MapEntry next = server->PeekNextMap();
        if (LoadingScreen::Show(next.level, next.mode, false, next.team != 0 ? next.team : server->NextRoundHumanTeam()))
        {
            KYBER_LOG(LogLevel::Info, "[LoadingScreen] shown instead of the stats screen");
            return;
        }
    }
    trampoline(entity, event);
}

void InstallLoadingScreenHooks()
{
    HookManager::CreateHook(HOOK_OFFSET(0x1413F91C0), EndOfRoundControlEventHk);
}

void LoadingScreenCommand(ConsoleContext& cc)
{
    std::vector<std::string> args;
    int team = -1; // team=<0|1|2>: the faction the screen shows; without it, the hosting server's next round
    if (cc.rawArguments != nullptr)
    {
        std::istringstream stream(cc.rawArguments);
        std::string token;
        while (stream >> token)
        {
            if (token.rfind("team=", 0) == 0)
            {
                team = atoi(token.c_str() + 5);
            }
            else
            {
                args.push_back(token);
            }
        }
    }
    if (args.size() == 1 && _stricmp(args[0].c_str(), "frontend") == 0)
    {
        args.push_back("-");
    }
    bool now = args.size() >= 3 && _stricmp(args[2].c_str(), "now") == 0; // internal: the switch after a join
    if (args.size() < 2)
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.LoadingScreen <Level> <GameMode> [team=<1|2>] (e.g. Clouds_04 HeroAssault team=2), or Auric.LoadingScreen frontend for the start-up screen");
        return;
    }
    if (team < 0)
    {
        // the switch after a join: a client does not know its team yet; else the team the host's next round gets
        Server* server = g_program != nullptr ? g_program->m_server : nullptr;
        team = now || server == nullptr ? 0 : server->NextRoundHumanTeam();
    }
    LoadingScreen::Show(args[0], args[1], !now, team);
}
} // namespace Kyber
