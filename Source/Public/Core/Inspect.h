// Auric.Inspect: read game objects through the engine's own reflection data (TypeInfo).

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace Kyber
{
class ConsoleContext;

// Live objects of a reflected type (exact type, no subclasses) by a heap scan for its vtables (~2 s for
// 5 GB: call it off the game thread). assetName: keep only data containers with that Name ("" = all).
std::vector<uintptr_t> FindObjectsOfType(const std::string& typeName, const std::string& assetName);

// Auric.Inspect <target> [+off | @off ...] [d=depth] [n=elements]
void InspectCommand(ConsoleContext& cc);

// Auric.Find <Type> [name part] [sub]
void FindCommand(ConsoleContext& cc);

// Auric.Follow [on|off]: bots in the marked follow area walk after the local human
void FollowCommand(ConsoleContext& cc);
void CountCommand(ConsoleContext& cc);
void WatchCommand(ConsoleContext& cc);

// Logging hooks for bot diagnostics (loadout entity events); call before Hook::ApplyQueuedActions.
void InstallInspectHooks();
} // namespace Kyber
