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
#include <chrono>
#include <thread>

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

    std::string typeName = type->getName();

    static bool s_announced = false;
    if (!s_announced)
    {
        s_announced = true;
        KYBER_LOG(LogLevel::Info, "MessageManager dispatch hook active (first message: " << typeName << ")");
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
        auto& mapList = server->m_mapList;
        GameSettings* gameSettings = Settings<GameSettings>("Game");

        // @TODO Research Game's Actual Map Rotation Implementation
        NextLevelInfo nextLevel;

        if (!mapList.empty())
        {
            MapRotation* map = mapList.front();

            SetEngineString(gameSettings->Level, map->Level);
            std::string gameModeStr = "GameMode=" + std::string(map->GameMode);
            SetEngineString(gameSettings->DefaultLayerInclusion, gameModeStr.c_str());
            server->m_currentLevel = map->Level;
            server->m_currentMode = map->GameMode;
            nextLevel.level = server->m_currentLevel.c_str();
            nextLevel.gameMode = server->m_currentMode.c_str();

            delete map;
            mapList.erase(mapList.begin());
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