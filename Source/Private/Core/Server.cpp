// Copyright BattleDash. All Rights Reserved.

#define _WINSOCKAPI_
#include <Core/Server.h>

#include <Core/Program.h>
#include <Core/LoadingScreen.h>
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
#include <unordered_map>
#include <vector>

#define OFFSET_SERVER_CONSTRUCTOR HOOK_OFFSET(0x140A53D80)
#define OFFSET_SERVER_START HOOK_OFFSET(0x140A5C960)
#define OFFSET_CREATESERVERBACKEND HOOK_OFFSET(0x140F5FB80)
#define OFFSET_APPLY_SETTINGS HOOK_OFFSET(0x1402012B0)
#define OFFSET_SERVERUPDATEGAME HOOK_OFFSET(0x140A5DDB0)
// Server inactivity check (this, deltaTime): kicks players idle longer than the WSGameSettings
// NoInteractivity* timeouts. Void; all its early exits jump straight to the epilogue.
#define OFFSET_SERVER_IDLECHECK HOOK_OFFSET(0x1411CA780)
// ServerPlayer::SetTeam (this, teamId): the game calls it for every player when a round loads (bots from
// exe+0x3b7b5e); it puts the human back on team 1. Hooked so that assignment gives the round's team (Server.h).
#define OFFSET_SERVERPLAYER_SETTEAM HOOK_OFFSET(0x140ACBED0)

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
    SetCurrentLevel(level, mode);
    NewRound();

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
    SetCurrentLevel(level, mode ? mode : "");
    NewRound();
    ServerLoadLevelMessage_post(&levelSetup, true, true);
}

void Server::LoadLevelStart(const LevelStart& start, const std::string& displayMode)
{
    // the game's multiplayer loading screen for this map and mode, as the lobby would set it, with the human's
    // faction for the coming round
    LoadingScreen::Show(start.level, displayMode, false, NextRoundHumanTeam());
    LoadLevel(start.level.c_str(), start.mode.c_str(), start.startPoint.c_str(), start.difficulty);
    SetCurrentLevel(start.level, displayMode);
}

void Server::SetCurrentLevel(const std::string& level, const std::string& mode)
{
    m_currentLevel = level;
    m_currentMode = mode;
    std::lock_guard<std::mutex> lock(m_queryMutex);
    m_queryLevel = level;
    m_queryMode = mode;
}

void Server::SetHostInfo(const std::string& info)
{
    std::lock_guard<std::mutex> lock(m_queryMutex);
    m_hostInfo = info;
}

bool Server::AnswerQuery(const uint8_t* packet, int size, std::string& reply)
{
    // "BESHQRY1", 4 bytes the asker chose (returned), zeros up to 512 bytes. The reply is never larger than the
    // question, so nobody can use a host to flood someone else.
    constexpr int kSize = 512;
    if (size != kSize || memcmp(packet, "BESHQRY1", 8) != 0)
    {
        return false;
    }
    reply.assign("BESHRPL1");
    reply.append(reinterpret_cast<const char*>(packet) + 8, 4);
    std::lock_guard<std::mutex> lock(m_queryMutex);
    reply += "level=" + m_queryLevel + "\nmode=" + m_queryMode + "\nplayers=" + std::to_string(m_humanCount.load()) + "\n" + m_hostInfo;
    if (reply.size() > kSize)
    {
        reply.resize(kSize);
    }
    return true;
}

