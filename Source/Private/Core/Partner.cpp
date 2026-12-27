// A bot as the player's partner ("Deploy on partner"), Besh.
//
// The game pairs players in twos, but only humans, and it links partners by their online id, which bots lack (0). Here every
// human without a human partner gets a bot of the team; the bot soldier's half (that one may deploy on it) is in the bot packs
// (maps/botlib.py partner_spawn). Everything runs on the server's thread.

#include <Hook/HookManager.h>
#include <Base/Log.h>
#include <SDK/SDK.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>

namespace Kyber
{
namespace
{
constexpr uint64_t BOT_ID = 0xBE50000000000000ull;  // no EA account has such a number
constexpr uint64_t LOOK_MS = 250;
constexpr uint64_t DEAD_MS = 10000;                 // the partner this long dead, the human waiting: another bot takes over
constexpr float CLOSE = 25.0f;                      // m: with an enemy nearer than this a bot is second choice

std::atomic<bool> g_auto{true};
std::atomic<int> g_wanted{-1};                      // Auric.Partner bot <n>
uint64_t g_nextId = BOT_ID;

struct Watch
{
    uint64_t partner = 0;
    uint64_t deadSince = 0;
};
std::unordered_map<uint64_t, Watch> g_watch;        // by the human's id

bool Position(ServerPlayer* p, float out[3])
{
    uint8_t* c = p->IsAlive() ? reinterpret_cast<uint8_t*>(p->GetCharacterEntity()) : nullptr;
    if (c == nullptr)
    {
        return false;
    }
    memcpy(out, c + 0x600, 3 * sizeof(float));      // as Auric.Where
    return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
}

uint64_t PartnerId(ServerPlayer* p)
{
    return p->GetOnlineServerPlayerExtent()->m_currentPartner;
}

ServerPlayer* Partner(ServerPlayerManager* m, ServerPlayer* p)
{
    const uint64_t id = PartnerId(p);
    return id != 0 ? m->GetPlayer(id, true) : nullptr;
}

// The living bot nearest to an enemy, but not right in front of one; bots of other humans are left alone.
ServerPlayer* Choose(ServerPlayerManager* m, ServerPlayer* human, ServerPlayer* not_)
{
    const uint32_t team = human->GetTeam();
    ServerPlayer* best = nullptr;
    float bestScore = std::numeric_limits<float>::max();
    for (ServerPlayer* bot : m->m_players)
    {
        float at[3];
        if (bot == nullptr || bot == not_ || !bot->IsAI() || bot->GetTeam() != team || Partner(m, bot) != nullptr || !Position(bot, at))
        {
            continue;
        }
        float nearest = 10000.0f;
        for (ServerPlayer* enemy : m->m_players)
        {
            float e[3];
            if (enemy != nullptr && enemy->GetTeam() != team && enemy->GetTeam() != 0 && Position(enemy, e))
            {
                nearest = (std::min)(nearest, std::hypot(at[0] - e[0], at[1] - e[1], at[2] - e[2]));
            }
        }
        const float score = nearest >= CLOSE ? nearest : 20000.0f - nearest;
        if (score < bestScore)
        {
            bestScore = score;
            best = bot;
        }
    }
    return best;
}

void Pair(ServerPlayerManager* m, ServerPlayer* human, ServerPlayer* with)
{
    for (ServerPlayer* p : {human, with})           // whoever was their partner is free again
    {
        if (ServerPlayer* old = p != nullptr ? Partner(m, p) : nullptr)
        {
            old->GetOnlineServerPlayerExtent()->SetPartner(nullptr);
        }
    }
    if (with != nullptr && with->m_id == 0)
    {
        OnlineId online = {};
        online.id = ++g_nextId;
        strncpy_s(online.name, with->m_name ? with->m_name : "Bot", _TRUNCATE);
        with->SetOnlineId(online);
    }
    human->GetOnlineServerPlayerExtent()->SetPartner(with);
    KYBER_LOG(LogLevel::Info, "[Partner] " << (human->m_name ? human->m_name : "?") << ": "
              << (with == nullptr ? "none" : with->m_name ? with->m_name : "?") << (with != nullptr && with->IsAI() ? " (bot)" : ""));
}

void Update(ServerPlayerManager* m, uint64_t now)
{
    const int wanted = g_wanted.exchange(-1);
    for (ServerPlayer* human : m->m_players)
    {
        if (human == nullptr || human->IsAI() || human->m_id == 0 || (human->GetTeam() != 1 && human->GetTeam() != 2))
        {
            continue;
        }
        const uint32_t team = human->GetTeam();
        ServerPlayer* partner = Partner(m, human);
        if (partner != nullptr && !partner->IsAI())
        {
            continue;                               // two humans: the game's business
        }
        if (wanted > 0)
        {
            int n = 0;
            for (ServerPlayer* bot : m->m_players)
            {
                if (bot != nullptr && bot->IsAI() && ++n == wanted && bot->GetTeam() == team)
                {
                    Pair(m, human, bot);
                    return;
                }
            }
            KYBER_LOG(LogLevel::Warning, "[Partner] no bot #" << wanted << " in " << (human->m_name ? human->m_name : "?") << "'s team");
            return;
        }
        if (!g_auto)
        {
            if (partner != nullptr)
            {
                Pair(m, human, nullptr);
            }
            continue;
        }
        // The game pairs humans only as long as neither has a partner, so a bot must not stand between them
        ServerPlayer* other = nullptr;
        for (ServerPlayer* p : m->m_players)
        {
            if (p != nullptr && p != human && !p->IsAI() && p->m_id != 0 && p->GetTeam() == team)
            {
                ServerPlayer* theirs = Partner(m, p);
                if (theirs == nullptr || theirs->IsAI())
                {
                    other = p;
                    break;
                }
            }
        }
        if (other != nullptr)
        {
            Pair(m, human, other);
            continue;
        }
        Watch& watch = g_watch[human->m_id];
        float at[3];
        if (partner != nullptr && partner->GetTeam() == team)
        {
            if (watch.partner != partner->m_id || Position(partner, at))
            {
                watch = {partner->m_id, 0};
            }
            else if (watch.deadSince == 0)
            {
                watch.deadSince = now;
            }
            if (watch.deadSince == 0 || now - watch.deadSince < DEAD_MS || Position(human, at))
            {
                continue;
            }
        }
        if (ServerPlayer* bot = Choose(m, human, partner))
        {
            Pair(m, human, bot);
            watch = {bot->m_id, 0};
        }
    }
}

// The bot provider's team lists, 0x388 bytes each: +0 team, +0x20 begin and +0x40 end of the queue of free bots (an EASTL deque:
// current, first, last, block in the list of blocks; 32 pointers a block). An entry: +0 name, +8 its ServerPlayer, +0x10 in use.
struct QueueAt
{
    uint8_t** current;
    uint8_t** first;
    uint8_t** last;
    uint8_t*** block;

