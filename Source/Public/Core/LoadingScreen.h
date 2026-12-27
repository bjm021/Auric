// The game's multiplayer loading screen (map picture, mode description, tips) for levels Auric loads.
//
// The game shows that screen only when its lobby menu prepares a match: the lobby's
// LoadingScreenControlEntity hands the UI the map's LevelInformationAsset and the mode's
// GameModeInformationAsset and activates UI/LoadingScreens/DefaultLoadingScreenAsset. Auric loads levels
// directly, so without this the game keeps the frontend's screen (R2-D2). This does what that entity does.
//
// Activated while the menu is up, the screen comes up at once and stays (PlayUntilEntityCall) until the
// level's UI takes over: the launcher uses that to cover the menu while the game goes online.

#pragma once

#include <string>

namespace Kyber
{
class ConsoleContext;

namespace LoadingScreen
{
// Start finding the loading screen asset (heap scans on a worker thread, retried until its bundle,
// ui/loadingscreens, is loaded). Called by Show and when the menu is up; safe to call any time.
void Prepare();

// Show the multiplayer loading screen for a level (path or name) and mode (GameModeId, e.g. HeroAssault).
// Game thread only. In a level it becomes the next load's screen. With queueIfNotReady (the console command,
// e.g. sent by the launcher right after injection) a request that cannot show at once yet (asset not found,
// menu not up, frontend screen still active) is kept and shown the moment the menu is up. `team` (1 Rebels,
// 2 Empire) is the faction the screen shows next to the mode name, as the lobby sets it for a real match;
// 0 shows none (a joining client does not know its team yet).
bool Show(const std::string& level, const std::string& mode, bool queueIfNotReady, int team = 0);

// A joining client learns the server's level from NetworkLoadLevelMessage (level name +0x48, inclusion options
// +0x50 with GameMode), received while the loading screen manager is still idle: show that map's screen.
// Ignored on the machine that runs the server (its own load already set it) and for the front end.
void OnServerLevel(const char* level, const char* mode);
} // namespace LoadingScreen

// At the end of a round the host sees the next map's screen instead of the (empty) stats screen.
void InstallLoadingScreenHooks();

// Auric.LoadingScreen <Level> <GameMode>: show the multiplayer loading screen now (e.g. over the menu).
void LoadingScreenCommand(ConsoleContext& cc);
} // namespace Kyber
