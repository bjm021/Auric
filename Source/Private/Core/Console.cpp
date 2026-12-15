// Copyright Nuuby. All Rights Reserved

#include <Core/Console.h>
#include <Core/Program.h>
#include <Core/Levels.h>

#include <Hook/Func.h>
#include <Hook/HookManager.h>
#include <Base/Log.h>

#include <cstdlib>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace Kyber
{
#define SINGLE_ARG(...) __VA_ARGS__

TL_DECLARE_FUNC(0x1401EB130, void, ConsoleRegistry_registerConsoleMethods, const char* groupName, ConsoleMethod* methods, int count);
TL_DECLARE_FUNC(0x1401EC2B0, SINGLE_ARG(eastl::fixed_vector<InstanceMethod, 128>&), ConsoleRegistry_getInstanceMethods);

void Console::RegisterConsoleCommand(StaticConsoleMethodPtr_t func, const char* name, const char* description)
{
    ConsoleMethod* method = new ConsoleMethod{ func, name, 0, description };
    ConsoleRegistry_registerConsoleMethods("Auric", method, 1);
}   

void ConsoleRegistry_registerInstanceMethod(
    fastdelegate::FastDelegate1<ConsoleContext&, void>& method, const char* name, const char* groupName)
{
    for (InstanceMethod& m : ConsoleRegistry_getInstanceMethods())
    {
        if (strcmp(m.name, name) == 0)
        {
            m.func = method;
            return;
        }
    }
    InstanceMethod& m = ConsoleRegistry_getInstanceMethods().push_back();
    m.description = "";
    m.func = method;
    m.groupName = groupName;
    m.name = name;
}

void Console::UnregisterCommand(const char* name)
{
    eastl::fixed_vector<InstanceMethod, 128>& methods = ConsoleRegistry_getInstanceMethods();
    for (eastl::fixed_vector<InstanceMethod, 128>::iterator it = methods.begin(); it != methods.end();)
    {
        if (strcmp(name, it->name) != 0)
        {
            ++it;
            continue;
        }

        it = methods.erase(it);
        return;
    }
}

void TeleportCommand(ConsoleContext& cc)
{
    auto stream = cc.stream();
    std::string playerName;
    float x, y, z = 0.f;

    stream >> playerName >> x >> y >> z;

    ServerPlayer* player = ServerGameContext::Get()->GetPlayerManager()->GetPlayer(playerName.c_str());
    if (player == nullptr)
    {
        cc << "Couldn't find player " << playerName;
        return;
    }
    
    LinearTransform trans(x, y, z);

    bool success = player->Teleport(trans);
}

void ExtentDebug(ConsoleContext& cc)
{
    ServerPlayer* serverPlayer = ServerGameContext::Get()->GetPlayerManager()->m_players[0];
    if (serverPlayer == nullptr)
    {
        cc << "Couldn't find serverPlayer ";
        return;
    }

    ClientPlayer* clientPlayer = ClientGameContext::Get()->GetPlayerManager()->m_players[0];
    if (clientPlayer == nullptr)
    {
        cc << "Couldn't find clientPlayer ";
        return;
    }

    serverPlayer->LogExtents();
    clientPlayer->LogExtents();
}

void IncreaseChargeAmount(ConsoleContext& cc)
{
    auto stream = cc.stream();
    std::string playerName;
    int numCharges;
    stream >> playerName >> numCharges;

    ServerPlayer* player = ServerGameContext::Get()->GetPlayerManager()->GetPlayer(playerName.c_str());
    if (player == nullptr)
    {
        cc << "Couldn't find player " << playerName;
        return;
    }

    player->GetForceCardServerPlayerExtent()->IncreaseChargeCount(numCharges);
}

void PrintPlayerManagers(ConsoleContext& cc)
{
    KYBER_LOG(LogLevel::Info, "ServerPlayerManager: " << std::hex << ServerGameContext::Get()->GetPlayerManager());
    KYBER_LOG(LogLevel::Info, "ClientPlayerManager: " << std::hex << ClientGameContext::Get()->GetPlayerManager());
    KYBER_LOG(LogLevel::Info, "FirstServerPlayer: " << std::hex << ServerGameContext::Get()->GetPlayerManager()->m_players[0]);
    KYBER_LOG(LogLevel::Info, "FirstClientPlayer: " << std::hex << ClientGameContext::Get()->GetPlayerManager()->m_players[0]);
}

void TestCommand(ConsoleContext& cc)
{ 
    g_program->m_server->Start("XP2/Levels/Clouds/Clouds_01/Clouds_01", "WalkerAssault", 40, SocketSpawnInfo(false, "", ""));
}

void EndLevelCommand(ConsoleContext& cc)
{
    if (!g_program->m_server->m_running)
    {
        KYBER_LOG(LogLevel::Warning, "EndLevel: no server running");
        return;
    }
    // Ends the round the way the game mode does at round end (ServerLevelCompletedMessage),
    // which exercises the map rotation in MessageManagerDispatchMessageHk.
    g_program->m_server->m_endLevelRequested = true;
}

// Console output goes to the Auric log window: ConsoleContext::operator<< does not reach the game.
// Arguments are read only when present (rawArguments may be null for a bare command).
static std::vector<std::string> ConsoleArgs(ConsoleContext& cc)
{
    std::vector<std::string> args;
    if (cc.rawArguments == nullptr)
    {
        return args;
    }
    std::istringstream stream(cc.rawArguments);
    std::string token;
    while (stream >> token)
    {
        args.push_back(token);
    }
    return args;
}

// A misspelled mode loads the level without its game mode, so refuse it instead.
static bool CheckMode(const std::string& name, std::string& out)
{
    if (ResolveMode(name, out))
    {
        return true;
    }
    KYBER_LOG(LogLevel::Warning, "Unknown game mode '" << name << "' (Auric.ListModes shows the valid ones)");
    return false;
}

static void LogMapList()
{
    Server* server = g_program->m_server;
    std::lock_guard<std::mutex> lock(server->m_mapListMutex);
    if (server->m_mapList.empty())
    {
        KYBER_LOG(LogLevel::Info, "Map rotation is empty: a finished round replays the current map");
        return;
    }
    KYBER_LOG(LogLevel::Info, "Map rotation (" << server->m_mapList.size() << ", loops):");
    for (size_t i = 0; i < server->m_mapList.size(); ++i)
    {
        const Server::MapEntry& e = server->m_mapList[i];
        KYBER_LOG(LogLevel::Info, "  " << (i + 1) << ". " << e.level << " (" << e.mode << ")" << (i == server->m_mapIndex ? "  <- playing" : ""));
    }
}

void AddMapCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    if (args.size() < 2)
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.AddMap <Level> <GameMode>, e.g. Auric.AddMap Clouds_01 WalkerAssault (Auric.ListLevels shows the levels)");
        return;
    }
    Server::MapEntry entry{ ResolveLevelPath(args[0]), "" };
    if (!CheckMode(args[1], entry.mode))
    {
        return;
    }
    Server* server = g_program->m_server;
    size_t count;
    {
        std::lock_guard<std::mutex> lock(server->m_mapListMutex);
        server->m_mapList.push_back(entry);
        count = server->m_mapList.size();
    }
    KYBER_LOG(LogLevel::Info, "Added map " << count << ": " << entry.level << " (" << entry.mode << ")");
}

void RemoveMapCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    Server* server = g_program->m_server;
    size_t number = 0;
    if (!args.empty())
    {
        number = strtoul(args[0].c_str(), nullptr, 10);
    }
    std::lock_guard<std::mutex> lock(server->m_mapListMutex);
    if (number < 1 || number > server->m_mapList.size())
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.RemoveMap <Number>, 1 to " << server->m_mapList.size() << " (Auric.ListMaps shows them)");
        return;
    }
    size_t index = number - 1;
    KYBER_LOG(LogLevel::Info, "Removed map " << number << ": " << server->m_mapList[index].level);
    server->m_mapList.erase(server->m_mapList.begin() + index);
    // Keep pointing at the playing entry; if that one was removed, the next round picks up
    // from the current level's position in the list (or starts over).
    if (server->m_mapIndex != SIZE_MAX)
    {
        if (index < server->m_mapIndex)
        {
            --server->m_mapIndex;
        }
        else if (index == server->m_mapIndex)
        {
            server->m_mapIndex = SIZE_MAX;
        }
    }
}

void ClearMapsCommand(ConsoleContext& cc)
{
    Server* server = g_program->m_server;
    {
        std::lock_guard<std::mutex> lock(server->m_mapListMutex);
        server->m_mapList.clear();
        server->m_mapIndex = SIZE_MAX;
    }
    KYBER_LOG(LogLevel::Info, "Map rotation cleared");
}

void ListMapsCommand(ConsoleContext& cc)
{
    LogMapList();
}

void ListLevelsCommand(ConsoleContext& cc)
{
    size_t count;
    const LevelInfo* levels = GetKnownLevels(count);
    KYBER_LOG(LogLevel::Info, "Levels (short name, planet, pack):");
    for (size_t i = 0; i < count; ++i)
    {
        KYBER_LOG(LogLevel::Info, "  " << levels[i].shortName << "  " << levels[i].planet << "  [" << levels[i].pack << "]");
    }
}

// Join a server hosted with Auric. Kyber's launcher did this through its API; the client hooks
// (ClientChangeStateHk keeps ServerIp while m_joining, ClientInitNetworkHk installs the Auric
// socket manager when ServerIp is set) are still in place.
void JoinCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    if (args.empty())
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.Join <IP>[:Port], e.g. Auric.Join 127.0.0.1 (port defaults to 25200)");
        return;
    }
    if (g_program->m_server->m_running)
    {
        KYBER_LOG(LogLevel::Warning, "Join: this game is hosting; join from another game");
        return;
    }
    std::string address = args[0];
    if (address.find(':') == std::string::npos)
    {
        address += ":25200";
    }
    KYBER_LOG(LogLevel::Info, "Joining " << address);
    g_program->m_server->m_socketSpawnInfo = SocketSpawnInfo(false, "", "");
    SetEngineString(Settings<ClientSettings>("Client")->ServerIp, address.c_str());
    g_program->m_joining = true;
    g_program->m_client->ChangeState(ClientState_Startup);
}

