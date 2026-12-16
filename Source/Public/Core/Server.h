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
    };
    std::vector<MapEntry> m_mapList;
    size_t m_mapIndex = SIZE_MAX; // entry playing now; SIZE_MAX = not started from the list
    std::mutex m_mapListMutex;

    // Picks the entry after the one playing now (the first if the current level is not in the
    // list) and makes it current. False if the list is empty.
    bool NextMapInRotation(MapEntry& out, size_t& index, size_t& count);

    // What the server is playing. Tracked here because the engine resets GameSettings.Level
    // (back to the frontend level) after a level has started loading.
    std::string m_currentLevel;
    std::string m_currentMode;

    bool m_running;
    bool m_hooksRemoved;

    // Set from the console thread; consumed on the server thread in ServerUpdateGameHk.
    std::atomic<bool> m_endLevelRequested{ false };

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
