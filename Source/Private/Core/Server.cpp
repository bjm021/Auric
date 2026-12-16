// Copyright BattleDash. All Rights Reserved.

#define _WINSOCKAPI_
#include <Core/Server.h>

#include <Core/Program.h>
#include <Hook/HookManager.h>
#include <Base/Log.h>
#include <Utilities/ErrorUtils.h>
#include <Utilities/MemoryUtils.h>
#include <Utilities/PlatformUtils.h>
#include <SDK/TypeInfo.h>
#include <SDK/SDK.h>

#include <ws2tcpip.h>
#include <iomanip>
#include <iostream>
#include <minhook/MinHook.h>
#include <sstream>
#include <stdio.h>
#include <thread>

#define OFFSET_SERVER_CONSTRUCTOR HOOK_OFFSET(0x140A53D80)
#define OFFSET_SERVER_START HOOK_OFFSET(0x140A5C960)
#define OFFSET_CREATESERVERBACKEND HOOK_OFFSET(0x140F5FB80)
#define OFFSET_APPLY_SETTINGS HOOK_OFFSET(0x1402012B0)
#define OFFSET_SERVERUPDATEGAME HOOK_OFFSET(0x140A5DDB0)
// Server inactivity check (this, deltaTime): kicks players idle longer than the WSGameSettings
// NoInteractivity* timeouts. Void; all its early exits jump straight to the epilogue.
#define OFFSET_SERVER_IDLECHECK HOOK_OFFSET(0x1411CA780)