void ListModesCommand(ConsoleContext& cc)
{
    size_t count;
    const ModeInfo* modes = GetKnownModes(count);
    KYBER_LOG(LogLevel::Info, "Game modes (id, menu name):");
    for (size_t i = 0; i < count; ++i)
    {
        KYBER_LOG(LogLevel::Info, "  " << modes[i].id << "  " << modes[i].menuName);
    }
}

void LoadLevelCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    if (args.size() < 2)
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.LoadLevel <Level> <GameMode> [StartPoint] [Difficulty], e.g. Auric.LoadLevel Clouds_01 WalkerAssault");
        return;
    }
    std::string levelPath = ResolveLevelPath(args[0]);
    std::string gamemode = args[1];
    std::string startPoint = args.size() > 2 ? args[2] : "";
    int difficulty = args.size() > 3 ? atoi(args[3].c_str()) : -1;
    if (!CheckMode(gamemode, gamemode))
    {
        return;
    }

    Server* server = g_program->m_server;
    LevelStart start = MakeLevelStart(levelPath, gamemode, startPoint, difficulty);
    server->ClearQueuedLoad();
    if (server->m_running)
    {
        server->LoadLevelStart(start, gamemode);
    }
    else if (IsSkirmishLevel(levelPath))
    {
        KYBER_LOG(LogLevel::Info, "Skirmish map: starting on Clouds_01 first, switching once it is up");
        server->QueueLoad(start, gamemode);
        server->Start("XP2/Levels/Clouds/Clouds_01/Clouds_01", "WalkerAssault", 40, SocketSpawnInfo(false, "", ""));
    }
    else
    {
        server->Start(levelPath.c_str(), gamemode.c_str(), 40, SocketSpawnInfo(false, "", ""), startPoint.c_str());
    }
}

void SetTeamCommand(ConsoleContext& cc)
{
    if (!g_program->m_server->m_running)
    {
        cc << "This is a server command, start a server to use it!";
    }

    auto stream = cc.stream();
    std::string playerName;
    int team;
    stream >> playerName >> team;

    ServerPlayer* player = ServerGameContext::Get()->GetPlayerManager()->GetPlayer(playerName.c_str());
    if (player == nullptr)
    {
        cc << "Couldn't find player " << playerName;
        return;
    }

    player->SetTeam(team);
    cc << "Set " << playerName << " to team " << team;
}

Console::Console()
{
    KYBER_LOG(LogLevel::Debug, "[Console] Initializing Console Commands");

    RegisterConsoleCommand(&ExtentDebug, "ExtentDebug", "");
    RegisterConsoleCommand(&IncreaseChargeAmount, "IncreaseCharges", "<Player> <NumCharges>");
    RegisterConsoleCommand(&LoadLevelCommand, "LoadLevel", "<Level> <GameMode> [StartPoint] [Difficulty]");
    RegisterConsoleCommand(&EndLevelCommand, "EndLevel", "Complete the current level (triggers map rotation)");
    RegisterConsoleCommand(&AddMapCommand, "AddMap", "<Level> <GameMode>: append to the map rotation");
    RegisterConsoleCommand(&RemoveMapCommand, "RemoveMap", "<Number>: remove from the map rotation");
    RegisterConsoleCommand(&ClearMapsCommand, "ClearMaps", "Empty the map rotation");
    RegisterConsoleCommand(&ListMapsCommand, "ListMaps", "Show the map rotation");
    RegisterConsoleCommand(&ListLevelsCommand, "ListLevels", "Show the level short names");
    RegisterConsoleCommand(&ListModesCommand, "ListModes", "Show the game mode names");
    RegisterConsoleCommand(&JoinCommand, "Join", "<IP>[:Port]: join a server hosted with Auric");
    RegisterConsoleCommand(&SetTeamCommand, "SetTeam", "<Player> <Team>");
    RegisterConsoleCommand(&PrintPlayerManagers, "PrintPlayerManagers", "");
    RegisterConsoleCommand(&TeleportCommand, "Teleport", "<player> <x> <y> <z>");
    RegisterConsoleCommand(&TestCommand, "Test", "");
}

void Console::EnqueueCommand(const char* cmd)
{
    auto delegate = fastdelegate::FastDelegate<void(const char*)>([](const char* result) {
        if (strlen(result) == 0)
        {
            return;
        }

        KYBER_LOG(LogLevel::Info, "[Console] " << result);
    });

    KYBER_LOG(LogLevel::Info, "[Console] > " << cmd);
    Console_enqueueCommand(cmd, delegate);
}
} // namespace Kyber
