// Copyright BattleDash. All Rights Reserved.

#include <Core/Inspect.h>
#include <Core/Program.h>
#include <Core/LoadingScreen.h>

#include <Base/Version.h>
#include <Base/Log.h>
#include <Utilities/ErrorUtils.h>
#include <Utilities/PlatformUtils.h>
#include <Utilities/MemoryUtils.h>
#include <Hook/HookManager.h>
#include <SDK/Funcs.h>
#include <SDK/TypeInfo.h>
#include <SDK/SDK.h>
#include <Core/Levels.h>
#include <Network/SocketManager.h>

#include <MinHook/MinHook.h>

#include <Windows.h>
#include <cstdio>
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <string>
#include <vector>

#define OFFSET_GET_SETTINGS_OBJECT HOOK_OFFSET(0x140202590)
// MessageManagerImpl::dispatchMessage(impl, Message*): called per message by the queue pump
// (exe+0x1A52B0) and by the immediate-send thunk MessageManager::executeMessage (exe+0x1A5290).
// The old value 0x1432FF6E0 lies outside the 1.0.16.9045 image, so the hook never installed.
#define OFFSET_MESSAGEMANAGERDISPATCHMESSAGE HOOK_OFFSET(0x1401A4FE0)
#define OFFSET_SETTINGS_CTR HOOK_OFFSET(0x1402024E0)

Kyber::Program* g_program;

