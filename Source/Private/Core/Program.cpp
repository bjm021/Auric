// Copyright BattleDash. All Rights Reserved.

#include <Core/Program.h>

#include <Base/Version.h>
#include <Base/Log.h>
#include <Utilities/ErrorUtils.h>
#include <Utilities/PlatformUtils.h>
#include <Utilities/MemoryUtils.h>
#include <Hook/HookManager.h>
#include <SDK/Funcs.h>
#include <SDK/TypeInfo.h>
#include <SDK/SDK.h>
#include <Network/SocketManager.h>
#include <API/KyberAPIService.h>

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

#define OFFSET_GET_SETTINGS_OBJECT HOOK_OFFSET(0x140202590)
// MessageManagerImpl::dispatchMessage(impl, Message*): called per message by the queue pump
// (exe+0x1A52B0) and by the immediate-send thunk MessageManager::executeMessage (exe+0x1A5290).
// The old value 0x1432FF6E0 lies outside the 1.0.16.9045 image, so the hook never installed.
#define OFFSET_MESSAGEMANAGERDISPATCHMESSAGE HOOK_OFFSET(0x1401A4FE0)
#define OFFSET_SETTINGS_CTR HOOK_OFFSET(0x1402024E0)

Kyber::Program* g_program;

namespace Kyber
{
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
    HANDLE stdoutHandle = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD dwMode;
    GetConsoleMode(stdoutHandle, &dwMode);
    dwMode |= ENABLE_VIRTUAL_TERMINAL_PROCESSING;
    SetConsoleMode(stdoutHandle, dwMode);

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

    Initialize();

    m_entityManager = new EntityManager();

    m_client = new Client();
    m_server = new Server();

    KYBER_LOG(LogLevel::Info, "Initialized Kyber v" << KYBER_VERSION);
    KYBER_LOG(LogLevel::Warning, "Press [INSERT] on your Keyboard to use Kyber!");

    while (1)
    {
        if (GetAsyncKeyState(VK_END) & 1)
        {
            KYBER_LOG(LogLevel::Info, "Ejecting Kyber");
            FreeLibrary(m_module);
            delete this;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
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
constexpr size_t kRecentMessages = 128;
RecentMessage g_recentMessages[kRecentMessages] = {};
size_t g_recentHead = 0; // index of the newest entry
std::mutex g_recentMutex;

void RecordMessage(const char* name)
{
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

void DumpRecentMessages(const char* reason)
{
    std::lock_guard<std::mutex> lock(g_recentMutex);
    const uint64_t now = GetTickCount64();
    KYBER_LOG(LogLevel::Info, "[Diag] Recent messages before " << reason << " (oldest first):");
    for (size_t i = 1; i <= kRecentMessages; ++i)
    {
        const RecentMessage& m = g_recentMessages[(g_recentHead + i) % kRecentMessages];
        if (m.name && now - m.lastTick < 3000)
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
        GameSettings* gameSettings = Settings<GameSettings>("Game");

        // @TODO Research Game's Actual Map Rotation Implementation
        NextLevelInfo nextLevel;

        Server::MapEntry map;
        size_t mapIndex = 0, mapCount = 0;
        if (server->NextMapInRotation(map, mapIndex, mapCount))
        {
            SetEngineString(gameSettings->Level, map.level.c_str());
            std::string gameModeStr = "GameMode=" + map.mode;
            SetEngineString(gameSettings->DefaultLayerInclusion, gameModeStr.c_str());
            server->m_currentLevel = map.level;
            server->m_currentMode = map.mode;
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
        ServerMapSequencer_LoadNextLevel(nextLevel);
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

HookTemplate program_hook_offsets[] = { 
    { OFFSET_GET_SETTINGS_OBJECT, GetSettingsObjectHk }, 
    { OFFSET_MESSAGEMANAGERDISPATCHMESSAGE, MessageManagerDispatchMessageHk },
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