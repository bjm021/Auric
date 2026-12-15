// Copyright BattleDash. All Rights Reserved.

#pragma once

#include <Network/SocketManager.h>
#include <SDK/SDK.h>
#include <SDK/TypeInfo.h>

#include <Windows.h>
#include <atomic>
#include <string>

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

    void LoadLevel(const char* level, const char* mode, const char* startpoint);
    void Start(const char* level, const char* mode, int maxPlayers, SocketSpawnInfo info);
    void Stop();

    SocketManager* m_socketManager;
    SocketSpawnInfo m_socketSpawnInfo;

    std::vector<MapRotation*> m_mapList;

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
    void EnforceIdleKickOff(); // per server tick: the level load re-applies the original values
    void RestoreIdleKick();
    bool m_idleKickSaved = false;
    float m_savedIdleTimeout = 0.f;
    float m_savedIdleTimeoutFirstSpawn = 0.f;
    float m_savedIdleTimeoutPrivate = 0.f;
};
} // namespace Kyber
