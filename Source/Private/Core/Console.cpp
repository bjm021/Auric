// Copyright Nuuby. All Rights Reserved

#include <Core/Console.h>
#include <Core/Program.h>
#include <Core/Levels.h>
#include <Core/Inspect.h>
#include <Core/LoadingScreen.h>

#include <Hook/Func.h>
#include <Hook/HookManager.h>
#include <Base/Log.h>

#include <Windows.h>

#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace Kyber
{
#define SINGLE_ARG(...) __VA_ARGS__

TL_DECLARE_FUNC(0x1401EB130, void, ConsoleRegistry_registerConsoleMethods, const char* groupName, ConsoleMethod* methods, int count);
TL_DECLARE_FUNC(0x1401EC2B0, SINGLE_ARG(eastl::fixed_vector<InstanceMethod, 128>&), ConsoleRegistry_getInstanceMethods);

void Console::RegisterConsoleCommand(StaticConsoleMethodPtr_t func, const char* name, const char* description)
{
    ConsoleMethod* method = new ConsoleMethod{ func, name, 0, description };
    ConsoleRegistry_registerConsoleMethods("Auric", method, 1);
}   

void ConsoleRegistry_registerInstanceMethod(
    fastdelegate::FastDelegate1<ConsoleContext&, void>& method, const char* name, const char* groupName)
{
    for (InstanceMethod& m : ConsoleRegistry_getInstanceMethods())
    {
        if (strcmp(m.name, name) == 0)
        {
            m.func = method;
            return;
        }
    }
    InstanceMethod& m = ConsoleRegistry_getInstanceMethods().push_back();
    m.description = "";
    m.func = method;
    m.groupName = groupName;
    m.name = name;
}

void Console::UnregisterCommand(const char* name)
{
    eastl::fixed_vector<InstanceMethod, 128>& methods = ConsoleRegistry_getInstanceMethods();
    for (eastl::fixed_vector<InstanceMethod, 128>::iterator it = methods.begin(); it != methods.end();)
    {
        if (strcmp(name, it->name) != 0)
        {
            ++it;
            continue;
        }

        it = methods.erase(it);
        return;
    }
}

static std::vector<std::string> ConsoleArgs(ConsoleContext& cc);

// --- Physics ray queries (navmesh sampling) -------------------------------------------------------
// exe+0xA020D0 is the engine's general ray/sweep query; 21 callers ("RaycastEntity",
// "VaultComponent::rayCast", "BulletEntity updateTransformSync", ...). Arguments as used by
// "ServerVehicleProjectileEntity::alignWithGround" (exe+0x12C6430): world = *(exe+0x2C16690)
// (server physics world), ident, 0, &from, &to (Vec4), hit array (0x40 each), max hits, 8, flags 4, exclusion
// list {begin,end} (empty), radius 0 (thin ray). Returns the number of hits.
struct alignas(16) PhysicsRayHit
{
    float position[4]; // 0x00
    float normal[4];   // 0x10
    int32_t id;        // 0x20 (-1 = empty)
    int32_t unk24;     // 0x24
    int64_t unk28;     // 0x28
    int32_t unk30;     // 0x30
    int32_t pad[3];    // 0x34
};
static_assert(sizeof(PhysicsRayHit) == 0x40, "RayCastHit is 0x40 bytes");

struct PhysicsExclusionList
{
    void** begin;
    void** end;
};

TL_DECLARE_FUNC(0x140A020D0, int, PhysicsRayQuery, void* world, const char* ident, int mode, const float* from,
                const float* to, PhysicsRayHit* hits, int maxHits, int a8, int flags, PhysicsExclusionList* exclusions, float radius);

static void** const kServerPhysicsWorld = reinterpret_cast<void**>(0x142C16690);

// Returns the hit count, or -1 if there is no world or the call faulted (logged by the caller).
// The array must hold kMaxRayHits: the game returns min(maxHits, 5) hits (constructor of its collector, 0x140DC8640).
// It had 4 until 2026-12-23: a ray through 5 surfaces wrote past it (crash in NavSolid on Forest_02).
static constexpr int kMaxRayHits = 5;

static int RawRayQuery(const float* from, const float* to, PhysicsRayHit (&hits)[kMaxRayHits], float radius = 0.f)
{
    void* world = *kServerPhysicsWorld;
    if (world == nullptr)
    {
        return -1;
    }
    void* none[1] = { nullptr };
    PhysicsExclusionList exclusions{ none, none };
    for (int i = 0; i < kMaxRayHits; ++i)
    {
        PhysicsRayHit& h = hits[i];
        memset(&h, 0, sizeof(h));
        h.id = -1;
        h.unk28 = -1;
    }
    __try
    {
        return PhysicsRayQuery(world, "Auric::navSample", 0, from, to, hits, kMaxRayHits, 8, 4, &exclusions, radius);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return -2;
    }
}

// Auric.Ray <x0> <y0> <z0> <x1> <y1> <z1> [radius]: one ray (radius 0) or sphere cast between two points; logs
// every hit with its normal. For the navmesh scan: does a cast that starts inside an object report it, and which
// way does the normal of a surface hit from behind point?
void RayCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    if (args.size() < 6)
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.Ray <x0> <y0> <z0> <x1> <y1> <z1> [radius=0]");
        return;
    }
    alignas(16) float from[4] = { (float)atof(args[0].c_str()), (float)atof(args[1].c_str()), (float)atof(args[2].c_str()), 0.f };
    alignas(16) float to[4] = { (float)atof(args[3].c_str()), (float)atof(args[4].c_str()), (float)atof(args[5].c_str()), 0.f };
    float radius = args.size() > 6 ? (float)atof(args[6].c_str()) : 0.f;
    PhysicsRayHit hits[kMaxRayHits];
    int n = RawRayQuery(from, to, hits, radius);
    KYBER_LOG(LogLevel::Info, "[Ray] (" << from[0] << "," << from[1] << "," << from[2] << ") -> (" << to[0] << "," << to[1] << ","
              << to[2] << ") radius " << radius << ": " << n << " hit(s)");
    for (int i = 0; i < n && i < kMaxRayHits; ++i)
    {
        const PhysicsRayHit& h = hits[i];
        KYBER_LOG(LogLevel::Info, "[Ray] hit " << i << ": pos=(" << h.position[0] << "," << h.position[1] << "," << h.position[2]
                  << ") normal=(" << h.normal[0] << "," << h.normal[1] << "," << h.normal[2] << ") id=" << h.id
                  << " +24=" << h.unk24 << " +30=" << h.unk30);
    }
}

