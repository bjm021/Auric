// The game's multiplayer loading screen for levels Auric loads (see LoadingScreen.h).
//
// Reverse engineered on build 1.0.16.9045 (notes: PROJECT_NOTES "Loading screen"):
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
#include <Base/Log.h>

#include <Windows.h>

#include <atomic>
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
const auto GetSettings = reinterpret_cast<GetSettings_t>(0x1402025A0);
const auto SetLevel = reinterpret_cast<SetLevel_t>(0x1412B55E0);
const auto SetTips = reinterpret_cast<SetTips_t>(0x1412B5B00);
const auto Activate = reinterpret_cast<Activate_t>(0x1412C1200);

const char* kAssetName = "UI/LoadingScreens/DefaultLoadingScreenAsset";

std::atomic<uintptr_t> g_asset{0};     // the WSUILoadingScreenAsset, once found
std::atomic<bool> g_scanStarted{false};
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

void ScanThread()
{
    DWORD t0 = GetTickCount();
    std::vector<uintptr_t> found = FindObjectsOfType("WSUILoadingScreenAsset", kAssetName);
    if (found.empty())
    {
        KYBER_LOG(LogLevel::Warning, "[LoadingScreen] " << kAssetName << " not found (" << (GetTickCount() - t0) << " ms)");
        g_scanStarted = false; // try again on the next request
        return;
    }
    g_asset = found[0];
    KYBER_LOG(LogLevel::Info, "[LoadingScreen] found " << kAssetName << " in " << (GetTickCount() - t0) << " ms");
    std::string pending;
    {
        std::lock_guard<std::mutex> lock(g_pendingLock);
        pending.swap(g_pending);
    }
    if (!pending.empty() && g_program != nullptr && g_program->m_console != nullptr)
    {
        // back onto the game thread
        g_program->m_console->EnqueueCommand(("Auric.LoadingScreen " + pending).c_str());
    }
}
} // namespace

namespace LoadingScreen
{
void Prepare()
{
    bool expected = false;
    if (g_asset == 0 && g_scanStarted.compare_exchange_strong(expected, true))
    {
        std::thread(ScanThread).detach();
    }
}

bool Show(const std::string& level, const std::string& mode, bool queueIfNotReady)
{
    uintptr_t levelInfo = 0, modeInfo = 0;
    if (!FindInfo(level, mode, levelInfo, modeInfo))
    {
        KYBER_LOG(LogLevel::Warning, "[LoadingScreen] " << BaseName(level) << " / " << mode << " is not in the game's mode list ("
                  << (modeInfo ? "level" : "mode") << " not found)");
        return false;
    }
    uintptr_t asset = g_asset;
    if (asset == 0)
    {
        if (queueIfNotReady)
        {
            std::lock_guard<std::mutex> lock(g_pendingLock);
            g_pending = level + " " + mode;
        }
        Prepare();
        KYBER_LOG(LogLevel::Info, "[LoadingScreen] still looking for the loading screen" << (queueIfNotReady ? "; shows when found" : ""));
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
    SetLevel(uiData, reinterpret_cast<void*>(levelInfo), reinterpret_cast<void*>(modeInfo));
    SetTips(uiData, reinterpret_cast<void*>(Ptr(loadData + 0x38)));
    Activate(manager, reinterpret_cast<void*>(loadData), playUntilEntityCall, nullptr);
    KYBER_LOG(LogLevel::Info, "[LoadingScreen] " << Str(Ptr(levelInfo + 0x18)) << " / " << Str(Ptr(modeInfo + 0x20))
              << " (manager state " << state << (state == 6 ? ": shown now" : ": used by the next level load") << ")");
    return true;
}
} // namespace LoadingScreen

void LoadingScreenCommand(ConsoleContext& cc)
{
    std::vector<std::string> args;
    if (cc.rawArguments != nullptr)
    {
        std::istringstream stream(cc.rawArguments);
        std::string token;
        while (stream >> token)
        {
            args.push_back(token);
        }
    }
    if (args.size() < 2)
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.LoadingScreen <Level> <GameMode>, e.g. Auric.LoadingScreen Clouds_04 HeroAssault");
        return;
    }
    LoadingScreen::Show(args[0], args[1], true);
}
} // namespace Kyber