namespace Kyber
{
Server::Server()
    : m_socketSpawnInfo(SocketSpawnInfo(false, "", ""))
    , m_socketManager(new SocketManager(ProtocolDirection::Clientbound, SocketSpawnInfo(false, "", "")))
    , m_running(false)
    , m_hooksRemoved(false)
{
    KYBER_LOG(LogLevel::Info, "[Server] Initializing");
}

Server::~Server()
{
    KYBER_LOG(LogLevel::Debug, "Destroying Server");
}

void Server::Start(const char* level, const char* mode, int maxPlayers, SocketSpawnInfo info, const char* startPoint)
{
    // Restarting while hosting: stop first, so the Startup handler in ClientChangeStateHk doesn't
    // run Stop() (hooks off, Level = FrontEnd) in the middle of this start.
    if (m_running)
    {
        Stop();
    }

    KYBER_LOG(LogLevel::Info, "[Server] Starting on '" << level << "' with mode '" << mode << "', " << maxPlayers << " players per team");

    EnableGameHooks();

    ClientLobbyInformation* clientLobby = ClientLobbyInformation::Get();
    clientLobby->info->playerCountTeam1 = maxPlayers;
    clientLobby->info->playerCountTeam2 = maxPlayers;
    // Engine-owned string fields: never assign borrowed pointers (see SetEngineString in Funcs.h).
    SetEngineString(clientLobby->info->gamemode, mode);
    SetEngineString(clientLobby->info->level, level);

    ClientSettings* clientSettings = Settings<ClientSettings>("Client");
    SetEngineString(clientSettings->ServerIp, "");

    GameSettings* gameSettings = Settings<GameSettings>("Game");
    SetEngineString(gameSettings->Level, level);
    SetEngineString(gameSettings->StartPoint, (startPoint && *startPoint) ? startPoint : "Offline_WalkerAssault");
    std::string gameMode = "GameMode=" + std::string(mode);
    SetEngineString(gameSettings->DefaultLayerInclusion, gameMode.c_str());

    info.serverMode = "SERVER";
    m_socketSpawnInfo = info;
    m_currentLevel = level;
    m_currentMode = mode;

    DisableIdleKick();

    g_program->m_client->ChangeState(ClientState_Startup);

    m_running = true;
    m_hooksRemoved = false;
}

void InitLevelSetup(LevelSetup* levelSetup, const char* level, const char* mode, const char* startPoint, int difficulty)
{
    KYBER_LOG(LogLevel::Info,
        "[Server] Loading Level '" << level << "' with mode '" << (mode ? mode : "none") << "', startpoint '" << startPoint
                                    << "', difficulty " << difficulty);

    LevelSetup_ctor(levelSetup);
    SetEngineString(levelSetup->Name, level);
    SetEngineString(levelSetup->StartPoint, startPoint);
    if (difficulty >= 0)
    {
        levelSetup->DifficultyIndex = static_cast<uint32_t>(difficulty);
    }

    if (mode)
    {
        LevelSetup_setInclusionOption(levelSetup, "GameMode", strdup(mode));
    }
}

void Server::LoadLevel(const char* level, const char* mode, const char* startpoint, int difficulty)
{
    LevelSetup levelSetup;
    InitLevelSetup(&levelSetup, level, mode, startpoint, difficulty);
    m_currentLevel = level;
    m_currentMode = mode ? mode : "";
    ServerLoadLevelMessage_post(&levelSetup, true, true);
}

void Server::LoadLevelStart(const LevelStart& start, const std::string& displayMode)
{
    LoadLevel(start.level.c_str(), start.mode.c_str(), start.startPoint.c_str(), start.difficulty);
    m_currentMode = displayMode;
}

void Server::QueueLoad(const LevelStart& start, const std::string& displayMode)
{
    std::lock_guard<std::mutex> lock(m_queuedMutex);
    m_queuedLoad = start;
    m_queuedDisplayMode = displayMode;
    m_hasQueuedLoad = true;
}

void Server::ClearQueuedLoad()
{
    std::lock_guard<std::mutex> lock(m_queuedMutex);
    m_hasQueuedLoad = false;
}

void Server::RunQueuedLoad()
{
    LevelStart start;
    std::string displayMode;
    {
        std::lock_guard<std::mutex> lock(m_queuedMutex);
        if (!m_hasQueuedLoad)
        {
            return;
        }
        start = m_queuedLoad;
        displayMode = m_queuedDisplayMode;
        m_hasQueuedLoad = false;
    }
    KYBER_LOG(LogLevel::Info, "[Server] Switching to the queued map " << start.level);
    LoadLevelStart(start, displayMode);
}

bool Server::NextMapInRotation(MapEntry& out, size_t& index, size_t& count)
{
    std::lock_guard<std::mutex> lock(m_mapListMutex);
    if (m_mapList.empty())
    {
        return false;
    }

    auto isCurrent = [this](const MapEntry& e) {
        return _stricmp(e.level.c_str(), m_currentLevel.c_str()) == 0 && _stricmp(e.mode.c_str(), m_currentMode.c_str()) == 0;
    };

    // Continue after the entry that is playing. The index alone could be stale (the list was
    // edited, or a level was loaded by hand), so it has to match what is actually running.
    size_t next = 0;
    if (m_mapIndex < m_mapList.size() && isCurrent(m_mapList[m_mapIndex]))
    {
        next = m_mapIndex + 1;
    }
    else
    {
        for (size_t i = 0; i < m_mapList.size(); ++i)
        {
            if (isCurrent(m_mapList[i]))
            {
                next = i + 1;
                break;
            }
        }
    }
    next %= m_mapList.size();

    m_mapIndex = next;
    out = m_mapList[next];
    index = next;
    count = m_mapList.size();
    return true;
}

__int64 ServerCtorHk(__int64 inst, ServerSpawnInfo& info, SocketManager* socketManager)
{
    static const auto trampoline = HookManager::Call(ServerCtorHk);

    info.isLocalHost = false;

    return trampoline(inst, info, socketManager);
}

__int64 ServerStartHk(__int64 inst, ServerSpawnInfo* info, ServerSpawnOverrides* spawnOverrides)
{
    static const auto trampoline = HookManager::Call(ServerStartHk);

    Server* server = g_program->m_server;
    if (server->m_running)
    {
        spawnOverrides->socketManager = server->m_socketManager;
        KYBER_LOG(LogLevel::Debug, "[Server] Initialized SocketManager");
    }

    return trampoline(inst, info, spawnOverrides);
}

__int64 SettingsManagerApplyHk(__int64 inst, __int64* a2, char* script, BYTE* a4)
{
    static const auto trampoline = HookManager::Call(SettingsManagerApplyHk);
    Server* server = g_program->m_server;
    if (server->m_running && !server->m_hooksRemoved)
    {
        server->m_hooksRemoved = true;
        server->DisableGameHooks();
    }
    KYBER_LOG(LogLevel::DebugPlusPlus, "SettingsManagerApplyHk(" << script << ")");
    if (strstr(script, "InstallationLevel"))
    {
        return 0;
    }
    return trampoline(inst, a2, script, a4);
}

__int64 CreateServerBackendHk(BackendType backendType, __int64 serverArena, __int64 configuration)
{
    static const auto trampoline = HookManager::Call(CreateServerBackendHk);

    // Only while Auric hosts. The main menu also runs on a local server; forcing Peer there leaves
    // the client unable to attach (LeaveIngame <-> WaitingForLevel loop after a Stop).
    if (!g_program->m_server->m_running)
    {
        return trampoline(backendType, serverArena, configuration);
    }

    BackendType newBackendType = Backend_Peer;

    KYBER_LOG(LogLevel::Debug, "Initialzed Server with Backend " << BackendTypeToString(newBackendType));
    return trampoline(newBackendType, serverArena, configuration);
}

// Overriding the timeouts alone is not enough: the engine re-applies the data values mid-match
// (seen when a map section streams in), and a check running in that window kicked an idle joiner
// 150 ms later. While hosting, the check is skipped entirely.
void ServerIdleCheckHk(void* inst, float deltaTime)
{
    static const auto trampoline = HookManager::Call(ServerIdleCheckHk);
    // The menu's own server runs this check every tick, also in the window right after injection
    // where the hooks are live but Program has not created m_server yet (crashed both games once).
    Server* server = g_program ? g_program->m_server : nullptr;
    if (server != nullptr && server->m_running)
    {
        return;
    }
    trampoline(inst, deltaTime);
}

void ServerUpdateGameHk(void* inst, const void* params)
{
    static const auto trampoline = HookManager::Call(ServerUpdateGameHk);
    trampoline(inst, params);

    Server* server = g_program->m_server;
    if (server != nullptr && server->m_running)
    {
        server->EnforceIdleKickOff();
        server->EnforceNetworkTimeouts();
    }
    if (server != nullptr && server->m_endLevelRequested.exchange(false))
    {
        KYBER_LOG(LogLevel::Info, "[Server] Completing level on request");
        ServerLevelControlEntity_CompleteLevel(nullptr);
    }

    if (g_program->m_entityManager != nullptr)
    {
        g_program->m_entityManager->UpdateEntities(Realm_Server, params);
    }
}

HookTemplate server_hook_offsets[] = {
    { OFFSET_SERVER_CONSTRUCTOR, ServerCtorHk },
    { OFFSET_SERVER_START, ServerStartHk },
    //{ OFFSET_APPLY_SETTINGS, SettingsManagerApplyHk },
    { OFFSET_CREATESERVERBACKEND, CreateServerBackendHk },
    { OFFSET_SERVERUPDATEGAME, ServerUpdateGameHk},
    { OFFSET_SERVER_IDLECHECK, ServerIdleCheckHk },
};

void Server::InitializeGameHooks()
{
    for (HookTemplate& hook : server_hook_offsets)
    {
        HookManager::CreateHook(hook.offset, hook.hook);
    }
    Hook::ApplyQueuedActions();
}

void Server::EnableGameHooks()
{
    HookManager::EnableHook(OFFSET_SERVER_CONSTRUCTOR);
    HookManager::EnableHook(OFFSET_SERVER_START);
    Hook::ApplyQueuedActions();
}

void Server::DisableGameHooks()
{
    HookManager::DisableHook(OFFSET_SERVER_CONSTRUCTOR);
    HookManager::DisableHook(OFFSET_SERVER_START);
    Hook::ApplyQueuedActions();
}

void Server::InitializeGamePatches()
{
    BYTE ptch[] = { 0xB9, 0x01, 0x00, 0x00, 0x00 };
    //MemoryUtils::Patch((void*)0x1408CF224, (void*)ptch, sizeof(ptch));

    BYTE ptch2[] = { 0x90, 0x90 };
    //MemoryUtils::Patch((void*)(0x1408CF224 + 0x5), (void*)ptch2, sizeof(ptch2));
}

void Server::Initialize()
{
    InitializeGameHooks();
    DisableGameHooks();
    InitializeGamePatches();
}

void Server::DisableIdleKick()
{
    WSGameSettings* ws = g_program->LookupSettingsObject<WSGameSettings>(WSGameSettings_TypeInfo);
    if (!ws)
    {
        KYBER_LOG(LogLevel::Warning, "[Server] WSGame settings not found, idle kick stays on");
        return;
    }
    if (!m_idleKickSaved)
    {
        m_savedIdleTimeout = ws->NoInteractivityTimeoutTime;
        m_savedIdleTimeoutFirstSpawn = ws->NoInteractivityTimeoutTimeFirstSpawn;
        m_savedIdleTimeoutPrivate = ws->PrivateMatchNoInteractivityTimeoutTime;
        m_idleKickSaved = true;
    }
    KYBER_LOG(LogLevel::Info, "[Server] Idle kick off (was " << m_savedIdleTimeout << "s / first spawn "
                                  << m_savedIdleTimeoutFirstSpawn << "s / private " << m_savedIdleTimeoutPrivate << "s)");
    EnforceIdleKickOff();
    EnforceNetworkTimeouts();
}

// Pausing (options menu, Alt+Tab, display-mode switch, a dropped Remote Desktop session) stalls the
// host's local client; after ~15 s its connection to its own server timed out ("NetworkDisconnected")
// and the level reloaded. Raise the in-game connection timeouts on both sides. Offsets from the game's
// reflection data (fieldinf): ClientSettings (TypeInfo exe+0x2FCBC10) IngameTimeout +0xE0;
// ServerSettings (TypeInfo exe+0x2FBD7D0) TimeoutTime +0x38, IngameTimeout +0x84.
void Server::EnforceNetworkTimeouts()
{
    constexpr float kLong = 3600.f; // one hour
    struct Field
    {
        __int64 typeInfo;
        int offset;
        const char* name;
    };
    static const Field fields[] = {
        { 0x142FCBC10, 0xE0, "Client.IngameTimeout" },
        { 0x142FBD7D0, 0x38, "Server.TimeoutTime" },
        { 0x142FBD7D0, 0x84, "Server.IngameTimeout" },
    };
    for (const Field& f : fields)
    {
        uint8_t* settings = g_program->LookupSettingsObject<uint8_t>(f.typeInfo);
        if (settings == nullptr)
        {
            continue;
        }
        float* value = reinterpret_cast<float*>(settings + f.offset);
        if (*value < kLong) // only raise (Server.TimeoutTime is already 9999 s)
        {
            KYBER_LOG(LogLevel::Debug, "[Server] " << f.name << " was " << *value << "s, setting " << kLong << "s");
            *value = kLong;
        }
    }
}

// The idle check (exe+0x11CA780) caches this settings object and reads it every tick; a level load
// re-applies the data values (180 s / 300 s first spawn), so the override has to be re-asserted.
void Server::EnforceIdleKickOff()
{
    constexpr float kNever = 1.0e9f; // ~31 years
    WSGameSettings* ws = g_program->LookupSettingsObject<WSGameSettings>(WSGameSettings_TypeInfo);
    if (!ws || ws->NoInteractivityTimeoutTime == kNever)
    {
        return;
    }
    KYBER_LOG(LogLevel::Debug, "[Server] Idle kick values were reset (" << ws->NoInteractivityTimeoutTime << "s), re-applying");
    ws->NoInteractivityTimeoutTime = kNever;
    ws->NoInteractivityTimeoutTimeFirstSpawn = kNever;
    ws->PrivateMatchNoInteractivityTimeoutTime = kNever;
}

void Server::RestoreIdleKick()
{
    if (!m_idleKickSaved)
    {
        return;
    }
    if (WSGameSettings* ws = g_program->LookupSettingsObject<WSGameSettings>(WSGameSettings_TypeInfo))
    {
        ws->NoInteractivityTimeoutTime = m_savedIdleTimeout;
        ws->NoInteractivityTimeoutTimeFirstSpawn = m_savedIdleTimeoutFirstSpawn;
        ws->PrivateMatchNoInteractivityTimeoutTime = m_savedIdleTimeoutPrivate;
    }
    m_idleKickSaved = false;
}

void Server::Stop()
{
    KYBER_LOG(LogLevel::Info, "[Server] Stopping");
    m_running = false;
    ClearQueuedLoad();
    // Same reason as in CreateServerBackendHk: the next (menu) server must start unmodified.
    DisableGameHooks();
    RestoreIdleKick();
    UDPSocket* socket = m_socketManager->m_sockets.back();
    m_socketManager->Close(socket);
    socket->Close();
}
} // namespace Kyber