// Auric.RayDown <x> <z> [top] [bottom]: vertical ray(s) through every surface of the column.
void RayDownCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    if (args.size() < 2)
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.RayDown <x> <z> [top=3000] [bottom=-1000]");
        return;
    }
    float x = (float)atof(args[0].c_str()), z = (float)atof(args[1].c_str());
    float top = args.size() > 2 ? (float)atof(args[2].c_str()) : 3000.f;
    float bottom = args.size() > 3 ? (float)atof(args[3].c_str()) : -1000.f;
    KYBER_LOG(LogLevel::Info, "[RayDown] world=" << *kServerPhysicsWorld << " column x=" << x << " z=" << z);

    float y = top;
    for (int pass = 0; pass < 16 && y > bottom; ++pass)
    {
        alignas(16) float from[4] = { x, y, z, 0.f };
        alignas(16) float to[4] = { x, bottom, z, 0.f };
        PhysicsRayHit hits[kMaxRayHits];
        int n = RawRayQuery(from, to, hits);
        if (n < 0)
        {
            KYBER_LOG(LogLevel::Error, "[RayDown] query failed (" << n << ")");
            return;
        }
        if (n == 0)
        {
            break;
        }
        float lowest = y;
        for (int i = 0; i < n && i < kMaxRayHits; ++i)
        {
            const PhysicsRayHit& h = hits[i];
            KYBER_LOG(LogLevel::Info, "[RayDown] pass " << pass << " hit " << i << ": y=" << h.position[1] << " pos=("
                      << h.position[0] << "," << h.position[1] << "," << h.position[2] << ") normal=(" << h.normal[0] << ","
                      << h.normal[1] << "," << h.normal[2] << ") id=" << h.id << " +24=" << h.unk24 << " +30=" << h.unk30);
            if (h.position[1] < lowest)
            {
                lowest = h.position[1];
            }
        }
        y = lowest - 0.05f; // continue just below the lowest surface found
    }
    KYBER_LOG(LogLevel::Info, "[RayDown] done");
}

// Auric.NavSolid <x0> <z0> <x1> <z1> <step> <ystep> <ybottom> <ytop> <name>
// Horizontal rays for the navmesh scan: a physics ray never reports a surface from inside an object (tested
// 2026-12-20: sphere casts and up-rays starting inside a tank report nothing / a ceiling), so down-rays alone take
// the floor under tall objects and walls for open floor. Rays along x and z, in both directions, through every
// surface of the line (repeated just past each hit), at heights ybottom, ybottom+ystep, ... <= ytop: a face hit by
// the forward ray and the next face hit by the backward ray bound a solid. Output %TEMP%\navsolid_<name>.bin:
//   header: "BNV1", float x0, z0, step, ybottom, ystep, int32 nx, nz, ny
//   axis 0 (rays along x): for iy, for iz: forward (+x) then backward (-x): uint16 count, count x float position
//   axis 1 (rays along z): for iy, for ix: forward (+z) then backward (-z): uint16 count, count x float position
// Synchronous on the game thread like NavSample.
void NavSolidCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    if (args.size() < 9)
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.NavSolid <x0> <z0> <x1> <z1> <step> <ystep> <ybottom> <ytop> <name>");
        return;
    }
    float x0 = (float)atof(args[0].c_str()), z0 = (float)atof(args[1].c_str());
    float x1 = (float)atof(args[2].c_str()), z1 = (float)atof(args[3].c_str());
    float step = (float)atof(args[4].c_str()), ystep = (float)atof(args[5].c_str());
    float ybottom = (float)atof(args[6].c_str()), ytop = (float)atof(args[7].c_str());
    std::string name = args[8];
    if (step <= 0.01f || ystep <= 0.01f || x1 <= x0 || z1 <= z0 || ytop < ybottom)
    {
        KYBER_LOG(LogLevel::Warning, "[NavSolid] need x1>x0, z1>z0, ytop>=ybottom, steps>0.01");
        return;
    }
    int32_t nx = (int32_t)((x1 - x0) / step) + 1, nz = (int32_t)((z1 - z0) / step) + 1;
    int32_t ny = (int32_t)((ytop - ybottom) / ystep) + 1;

    char tmp[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    std::string path = std::string(tmp) + "navsolid_" + name + ".bin";
    FILE* f = fopen(path.c_str(), "wb");
    if (f == nullptr)
    {
        KYBER_LOG(LogLevel::Error, "[NavSolid] cannot write " << path);
        return;
    }
    fwrite("BNV1", 1, 4, f);
    float hdr[5] = { x0, z0, step, ybottom, ystep };
    fwrite(hdr, sizeof(float), 5, f);
    fwrite(&nx, 4, 1, f);
    fwrite(&nz, 4, 1, f);
    fwrite(&ny, 4, 1, f);
    KYBER_LOG(LogLevel::Info, "[NavSolid] " << nx << " x " << nz << " lines, " << ny << " heights -> " << path);

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    uint64_t rays = 0, faces = 0;
    const float margin = 1.f;
    std::vector<float> pos;
    pos.reserve(1024);
    // One line: axis 0 = along x at (y, z = c), axis 1 = along z at (y, x = c); dir +1 / -1.
    auto castLine = [&](int axis, float y, float c, int dir) -> bool
    {
        pos.clear();
        float lo = axis == 0 ? x0 - margin : z0 - margin;
        float hi = axis == 0 ? x1 + margin : z1 + margin;
        float t = dir > 0 ? lo : hi, end = dir > 0 ? hi : lo;
        while (pos.size() < 4096 && (dir > 0 ? t < end : t > end))
        {
            alignas(16) float from[4] = { axis == 0 ? t : c, y, axis == 0 ? c : t, 0.f };
            alignas(16) float to[4] = { axis == 0 ? end : c, y, axis == 0 ? c : end, 0.f };
            PhysicsRayHit hits[kMaxRayHits];
            int n = RawRayQuery(from, to, hits);
            ++rays;
            if (n < 0)
            {
                KYBER_LOG(LogLevel::Error, "[NavSolid] query failed (" << n << ")");
                return false;
            }
            if (n == 0)
            {
                break;
            }
            float nearest = end;
            for (int i = 0; i < n && i < kMaxRayHits; ++i)
            {
                float p = hits[i].position[axis == 0 ? 0 : 2];
                if (dir > 0 ? p < nearest : p > nearest)
                {
                    nearest = p;
                }
            }
            if (dir > 0 ? nearest <= t : nearest >= t)
            {
                break; // no progress
            }
            pos.push_back(nearest);
            t = nearest + dir * 0.02f;
        }
        uint16_t count = (uint16_t)pos.size();
        fwrite(&count, 2, 1, f);
        if (count)
        {
            fwrite(pos.data(), 4, count, f);
        }
        faces += count;
        return true;
    };
    for (int axis = 0; axis < 2; ++axis)
    {
        for (int32_t iy = 0; iy < ny; ++iy)
        {
            float y = ybottom + iy * ystep;
            int32_t lines = axis == 0 ? nz : nx;
            for (int32_t i = 0; i < lines; ++i)
            {
                float c = axis == 0 ? z0 + i * step : x0 + i * step;
                if (!castLine(axis, y, c, +1) || !castLine(axis, y, c, -1))
                {
                    fclose(f);
                    return;
                }
            }
        }
    }
    fclose(f);
    QueryPerformanceCounter(&t1);
    double secs = (double)(t1.QuadPart - t0.QuadPart) / freq.QuadPart;
    KYBER_LOG(LogLevel::Info, "[NavSolid] done: " << rays << " rays, " << faces << " faces in " << secs << " s");
}