static int CountHumansGuarded()
{
    __try
    {
        ServerGameContext* context = ServerGameContext::Get();
        ServerPlayerManager* players = context != nullptr ? context->GetPlayerManager() : nullptr;
        if (players == nullptr)
        {
            return 0;
        }
        int count = 0;
        for (ServerPlayer* player : players->m_players)
        {
            count += player != nullptr && !player->IsAI() ? 1 : 0;
        }
        return count;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}

void Server::CountHumans()
{
    m_humanCount = CountHumansGuarded();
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

size_t Server::NextMapIndex()
{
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
    return next % m_mapList.size();
}

bool Server::NextMapInRotation(MapEntry& out, size_t& index, size_t& count)
{
    std::lock_guard<std::mutex> lock(m_mapListMutex);
    if (m_mapList.empty())
    {
        return false;
    }
    m_mapIndex = NextMapIndex();
    out = m_mapList[m_mapIndex];
    index = m_mapIndex;
    count = m_mapList.size();
    return true;
}

Server::MapEntry Server::PeekNextMap()
{
    std::lock_guard<std::mutex> lock(m_mapListMutex);
    if (!m_mapList.empty())
    {
        return m_mapList[NextMapIndex()];
    }
    MapEntry current;
    current.level = m_currentLevel;
    current.mode = m_currentMode;
    return current;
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

// --- the human's team and the bot counts that follow from it (see Server.h) ---

// First non-AI player, or null. Guarded: the player list is read on the server thread while players come and go.
static ServerPlayer* FirstHumanGuarded(ServerPlayer** players, size_t count)
{
    __try
    {
        for (size_t i = 0; i < count; ++i)
        {
            if (players[i] != nullptr && !players[i]->IsAI())
            {
                return players[i];
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return nullptr;
}

static bool HumanStateGuarded(ServerPlayer* p, uint32_t* team, bool* spawned)
{
    __try
    {
        *team = p->GetTeam();
        *spawned = p->GetCharacterEntity() != nullptr;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static ServerPlayer* FirstHuman()
{
    ServerGameContext* ctx = ServerGameContext::Get();
    if (ctx == nullptr || ctx->m_serverPlayerManager == nullptr)
    {
        return nullptr;
    }
    auto& players = ctx->m_serverPlayerManager->m_players;
    size_t count = players.size();
    if (count == 0 || count > 64)
    {
        return nullptr;
    }
    return FirstHumanGuarded(players.data(), count);
}

static bool IsHumanGuarded(ServerPlayer* p)
{
    __try
    {
        return p != nullptr && !p->IsAI();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// The game's own team assignment of the human (round load, "Next Match") gives the round's team while it is
// still to be applied, so the human never changes team after the round's bots exist.
void ServerPlayerSetTeamHk(ServerPlayer* player, int team)
{
    static const auto trampoline = HookManager::Call(ServerPlayerSetTeamHk);
    Server* server = g_program ? g_program->m_server : nullptr;
    if (server != nullptr && server->m_running && server->m_humanTeamPending.load() && IsHumanGuarded(player))
    {
        int want = server->m_humanTeam.load();
        if ((want == 1 || want == 2) && team != want)
        {
            KYBER_LOG(LogLevel::Info, "[Team] game assigns " << (player->m_name ? player->m_name : "?") << " team " << team
                                                                << ", round's team is " << want);
            team = want;
        }
    }
    trampoline(player, team);
}

void Server::EnforceHumanTeam()
{
    int want = m_humanTeam.load();
    if (!m_humanTeamPending.load() || (want != 1 && want != 2))
    {
        return;
    }
    ServerPlayer* human = FirstHuman();
    uint32_t team = 0;
    bool spawned = false;
    if (human == nullptr || !HumanStateGuarded(human, &team, &spawned))
    {
        return;
    }
    if (!spawned)
    {
        m_humanInOldLevel = false;
    }
    else if (m_humanInOldLevel.load())
    {
        return;
    }
    if (spawned)
    {
        // first spawn of this level: from here on the game handles teams (e.g. the swap between rounds)
        m_humanTeamPending = false;
        KYBER_LOG(LogLevel::Info, "[Team] " << (human->m_name ? human->m_name : "?") << " spawned on team " << team);
        return;
    }
    if (team != (uint32_t)want)
    {
        human->SetTeam(want);
        KYBER_LOG(LogLevel::Info, "[Team] " << (human->m_name ? human->m_name : "?") << ": team " << team << " -> " << want);
    }
}

// AIPlayerProviderData: Teams +0x20 = array of AIPlayerProviderTeam {TeamId, HighPrioCount, MediumPrioCount,
// LowPrioCount} (0x10 each), element count 4 bytes before the first element (checked in memory).
static bool ReadProviderTeams(void* data, uint32_t** teams, uint32_t* count)
{
    __try
    {
        uint8_t* p = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(data) + 0x20);
        if (p == nullptr)
        {
            return false;
        }
        *teams = reinterpret_cast<uint32_t*>(p);
        *count = *reinterpret_cast<uint32_t*>(p - 4);
        return *count > 0 && *count <= 8;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

void Server::NewRound()
{
    std::lock_guard<std::mutex> lock(m_roundMutex);
    ++m_roundGen;
}

void Server::RequestHumanTeam(int team)
{
    m_humanInOldLevel = m_running; // before pending: the server thread checks both
    m_humanTeam = team;
    m_humanTeamPending = true;
}

int Server::NextRoundHumanTeam()
{
    std::lock_guard<std::mutex> lock(m_roundMutex);
    int requested = m_humanTeam.load();
    if (m_humanTeamPending.load() && (requested == 1 || requested == 2))
    {
        return requested;
    }
    return m_roundTeam == 1 || m_roundTeam == 2 ? 3 - m_roundTeam : 1;
}

int Server::RoundHumanTeam(const char** source)
{
    std::lock_guard<std::mutex> lock(m_roundMutex);
    if (m_decidedGen != m_roundGen)
    {
        // The human's team for this round: the requested one on the first load after Auric.LoadLevel team=<n>,
        // else the other side from last round (team 1 if there was none).
        int requested = m_humanTeam.load();
        int human;
        if (m_humanTeamPending.load() && (requested == 1 || requested == 2))
        {
            human = requested;
            m_decidedSource = "requested";
        }
        else if (m_roundTeam == 1 || m_roundTeam == 2)
        {
            human = 3 - m_roundTeam;
            m_decidedSource = "sides swap after the round";
        }
        else
        {
            human = 1;
            m_decidedSource = "first round, default";
        }
        m_roundTeam = human;
        m_humanTeam = human;
        m_humanTeamPending = true; // EnforceHumanTeam puts the human there before their first spawn of the round
        m_decidedGen = m_roundGen;
    }
    if (source != nullptr)
    {
        *source = m_decidedSource;
    }
    return m_roundTeam;
}

#define HUMAN_IMPERIAL_MARKER 0xB36FFF

static bool MarkerFlagsGuarded(void* data, uint32_t* flags)
{
    __try
    {
        *flags = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(data) + 0x10); // DataBusPeer::Flags
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

void Server::ApplyHumanTeamMarker(void* data)
{
    uint32_t flags = 0;
    if (!m_running || !MarkerFlagsGuarded(data, &flags) || (flags & 0xFFFFFF) != HUMAN_IMPERIAL_MARKER)
    {
        return;
    }
    bool imperial = RoundHumanTeam() == 2;
    *(reinterpret_cast<uint8_t*>(data) + 0x1C) = imperial ? 1 : 0; // BoolEntityData::DefaultValue
    KYBER_LOG(LogLevel::Info, "[Team] bot logic marker: human plays " << (imperial ? "Imperial" : "Rebel"));
}

// Flags (low 24 bits) of that provider, set by maps/arctic_01/walkerassault/bots.py
#define WALKER_ASSAULT_PROVIDER 0xB4A0F0

bool Server::IsForeignProvider(void* data)
{
    uint32_t flags = 0;
    if (!m_running || !MarkerFlagsGuarded(data, &flags) || (flags & 0xFFFFFF) != WALKER_ASSAULT_PROVIDER ||
        _stricmp(m_currentMode.c_str(), "WalkerAssault") == 0)
    {
        return false;
    }
    KYBER_LOG(LogLevel::Info, "[Team] Walker Assault's bot provider left out (" << m_currentMode << ")");
    return true;
}

void Server::AdjustBotCounts(void* data)
{
    if (!m_running || IsSkirmishLevel(m_currentLevel))
    {
        return;
    }
    uint32_t* teams = nullptr;
    uint32_t count = 0;
    if (!ReadProviderTeams(data, &teams, &count))
    {
        return;
    }

    const char* source = "";
    int human = RoundHumanTeam(&source);

    static std::mutex s_mutex;
    static std::unordered_map<void*, std::vector<uint32_t>> s_originals;
    std::lock_guard<std::mutex> lock(s_mutex);
    std::vector<uint32_t>& original = s_originals[data];
    if (original.size() != count)
    {
        original.clear();
        for (uint32_t i = 0; i < count; ++i)
        {
            original.push_back(teams[i * 4 + 1]);
        }
    }
    std::ostringstream log;
    for (uint32_t i = 0; i < count; ++i)
    {
        uint32_t teamId = teams[i * 4];
        uint32_t full = original[i];
        uint32_t bots = (int)teamId == human && full > 0 ? full - 1 : full;
        teams[i * 4 + 1] = bots;
        log << " team " << teamId << ": " << bots << (bots != full ? " (one off for the human)" : "");
    }
    KYBER_LOG(LogLevel::Info, "[Team] human on team " << human << " (" << source << "), bot provider counts:" << log.str());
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

void RunPendingTeleport(); // Console.cpp
void UpdatePartners();    // Partner.cpp
void InitPartnerHooks();

void ServerUpdateGameHk(void* inst, const void* params)
{
    static const auto trampoline = HookManager::Call(ServerUpdateGameHk);
    trampoline(inst, params);

    Server* server = g_program->m_server;
    if (server != nullptr && server->m_running)
    {
        server->EnforceIdleKickOff();
        server->EnforceNetworkTimeouts();
        server->EnforceHumanTeam();
        server->CountHumans();
        RunPendingTeleport();
        UpdatePartners();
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
    { OFFSET_SERVERPLAYER_SETTEAM, ServerPlayerSetTeamHk },
};

void Server::InitializeGameHooks()
{
    for (HookTemplate& hook : server_hook_offsets)
    {
        HookManager::CreateHook(hook.offset, hook.hook);
    }
    InitPartnerHooks();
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
