// Multiplayer level paths of SWBF (2015), for the map rotation console commands.
// Taken from the level superbundle names of build 1.0.16.9045 (Data/Win32/**/levels/**.toc);
// story chapters and the frontend are left out; the Skirmish (offline) variants are at the end.

#include <Core/Levels.h>

#include <cstring>

namespace Kyber
{
static const LevelInfo s_levels[] = {
    { "Arctic_01", "Levels/Arctic/Arctic_01/Arctic_01", "Hoth", "Base" },
    { "Arctic_02", "Levels/Arctic/Arctic_02/Arctic_02", "Hoth", "Base" },
    { "Arctic_02_Survival", "Levels/Arctic/Arctic_02_Survival/Arctic_02_Survival", "Hoth", "Base" },
    { "Arctic_03", "Levels/Arctic/Arctic_03/Arctic_03", "Hoth", "Base" },
    { "Arctic_04", "Levels/Arctic/Arctic_04/Arctic_04", "Hoth", "Base" },
    { "Desert_01", "Levels/Desert/Desert_01/Desert_01", "Tatooine", "Base" },
    { "Desert_02", "Levels/Desert/Desert_02/Desert_02", "Tatooine", "Base" },
    { "Desert_03", "Levels/Desert/Desert_03/Desert_03", "Tatooine", "Base" },
    { "Desert_03_Survival", "Levels/Desert/Desert_03_Survival/Desert_03_Survival", "Tatooine", "Base" },
    { "Desert_04", "Levels/Desert/Desert_04/Desert_04", "Tatooine", "Base" },
    { "Desert_13_MP", "Levels/Desert/Desert_13_MP/Desert_13_MP", "Tatooine", "Base" },
    { "Forest_01", "Levels/Forest/Forest_01/Forest_01", "Endor", "Base" },
    { "Forest_02", "Levels/Forest/Forest_02/Forest_02", "Endor", "Base" },
    { "Forest_03", "Levels/Forest/Forest_03/Forest_03", "Endor", "Base" },
    { "Forest_06", "Levels/Forest/Forest_06/Forest_06", "Endor", "Base" },
    { "Volcanic_01", "Levels/Volcanic/Volcanic_01/Volcanic_01", "Sullust", "Base" },
    { "Volcanic_02", "Levels/Volcanic/Volcanic_02/Volcanic_02", "Sullust", "Base" },
    { "Volcanic_03", "Levels/Volcanic/Volcanic_03/Volcanic_03", "Sullust", "Base" },
    { "Valley_01", "XP0/Levels/Valley/Valley_01/Valley_01", "Jakku", "Battle of Jakku" },
    { "Valley_02", "XP0/Levels/Valley/Valley_02/Valley_02", "Jakku", "Battle of Jakku" },
    { "Industrial_01", "XP1/Levels/Industrial_01/Industrial_01", "Sullust", "Outer Rim" },
    { "Industrial_02", "XP1/Levels/Industrial_02/Industrial_02", "Sullust", "Outer Rim" },
    { "Palace_01", "XP1/Levels/Palace_01/Palace_01", "Tatooine", "Outer Rim" },
    { "Palace_02", "XP1/Levels/Palace_02/Palace_02", "Tatooine", "Outer Rim" },
    { "Clouds_01", "XP2/Levels/Clouds/Clouds_01/Clouds_01", "Bespin", "Bespin" },
    { "Clouds_02", "XP2/Levels/Clouds/Clouds_02/Clouds_02", "Bespin", "Bespin" },
    { "Clouds_03", "XP2/Levels/Clouds/Clouds_03/Clouds_03", "Bespin", "Bespin" },
    { "Clouds_04", "XP2/Levels/Clouds/Clouds_04/Clouds_04", "Bespin", "Bespin" },
    { "Clouds_05", "XP2/Levels/Clouds/Clouds_05/Clouds_05", "Bespin", "Bespin" },
    { "Space_01", "XP3/Levels/Space/Space_01/Space_01", "Death Star", "Death Star" },
    { "Space_02", "XP3/Levels/Space/Space_02/Space_02", "Death Star", "Death Star" },
    { "Space_03", "XP3/Levels/Space/Space_03/Space_03", "Death Star", "Death Star" },
    { "Beach_01", "XP4/Levels/Beach/Beach_01/Beach_01", "Scarif", "Rogue One: Scarif" },
    { "Beach_02", "XP4/Levels/Beach/Beach_02/Beach_02", "Scarif", "Rogue One: Scarif" },
    { "Beach_03", "XP4/Levels/Beach/Beach_03/Beach_03", "Scarif", "Rogue One: Scarif" },
    // Skirmish (offline vs AI) variants: they carry the Offline_Shared part with the AI player
    // provider. Skirmish loads them with GameMode=Coop1p, startpoint "<Mode>_Offline", difficulty 9.
    { "Arctic_01_Offline", "XP_Offline/Levels/Arctic/Arctic_01_Offline/Arctic_01_Offline", "Hoth", "Skirmish" },
    { "Arctic_04_Offline", "XP_Offline/Levels/Arctic/Arctic_04_Offline/Arctic_04_Offline", "Hoth", "Skirmish" },
    { "Desert_01_Offline", "XP_Offline/Levels/Desert/Desert_01_Offline/Desert_01_Offline", "Tatooine", "Skirmish" },
    { "Desert_02_Offline", "XP_Offline/Levels/Desert/Desert_02_Offline/Desert_02_Offline", "Tatooine", "Skirmish" },
    { "Forest_01_Offline", "XP_Offline/Levels/Forest/Forest_01_Offline/Forest_01_Offline", "Endor", "Skirmish" },
    { "Forest_06_Offline", "XP_Offline/Levels/Forest/Forest_06_Offline/Forest_06_Offline", "Endor", "Skirmish" },
    { "Valley_01_Offline", "XP_Offline/Levels/Valley/Valley_01_Offline/Valley_01_Offline", "Jakku", "Skirmish" },
    { "Volcanic_01_Offline", "XP_Offline/Levels/Volcanic/Volcanic_01_Offline/Volcanic_01_Offline", "Sullust", "Skirmish" },
};

// The options of the GameMode criterion (Gameplay/GameModes/GameModeInclusionSettings), read from
// game memory at the main menu. The level data only reacts to these exact values: a misspelled
// mode loads the level without its game mode. Menu names confirmed in-game (session 5).
static const ModeInfo s_modes[] = {
    { "WalkerAssault", "Walker Assault" },
    { "Supremacy", "Supremacy" },
    { "FighterSquadron", "Fighter Squadron" },
    { "TeamDeathMatch", "Blast" },
    { "DropZone", "Drop Zone" },
    { "Domination", "Droid Run" },
    { "Cargo", "Cargo" },
    { "HeroesVersusVillains", "Heroes vs. Villains" },
    { "HeroHunt", "Hero Hunt" },
    { "HeroTeamDeathmatch", "Hero Blast (cut, never released)" },
    { "RebelAssault", "Turning Point (Walker Assault maps)" },
    { "Payload", "Extraction" },
    { "HeroAssault", "Sabotage (Bespin)" },
    { "SpaceBattle", "Battle Station (Death Star)" },
    { "SpaceToGround", "Infiltration (Scarif)" },
    { "Coop1p", "Missions, solo" },
    { "Coop2p", "Missions, co-op" },
    { "SplitScreen", "Missions, split screen" },
};

const LevelInfo* GetKnownLevels(size_t& count)
{
    count = sizeof(s_levels) / sizeof(s_levels[0]);
    return s_levels;
}

const ModeInfo* GetKnownModes(size_t& count)
{
    count = sizeof(s_modes) / sizeof(s_modes[0]);
    return s_modes;
}

bool IsSkirmishLevel(const std::string& path)
{
    return _strnicmp(path.c_str(), "XP_Offline/", 11) == 0;
}

LevelStart MakeLevelStart(const std::string& level, const std::string& mode, const std::string& startPoint, int difficulty)
{
    LevelStart start{ level, mode, startPoint, difficulty };
    if (!IsSkirmishLevel(level))
    {
        return start;
    }
    bool isMissionMode = _stricmp(mode.c_str(), "Coop1p") == 0 || _stricmp(mode.c_str(), "Coop2p") == 0 ||
                         _stricmp(mode.c_str(), "SplitScreen") == 0;
    if (!isMissionMode)
    {
        if (start.startPoint.empty())
        {
            start.startPoint = mode + "_Offline"; // verified for WalkerAssault
        }
        start.mode = "Coop1p";
    }
    if (start.difficulty < 0)
    {
        start.difficulty = 9;
    }
    return start;
}

bool ResolveMode(const std::string& name, std::string& out)
{
    for (const ModeInfo& mode : s_modes)
    {
        if (_stricmp(mode.id, name.c_str()) == 0)
        {
            out = mode.id;
            return true;
        }
    }
    out = name;
    return false;
}

std::string ResolveLevelPath(const std::string& name)
{
    if (name.find('/') != std::string::npos)
    {
        return name;
    }
    for (const LevelInfo& level : s_levels)
    {
        if (_stricmp(level.shortName, name.c_str()) == 0)
        {
            return level.path;
        }
    }
    return name;
}
} // namespace Kyber
