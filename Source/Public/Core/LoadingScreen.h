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
// Start finding the loading screen asset (heap scan on a worker thread, once). Call when the menu is up:
// its bundle (ui/loadingscreens, a static UI bundle) is loaded by then.
void Prepare();

// Show the multiplayer loading screen for a level (path or name) and mode (GameModeId, e.g. HeroAssault).
// Game thread only. Returns false (and logs why) if the level or mode is not in the game's UI data or the
// asset is not found yet; with queueIfNotReady the request is applied once the scan has finished.
bool Show(const std::string& level, const std::string& mode, bool queueIfNotReady);
} // namespace LoadingScreen

// Auric.LoadingScreen <Level> <GameMode>: show the multiplayer loading screen now (e.g. over the menu).
void LoadingScreenCommand(ConsoleContext& cc);
} // namespace Kyber