// Auric.NavSample <x0> <z0> <x1> <z1> <step> <name> [top] [bottom]
// Scans the rectangle on a grid of vertical rays and records every surface in each column
// (repeating the ray just below each hit). Output: %TEMP%\navsample_<name>.bin
//   header: "BNS1", float x0, z0, step, top, bottom, int32 nx, nz
//   per column (x fastest): uint8 count, then count × { float y; int8 nx, ny, nz (normal × 127) }
// Runs synchronously on the calling (game) thread: keep areas modest until the ray cost is known.
void NavSampleCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    if (args.size() < 6)
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.NavSample <x0> <z0> <x1> <z1> <step> <name> [top=3000] [bottom=-1000]");
        return;
    }
    float x0 = (float)atof(args[0].c_str()), z0 = (float)atof(args[1].c_str());
    float x1 = (float)atof(args[2].c_str()), z1 = (float)atof(args[3].c_str());
    float step = (float)atof(args[4].c_str());
    std::string name = args[5];
    float top = args.size() > 6 ? (float)atof(args[6].c_str()) : 3000.f;
    float bottom = args.size() > 7 ? (float)atof(args[7].c_str()) : -1000.f;
    if (step <= 0.01f || x1 <= x0 || z1 <= z0)
    {
        KYBER_LOG(LogLevel::Warning, "[NavSample] need x1>x0, z1>z0, step>0.01");
        return;
    }
    int32_t nx = (int32_t)((x1 - x0) / step) + 1, nz = (int32_t)((z1 - z0) / step) + 1;

    char tmp[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    std::string path = std::string(tmp) + "navsample_" + name + ".bin";
    FILE* f = fopen(path.c_str(), "wb");
    if (f == nullptr)
    {
        KYBER_LOG(LogLevel::Error, "[NavSample] cannot write " << path);
        return;
    }
    fwrite("BNS1", 1, 4, f);
    float hdr[5] = { x0, z0, step, top, bottom };
    fwrite(hdr, sizeof(float), 5, f);
    fwrite(&nx, 4, 1, f);
    fwrite(&nz, 4, 1, f);

    KYBER_LOG(LogLevel::Info, "[NavSample] " << nx << " x " << nz << " columns, step " << step << " -> " << path);
    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    uint64_t rays = 0, surfaces = 0, maxLayers = 0;

    struct Surface { float y; int8_t n[3]; };
    for (int32_t iz = 0; iz < nz; ++iz)
    {
        for (int32_t ix = 0; ix < nx; ++ix)
        {
            float x = x0 + ix * step, z = z0 + iz * step;
            Surface col[32];
            uint8_t count = 0;
            float y = top;
            while (count < 32 && y > bottom)
            {
                alignas(16) float from[4] = { x, y, z, 0.f };
                alignas(16) float to[4] = { x, bottom, z, 0.f };
                PhysicsRayHit hits[kMaxRayHits];
                int n = RawRayQuery(from, to, hits);
                ++rays;
                if (n < 0)
                {
                    KYBER_LOG(LogLevel::Error, "[NavSample] query failed (" << n << ") at " << x << "," << z);
                    fclose(f);
                    return;
                }
                if (n == 0)
                {
                    break;
                }
                float lowest = y;
                for (int i = 0; i < n && i < kMaxRayHits && count < 32; ++i)
                {
                    const PhysicsRayHit& h = hits[i];
                    Surface& s = col[count++];
                    s.y = h.position[1];
                    for (int k = 0; k < 3; ++k)
                    {
                        float c = h.normal[k] * 127.f;
                        s.n[k] = (int8_t)(c > 127.f ? 127 : c < -127.f ? -127 : c);
                    }
                    if (h.position[1] < lowest)
                    {
                        lowest = h.position[1];
                    }
                }
                if (lowest >= y)
                {
                    break; // no progress: stop this column
                }
                y = lowest - 0.05f;
            }
            fwrite(&count, 1, 1, f);
            for (uint8_t i = 0; i < count; ++i)
            {
                fwrite(&col[i].y, 4, 1, f);
                fwrite(col[i].n, 1, 3, f);
            }
            surfaces += count;
            if (count > maxLayers)
            {
                maxLayers = count;
            }
        }
    }
    fclose(f);
    QueryPerformanceCounter(&t1);
    double sec = double(t1.QuadPart - t0.QuadPart) / double(freq.QuadPart);
    KYBER_LOG(LogLevel::Info, "[NavSample] done: " << (uint64_t)nx * nz << " columns, " << rays << " rays, " << surfaces
              << " surfaces (max " << maxLayers << " per column) in " << sec << " s = " << (rays ? sec * 1e6 / rays : 0)
              << " us/ray");
}

// --- Local player position (marking navmesh problems) ---------------------------------------------
// Where the soldier's position lives is found empirically: Auric.FindPos <x> <z> teleports the local
// player there, Auric.FindPos (no args) then searches the character entity (and one pointer level
// deeper) for those coordinates. Auric.Where / the F8 marker (Program.cpp) read it afterwards.
static int g_posPtrOffset = -1;  // -1: position directly in the character entity
static int g_posOffset = 0x600;  // offset of x (y, z follow); found with Auric.FindPos on 2026-12-16
                                 // (ServerCharacterEntity + 0x600, feet height; mirrored at +0x720 ...)
