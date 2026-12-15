// Multiplayer level paths of SWBF (2015), for the map rotation console commands.

#pragma once

#include <cstddef>
#include <string>

namespace Kyber
{
struct LevelInfo
{
    const char* shortName; // what you type: "Clouds_01" (any case)
    const char* path;      // the level asset the server loads
    const char* planet;
    const char* pack;      // "Base" or the DLC that ships it
};

struct ModeInfo
{
    const char* id;       // the GameMode inclusion value the level data checks
    const char* menuName; // what the game's menu calls it
};

const LevelInfo* GetKnownLevels(size_t& count);
const ModeInfo* GetKnownModes(size_t& count);

// Case-insensitive match against the mode ids; on success out gets the exact spelling.
bool ResolveMode(const std::string& name, std::string& out);

// The Skirmish (XP_Offline) maps carry the AI. The menu's Skirmish start loads them with GameMode
// Coop1p, start point "<Mode>_Offline" (which pulls in the Offline_Shared part with the AI player
// provider) and difficulty 9.
bool IsSkirmishLevel(const std::string& path);

struct LevelStart
{
    std::string level;
    std::string mode;       // the GameMode inclusion value actually loaded
    std::string startPoint; // empty: the engine default
    int difficulty = -1;    // < 0: the engine default
};

// For a Skirmish map with a normal mode (e.g. WalkerAssault) this fills in the Skirmish start;
// an explicit start point or difficulty is kept. Other levels pass through unchanged.
LevelStart MakeLevelStart(const std::string& level, const std::string& mode, const std::string& startPoint, int difficulty);

// A short name ("clouds_01", any case) becomes the full level path. Anything with a '/' is
// taken as a path already and returned unchanged, so unlisted levels still work.
std::string ResolveLevelPath(const std::string& name);
} // namespace Kyber
