#pragma once

#include <SDK/TypeInfo.h>
#include <SDK/SDK.h>

#include <Hook/Func.h>

namespace Kyber
{

TL_DECLARE_FUNC(0x1412716D0, void, ServerMapSequencer_LoadNextLevel, NextLevelInfo a1);
// ClientPlayerSwitchTeamMessage (0x40 bytes: ClientPlayer* at +0x30, the old team at +0x38): the client sends it
// itself (exe+0x8faf20) when a player's team changes, executing it on a stack object (no destructor) with
// MessageManager_Execute(ClientGameContext + 0x10, msg). Local-player HUD entities only re-read the team on it.
TL_DECLARE_FUNC(0x141DF42E0, void*, ClientPlayerSwitchTeamMessage_Ctor, void* self);
TL_DECLARE_FUNC(0x1401A5290, void, MessageManager_Execute, void* messageManager, void* message);
// ServerLevelControlEntity's handler for its level-complete event (reached from its onEvent, exe+0xAD2F40,
// event hash 0x56203A8A). Sends NetworkMetricsLevelCompleteMessage to clients, then executes
// ServerLevelCompletedMessage locally. Does not use 'self'. Call on the server thread.
TL_DECLARE_FUNC(0x140ADA130, void, ServerLevelControlEntity_CompleteLevel, void* self);
TL_DECLARE_FUNC(0x1402025A0, __int64, Settings_LookupObject, __int64 inst, __int64 typeInfo);

TL_DECLARE_FUNC(0x141DF1C20, void, LevelSetup_ctor, LevelSetup* levelSetup);
TL_DECLARE_FUNC(0x14086DAB0, void, LevelSetup_setInclusionOption, LevelSetup*, char* category, char* mode);
TL_DECLARE_FUNC(0x141DF2180, void, LevelSetup_setEqual, LevelSetup* m_setup, LevelSetup* setup_2);
TL_DECLARE_FUNC(0x140A5AC10, void, ServerLoadLevelMessage_post, LevelSetup* levelSetup, bool fadeOut, bool forceReloadResources);

TL_DECLARE_FUNC(0x140A920C0, void, ServerConnection_KickPlayer, __int64 inst, __int64 reason, const std::string& reasonText);
TL_DECLARE_FUNC(0x140AE01C0, __int64, ServerPeer_ConnectionForPlayer, __int64 inst, ServerPlayer* player);

TL_DECLARE_FUNC(0x140AC0290, ServerPlayer*, ServerPlayerManager_createPlayer, ServerPlayerManager* playerManager, uint64_t playerId, uint32_t localPlayerId, uint32_t connectionId, bool isSpectator);
TL_DECLARE_FUNC(0x140ABE090, void, ServerPlayerManager_addPlayer, ServerPlayerManager* playerManager, ServerPlayer* player, const char* nickname);
TL_DECLARE_FUNC(0x140AC12D0, void, ServerPlayerManager_deletePlayer, ServerPlayerManager* playerManager, ServerPlayer* player);

TL_DECLARE_FUNC(0x140A041E0, __int64, GameComponentEntity_externalSetWorldTransform, TypeObject* inst, const LinearTransform& transform, bool external);

// --- Engine strings ---------------------------------------------------------------------------
// String fields in engine objects (settings, LevelSetup, lobby info, ...) are a single char* that
// is either allocated from an engine memory arena or points at the shared empty string. The engine
// FREES the old value whenever it assigns a new one, so a borrowed pointer (string literal,
// strdup/CRT heap, std::string buffer) in such a field crashes the game later (garbage arena block
// header -> ACCESS_VIOLATION at exe+0x5b7570 -> crash handler freezes all engine threads).
// Always write engine string fields through SetEngineString().
TL_DECLARE_FUNC(0x1401C2C60, void*, FbMemory_GetArena, const void* address, bool fallbackToDefaultArena);
TL_DECLARE_FUNC(0x1401D2400, void*, FbArena_Alloc, void* arena, uint64_t size, uint64_t alignment);
TL_DECLARE_FUNC(0x1401A9040, char**, FbString_MoveAssign, char** dst, char** src);
constexpr uintptr_t OFFSET_FB_EMPTY_STRING = 0x142835EEC;

// Copies `text` into engine-owned memory and assigns it to `field` the way the engine does
// (exe+0x1ae3aa..0x1ae3eb): the previous value is released by the engine allocator.
void SetEngineStringRaw(char** field, const char* text);

template<typename T>
inline void SetEngineString(T& field, const char* text)
{
    static_assert(sizeof(T) == sizeof(char*), "engine string fields are a single char*");
    // via void*: also accepts `const char*` fields (e.g. GameModeInformation) without const errors
    SetEngineStringRaw(static_cast<char**>(static_cast<void*>(&field)), text);
}

} // namespace Kyber