static int g_markerCount = 0;
static std::mutex g_marksMutex;               // F8 comes from Program's loop, Auric.Teleport from the console
static std::vector<std::array<float, 3>> g_marks;  // #n = g_marks[n - 1]; NaN: no position

// The human host: first non-AI entry of m_players. (m_localPlayers is laid out wrongly in this SDK:
// reading it crashed.)
static ServerPlayer* FirstHumanPlayer(ServerPlayer** begin, size_t count)
{
    for (size_t i = 0; i < count; ++i)
    {
        if (begin[i] != nullptr && !begin[i]->IsAI())
        {
            return begin[i];
        }
    }
    return nullptr;
}

static ServerPlayer* GuardedFirstHuman(ServerPlayer** begin, size_t count)
{
    __try
    {
        return FirstHumanPlayer(begin, count);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return nullptr;
    }
}

static ServerPlayer* LocalServerPlayer()
{
    ServerGameContext* ctx = ServerGameContext::Get();
    if (ctx == nullptr || ctx->m_serverPlayerManager == nullptr)
    {
        return nullptr;
    }
    auto& players = ctx->m_serverPlayerManager->m_players;
    size_t count = players.size();
    if (count == 0 || count > 64)
    {
        return nullptr;
    }
    return GuardedFirstHuman(players.data(), count);
}

