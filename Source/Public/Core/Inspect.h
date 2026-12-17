// Auric.Inspect: read game objects through the engine's own reflection data (TypeInfo).

#pragma once

namespace Kyber
{
class ConsoleContext;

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