    void Next()
    {
        if (++current == last)
        {
            first = *++block;
            last = first + 32;
            current = first;
        }
    }
};

// Bots come back in the order they died, and there are more bots than places: a partner could stay away for a minute. It goes to
// the front of the queue.
void PartnerFirst(uint8_t* provider, uint32_t team)
{
    uint8_t* end = *reinterpret_cast<uint8_t**>(provider + 0x18);
    for (uint8_t* list = *reinterpret_cast<uint8_t**>(provider + 0x10); list != end; list += 0x388)
    {
        if (*reinterpret_cast<uint32_t*>(list) != team)
        {
            continue;
        }
        const QueueAt begin = *reinterpret_cast<QueueAt*>(list + 0x20);
        uint8_t** stop = *reinterpret_cast<uint8_t***>(list + 0x40);
        int n = 0;
        for (QueueAt at = begin; at.current != stop && n < 64; at.Next(), ++n)
        {
            ServerPlayer* bot = *reinterpret_cast<ServerPlayer**>(*at.current + 8);
            if (bot == nullptr || PartnerId(bot) == 0)
            {
                continue;
            }
            uint8_t* entry = *at.current;           // the ones before it move back by one
            QueueAt to = begin;
            for (uint8_t* carried = entry; ; to.Next())
            {
                std::swap(carried, *to.current);
                if (to.current == at.current)
                {
                    break;
                }
            }
            return;
        }
        return;
    }
}

void PartnerFirstGuarded(uint8_t* provider, uint32_t team)
{
    __try
    {
        PartnerFirst(provider, team);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

bool UpdateGuarded(uint64_t now)
{
    __try
    {
        ServerGameContext* context = ServerGameContext::Get();
        if (context != nullptr && context->GetPlayerManager() != nullptr)
        {
            Update(context->GetPlayerManager(), now);
        }
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// (provider part, team) -> a free bot of the team for a spawner, or null
void* TakeBotHk(uint8_t* provider, uint32_t team)
{
    static const auto trampoline = HookManager::Call(TakeBotHk);
    PartnerFirstGuarded(provider, team);
    return trampoline(provider, team);
}
} // namespace

void InitPartnerHooks()
{
    HookManager::CreateHook(HOOK_OFFSET(0x1403B3980), TakeBotHk);
}

// Server.cpp, after the server's update.
void UpdatePartners()
{
    static uint64_t s_next = 0;
    static int s_failed = 0;
    const uint64_t now = GetTickCount64();
    if (now < s_next || s_failed >= 3)
    {
        return;
    }
    s_next = now + LOOK_MS;
    if (!UpdateGuarded(now))
    {
        KYBER_LOG(LogLevel::Warning, "[Partner] failed" << (++s_failed >= 3 ? ", switched off" : ""));
    }
}

void SetPartnerMode(bool automatic, int bot)
{
    g_auto = automatic;
    g_wanted = bot;
}
} // namespace Kyber
