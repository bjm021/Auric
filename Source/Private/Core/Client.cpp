// Copyright Nuuby. All Rights Reserved.

#include <Core/Client.h>

#include <Core/Program.h>
#include <Core/LoadingScreen.h>
#include <Hook/HookManager.h>
#include <Base/Log.h>
#include <SDK/TypeInfo.h>
#include <SDK/SDK.h>
#include <SDK/Funcs.h>

#define OFFSET_CLIENTCHANGESTATE HOOK_OFFSET(0x1408C8B60)
#define OFFSET_CLIENT_INIT_NETWORK HOOK_OFFSET(0x1408CA450)
#define OFFSET_CLIENT_CONNECTTOADDRESS HOOK_OFFSET(0x14093F880)
#define OFFSET_CLIENTUPDATEGAME HOOK_OFFSET(0x1408CFE10)

namespace Kyber
{
Client::Client()
    : m_clientState(ClientState_None)
    , m_socketManager(new SocketManager(ProtocolDirection::Serverbound, SocketSpawnInfo(false, "", "")))
{
    KYBER_LOG(LogLevel::Info, "[Client] Initializing");
}

__int64 ClientChangeStateHk(GameClient* inst, ClientState currentClientState, ClientState lastClientState)
{
    static const auto trampoline = HookManager::Call(ClientChangeStateHk);

    g_program->m_client->m_clientState = currentClientState;

    KYBER_LOG(LogLevel::Debug, "ClientState changed to " << ClientStateToString(currentClientState));

    if (currentClientState == ClientState_LeaveIngame)
    {
        DumpRecentMessages("LeaveIngame");
    }

    Server* server = g_program->m_server;
    if (currentClientState == ClientState_Ingame && server->m_running)
    {
        server->RunQueuedLoad(); // second step of hosting a Skirmish map, see Server::QueueLoad
    }
    if (currentClientState == ClientState_Ingame && !server->m_running)
    {
        LoadingScreen::Prepare(); // the menu is up: find the multiplayer loading screen in the background
    }
    if (currentClientState == ClientState_Startup)
    {
        if (server->m_running)
        {
            server->Stop();

            GameSettings* gameSettings = Settings<GameSettings>("Game");
            SetEngineString(gameSettings->Level, "Levels/FrontEnd/FrontEnd");
            SetEngineString(gameSettings->DefaultLayerInclusion, "");
        }
        else
        {
            if (!g_program->m_joining)
            {
                SetEngineString(Settings<ClientSettings>("Client")->ServerIp, "");
            }
            else
            {
                g_program->m_joining = false;
            }
        }
    }

    return trampoline(inst, currentClientState, lastClientState);
}

bool ClientInitNetworkHk(GameClient* client, bool singleplayer, bool localhost, bool coop, bool hosted)
{
    static const auto trampoline = HookManager::Call(ClientInitNetworkHk);
    if (g_program->m_server->m_running || strlen(Settings<ClientSettings>("Client")->ServerIp) > 0)
    {
        client->m_socketManagerCreator =
            new SocketManagerCreator(&g_program->m_client->m_socketManager, g_program->m_server->m_socketSpawnInfo);
    }
    return trampoline(client, singleplayer, localhost, coop, hosted);
}

void ClientConnectToAddressHk(GameClient* client, const char* ipAddress, const char* serverPassword)
{
    static const auto trampoline = HookManager::Call(ClientConnectToAddressHk);
    SocketSpawnInfo info = g_program->m_server->m_socketSpawnInfo;
    if (info.isProxied)
    {
        trampoline(client, (std::string(info.proxyAddress) + ":25200").c_str(), serverPassword);
    }
    else
    {
        trampoline(client, ipAddress, serverPassword);
    }
}

// The client's local player (first entry of ClientPlayerManager::m_localPlayers) and its team.
static ClientPlayer* LocalClientPlayerGuarded(uint32_t* team)
{
    __try
    {
        ClientPlayerManager* pm = ClientGameContext::Get()->GetPlayerManager();
        if (pm == nullptr || pm->m_localPlayers.size() == 0)
        {
            return nullptr;
        }
        ClientPlayer* player = pm->m_localPlayers[0];
        if (player != nullptr)
        {
            *team = player->teamId;
        }
        return player;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return nullptr;
    }
}

static bool ReplaySwitchTeamGuarded(ClientPlayer* player, uint32_t team)
{
    __try
    {
        alignas(16) uint8_t msg[0x80] = {};
        ClientPlayerSwitchTeamMessage_Ctor(msg);
        *reinterpret_cast<ClientPlayer**>(msg + 0x30) = player;
        *reinterpret_cast<uint32_t*>(msg + 0x38) = team; // "old" team: the same, nothing changes
        MessageManager_Execute(reinterpret_cast<uint8_t*>(ClientGameContext::Get()) + 0x10, msg);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// HUD team refresh (2026-12-19). Each round the client builds a new local player that starts without a team and
// gets it a moment later; HUD entities created in between (ClientLocalPlayerEntity: escape point colour/texts,
// generator states, minimap) keep "no team" and only re-read it on ClientPlayerSwitchTeamMessage. Real MP has the
// team before the level loads. So once in game (HUD built), replay that message for the team the player already
// has: every listener re-reads the right team; the server and the team itself are not touched.
static void RefreshHudTeam()
{
    static uint64_t s_ingameAt = 0;
    static int s_replays = 0;
    Server* server = g_program->m_server;
    if (server == nullptr || !server->m_running || g_program->m_client->m_clientState != ClientState_Ingame)
    {
        s_ingameAt = 0;
        s_replays = 0;
        return;
    }
    const uint64_t now = GetTickCount64();
    if (s_ingameAt == 0)
    {
        s_ingameAt = now;
    }
    static const uint64_t kAfter[] = { 1000, 4000 }; // after the HUD is up; again in case the team came late
    if (s_replays >= 2 || now - s_ingameAt < kAfter[s_replays])
    {
        return;
    }
    uint32_t team = 0;
    ClientPlayer* player = LocalClientPlayerGuarded(&team);
    if (player == nullptr || (team != 1 && team != 2))
    {
        return; // no team yet: try again next frame
    }
    ++s_replays;
    bool ok = ReplaySwitchTeamGuarded(player, team);
    const char* name = player->m_name ? player->m_name : "?";
    if (ok)
    {
        KYBER_LOG(LogLevel::Info, "[Team] HUD refresh " << s_replays << ": switch-team message for " << name << " on team " << team);
    }
    else
    {
        KYBER_LOG(LogLevel::Warning, "[Team] HUD refresh " << s_replays << " FAILED for " << name);
    }
}

void ClientUpdateGameHk(void* inst, const void* params)
{
    static const auto trampoline = HookManager::Call(ClientUpdateGameHk);
    trampoline(inst, params);
    RefreshHudTeam();

    if (g_program->m_entityManager != nullptr)
    {
        g_program->m_entityManager->UpdateEntities(Realm_Client, params);
    }
}

void Client::ChangeState(ClientState newState)
{
    ClientChangeStateHk(GameClient::Get(), newState, m_clientState);
}

void Client::Initialize()
{
    InitializeHooks();

    // Not in the constructor: Settings<> goes through GetSettingsObjectHk, which needs the hooks (the
    // constructor now runs before them, see Program::InitializationThread).
    SetEngineString(Settings<OnlineSettings>("Online")->MatchmakingScenario, "DevUltraQuick");
}

// clang-format off
HookTemplate client_hook_offsets[] = {
    { OFFSET_CLIENTCHANGESTATE, ClientChangeStateHk },
    { OFFSET_CLIENT_CONNECTTOADDRESS, ClientConnectToAddressHk },
    { OFFSET_CLIENT_INIT_NETWORK, ClientInitNetworkHk },
    { OFFSET_CLIENTUPDATEGAME, ClientUpdateGameHk},
};

void Client::InitializeHooks()
{
	for (HookTemplate& hook : client_hook_offsets)
    {
        HookManager::CreateHook(hook.offset, hook.hook);
    }
    Hook::ApplyQueuedActions();
}

Client::~Client()
{ 
	KYBER_LOG(LogLevel::Debug, "[Client] Destroying"); 
}
}