namespace Kyber
{
void LogPositionMarker(); // Console.cpp

Program::Program(HMODULE module)
    : m_module(module)
    , m_console(nullptr)
    , m_entityManager(nullptr)
    , m_server(nullptr)
    , m_client(nullptr)
    , m_clientState(ClientState_None)
    , m_joining(false)
{
    if (g_program || MH_Initialize() != MH_OK)
    {
        ErrorUtils::ThrowException("Initialization failed. Please restart Battlefront and try again!");
    }

    // Open a console
    AllocConsole();
    FILE* pFile;
    freopen_s(&pFile, "CONOUT$", "w", stdout);

    // ANSI Colors
    // The console itself, not GetStdHandle: a game started by a launcher with redirected output (Maxima)
    // inherits that handle, and the color mode then never reached this window (raw escape codes).
    HANDLE stdoutHandle = CreateFileA("CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      nullptr, OPEN_EXISTING, 0, nullptr);
    DWORD dwMode = 0;
    if (stdoutHandle != INVALID_HANDLE_VALUE)
    {
        GetConsoleMode(stdoutHandle, &dwMode);
        SetConsoleMode(stdoutHandle, dwMode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
        CloseHandle(stdoutHandle);
    }

    // No QuickEdit: a click into this window starts a text selection, which blocks every write to
    // it, so the next log line from a game thread freezes the whole game until the selection ends.
    HANDLE conin = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, 0, nullptr);
    if (conin != INVALID_HANDLE_VALUE)
    {
        DWORD inMode = 0;
        if (GetConsoleMode(conin, &inMode))
        {
            SetConsoleMode(conin, (inMode & ~ENABLE_QUICK_EDIT_MODE) | ENABLE_EXTENDED_FLAGS);
        }
        CloseHandle(conin);
    }

    SetConsoleTitleA(("Kyber v" + KYBER_VERSION).c_str());

    new std::thread(&Program::InitializationThread, this);
}

Program::~Program()
{
    KYBER_LOG(LogLevel::Info, "Destroying Kyber");
    HookManager::RemoveHooks();
    delete m_server;
}

DWORD WINAPI Program::InitializationThread()
{
    KYBER_LOG(LogLevel::Info, "Initializing...");
    KYBER_LOG(LogLevel::Info, " __ __              __           ");
    KYBER_LOG(LogLevel::Info, "|  \\  | _  _  _  _ |  |, __  _   ");
    KYBER_LOG(LogLevel::Info, "|  |  || || || || ||  o \\\\ \\| |   ");
    KYBER_LOG(LogLevel::Info, "|__\\__|\\____|\\____||____| \\  //   ");
    KYBER_LOG(LogLevel::Info, "                           ///    ");

    // Create the objects before Initialize() switches the hooks on: injected early (Maxima, at the first
    // LSX message) the game changes client state within this window, and ClientChangeStateHk then
    // wrote through a still-null m_client (crash at Kyber.dll+0x7b4b7). At the menu nothing fired here.
    m_entityManager = new EntityManager();

    m_client = new Client();
    m_server = new Server();

    Initialize();

    KYBER_LOG(LogLevel::Info, "Initialized Kyber v" << KYBER_VERSION);
    KYBER_LOG(LogLevel::Warning, "Press [INSERT] on your Keyboard to use Kyber!");

    // F8 marker: edge-detect the key-down bit ourselves. The "pressed since last query" bit (& 1) is
    // shared with every other caller of GetAsyncKeyState (the game included) and missed presses.
    bool f8WasDown = false;
    // F7 step marker: "[Step] #n" in the log, for test steps (tools/auric.py --on-step waits for it and
    // then sends its commands), so a step needs no message outside the game.
    bool f7WasDown = false;
    int stepCount = 0;
    int tick = 0;
    // Command file: %TEMP%\auric_cmd_<pid>.txt, one console command per line (tools/auric.py writes it
    // atomically: temp file, then rename). Read, deleted, and each line queued like a typed command, so
    // long addresses need not be typed into the game console by hand.
    char cmdPath[640] = {};
    {
        const char* temp = getenv("TEMP");
        if (!temp || !*temp)
        {
            temp = getenv("TMP");
        }
        sprintf_s(cmdPath, sizeof(cmdPath), "%s\\auric_cmd_%lu.txt", (temp && *temp) ? temp : ".", GetCurrentProcessId());
        DeleteFileA(cmdPath); // a stale file from an earlier game with the same pid
    }
    while (1)
    {
        if (tick % 12 == 0 && m_console != nullptr && GetFileAttributesA(cmdPath) != INVALID_FILE_ATTRIBUTES)
        {
            std::vector<std::string> lines;
            if (FILE* cf = _fsopen(cmdPath, "r", _SH_DENYWR))
            {
                char buf[1024];
                while (fgets(buf, sizeof(buf), cf))
                {
                    std::string l(buf);
                    while (!l.empty() && (l.back() == '\n' || l.back() == '\r' || l.back() == ' '))
                    {
                        l.pop_back();
                    }
                    if (!l.empty())
                    {
                        lines.push_back(l);
                    }
                }
                fclose(cf);
                DeleteFileA(cmdPath);
            }
            for (const std::string& l : lines)
            {
                m_console->EnqueueCommand(l.c_str());
            }
        }
        bool f8Down = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
        if (f8Down && !f8WasDown)
        {
            LogPositionMarker(); // navmesh problem spots: numbered marker with the position in the log
        }
        f8WasDown = f8Down;
        bool f7Down = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
        if (f7Down && !f7WasDown)
        {
            KYBER_LOG(LogLevel::Info, "[Step] #" << ++stepCount);
        }
        f7WasDown = f7Down;
        if (++tick % 5 == 0 && (GetAsyncKeyState(VK_END) & 1))
        {
            KYBER_LOG(LogLevel::Info, "Ejecting Kyber");
            FreeLibrary(m_module);
            delete this;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    return 0;
}

__int64 GetSettingsObjectHk(__int64 inst, const char* identifier)
{
    static const auto trampoline = HookManager::Call(GetSettingsObjectHk);
    return trampoline(inst, identifier);
}

// Ring buffer of recently dispatched message types, for diagnosing what triggers a state change.
// Names point at the engine's static reflection data, so storing the pointer is safe.
namespace
{
struct RecentMessage
{
    const char* name;
    uint32_t count;
    uint64_t lastTick;
};
constexpr size_t kRecentMessages = 512;
RecentMessage g_recentMessages[kRecentMessages] = {};
size_t g_recentHead = 0; // index of the newest entry
std::mutex g_recentMutex;

// Per-frame traffic that would push everything else out of the ring within a second or two.
bool IsNoiseMessage(const char* name)
{
    return strcmp(name, "PerformanceClientMessage") == 0 || strcmp(name, "ClientInputUnchangedInputMessage") == 0 ||
           strcmp(name, "ServerPlayerTickMessage") == 0;
}

void RecordMessage(const char* name)
{
    if (IsNoiseMessage(name))
    {
        return;
    }
    std::lock_guard<std::mutex> lock(g_recentMutex);
    RecentMessage& newest = g_recentMessages[g_recentHead];
    if (newest.name == name)
    {
        newest.count++;
        newest.lastTick = GetTickCount64();
        return;
    }
    g_recentHead = (g_recentHead + 1) % kRecentMessages;
    g_recentMessages[g_recentHead] = { name, 1, GetTickCount64() };
}
} // namespace

void DumpRecentMessages(const char* reason, uint64_t windowMs)
{
    std::lock_guard<std::mutex> lock(g_recentMutex);
    const uint64_t now = GetTickCount64();
    KYBER_LOG(LogLevel::Info, "[Diag] Recent messages before " << reason << " (oldest first):");
    for (size_t i = 1; i <= kRecentMessages; ++i)
    {
        const RecentMessage& m = g_recentMessages[(g_recentHead + i) % kRecentMessages];
        if (m.name && now - m.lastTick < windowMs)
        {
            KYBER_LOG(LogLevel::Info, "[Diag]   -" << (now - m.lastTick) << "ms " << m.name << " x" << m.count);
        }
    }
}

void MessageManagerDispatchMessageHk(void* inst, Message* message)
{
    static const auto trampoline = HookManager::Call(MessageManagerDispatchMessageHk);

    if (!message)
    {
        return;
    }

    TypeInfo* type = message->getType();
    if (!type || !type->typeInfoData)
    {
        trampoline(inst, message);
        return;
    }

    RecordMessage(type->getName());
    std::string typeName = type->getName();

    static bool s_announced = false;
    if (!s_announced)
    {
        s_announced = true;
        KYBER_LOG(LogLevel::Info, "MessageManager dispatch hook active (first message: " << typeName << ")");
    }

    // Diagnostics: the reason fields of "back to the menu" messages are not reflected, so dump the
    // first few of each as hex (size from the TypeInfoData, +0xA). Enums: UIExitToMenuReason
    // (2 ConnectionLost, 3 DisconnectedFromServer, 7 ServerError, 15 NoneKnown) and ExitToMenuReason
    // (2 DisconnectedFromServer, 3 UnableToConnectToServer, 6 MissingContent, 21 WantToConnectToOnline).
    if (typeName == "UIExitToMenuReasonMessage" || typeName == "ClientReturnToMenuMessage" ||
        typeName == "ClientDisconnectedMessage" || typeName == "NetworkDisconnectedMessage")
    {
        static std::mutex s_dumpMutex;
        static std::unordered_map<std::string, int> s_dumped;
        std::lock_guard<std::mutex> lock(s_dumpMutex);
        if (s_dumped[typeName]++ < 3)
        {
            size_t size = *reinterpret_cast<const uint16_t*>(reinterpret_cast<const uint8_t*>(type->typeInfoData) + 0xA);
            size = (std::min)((std::max)(size, size_t(0x18)), size_t(0x80));
            const uint8_t* bytes = reinterpret_cast<const uint8_t*>(message);
            std::ostringstream hex;
            for (size_t i = 0; i < size; ++i)
            {
                hex << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(bytes[i]) << ((i % 8 == 7) ? "  " : " ");
            }
            KYBER_LOG(LogLevel::Info, "[Diag] " << typeName << " (" << size << " bytes): " << hex.str());
        }
    }

    // A joining client gets the server's level here (+0x48 name, +0x50 inclusion options {Criterion, Value},
    // count at ptr-4), while its loading screen is still idle: give it that map's loading screen.
    if (typeName == "NetworkLoadLevelMessage")
    {
        const uint8_t* msg = reinterpret_cast<const uint8_t*>(message);
        const char* level = *reinterpret_cast<const char* const*>(msg + 0x48);
        const LevelSetupOptions* options = *reinterpret_cast<const LevelSetupOptions* const*>(msg + 0x50);
        uint32_t count = options ? *reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(options) - 4) : 0;
        const char* mode = nullptr;
        for (uint32_t i = 0; i < count && i < 32; ++i)
        {
            if (options[i].Criterion && options[i].Value && _stricmp(options[i].Criterion, "GameMode") == 0)
            {
                mode = options[i].Value;
            }
        }
        LoadingScreen::OnServerLevel(level, mode);
    }

    // A failed connect (e.g. NoReply after 15 s) leaves no trace otherwise: dump what both realms
    // did while the client waited. At most once per 30 s.
    if (typeName == "NetworkDisconnectedMessage")
    {
        static uint64_t s_lastDump = 0;
        const uint64_t now = GetTickCount64();
        if (now - s_lastDump > 30000)
        {
            s_lastDump = now;
            DumpRecentMessages("NetworkDisconnected", 20000);
        }
    }

    // Skirmish and the missions start through this message (exe+0x1DF4470); log the LevelSetup it
    // carries at +0x30 (Name +0, InclusionOptions +8 as {Criterion, Value} pairs with the count at
    // ptr-4, DifficultyIndex +0x10, StartPoint +0x18), to rebuild the same start when hosting.
    if (typeName == "ClientStartSingleplayerMessageBase")
    {
        const uint8_t* setup = reinterpret_cast<const uint8_t*>(message) + 0x30;
        const char* name = *reinterpret_cast<const char* const*>(setup);
        const LevelSetupOptions* options = *reinterpret_cast<const LevelSetupOptions* const*>(setup + 8);
        uint32_t count = options ? *reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(options) - 4) : 0;
        const char* startPoint = *reinterpret_cast<const char* const*>(setup + 0x18);
        std::ostringstream opts;
        for (uint32_t i = 0; i < count && i < 32; ++i)
        {
            opts << (i ? ", " : "") << (options[i].Criterion ? options[i].Criterion : "?") << "="
                 << (options[i].Value ? options[i].Value : "?");
        }
        KYBER_LOG(LogLevel::Info, "[Diag] Singleplayer start: level '" << (name ? name : "") << "', options {" << opts.str()
                                      << "}, difficulty " << *reinterpret_cast<const uint32_t*>(setup + 0x10)
                                      << ", startpoint '" << (startPoint ? startPoint : "") << "'");
    }

    if (typeName == "NetworkCreatePlayerMessage")
    {
        // Layout verified on 1.0.16.9045: size 0x58, fb::String name at +0x48, bool at +0x50.
        NetworkCreateJoiningPlayerMessage* msg = (NetworkCreateJoiningPlayerMessage*)message;
        KYBER_LOG(LogLevel::Info, "NetworkCreatePlayerMessage for '" << (msg->playerName ? msg->playerName : "")
                                      << "' isSpectator=" << static_cast<int>(msg->isSpectator) << " -> 0");
        msg->isSpectator = false;
    }

    if (typeName == "ServerLevelCompletedMessage")
    {
        KYBER_LOG(LogLevel::Info, "Game ended, moving to next level");

        Server* server = g_program->m_server;
        server->NewRound();
        GameSettings* gameSettings = Settings<GameSettings>("Game");

        // @TODO Research Game's Actual Map Rotation Implementation
        NextLevelInfo nextLevel;

        Server::MapEntry map;
        size_t mapIndex = 0, mapCount = 0;
        bool fromList = server->NextMapInRotation(map, mapIndex, mapCount);
        std::string targetLevel = fromList ? map.level : server->m_currentLevel;
        std::string targetMode = fromList ? map.mode : server->m_currentMode;
        if (fromList && map.team != 0)
        {
            server->RequestHumanTeam(map.team);
        }
        if (IsSkirmishLevel(targetLevel))
        {
            // LoadNextLevel only carries level and mode; a Skirmish map also needs its start point
            // and difficulty, or it comes up without the AI. Load it like Auric.LoadLevel does.
            KYBER_LOG(LogLevel::Info, (fromList ? "Rotation: " : "Map list empty, reloading ") << targetLevel << " (" << targetMode << ")");
            server->LoadLevelStart(MakeLevelStart(targetLevel, targetMode, "", -1), targetMode);
        }
        else if (fromList)
        {
            SetEngineString(gameSettings->Level, map.level.c_str());
            std::string gameModeStr = "GameMode=" + map.mode;
            SetEngineString(gameSettings->DefaultLayerInclusion, gameModeStr.c_str());
            server->SetCurrentLevel(map.level, map.mode);
            nextLevel.level = server->m_currentLevel.c_str();
            nextLevel.gameMode = server->m_currentMode.c_str();
            KYBER_LOG(LogLevel::Info, "Rotation " << (mapIndex + 1) << "/" << mapCount << ": " << map.level << " (" << map.mode << ")");
        }
        else
        {
            // No rotation configured: replay the current level. LoadNextLevel copies both strings.
            // (GameSettings.Level is not usable here: the engine has reset it to the frontend.)
            nextLevel.level = server->m_currentLevel.c_str();
            nextLevel.gameMode = server->m_currentMode.c_str();
            KYBER_LOG(LogLevel::Info, "Map list empty, reloading " << nextLevel.level << " (" << nextLevel.gameMode << ")");
        }
        if (!IsSkirmishLevel(targetLevel))
        {
            // else the game shows its start-up screen (LoadLevelStart does the same for Auric.LoadLevel)
            LoadingScreen::Show(targetLevel, targetMode, false, server->NextRoundHumanTeam());
            ServerMapSequencer_LoadNextLevel(nextLevel);
        }
    }
    trampoline(inst, message);
}

__int64 ServerPlayerSetUnlocksHk(ServerPlayer* player, FBBitArray* bitArray)
{
    static const auto trampoline = HookManager::Call(ServerPlayerSetUnlocksHk);

    KYBER_LOG(LogLevel::DebugPlusPlus, "[Persistence] Initializing Unlock Array for " << player->m_name);

    bitArray->SetAllBits();

    return trampoline(player, bitArray);
}

// Size and position of a monitor (renderer, index, out width, height, x, y). The renderer's list of monitors (+0x2A8 ->
// +0x708, 0xD0 bytes each) is empty while the PC has none, as in a disconnected Remote Desktop session: the game read
// address 0xA0 and crashed at its first level. Its own fallback for a monitor without a size, the window's, does here too.
void GetMonitorRectHk(__int64 renderer, unsigned int index, int* width, int* height, int* x, int* y)
{
    static const auto trampoline = HookManager::Call(GetMonitorRectHk);

    __int64 display = *reinterpret_cast<__int64*>(renderer + 0x2A8);
    if (*reinterpret_cast<__int64*>(display + 0x708))
    {
        trampoline(renderer, index, width, height, x, y);
        return;
    }
    static bool logged = false;
    if (!logged)
    {
        logged = true;
        KYBER_LOG(LogLevel::Info, "No monitor: using the window's size");
    }
    __int64 window = *reinterpret_cast<__int64*>(0x142C38020);
    __int64 size = (*reinterpret_cast<__int64 (***)(__int64)>(window))[0x160 / 8](window);
    *width = *reinterpret_cast<int*>(size + 0x24);
    *height = *reinterpret_cast<int*>(size + 0x20);
    *x = 0;
    *y = 0;
}

HookTemplate program_hook_offsets[] = { 
    { OFFSET_GET_SETTINGS_OBJECT, GetSettingsObjectHk }, 
    { OFFSET_MESSAGEMANAGERDISPATCHMESSAGE, MessageManagerDispatchMessageHk },
    { HOOK_OFFSET(0x140CE8670), GetMonitorRectHk },
    // @TODO move to Persistence Manager
    { HOOK_OFFSET(0x140ACBF40), ServerPlayerSetUnlocksHk } };

void Program::InitializeGamePatches()
{
    BYTE alwaysTruePatch[6] = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
    MemoryUtils::Patch((void*)0x1401D8FC1, alwaysTruePatch, sizeof(alwaysTruePatch)); // Enable All Console Commands
    MemoryUtils::Patch((void*)0x140200BEC, alwaysTruePatch, sizeof(alwaysTruePatch)); // Expose Hidden Settings to Console

    BYTE alwaysFalsePatch[2] = { 0xEB, 0x0F };
    MemoryUtils::Patch((void*)0x14019BFB0, alwaysFalsePatch, sizeof(alwaysFalsePatch)); // Allow Multiple Game Instances 
}

void Program::InitializeConsole()
{
    m_console = new Console();
}

void Program::InitializeGameHooks()
{
    for (HookTemplate& hook : program_hook_offsets)
    {
        HookManager::CreateHook(hook.offset, hook.hook);
    }
    InstallInspectHooks();
    InstallLoadingScreenHooks();
    Hook::ApplyQueuedActions();
}

void Program::Initialize()
{
    InitializeGamePatches();
    InitializeGameHooks();

    m_server->Initialize();
    m_client->Initialize();

    // Default Settings
    WSGameSettings* wsSettings = Settings<WSGameSettings>("WhiteShark");

    wsSettings->SkipLobby = true;
    wsSettings->SkipPreRound = true;
    wsSettings->LobbyThreshold = 1;
    wsSettings->LobbyMaxTeamDiff = 1;
    // @TODO Setup inside MainInitHk
    InitializeConsole();
}
} // namespace Kyber