static bool ReadPosRaw(uint8_t* entity, int ptrOffset, int offset, float out[3])
{
    __try
    {
        uint8_t* base = entity;
        if (ptrOffset >= 0)
        {
            base = *reinterpret_cast<uint8_t**>(entity + ptrOffset);
        }
        if (base == nullptr)
        {
            return false;
        }
        memcpy(out, base + offset, 12);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// Returns false if there is no local soldier or the position offset is not known yet.
bool GetLocalPlayerPosition(float out[3])
{
    if (g_posOffset < 0)
    {
        return false;
    }
    ServerPlayer* player = LocalServerPlayer();
    if (player == nullptr)
    {
        return false;
    }
    uint8_t* character = reinterpret_cast<uint8_t*>(player->GetCharacterEntity());
    return character != nullptr && ReadPosRaw(character, g_posPtrOffset, g_posOffset, out);
}

// F8 (Program.cpp main loop): numbered marker with the position in the log.
void LogPositionMarker()
{
    float p[3];
    ++g_markerCount;
    bool known = GetLocalPlayerPosition(p);
    {
        std::lock_guard<std::mutex> lock(g_marksMutex);
        g_marks.push_back(known ? std::array<float, 3>{ p[0], p[1], p[2] } : std::array<float, 3>{ NAN, NAN, NAN });
    }
    if (known)
    {
        KYBER_LOG(LogLevel::Info, "[Marker] #" << g_markerCount << " x=" << p[0] << " y=" << p[1] << " z=" << p[2]);
    }
    else
    {
        KYBER_LOG(LogLevel::Warning, "[Marker] #" << g_markerCount << " (no position: no soldier, or offset unknown - run Auric.FindPos)");
    }
}

// Candidate (x, y, z) float triples: inside plausible map bounds and not near the origin.
static int ScanTriples(uint8_t* base, int size, int* found, float (*vals)[3], int maxFound)
{
    int n = 0;
    __try
    {
        for (int o = 0; o + 12 <= size && n < maxFound; o += 4)
        {
            float* f = reinterpret_cast<float*>(base + o);
            if (!(fabsf(f[0]) < 8000.f && fabsf(f[2]) < 8000.f && f[1] > -500.f && f[1] < 3000.f))
            {
                continue;
            }
            if (fabsf(f[0]) < 1.f || fabsf(f[2]) < 1.f || f[0] != f[0] || f[2] != f[2])
            {
                continue;
            }
            found[n] = o;
            vals[n][0] = f[0];
            vals[n][1] = f[1];
            vals[n][2] = f[2];
            ++n;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return n;
}

static bool ReadPtr(uint8_t* at, uint8_t** out)
{
    __try
    {
        *out = *reinterpret_cast<uint8_t**>(at);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// A triple is the soldier's position if there is ground right below (x, z) within 2.5 m of y.
static bool OnGround(const float v[3])
{
    alignas(16) float from[4] = { v[0], v[1] + 2.f, v[2], 0.f };
    alignas(16) float to[4] = { v[0], v[1] - 3.f, v[2], 0.f };
    PhysicsRayHit hits[kMaxRayHits];
    return RawRayQuery(from, to, hits) > 0 && fabsf(hits[0].position[1] - v[1]) < 2.5f;
}

// Auric.FindPos: stand still on the ground, run it. Searches the character entity (and one pointer
// level) for a coordinate triple that has ground right below it; uses the first match.
void FindPosCommand(ConsoleContext& cc)
{
    ServerPlayer* player = LocalServerPlayer();
    if (player == nullptr || player->GetCharacterEntity() == nullptr)
    {
        KYBER_LOG(LogLevel::Warning, "[FindPos] no local soldier (spawn first)");
        return;
    }
    uint8_t* character = reinterpret_cast<uint8_t*>(player->GetCharacterEntity());
    static int found[512];
    static float vals[512][3];
    int matches = 0;
    int n = ScanTriples(character, 0x3000, found, vals, 512);
    for (int i = 0; i < n && matches < 12; ++i)
    {
        if (OnGround(vals[i]))
        {
            KYBER_LOG(LogLevel::Info, "[FindPos] direct: character+0x" << std::hex << found[i] << std::dec << " = (" << vals[i][0]
                      << ", " << vals[i][1] << ", " << vals[i][2] << ")");
            if (matches++ == 0)
            {
                g_posPtrOffset = -1;
                g_posOffset = found[i];
            }
        }
    }
    for (int p = 0; p < 0x800 && matches < 24; p += 8)
    {
        uint8_t* q = nullptr;
        if (!ReadPtr(character + p, &q) || reinterpret_cast<uintptr_t>(q) < 0x10000 || reinterpret_cast<uintptr_t>(q) > 0x7FFFFFFFFFFF ||
            (reinterpret_cast<uintptr_t>(q) & 7) != 0)
        {
            continue;
        }
        int m = ScanTriples(q, 0x400, found, vals, 512);
        for (int i = 0; i < m && matches < 24; ++i)
        {
            if (OnGround(vals[i]))
            {
                KYBER_LOG(LogLevel::Info, "[FindPos] indirect: *(character+0x" << std::hex << p << ")+0x" << found[i] << std::dec << " = ("
                          << vals[i][0] << ", " << vals[i][1] << ", " << vals[i][2] << ")");
                if (matches++ == 0)
                {
                    g_posPtrOffset = p;
                    g_posOffset = found[i];
                }
            }
        }
    }
    if (matches > 0)
    {
        KYBER_LOG(LogLevel::Info, "[FindPos] using the first match - walk around and check Auric.Where; F8 logs a marker");
    }
    else
    {
        KYBER_LOG(LogLevel::Warning, "[FindPos] no position found (stand on the ground and try again)");
    }
}

// Auric.Bots: every AI player (#n = bot<n> for Auric.Inspect) with team and position (character + g_posOffset) in the log, to see
// where bots stand or get stuck (positions comparable with the navmesh tools).
static bool BotInfo(ServerPlayer* p, int* team, bool* ai, uint8_t** character)
{
    __try
    {
        *ai = p->IsAI();
        *team = (int)p->GetTeam();
        *character = reinterpret_cast<uint8_t*>(p->GetCharacterEntity());
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

void BotsCommand(ConsoleContext& cc)
{
    ServerGameContext* ctx = ServerGameContext::Get();
    if (ctx == nullptr || ctx->m_serverPlayerManager == nullptr)
    {
        KYBER_LOG(LogLevel::Warning, "[Bots] no server");
        return;
    }
    auto& players = ctx->m_serverPlayerManager->m_players;
    int alive = 0, total = 0;
    int perTeam[5] = {}, alivePerTeam[5] = {};
    for (size_t i = 0; i < players.size() && i < 64; ++i)
    {
        ServerPlayer* p = players[i];
        int team = 0;
        bool ai = false;
        uint8_t* character = nullptr;
        if (p == nullptr || !BotInfo(p, &team, &ai, &character) || !ai)
        {
            continue;
        }
        ++total;
        if (team >= 0 && team < 5) ++perTeam[team];
        float pos[3];
        if (character != nullptr && ReadPosRaw(character, g_posPtrOffset, g_posOffset, pos))
        {
            ++alive;
            if (team >= 0 && team < 5) ++alivePerTeam[team];
            // soldier +0x1d8 -> WSServerSoldierHealthComponent: health +0x20, max health +0x24
            float health[3] = {};
            bool hasHealth = ReadPosRaw(character, 0x1d8, 0x20, health);
            uint8_t* component = nullptr;       // for scripts that watch it (tools/run/bacta.py)
            ReadPtr(character + 0x1d8, &component);
            KYBER_LOG(LogLevel::Info, "[Bots] #" << total << " team " << team << " " << (p->m_name ? p->m_name : "?") << " x=" << pos[0] << " y=" << pos[1]
                      << " z=" << pos[2] << " hp=" << (hasHealth ? health[0] : -1.0f) << "/" << (hasHealth ? health[1] : -1.0f) << " at=" << (void*)component);
        }
    }
    KYBER_LOG(LogLevel::Info, "[Bots] " << total << " bots, " << alive << " spawned; team 1: " << perTeam[1] << " (" << alivePerTeam[1]
              << " spawned), team 2: " << perTeam[2] << " (" << alivePerTeam[2] << " spawned)" << (perTeam[0] + perTeam[3] + perTeam[4] ? ", other teams too" : ""));
    cc << total << " bots, " << alive << " spawned (positions in the Auric log)";
}

// Auric.Where: current position (console + log).
void WhereCommand(ConsoleContext& cc)
{
    float p[3];
    if (GetLocalPlayerPosition(p))
    {
        KYBER_LOG(LogLevel::Info, "[Where] x=" << p[0] << " y=" << p[1] << " z=" << p[2]);
        cc << "x=" << p[0] << " y=" << p[1] << " z=" << p[2];
    }
    else
    {
        KYBER_LOG(LogLevel::Warning, "[Where] no position (no soldier, or offset unknown - run Auric.FindPos)");
    }
}

// Auric.SetPosOffset <offset hex> [pointer offset hex]: use a known position location.
void SetPosOffsetCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    if (args.empty())
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.SetPosOffset <offset hex> [pointer offset hex]");
        return;
    }
    g_posOffset = (int)strtol(args[0].c_str(), nullptr, 16);
    g_posPtrOffset = args.size() > 1 ? (int)strtol(args[1].c_str(), nullptr, 16) : -1;
    KYBER_LOG(LogLevel::Info, "[Where] position offset set");
}

// Auric.Teleport <x> <y> <z> | mark [n] | bot <n>: puts the local player at a place (feet height), at F8 mark #n (default: the last one) or at
// bot #n of Auric.Bots. The console only notes the place; the server's update does it (RunPendingTeleport), as the game's own
// ServerTeleportEntity would.
static std::mutex g_teleportMutex;
static bool g_teleportPending = false;
static float g_teleportTo[3];

static bool BotPosition(int number, float out[3])
{
    ServerGameContext* ctx = ServerGameContext::Get();
    if (ctx == nullptr || ctx->m_serverPlayerManager == nullptr)
    {
        return false;
    }
    auto& players = ctx->m_serverPlayerManager->m_players;
    int total = 0;
    for (size_t i = 0; i < players.size() && i < 64; ++i)
    {
        int team = 0;
        bool ai = false;
        uint8_t* character = nullptr;
        if (players[i] != nullptr && BotInfo(players[i], &team, &ai, &character) && ai && ++total == number)
        {
            return character != nullptr && ReadPosRaw(character, g_posPtrOffset, g_posOffset, out);
        }
    }
    return false;
}

static bool ParseFloat(const std::string& text, float* out)
{
    char* end = nullptr;
    *out = strtof(text.c_str(), &end);
    return end != text.c_str() && *end == 0 && std::isfinite(*out);
}

void TeleportCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    float to[3];
    bool known = false;
    if (args.size() == 3)
    {
        known = ParseFloat(args[0], &to[0]) && ParseFloat(args[1], &to[1]) && ParseFloat(args[2], &to[2]);
    }
    else if (!args.empty() && args.size() <= 2 && args[0] == "mark")
    {
        std::lock_guard<std::mutex> lock(g_marksMutex);
        int n = args.size() == 2 ? atoi(args[1].c_str()) : (int)g_marks.size();
        if (n >= 1 && n <= (int)g_marks.size() && std::isfinite(g_marks[n - 1][0]))
        {
            memcpy(to, g_marks[n - 1].data(), sizeof(to));
            known = true;
        }
    }
    else if (args.size() == 2 && args[0] == "bot")
    {
        known = BotPosition(atoi(args[1].c_str()), to);
    }
    if (!known)
    {
        KYBER_LOG(LogLevel::Warning, "[Teleport] no such place. Usage: Auric.Teleport <x> <y> <z> | mark [n] | bot <n>");
        cc << "No such place. Usage: Auric.Teleport <x> <y> <z> | mark [n] | bot <n>";
        return;
    }
    std::lock_guard<std::mutex> lock(g_teleportMutex);
    memcpy(g_teleportTo, to, sizeof(to));
    g_teleportPending = true;
}

static bool TeleportRaw(ServerPlayer* player, const LinearTransform& transform)
{
    __try
    {
        return player->Teleport(transform);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// Server.cpp, after the server's update.
void RunPendingTeleport()
{
    float to[3];
    {
        std::lock_guard<std::mutex> lock(g_teleportMutex);
        if (!g_teleportPending)
        {
            return;
        }
        g_teleportPending = false;
        memcpy(to, g_teleportTo, sizeof(to));
    }
    ServerPlayer* player = LocalServerPlayer();
    LinearTransform transform(to[0], to[1] + 0.1f, to[2]);     // not into the ground
    if (player != nullptr && player->GetCharacterEntity() != nullptr && TeleportRaw(player, transform))
    {
        KYBER_LOG(LogLevel::Info, "[Teleport] to x=" << to[0] << " y=" << to[1] << " z=" << to[2]);
    }
    else
    {
        KYBER_LOG(LogLevel::Warning, "[Teleport] failed (no soldier: spawn first)");
    }
}

// Auric.Partner auto | off | bot <n>: Partner.cpp; auto is on from the start, bot <n> = #n of Auric.Bots.
void SetPartnerMode(bool automatic, int bot); // Partner.cpp

void PartnerCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    const int bot = args.size() == 2 && args[0] == "bot" ? atoi(args[1].c_str()) : 0;
    if (bot <= 0 && (args.size() != 1 || (args[0] != "auto" && args[0] != "off")))
    {
        cc << "Usage: Auric.Partner auto | off | bot <n>";
        return;
    }
    SetPartnerMode(args[0] != "off", bot > 0 ? bot : -1);
}

void ExtentDebug(ConsoleContext& cc)
{
    ServerPlayer* serverPlayer = ServerGameContext::Get()->GetPlayerManager()->m_players[0];
    if (serverPlayer == nullptr)
    {
        cc << "Couldn't find serverPlayer ";
        return;
    }

    ClientPlayer* clientPlayer = ClientGameContext::Get()->GetPlayerManager()->m_players[0];
    if (clientPlayer == nullptr)
    {
        cc << "Couldn't find clientPlayer ";
        return;
    }

    serverPlayer->LogExtents();
    clientPlayer->LogExtents();
}

void IncreaseChargeAmount(ConsoleContext& cc)
{
    auto stream = cc.stream();
    std::string playerName;
    int numCharges;
    stream >> playerName >> numCharges;

    ServerPlayer* player = ServerGameContext::Get()->GetPlayerManager()->GetPlayer(playerName.c_str());
    if (player == nullptr)
    {
        cc << "Couldn't find player " << playerName;
        return;
    }

    player->GetForceCardServerPlayerExtent()->IncreaseChargeCount(numCharges);
}

void PrintPlayerManagers(ConsoleContext& cc)
{
    KYBER_LOG(LogLevel::Info, "ServerPlayerManager: " << std::hex << ServerGameContext::Get()->GetPlayerManager());
    KYBER_LOG(LogLevel::Info, "ClientPlayerManager: " << std::hex << ClientGameContext::Get()->GetPlayerManager());
    KYBER_LOG(LogLevel::Info, "FirstServerPlayer: " << std::hex << ServerGameContext::Get()->GetPlayerManager()->m_players[0]);
    KYBER_LOG(LogLevel::Info, "FirstClientPlayer: " << std::hex << ClientGameContext::Get()->GetPlayerManager()->m_players[0]);
}

void TestCommand(ConsoleContext& cc)
{ 
    g_program->m_server->Start("XP2/Levels/Clouds/Clouds_01/Clouds_01", "WalkerAssault", 40, SocketSpawnInfo(false, "", ""));
}

// Lists the message types dispatched in the last N seconds (default 10), oldest first, from the ring the
// dispatch hook keeps (per-frame noise filtered). For finding what the game sends when the player acts.
void MessagesCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    double seconds = args.empty() ? 10.0 : atof(args[0].c_str());
    if (seconds <= 0)
    {
        seconds = 10.0;
    }
    DumpRecentMessages("now", static_cast<uint64_t>(seconds * 1000));
}

void EndLevelCommand(ConsoleContext& cc)
{
    if (!g_program->m_server->m_running)
    {
        KYBER_LOG(LogLevel::Warning, "EndLevel: no server running");
        return;
    }
    // Ends the round the way the game mode does at round end (ServerLevelCompletedMessage),
    // which exercises the map rotation in MessageManagerDispatchMessageHk.
    g_program->m_server->m_endLevelRequested = true;
}

// Console output goes to the Auric log window: ConsoleContext::operator<< does not reach the game.
// Arguments are read only when present (rawArguments may be null for a bare command).
static std::vector<std::string> ConsoleArgs(ConsoleContext& cc)
{
    std::vector<std::string> args;
    if (cc.rawArguments == nullptr)
    {
        return args;
    }
    std::istringstream stream(cc.rawArguments);
    std::string token;
    while (stream >> token)
    {
        args.push_back(token);
    }
    return args;
}

// A misspelled mode loads the level without its game mode, so refuse it instead.
static bool CheckMode(const std::string& name, std::string& out)
{
    if (ResolveMode(name, out))
    {
        return true;
    }
    KYBER_LOG(LogLevel::Warning, "Unknown game mode '" << name << "' (Auric.ListModes shows the valid ones)");
    return false;
}

static void LogMapList()
{
    Server* server = g_program->m_server;
    std::lock_guard<std::mutex> lock(server->m_mapListMutex);
    if (server->m_mapList.empty())
    {
        KYBER_LOG(LogLevel::Info, "Map rotation is empty: a finished round replays the current map");
        return;
    }
    KYBER_LOG(LogLevel::Info, "Map rotation (" << server->m_mapList.size() << ", loops):");
    for (size_t i = 0; i < server->m_mapList.size(); ++i)
    {
        const Server::MapEntry& e = server->m_mapList[i];
        KYBER_LOG(LogLevel::Info, "  " << (i + 1) << ". " << e.level << " (" << e.mode << ")" << (i == server->m_mapIndex ? "  <- playing" : ""));
    }
}

void AddMapCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    if (args.size() < 2)
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.AddMap <Level> <GameMode> [team=<1|2>], e.g. Auric.AddMap Clouds_01 WalkerAssault (Auric.ListLevels shows the levels)");
        return;
    }
    Server::MapEntry entry{ ResolveLevelPath(args[0]), "" };
    if (args.size() > 2 && (args[2] == "team=1" || args[2] == "team=2"))
    {
        entry.team = args[2].back() - '0';
    }
    if (!CheckMode(args[1], entry.mode))
    {
        return;
    }
    Server* server = g_program->m_server;
    size_t count;
    {
        std::lock_guard<std::mutex> lock(server->m_mapListMutex);
        server->m_mapList.push_back(entry);
        count = server->m_mapList.size();
    }
    KYBER_LOG(LogLevel::Info, "Added map " << count << ": " << entry.level << " (" << entry.mode << ")");
}

void RemoveMapCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    Server* server = g_program->m_server;
    size_t number = 0;
    if (!args.empty())
    {
        number = strtoul(args[0].c_str(), nullptr, 10);
    }
    std::lock_guard<std::mutex> lock(server->m_mapListMutex);
    if (number < 1 || number > server->m_mapList.size())
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.RemoveMap <Number>, 1 to " << server->m_mapList.size() << " (Auric.ListMaps shows them)");
        return;
    }
    size_t index = number - 1;
    KYBER_LOG(LogLevel::Info, "Removed map " << number << ": " << server->m_mapList[index].level);
    server->m_mapList.erase(server->m_mapList.begin() + index);
    // Keep pointing at the playing entry; if that one was removed, the next round picks up
    // from the current level's position in the list (or starts over).
    if (server->m_mapIndex != SIZE_MAX)
    {
        if (index < server->m_mapIndex)
        {
            --server->m_mapIndex;
        }
        else if (index == server->m_mapIndex)
        {
            server->m_mapIndex = SIZE_MAX;
        }
    }
}

void ClearMapsCommand(ConsoleContext& cc)
{
    Server* server = g_program->m_server;
    {
        std::lock_guard<std::mutex> lock(server->m_mapListMutex);
        server->m_mapList.clear();
        server->m_mapIndex = SIZE_MAX;
    }
    KYBER_LOG(LogLevel::Info, "Map rotation cleared");
}

void ListMapsCommand(ConsoleContext& cc)
{
    LogMapList();
}

void ListLevelsCommand(ConsoleContext& cc)
{
    size_t count;
    const LevelInfo* levels = GetKnownLevels(count);
    KYBER_LOG(LogLevel::Info, "Levels (short name, planet, pack):");
    for (size_t i = 0; i < count; ++i)
    {
        KYBER_LOG(LogLevel::Info, "  " << levels[i].shortName << "  " << levels[i].planet << "  [" << levels[i].pack << "]");
    }
}

// Join a server hosted with Auric. Kyber's launcher did this through its API; the client hooks
// (ClientChangeStateHk keeps ServerIp while m_joining, ClientInitNetworkHk installs the Auric
// socket manager when ServerIp is set) are still in place.
void JoinCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    if (args.empty())
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.Join <IP>[:Port], e.g. Auric.Join 127.0.0.1 (port defaults to 25200)");
        return;
    }
    if (g_program->m_server->m_running)
    {
        KYBER_LOG(LogLevel::Warning, "Join: this game is hosting; join from another game");
        return;
    }
    std::string address = args[0];
    if (address.find(':') == std::string::npos)
    {
        address += ":25200";
    }
    KYBER_LOG(LogLevel::Info, "Joining " << address);
    g_program->m_server->m_socketSpawnInfo = SocketSpawnInfo(false, "", "");
    SetEngineString(Settings<ClientSettings>("Client")->ServerIp, address.c_str());
    g_program->m_joining = true;
    g_program->m_client->ChangeState(ClientState_Startup);
}

