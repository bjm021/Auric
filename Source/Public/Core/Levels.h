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
    const char* menuName; // what the game's menu calls it; "?" marks an unconfirmed guess
};

const LevelInfo* GetKnownLevels(size_t& count);
const ModeInfo* GetKnownModes(size_t& count);

// Case-insensitive match against the mode ids; on success out gets the exact spelling.
bool ResolveMode(const std::string& name, std::string& out);

// A short name ("clouds_01", any case) becomes the full level path. Anything with a '/' is
// taken as a path already and returned unchanged, so unlisted levels still work.
std::string ResolveLevelPath(const std::string& name);
} // namespace Kyber
