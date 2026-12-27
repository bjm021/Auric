// Copyright BattleDash. All Rights Reserved.

#pragma once

#include <Core/Levels.h>
#include <Network/SocketManager.h>
#include <SDK/SDK.h>
#include <SDK/TypeInfo.h>

#include <Windows.h>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace Kyber
{
class Server
{
public:
    Server();
    ~Server();

    void Initialize();
    void InitializeGameHooks();
    void InitializeGamePatches();
    void EnableGameHooks();
    void DisableGameHooks();

    // startPoint selects which parts of a level load (Skirmish: "WalkerAssault_Offline" pulls in the
    // AI). difficulty < 0 keeps the engine default (Skirmish uses 9).
    void LoadLevel(const char* level, const char* mode, const char* startpoint, int difficulty = -1);
    void Start(const char* level, const char* mode, int maxPlayers, SocketSpawnInfo info, const char* startPoint = nullptr);
    void Stop();

    // Loads a LevelStart in the running match; displayMode is what the map list and the rotation
    // see (e.g. WalkerAssault for a Skirmish map loaded as Coop1p).
    void LoadLevelStart(const LevelStart& start, const std::string& displayMode);

    // A fresh server never starts loading a Skirmish map (the client gets no reply), but switching
    // to one in a running match works. So Auric starts on a normal map, queues the Skirmish map and
    // loads it once the client is in (RunQueuedLoad, from ClientChangeStateHk on Ingame).
    void QueueLoad(const LevelStart& start, const std::string& displayMode);
    void ClearQueuedLoad();
    void RunQueuedLoad();
    std::mutex m_queuedMutex;
    bool m_hasQueuedLoad = false;
    LevelStart m_queuedLoad;
    std::string m_queuedDisplayMode;

    SocketManager* m_socketManager;
    SocketSpawnInfo m_socketSpawnInfo;

    // Map rotation, filled with Auric.AddMap. It loops: after the last entry comes the first.
    // Written from the console, read on the server thread at round end: guard with the mutex.
    struct MapEntry
    {
        std::string level;
        std::string mode;
        int team = 0; // the human's (1 Rebels, 2 Empire); 0 = the other side than in the round before
    };
    std::vector<MapEntry> m_mapList;
    size_t m_mapIndex = SIZE_MAX; // entry playing now; SIZE_MAX = not started from the list
    std::mutex m_mapListMutex;

    // Picks the entry after the one playing now (the first if the current level is not in the
    // list) and makes it current. False if the list is empty.
    bool NextMapInRotation(MapEntry& out, size_t& index, size_t& count);
    // Same choice without making it current: what comes after this round (the current level again if the list is empty).
    MapEntry PeekNextMap();
    size_t NextMapIndex(); // m_mapListMutex held, list not empty

    // What the server is playing. Tracked here because the engine resets GameSettings.Level
    // (back to the frontend level) after a level has started loading.
    std::string m_currentLevel;
    std::string m_currentMode;

    void SetCurrentLevel(const std::string& level, const std::string& mode);

    // The launcher of someone who wants to join asks the game's own port (25200) what is played here, before it starts
    // the game (Besh: Launcher/rust/core/src/query.rs has the format). UDPSocket::ReceiveFrom gives such packets here
    // and sends the reply; the engine never sees them. m_hostInfo is the launcher's text (Auric.HostInfo), passed on.
    bool AnswerQuery(const uint8_t* packet, int size, std::string& reply);
    void SetHostInfo(const std::string& info);
    void CountHumans(); // per server tick, for the reply
    std::mutex m_queryMutex; // guards the three strings below
    std::string m_queryLevel;
    std::string m_queryMode;
    std::string m_hostInfo;
    std::atomic<int> m_humanCount{ 0 };

    bool m_running;
    bool m_hooksRemoved;

    // Set from the console thread; consumed on the server thread in ServerUpdateGameHk.
    std::atomic<bool> m_endLevelRequested{ false };

    // The human's team (1 Rebels, 2 Empire). Auric.LoadLevel ... team=<n> requests it for the first round;
    // AdjustBotCounts then decides it for every round (sides swap) and arms m_humanTeamPending. MP modes have no
    // faction screen: until the human first spawns in the round, EnforceHumanTeam (per server tick) keeps them on it,
    // also against the game's own swap at "Next Match".
    std::atomic<int> m_humanTeam{ 0 };
    std::atomic<bool> m_humanTeamPending{ false };
    // Set when a team is requested for a level loaded over a running one: the human's soldier there still stands and
    // must not count as the new level's first spawn (that dropped the request). Cleared once that soldier is gone.
    std::atomic<bool> m_humanInOldLevel{ false };
    int m_roundTeam = 0; // the human's team in the round now loading/playing (server thread); sides swap per round
    void RequestHumanTeam(int team); // for the next level load
    void EnforceHumanTeam();

    // One round = one level load Auric starts (Start, LoadLevel, the level-completed rotation). RoundHumanTeam decides
    // the human's team once per round, for whichever data asks first (bot provider, bot logic marker).
    void NewRound();
    int RoundHumanTeam(const char** source = nullptr);
    // The team RoundHumanTeam will decide for the next round (the requested one, else the other side), without
    // deciding it: the loading screen shows that faction before the round's data loads.
    int NextRoundHumanTeam();
    // Bot logic marker (mods: clouds04_sabotage.py "human_imp"): a BoolEntityData with Flags id HUMAN_IMPERIAL_MARKER
    // starts true when the human plays Imperial, so the bot logic can balance by the human's team.
    void ApplyHumanTeamMarker(void* data);
    std::mutex m_roundMutex;
    uint32_t m_roundGen = 0;
    uint32_t m_decidedGen = 0xFFFFFFFF;
    const char* m_decidedSource = "";

    // Called for each AIPlayerProviderData before its provider is created, i.e. once per round as it loads. It
    // decides the human's team for the round: the requested one on the first load after Auric.LoadLevel team=<n>
    // (or team 1), then the other side each round (real MP swapped sides; the game swaps the human itself only
    // at "Next Match", after the bots are created, which left the bot counts and the client's view of already
    // spawned bots on the old sides). It arms EnforceHumanTeam for that team and sets the counts: the data holds a
    // full team of bots per side (MP: team size + the 2 slots the provider keeps free); one bot comes off the
    // human's team. Original values are kept per data object, so a reload does not subtract twice. Not on Skirmish
    // maps (there the human takes one of the slots).
    void AdjustBotCounts(void* data);

    // The bot provider of Hoth's Walker Assault sits in the level's schematic (in the mode's own layer it is created too
    // late and no bot spawns), so other modes of the map would run it too: true = do not create it.
    bool IsForeignProvider(void* data);

    // Idle kick (WSGameSettings.NoInteractivity*) is disabled while hosting and restored on Stop().
    void DisableIdleKick();
    void EnforceIdleKickOff();
    void EnforceNetworkTimeouts(); // per server tick: the level load re-applies the original values
    void RestoreIdleKick();
    bool m_idleKickSaved = false;
    float m_savedIdleTimeout = 0.f;
    float m_savedIdleTimeoutFirstSpawn = 0.f;
    float m_savedIdleTimeoutPrivate = 0.f;
};
} // namespace Kyber