void HostInfoCommand(ConsoleContext& cc)
{
    std::string info;
    for (const std::string& arg : ConsoleArgs(cc))
    {
        info += arg + "\n";
    }
    g_program->m_server->SetHostInfo(info);
}

void ListModesCommand(ConsoleContext& cc)
{
    size_t count;
    const ModeInfo* modes = GetKnownModes(count);
    KYBER_LOG(LogLevel::Info, "Game modes (id, menu name):");
    for (size_t i = 0; i < count; ++i)
    {
        KYBER_LOG(LogLevel::Info, "  " << modes[i].id << "  " << modes[i].menuName);
    }
}

void LoadLevelCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = ConsoleArgs(cc);
    // team=<1|2> anywhere: the human's team in this level (MP modes have no faction screen), see Server::m_humanTeam
    int team = 0;
    for (auto it = args.begin(); it != args.end();)
    {
        if (it->rfind("team=", 0) == 0)
        {
            team = atoi(it->c_str() + 5);
            it = args.erase(it);
        }
        else
        {
            ++it;
        }
    }
    if (team != 0 && team != 1 && team != 2)
    {
        KYBER_LOG(LogLevel::Warning, "LoadLevel: team must be 1 (Rebels) or 2 (Empire)");
        return;
    }
    if (args.size() < 2)
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.LoadLevel <Level> <GameMode> [StartPoint] [Difficulty] [team=<1|2>], e.g. Auric.LoadLevel Clouds_04 HeroAssault team=2");
        return;
    }
    std::string levelPath = ResolveLevelPath(args[0]);
    std::string gamemode = args[1];
    std::string startPoint = args.size() > 2 ? args[2] : "";
    int difficulty = args.size() > 3 ? atoi(args[3].c_str()) : -1;
    // a bare number in place of the start point is the difficulty: Auric.LoadLevel Clouds_04 HeroAssault 9
    if (args.size() == 3 && !startPoint.empty() && startPoint.find_first_not_of("0123456789") == std::string::npos)
    {
        difficulty = atoi(startPoint.c_str());
        startPoint.clear();
    }
    if (!CheckMode(gamemode, gamemode))
    {
        return;
    }

    Server* server = g_program->m_server;
    if (team != 0)
    {
        server->RequestHumanTeam(team);
        KYBER_LOG(LogLevel::Info, "[Team] you play on team " << team << (team == 1 ? " (Rebels)" : " (Empire)"));
    }
    LevelStart start = MakeLevelStart(levelPath, gamemode, startPoint, difficulty);
    server->ClearQueuedLoad();
    if (server->m_running)
    {
        server->LoadLevelStart(start, gamemode);
    }
    else if (IsSkirmishLevel(levelPath))
    {
        LoadingScreen::Show(levelPath, gamemode, false, server->NextRoundHumanTeam()); // the target's screen, not Clouds_01's
        KYBER_LOG(LogLevel::Info, "Skirmish map: starting on Clouds_01 first, switching once it is up");
        server->QueueLoad(start, gamemode);
        server->Start("XP2/Levels/Clouds/Clouds_01/Clouds_01", "WalkerAssault", 40, SocketSpawnInfo(false, "", ""));
    }
    else
    {
        // from the menu: the game's multiplayer loading screen for this map and mode, as the lobby sets it
        LoadingScreen::Show(levelPath, gamemode, false, server->NextRoundHumanTeam());
        server->Start(levelPath.c_str(), gamemode.c_str(), 40, SocketSpawnInfo(false, "", ""), startPoint.c_str());
    }
}

void SetTeamCommand(ConsoleContext& cc)
{
    if (!g_program->m_server->m_running)
    {
        cc << "This is a server command, start a server to use it!";
    }

    auto stream = cc.stream();
    std::string playerName;
    int team;
    stream >> playerName >> team;

    ServerPlayer* player = ServerGameContext::Get()->GetPlayerManager()->GetPlayer(playerName.c_str());
    if (player == nullptr)
    {
        cc << "Couldn't find player " << playerName;
        return;
    }

    player->SetTeam(team);
    cc << "Set " << playerName << " to team " << team;
}

Console::Console()
{
    KYBER_LOG(LogLevel::Debug, "[Console] Initializing Console Commands");

    RegisterConsoleCommand(&ExtentDebug, "ExtentDebug", "");
    RegisterConsoleCommand(&IncreaseChargeAmount, "IncreaseCharges", "<Player> <NumCharges>");
    RegisterConsoleCommand(&LoadLevelCommand, "LoadLevel", "<Level> <GameMode> [StartPoint] [Difficulty] [team=<1|2>]");
    RegisterConsoleCommand(&EndLevelCommand, "EndLevel", "Complete the current level (triggers map rotation)");
    RegisterConsoleCommand(&MessagesCommand, "Messages", "[seconds]: message types dispatched in the last seconds (default 10)");
    RegisterConsoleCommand(&AddMapCommand, "AddMap", "<Level> <GameMode> [team=<1|2>]: append to the map rotation");
    RegisterConsoleCommand(&RemoveMapCommand, "RemoveMap", "<Number>: remove from the map rotation");
    RegisterConsoleCommand(&ClearMapsCommand, "ClearMaps", "Empty the map rotation");
    RegisterConsoleCommand(&ListMapsCommand, "ListMaps", "Show the map rotation");
    RegisterConsoleCommand(&ListLevelsCommand, "ListLevels", "Show the level short names");
    RegisterConsoleCommand(&ListModesCommand, "ListModes", "Show the game mode names");
    RegisterConsoleCommand(&JoinCommand, "Join", "<IP>[:Port]: join a server hosted with Auric");
    RegisterConsoleCommand(&HostInfoCommand, "HostInfo", "<key=value> ...: told to launchers that ask this host what it plays");
    RegisterConsoleCommand(&SetTeamCommand, "SetTeam", "<Player> <Team>");
    RegisterConsoleCommand(&PrintPlayerManagers, "PrintPlayerManagers", "");
    RegisterConsoleCommand(&PartnerCommand, "Partner", "auto | off | bot <n>");
    RegisterConsoleCommand(&TeleportCommand, "Teleport", "<x> <y> <z> | mark [n] | bot <n>");
    RegisterConsoleCommand(&BotsCommand, "Bots", "List all bots with team and position (in the Auric log)");
    RegisterConsoleCommand(&WhereCommand, "Where", "Show your position (F8 logs a numbered marker)");
    RegisterConsoleCommand(&FindPosCommand, "FindPos", "Stand on the ground: find your position in memory (then Where / F8 work)");
    RegisterConsoleCommand(&SetPosOffsetCommand, "SetPosOffset", "<offset hex> [pointer offset hex]");
    RegisterConsoleCommand(&NavSampleCommand, "NavSample", "<x0> <z0> <x1> <z1> <step> <name>: scan surfaces on a grid to %TEMP%\\navsample_<name>.bin");
    RegisterConsoleCommand(&NavSolidCommand, "NavSolid", "<x0> <z0> <x1> <z1> <step> <ystep> <ybottom> <ytop> <name>: horizontal ray scan for solids (navmesh)");
    RegisterConsoleCommand(&RayCommand, "Ray", "<x0> <y0> <z0> <x1> <y1> <z1> [radius]: one ray or sphere cast, logs hits and normals");
    RegisterConsoleCommand(&RayDownCommand, "RayDown", "<x> <z> [top] [bottom]: list the surfaces below a point (physics ray)");
    RegisterConsoleCommand(&InspectCommand, "Inspect", "<me|bot<n>[.player]|0x<addr>> [+off|@off ...] [d=2] [n=32] [x]: dump an object via reflection to %TEMP%\\auric_inspect");
    RegisterConsoleCommand(&CountCommand, "Count", "[exe+<off> ...] | calls exe+<func> | reset | off: count calls of any function by caller (without argument: list the counts)");
    RegisterConsoleCommand(&WatchCommand, "Watch", "0x<addr> [1|2|4|8] | off: hardware write breakpoint, logs who writes the address (without argument: list the hits)");
    RegisterConsoleCommand(&FollowCommand, "Follow", "[on|off]: bots in the follow area walk after you (toggles without argument)");
    RegisterConsoleCommand(&LoadingScreenCommand, "LoadingScreen", "<Level> <GameMode>: show the game's multiplayer loading screen for that map and mode (e.g. over the menu); level loads set it themselves");
    RegisterConsoleCommand(&FindCommand, "Find", "<Type|exe+<vtable>> [name part] [sub] [d=depth] [r=<hex bytes>]: list (and dump) live objects of a reflected type or vtable");
    RegisterConsoleCommand(&TestCommand, "Test", "");
}

void Console::EnqueueCommand(const char* cmd)
{
    auto delegate = fastdelegate::FastDelegate<void(const char*)>([](const char* result) {
        if (strlen(result) == 0)
        {
            return;
        }

        KYBER_LOG(LogLevel::Info, "[Console] " << result);
    });

    KYBER_LOG(LogLevel::Info, "[Console] > " << cmd);
    Console_enqueueCommand(cmd, delegate);
}
} // namespace Kyber
