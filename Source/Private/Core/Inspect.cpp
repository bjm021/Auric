// Auric.Inspect: read game objects through the engine's own reflection data (TypeInfo), to see what
// a soldier, a component or a data asset holds at runtime (first use: why the Clouds_04 bots carry
// no weapon). The dump goes to %TEMP%\auric_inspect\<pid>_<n>_<target>.txt, one file per call, so two
// dumps (our bot, a Skirmish bot) can be diffed.
//
// Reflection layout of build 1.0.16.9045 (read from the exe's typeinfo/fieldinf sections):
//   object +0 vtable; vtable[0] = getType(): 'lea rax,[rip+TypeInfo]; ret'
//   TypeInfo +0 -> TypeInfoData
//   TypeInfoData +0 name, +8 u16 flags (kind = flags >> 4 & 0x1f), +0xA u16 size, +0x1A u8 count;
//     class: +0x20 parent TypeInfo, +0x30 fields   struct: +0x28 fields
//     enum:  +0x20 values                          array:  +0x20 element TypeInfo
//   field record (0x18 bytes): +0 name, +0xA u16 offset, +0x10 field TypeInfo (enum: the value)
//   array value: pointer to the first element, u32 count right before it
// Runtime classes (entities, components) reflect only their names, no fields: their memory is
// scanned instead, for pointers to objects with a vtable and for embedded objects.

#include <Core/Inspect.h>

#include <atomic>
#include <intrin.h>
#include <Core/Console.h>

#include <Base/Log.h>
#include <Hook/HookManager.h>
#include <MinHook/MinHook.h>
#include <SDK/SDK.h>

#include <Windows.h>
#include <TlHelp32.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Kyber
{
namespace
{
enum Kind : uint8_t
{
    Kind_Void = 0,
    Kind_DbObject = 1,
    Kind_Struct = 2,
    Kind_Class = 3,
    Kind_Array = 4,
    Kind_FixedArray = 5,
    Kind_String = 6,
    Kind_CString = 7,
    Kind_Enum = 8,
    Kind_FileRef = 9,
    Kind_Bool = 10,
    Kind_Int8 = 11,
    Kind_Uint8 = 12,
    Kind_Int16 = 13,
    Kind_Uint16 = 14,
    Kind_Int32 = 15,
    Kind_Uint32 = 16,
    Kind_Int64 = 17,
    Kind_Uint64 = 18,
    Kind_Float32 = 19,
    Kind_Float64 = 20,
    Kind_Guid = 21,
    Kind_SHA1 = 22,
    Kind_ResourceRef = 23,
    Kind_TypeRef = 25,
};

uintptr_t g_imgLo = 0;
uintptr_t g_imgHi = 0;

void InitImage()
{
    if (g_imgHi != 0)
    {
        return;
    }
    uint8_t* m = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(m);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(m + dos->e_lfanew);
    g_imgLo = reinterpret_cast<uintptr_t>(m);
    g_imgHi = g_imgLo + nt->OptionalHeader.SizeOfImage;
}

bool InImage(uintptr_t a)
{
    return a >= g_imgLo && a < g_imgHi;
}

bool Plausible(uintptr_t a)
{
    return a >= 0x10000 && a < 0x7FFFFFFF0000 && (a & 7) == 0;
}

// --- guarded memory access (objects can die while we read them) ----------------------------------
bool SafeCopy(void* dst, uintptr_t src, size_t n)
{
    if (src < 0x10000 || src > 0x7FFFFFFF0000)
    {
        return false;
    }
    __try
    {
        memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

bool SafeStr(uintptr_t src, char* buf, size_t cap)
{
    buf[0] = 0;
    if (src < 0x10000 || src > 0x7FFFFFFF0000)
    {
        return false;
    }
    __try
    {
        const char* s = reinterpret_cast<const char*>(src);
        size_t i = 0;
        for (; i + 1 < cap && s[i] != 0; ++i)
        {
            buf[i] = s[i];
        }
        buf[i] = 0;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        buf[0] = 0;
        return false;
    }
}

template <typename T>
bool Rd(uintptr_t a, T& out)
{
    return SafeCopy(&out, a, sizeof(T));
}

uintptr_t Q(uintptr_t a)
{
    uintptr_t v = 0;
    Rd(a, v);
    return v;
}

std::string Str(uintptr_t p)
{
    char buf[256];
    SafeStr(p, buf, sizeof(buf));
    return buf;
}

std::string Hex(uintptr_t v)
{
    char buf[24];
    snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(v));
    return buf;
}

std::string ExeRel(uintptr_t v)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "exe+0x%llx", static_cast<unsigned long long>(v - g_imgLo));
    return buf;
}

// --- reflection -----------------------------------------------------------------------------------
struct Type
{
    uintptr_t data = 0;
    std::string name;
    uint16_t size = 0;
    uint8_t kind = 0;
    uint8_t count = 0;
};

struct Field
{
    std::string name;
    uint16_t offset = 0;
    uintptr_t type = 0; // TypeInfo
};

std::unordered_map<uintptr_t, Type> g_types;

const Type* GetType(uintptr_t ti)
{
    auto it = g_types.find(ti);
    if (it != g_types.end())
    {
        return it->second.data ? &it->second : nullptr;
    }
    Type t;
    uint16_t flags = 0;
    uintptr_t data = Q(ti);
    if (data != 0 && Rd(data + 8, flags) && Rd(data + 0xA, t.size) && Rd(data + 0x1A, t.count))
    {
        t.data = data;
        t.name = Str(Q(data));
        t.kind = static_cast<uint8_t>((flags >> 4) & 0x1F);
    }
    Type& stored = g_types[ti] = t;
    return stored.data ? &stored : nullptr;
}

std::string TypeName(uintptr_t ti)
{
    const Type* t = GetType(ti);
    if (t == nullptr)
    {
        return "?";
    }
    if (t->kind == Kind_Array)
    {
        return "Array<" + TypeName(Q(t->data + 0x20)) + ">";
    }
    return t->name.empty() ? "?" : t->name;
}

std::vector<Field> ReadFieldList(uintptr_t records, int count)
{
    std::vector<Field> out;
    for (int i = 0; i < count; ++i)
    {
        uintptr_t r = records + static_cast<uintptr_t>(i) * 0x18;
        Field f;
        if (!Rd(r + 0xA, f.offset))
        {
            break;
        }
        f.name = Str(Q(r));
        f.type = Q(r + 0x10);
        out.push_back(f);
    }
    return out;
}

// All fields of a class (parents first) or a struct, sorted by offset.
std::vector<Field> FieldsOf(uintptr_t ti)
{
    std::vector<Field> all;
    const Type* t = GetType(ti);
    if (t == nullptr)
    {
        return all;
    }
    if (t->kind == Kind_Struct)
    {
        all = ReadFieldList(Q(t->data + 0x28), t->count);
    }
    else if (t->kind == Kind_Class)
    {
        uintptr_t cur = ti;
        for (int guard = 0; cur != 0 && guard < 32; ++guard)
        {
            const Type* c = GetType(cur);
            if (c == nullptr || c->kind != Kind_Class)
            {
                break;
            }
            std::vector<Field> own = ReadFieldList(Q(c->data + 0x30), c->count);
            all.insert(all.begin(), own.begin(), own.end());
            uintptr_t parent = Q(c->data + 0x20);
            cur = parent == cur ? 0 : parent;
        }
    }
    std::stable_sort(all.begin(), all.end(), [](const Field& a, const Field& b) { return a.offset < b.offset; });
    return all;
}

std::string EnumName(uintptr_t ti, int64_t value)
{
    const Type* t = GetType(ti);
    if (t == nullptr)
    {
        return "";
    }
    uintptr_t records = Q(t->data + 0x20);
    for (int i = 0; i < t->count; ++i)
    {
        uintptr_t r = records + static_cast<uintptr_t>(i) * 0x18;
        int32_t v = 0;
        if (Rd(r + 0x10, v) && v == value)
        {
            return Str(Q(r));
        }
    }
    return "";
}

// vtable -> TypeInfo, if slot 0 is a reflected getType ('lea rax,[rip+X]; ret').
uintptr_t TypeOfVtable(uintptr_t vt)
{
    if (!InImage(vt))
    {
        return 0;
    }
    uintptr_t fn = Q(vt);
    uint8_t b[8];
    if (!InImage(fn) || !SafeCopy(b, fn, sizeof(b)))
    {
        return 0;
    }
    if (b[0] != 0x48 || b[1] != 0x8D || b[2] != 0x05 || b[7] != 0xC3)
    {
        return 0;
    }
    int32_t rel = 0;
    memcpy(&rel, b + 3, 4);
    uintptr_t ti = fn + 7 + rel;
    const Type* t = InImage(ti) ? GetType(ti) : nullptr;
    return t != nullptr && !t->name.empty() ? ti : 0;
}

uintptr_t TypeOfObject(uintptr_t obj)
{
    return Plausible(obj) ? TypeOfVtable(Q(obj)) : 0;
}

// Data containers carry their asset name in a 'Name' field.
std::string AssetName(uintptr_t obj, uintptr_t ti)
{
    for (const Field& f : FieldsOf(ti))
    {
        const Type* ft = GetType(f.type);
        if (f.name == "Name" && ft != nullptr && ft->kind == Kind_CString)
        {
            return Str(Q(obj + f.offset));
        }
    }
    return "";
}

// One line about a pointer: address, reflected type and asset name, or the vtable if unreflected.
std::string Describe(uintptr_t p)
{
    if (p == 0)
    {
        return "null";
    }
    std::string s = Hex(p);
    uintptr_t ti = TypeOfObject(p);
    if (ti != 0)
    {
        s += " " + TypeName(ti);
        std::string name = AssetName(p, ti);
        if (!name.empty())
        {
            s += " \"" + name + "\"";
        }
        return s;
    }
    uintptr_t vt = Plausible(p) ? Q(p) : 0;
    if (InImage(vt) && InImage(Q(vt)))
    {
        s += " (vtable " + ExeRel(vt) + ")";
    }
    return s;
}

// --- the dump -------------------------------------------------------------------------------------
class Dumper
{
public:
    std::ostringstream out;
    int maxElems = 32;
    int scanSize = 0; // 0: the reflected size (or 0x800 if unknown)
    bool expandData = false; // memory scans also dump the data containers they point to (x)

    // Raw hex dump (r=<bytes>): for what reflection does not describe, e.g. ServerPlayer's unlock bits.
    void Raw(uintptr_t obj, int size)
    {
        for (int off = 0; off < size; off += 16)
        {
            uint8_t b[16];
            if (!SafeCopy(b, obj + off, 16))
            {
                Line(2) << "+" << Off(off) << " (unreadable)";
                return;
            }
            std::ostringstream& l = Line(2);
            l << "+" << Off(off) << " ";
            char buf[4];
            for (int i = 0; i < 16; ++i)
            {
                snprintf(buf, sizeof(buf), "%02x%s", b[i], i == 7 ? "  " : " ");
                l << buf;
            }
            for (int k = 0; k < 2; ++k)
            {
                uintptr_t q = 0;
                memcpy(&q, b + 8 * k, 8);
                if (Plausible(q) && (InImage(q) || InImage(Q(q))))
                {
                    l << (k ? "| +8 " : " | ") << Describe(q);
                }
            }
        }
    }
    int lines = 0;

    // Whole object: reflected fields, or a memory scan for runtime classes.
    void Object(uintptr_t obj, int depth, int indent)
    {
        seen_.insert(obj);
        uintptr_t ti = TypeOfObject(obj);
        std::vector<Field> fields = ti ? FieldsOf(ti) : std::vector<Field>();
        if (fields.empty())
        {
            const Type* t = ti ? GetType(ti) : nullptr;
            int size = scanSize > 0 ? scanSize : (t != nullptr && t->size > 0 ? t->size : 0x800);
            Scan(obj, size, depth, indent);
            return;
        }
        for (const Field& f : fields)
        {
            Line(indent) << "+" << Off(f.offset) << " " << f.name << " : " << TypeName(f.type) << " = ";
            Value(obj + f.offset, f.type, depth, indent);
        }
    }

private:
    std::unordered_set<uintptr_t> seen_;

    std::ostringstream& Line(int indent)
    {
        if (lines++ > 0)
        {
            out << "\n";
        }
        out << std::string(indent, ' ');
        return out;
    }

    static std::string Off(int off)
    {
        char buf[16];
        snprintf(buf, sizeof(buf), "0x%04x", off);
        return buf;
    }

    // Writes the value to the current line; nested data goes on following lines.
    void Value(uintptr_t a, uintptr_t ti, int depth, int indent)
    {
        const Type* t = GetType(ti);
        if (t == nullptr)
        {
            out << "(no type)";
            return;
        }
        if (indent > 60)
        {
            out << "(too deep)";
            return;
        }
        switch (t->kind)
        {
        case Kind_Bool:
        {
            uint8_t v = 0;
            if (Rd(a, v))
            {
                out << (v == 0 ? "false" : v == 1 ? "true" : std::to_string(v));
            }
            return;
        }
        case Kind_Int8: return Num<int8_t>(a);
        case Kind_Uint8: return Num<uint8_t>(a);
        case Kind_Int16: return Num<int16_t>(a);
        case Kind_Uint16: return Num<uint16_t>(a);
        case Kind_Int32: return Num<int32_t>(a);
        case Kind_Uint32: return Num<uint32_t>(a);
        case Kind_Int64: return Num<int64_t>(a);
        case Kind_Uint64: return Num<uint64_t>(a);
        case Kind_Float32: return Num<float>(a);
        case Kind_Float64: return Num<double>(a);
        case Kind_CString:
        case Kind_FileRef:
        {
            uintptr_t p = Q(a);
            out << (p ? "\"" + Str(p) + "\"" : "null");
            return;
        }
        case Kind_Enum:
        {
            int64_t v = 0;
            if (t->size == 1)
            {
                uint8_t x = 0;
                Rd(a, x);
                v = x;
            }
            else if (t->size == 2)
            {
                uint16_t x = 0;
                Rd(a, x);
                v = x;
            }
            else
            {
                int32_t x = 0;
                Rd(a, x);
                v = x;
            }
            std::string name = EnumName(ti, v);
            out << (name.empty() ? std::to_string(v) : name + " (" + std::to_string(v) + ")");
            return;
        }
        case Kind_Guid:
        {
            uint8_t g[16] = {};
            uint32_t d1 = 0;
            uint16_t d2 = 0, d3 = 0;
            Rd(a, g);
            memcpy(&d1, g, 4);
            memcpy(&d2, g + 4, 2);
            memcpy(&d3, g + 6, 2);
            char buf[48];
            snprintf(buf, sizeof(buf), "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", d1, d2, d3, g[8], g[9], g[10], g[11], g[12],
                     g[13], g[14], g[15]);
            out << buf;
            return;
        }
        case Kind_ResourceRef:
            out << Hex(Q(a));
            return;
        case Kind_TypeRef:
        {
            uintptr_t p = Q(a);
            const Type* rt = p ? GetType(p) : nullptr;
            out << (rt != nullptr && !rt->name.empty() ? "type " + rt->name : Hex(p));
            return;
        }
        case Kind_Struct:
        {
            out << "{";
            for (const Field& f : FieldsOf(ti))
            {
                Line(indent + 4) << "." << f.name << " : " << TypeName(f.type) << " = ";
                Value(a + f.offset, f.type, depth, indent + 4);
            }
            return;
        }
        case Kind_Class:
            return Pointer(Q(a), depth, indent);
        case Kind_Array:
            return Array(a, Q(t->data + 0x20), depth, indent);
        default:
            Bytes(a, t->size > 0 && t->size < 32 ? t->size : 16);
            return;
        }
    }

    template <typename T>
    void Num(uintptr_t a)
    {
        T v{};
        if (Rd(a, v))
        {
            if (sizeof(T) == 1)
            {
                out << static_cast<int>(v);
            }
            else
            {
                out << v;
            }
        }
        else
        {
            out << "(unreadable)";
        }
    }

    void Bytes(uintptr_t a, int n)
    {
        uint8_t b[32] = {};
        if (!SafeCopy(b, a, n))
        {
            out << "(unreadable)";
            return;
        }
        char buf[4];
        for (int i = 0; i < n; ++i)
        {
            snprintf(buf, sizeof(buf), "%02x", b[i]);
            out << buf;
        }
    }

    void Pointer(uintptr_t p, int depth, int indent)
    {
        out << "-> " << Describe(p);
        if (p == 0 || depth <= 0)
        {
            return;
        }
        if (seen_.count(p))
        {
            out << " (above)";
            return;
        }
        uintptr_t ti = TypeOfObject(p);
        if (ti != 0 && !FieldsOf(ti).empty())
        {
            Object(p, depth - 1, indent + 4);
        }
    }

    void Array(uintptr_t a, uintptr_t elemTi, int depth, int indent)
    {
        uintptr_t first = Q(a);
        uint32_t count = 0;
        if (first == 0)
        {
            out << "[0]";
            return;
        }
        if (!Rd(first - 4, count) || count > 1000000)
        {
            out << "(array at " << Hex(first) << ", count unreadable)";
            return;
        }
        out << "[" << count << "]";
        const Type* et = GetType(elemTi);
        if (et == nullptr)
        {
            return;
        }
        size_t stride = et->kind == Kind_Class ? 8 : et->size;
        if (stride == 0)
        {
            return;
        }
        uint32_t shown = std::min<uint32_t>(count, static_cast<uint32_t>(maxElems));
        for (uint32_t i = 0; i < shown; ++i)
        {
            Line(indent + 4) << "[" << i << "] ";
            Value(first + i * stride, elemTi, depth, indent + 4);
        }
        if (shown < count)
        {
            Line(indent + 4) << "... " << (count - shown) << " more (n=<count> shows more)";
        }
    }

    // Runtime class: list every pointer to an object with a vtable, and embedded objects.
    void Scan(uintptr_t obj, int size, int depth, int indent)
    {
        Line(indent) << "(no reflected fields: memory scan of 0x" << std::hex << size << std::dec << " bytes)";
        for (int off = 8; off + 8 <= size; off += 8)
        {
            uintptr_t v = 0;
            if (!Rd(obj + off, v))
            {
                Line(indent) << "+" << Off(off) << " (unreadable, scan stops)";
                return;
            }
            if (InImage(v))
            {
                uintptr_t ti = TypeOfVtable(v);
                if (ti != 0)
                {
                    Line(indent) << "@" << Off(off) << " embedded " << TypeName(ti) << " at " << Hex(obj + off);
                }
                continue;
            }
            if (!Plausible(v) || v == obj)
            {
                continue;
            }
            uintptr_t vt = Q(v);
            if (!InImage(vt) || !InImage(Q(vt)))
            {
                continue;
            }
            Line(indent) << "+" << Off(off) << " -> " << Describe(v);
            uintptr_t ti = TypeOfObject(v);
            if (expandData && depth > 0 && ti != 0 && !seen_.count(v) && !FieldsOf(ti).empty())
            {
                Object(v, depth - 1, indent + 4);
            }
        }
    }
};

// --- targets --------------------------------------------------------------------------------------
bool PlayerInfo(ServerPlayer* p, bool* ai, uintptr_t* character)
{
    __try
    {
        *ai = p->IsAI();
        *character = reinterpret_cast<uintptr_t>(p->GetCharacterEntity());
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

// "me" = the first human player, "bot<n>" = the n-th AI player (1-based, the numbering of Auric.Bots).
ServerPlayer* FindPlayer(const std::string& who, uintptr_t* character)
{
    ServerGameContext* ctx = ServerGameContext::Get();
    if (ctx == nullptr || ctx->m_serverPlayerManager == nullptr)
    {
        return nullptr;
    }
    bool wantMe = who == "me";
    int wantBot = 0;
    if (!wantMe)
    {
        if (who.rfind("bot", 0) != 0 || (wantBot = atoi(who.c_str() + 3)) <= 0)
        {
            return nullptr;
        }
    }
    auto& players = ctx->m_serverPlayerManager->m_players;
    int bots = 0;
    for (size_t i = 0; i < players.size() && i < 64; ++i)
    {
        ServerPlayer* p = players[i];
        bool ai = false;
        uintptr_t ch = 0;
        if (p == nullptr || !PlayerInfo(p, &ai, &ch))
        {
            continue;
        }
        if ((wantMe && !ai) || (ai && ++bots == wantBot))
        {
            *character = ch;
            return p;
        }
    }
    return nullptr;
}

bool ParseNum(const std::string& s, uintptr_t& out)
{
    const char* c = s.c_str();
    char* end = nullptr;
    out = static_cast<uintptr_t>(strtoull(c, &end, 16)); // "0x" prefix is accepted by base 16
    return end != c && *end == 0;
}

// <target>: me | bot<n> (the soldier), with ".player" the ServerPlayer; 0x<address>; exe+<offset>.
bool ResolveTarget(const std::string& target, uintptr_t& addr, std::string& err)
{
    std::string base = target;
    bool player = false;
    size_t dot = target.find(".player");
    if (dot != std::string::npos)
    {
        base = target.substr(0, dot);
        player = true;
    }
    if (base == "me" || base.rfind("bot", 0) == 0)
    {
        uintptr_t character = 0;
        ServerPlayer* p = FindPlayer(base, &character);
        if (p == nullptr)
        {
            err = "no player '" + base + "' (Auric.Bots numbers the bots)";
            return false;
        }
        addr = player ? reinterpret_cast<uintptr_t>(p) : character;
        if (addr == 0)
        {
            err = base + " has no soldier (not spawned)";
            return false;
        }
        return true;
    }
    if (base.rfind("exe+", 0) == 0)
    {
        if (!ParseNum(base.substr(4), addr))
        {
            err = "bad offset " + base;
            return false;
        }
        addr += g_imgLo;
        return true;
    }
    if (!ParseNum(base, addr))
    {
        err = "unknown target " + base;
        return false;
    }
    return true;
}

// --- finding objects by type ----------------------------------------------------------------------
// Every vtable in the image whose slot 0 is a reflected getType (built once, ~1 s).
// Keys are stored inverted (~vtable) so the heap scan does not find this table's own nodes.
std::unordered_map<uintptr_t, uintptr_t> g_vtables; // ~vtable -> TypeInfo

void ScanImageForVtables(uintptr_t start, size_t size)
{
    for (size_t o = 0; o + 8 <= size; o += 8)
    {
        uintptr_t q = 0;
        if (!Rd(start + o, q) || !InImage(q))
        {
            continue;
        }
        uintptr_t ti = TypeOfVtable(start + o);
        if (ti != 0)
        {
            g_vtables[~(start + o)] = ti;
        }
    }
}

void BuildVtables()
{
    if (!g_vtables.empty())
    {
        return;
    }
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(g_imgLo);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(g_imgLo + dos->e_lfanew);
    IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec)
    {
        // vtables are read-only data; skip code and writable sections
        if ((sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) || (sec->Characteristics & IMAGE_SCN_MEM_WRITE) ||
            !(sec->Characteristics & IMAGE_SCN_MEM_READ))
        {
            continue;
        }
        ScanImageForVtables(g_imgLo + sec->VirtualAddress, sec->Misc.VirtualSize);
    }
}

bool IsA(uintptr_t ti, const std::string& name, bool sub)
{
    for (int guard = 0; ti != 0 && guard < 32; ++guard)
    {
        const Type* t = GetType(ti);
        if (t == nullptr)
        {
            return false;
        }
        if (t->name == name)
        {
            return true;
        }
        if (!sub || t->kind != Kind_Class)
        {
            return false;
        }
        uintptr_t parent = Q(t->data + 0x20);
        ti = parent == ti ? 0 : parent;
    }
    return false;
}

// Objects in [base, base+size) whose first qword is one of vts; appends to out (up to cap).
size_t ScanRegion(uintptr_t base, size_t size, const uintptr_t* vts, size_t nvts, uintptr_t* out, size_t n, size_t cap)
{
    __try
    {
        const uintptr_t* p = reinterpret_cast<const uintptr_t*>(base);
        size_t count = size / 8;
        for (size_t i = 0; i < count && n < cap; ++i)
        {
            uintptr_t v = p[i];
            if (v < g_imgLo || v >= g_imgHi)
            {
                continue;
            }
            for (size_t k = 0; k < nvts; ++k)
            {
                if (v == vts[k])
                {
                    out[n++] = base + i * 8;
                    break;
                }
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return n;
}

bool ContainsNoCase(const std::string& hay, const std::string& needle)
{
    auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
                          [](char a, char b) { return tolower(static_cast<unsigned char>(a)) == tolower(static_cast<unsigned char>(b)); });
    return it != hay.end();
}

int g_dumpCount = 0;

std::string FileLabel(const std::string& s)
{
    std::string out;
    for (char c : s)
    {
        out += (isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '.') ? c : '_';
    }
    return out.substr(0, 60);
}

std::vector<std::string> Args(ConsoleContext& cc)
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
// %TEMP%\auric_inspect\<pid>_<n>_<label>.txt
std::string WriteDump(const std::string& label, const std::string& text)
{
    char dir[MAX_PATH];
    GetTempPathA(MAX_PATH, dir);
    std::string folder = std::string(dir) + "auric_inspect";
    CreateDirectoryA(folder.c_str(), nullptr);
    char num[32];
    snprintf(num, sizeof(num), "%lu_%03d", GetCurrentProcessId(), ++g_dumpCount);
    std::string file = folder + "\\" + num + "_" + FileLabel(label) + ".txt";
    std::ofstream(file) << text << "\n";
    return file;
}
} // namespace

std::vector<uintptr_t> FindObjectsOfType(const std::string& typeName, const std::string& assetName)
{
    InitImage();
    BuildVtables();
    std::vector<uintptr_t> vts;
    for (const auto& kv : g_vtables)
    {
        if (IsA(kv.second, typeName, false))
        {
            vts.push_back(~kv.first);
        }
    }
    std::vector<uintptr_t> found;
    if (vts.empty())
    {
        return found;
    }
    const size_t cap = 4096;
    std::vector<uintptr_t> hits(cap);
    size_t n = 0;
    MEMORY_BASIC_INFORMATION mbi;
    for (uintptr_t a = 0x10000; a < 0x7FFFFFFF0000 && n < cap; a += mbi.RegionSize)
    {
        if (VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)) == 0)
        {
            break;
        }
        DWORD prot = mbi.Protect & 0xFF;
        bool readable = prot == PAGE_READWRITE || prot == PAGE_READONLY || prot == PAGE_WRITECOPY;
        if (mbi.State != MEM_COMMIT || !readable || (mbi.Protect & PAGE_GUARD) || mbi.Type == MEM_IMAGE)
        {
            continue;
        }
        n = ScanRegion(reinterpret_cast<uintptr_t>(mbi.BaseAddress), mbi.RegionSize, vts.data(), vts.size(), hits.data(), n, cap);
    }
    uintptr_t ownLo = reinterpret_cast<uintptr_t>(vts.data()), ownHi = ownLo + vts.size() * 8;
    for (size_t i = 0; i < n; ++i)
    {
        if (hits[i] >= ownLo && hits[i] < ownHi)
        {
            continue; // our own search list
        }
        uintptr_t ti = TypeOfObject(hits[i]);
        if (ti == 0 || (!assetName.empty() && AssetName(hits[i], ti) != assetName))
        {
            continue;
        }
        found.push_back(hits[i]);
    }
    return found;
}

// Auric.Inspect <target> [+off | @off ...] [d=depth] [n=elements] [s=scan bytes, hex] [x]
//   +off follows the pointer at that offset, @off moves to an embedded object at that offset;
//   x: a memory scan also dumps the data containers it finds (up to the depth);
//   r=<hex>: raw hex dump of that many bytes instead (e.g. bot1.player @2c48 r=20: the unlock bits).
//   Examples: Auric.Inspect bot1          the soldier of bot 1 (memory scan: components, data)
//             Auric.Inspect bot1 +38      the object bot 1's soldier points to at +0x38
//             Auric.Inspect bot1.player   bot 1's ServerPlayer
void InspectCommand(ConsoleContext& cc)
{
    InitImage();
    std::vector<std::string> args = Args(cc);
    if (args.empty())
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.Inspect <me|bot<n>[.player]|0x<addr>|exe+<off>> [+off|@off ...] [d=2] [n=32] [s=<hex>] [x] [r=<hex bytes>]");
        return;
    }
    uintptr_t addr = 0;
    std::string err;
    if (!ResolveTarget(args[0], addr, err))
    {
        KYBER_LOG(LogLevel::Warning, "[Inspect] " << err);
        return;
    }
    Dumper dump;
    int depth = 2;
    int raw = 0;
    std::string path = args[0];
    for (size_t i = 1; i < args.size(); ++i)
    {
        const std::string& a = args[i];
        uintptr_t off = 0;
        if (a == "x")
        {
            dump.expandData = true;
            continue;
        }
        if (a.rfind("r=", 0) == 0)
        {
            raw = static_cast<int>(strtol(a.c_str() + 2, nullptr, 16));
            continue;
        }
        if (a.size() > 2 && a[1] == '=')
        {
            int v = a[0] == 's' ? static_cast<int>(strtol(a.c_str() + 2, nullptr, 16)) : atoi(a.c_str() + 2);
            (a[0] == 'd' ? depth : a[0] == 'n' ? dump.maxElems : dump.scanSize) = v;
            continue;
        }
        if ((a[0] != '+' && a[0] != '@') || !ParseNum(a.substr(1), off))
        {
            KYBER_LOG(LogLevel::Warning, "[Inspect] bad argument '" << a << "' (+off, @off, d=, n=, s=)");
            return;
        }
        uintptr_t next = a[0] == '@' ? addr + off : Q(addr + off);
        if (next == 0)
        {
            KYBER_LOG(LogLevel::Warning, "[Inspect] " << path << " " << a << " is null or unreadable");
            return;
        }
        addr = next;
        path += " " + a;
    }

    std::string head = Describe(addr);
    dump.out << "Auric.Inspect " << path << "\n" << head << "\n";
    if (raw > 0)
    {
        dump.Raw(addr, raw);
    }
    else
    {
        dump.Object(addr, depth, 2);
    }

    std::string file = WriteDump(path, dump.out.str());
    KYBER_LOG(LogLevel::Info, "[Inspect] " << path << " = " << head << " (" << dump.lines << " lines -> " << file << ")");
}

// Auric.Find <Type> [name part] [sub] [d=depth]: every live object of a reflected type (with "sub" also
// of its subclasses), found by scanning the committed heap for the type's vtables; data containers can
// be filtered by a part of their asset name; d= dumps every match (as Inspect with x). Addresses feed
// Auric.Inspect 0x<addr>.
//   Example: Auric.Find CustomizeSoldierData Grunt_Rifle
void FindCommand(ConsoleContext& cc)
{
    InitImage();
    std::vector<std::string> args = Args(cc);
    if (args.empty())
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.Find <TypeName|exe+<vtable>|0x<vtable>> [name part] [sub] [d=<depth>: dump every match] [r=<hex bytes>: raw dump of every match]");
        return;
    }
    std::string typeName = args[0];
    std::string namePart;
    bool sub = false;
    int depth = 0;
    int raw = 0;
    for (size_t i = 1; i < args.size(); ++i)
    {
        if (args[i] == "sub")
        {
            sub = true;
        }
        else if (args[i].rfind("r=", 0) == 0)
        {
            raw = static_cast<int>(strtol(args[i].c_str() + 2, nullptr, 16));
        }
        else if (args[i].rfind("d=", 0) == 0)
        {
            depth = atoi(args[i].c_str() + 2);
        }
        else
        {
            namePart = args[i];
        }
    }

    DWORD t0 = GetTickCount();
    std::vector<uintptr_t> vts;
    // a bare vtable (exe+<off> or 0x<addr>): classes without type info, e.g. the AI system's native objects
    bool byVtable = typeName.rfind("exe+", 0) == 0 || typeName.rfind("0x", 0) == 0;
    if (byVtable)
    {
        uintptr_t vt = 0;
        std::string err;
        if (!ResolveTarget(typeName, vt, err) || !InImage(vt))
        {
            KYBER_LOG(LogLevel::Warning, "[Find] " << typeName << " is not an address in the exe");
            return;
        }
        vts.push_back(vt);
    }
    else
    {
        BuildVtables();
        for (const auto& kv : g_vtables)
        {
            if (IsA(kv.second, typeName, sub))
            {
                vts.push_back(~kv.first);
            }
        }
    }
    if (vts.empty())
    {
        KYBER_LOG(LogLevel::Warning, "[Find] no vtable of a reflected type '" << typeName << "' (" << g_vtables.size()
                  << " reflected vtables known; type names are case-sensitive)");
        return;
    }
    if (vts.size() > 64)
    {
        vts.resize(64);
    }

    const size_t cap = 20000;
    std::vector<uintptr_t> hits(cap);
    size_t n = 0;
    unsigned long long scanned = 0;
    MEMORY_BASIC_INFORMATION mbi;
    for (uintptr_t a = 0x10000; a < 0x7FFFFFFF0000 && n < cap; a += mbi.RegionSize)
    {
        if (VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof(mbi)) == 0)
        {
            break;
        }
        DWORD prot = mbi.Protect & 0xFF;
        bool readable = prot == PAGE_READWRITE || prot == PAGE_READONLY || prot == PAGE_WRITECOPY;
        if (mbi.State != MEM_COMMIT || !readable || (mbi.Protect & PAGE_GUARD) || mbi.Type == MEM_IMAGE)
        {
            continue;
        }
        n = ScanRegion(reinterpret_cast<uintptr_t>(mbi.BaseAddress), mbi.RegionSize, vts.data(), vts.size(), hits.data(), n, cap);
        scanned += mbi.RegionSize;
    }

    std::ostringstream out;
    out << "Auric.Find " << typeName << (namePart.empty() ? "" : " " + namePart) << (sub ? " sub" : "") << "\n";
    int shown = 0;
    uintptr_t ownLo = reinterpret_cast<uintptr_t>(vts.data()), ownHi = ownLo + vts.size() * 8;
    for (size_t i = 0; i < n; ++i)
    {
        if (hits[i] >= ownLo && hits[i] < ownHi)
        {
            continue; // our own search list
        }
        uintptr_t ti = byVtable ? 0 : TypeOfObject(hits[i]);
        if (byVtable ? Q(hits[i]) != vts[0] : ti == 0)
        {
            continue; // changed since the scan (stack, freed memory)
        }
        if (!byVtable && !namePart.empty() && !ContainsNoCase(AssetName(hits[i], ti), namePart))
        {
            continue;
        }
        std::string line = Describe(hits[i]);
        out << line << "\n";
        if (raw > 0 && shown < 100)
        {
            Dumper dump;
            dump.Raw(hits[i], raw);
            out << dump.out.str() << "\n";
        }
        if (depth > 0 && shown < 100)
        {
            Dumper dump;
            dump.expandData = true;
            dump.Object(hits[i], depth, 4);
            out << dump.out.str() << "\n\n";
        }
        if (shown++ < 20)
        {
            KYBER_LOG(LogLevel::Info, "[Find] " << line);
        }
    }
    std::string file = WriteDump("find_" + typeName + (namePart.empty() ? "" : "_" + namePart), out.str());
    KYBER_LOG(LogLevel::Info, "[Find] " << shown << " of " << n << (n >= cap ? "+" : "") << " " << typeName << " objects match ("
              << (scanned >> 20) << " MB scanned, " << (GetTickCount() - t0) << " ms) -> " << file);
}

// --- loadout tracing ------------------------------------------------------------------------------
// ServerCustomizeSoldierEntity::event (slot 4 of its vtable exe+0x21cb430): on Apply (0x0c487271) it
// collects what its Characters link (0x40ae188f) connects to and customizes those soldiers. Logging
// every event shows whether our bots' loadout entities are ever triggered.
namespace
{
void LogCustomizeEvent(uintptr_t self, uintptr_t ev)
{
    InitImage();
    uint32_t id = 0;
    Rd(ev + 8, id);
    uintptr_t loadout = Q(Q(self + 0x28) + 0x20); // entity data -> CustomizeSoldierData
    std::string name = Str(Q(loadout + 0x10));
    char buf[16];
    snprintf(buf, sizeof(buf), "0x%08x", id);
    KYBER_LOG(LogLevel::Info, "[Customize] " << Hex(self) << " " << (name.empty() ? "?" : name) << " event " << buf
              << (id == 0x0c487271 ? " (Apply)" : ""));
}

__int64 CustomizeSoldierEventHk(void* self, void* ev, void* a3, void* a4)
{
    static const auto trampoline = HookManager::Call(CustomizeSoldierEventHk);
    LogCustomizeEvent(reinterpret_cast<uintptr_t>(self), reinterpret_cast<uintptr_t>(ev));
    return trampoline(self, ev, a3, a4);
}
} // namespace

// --- Auric.Follow: bots follow the local human ----------------------------------------------------
// An AI preferred area with ObjectToFollow (Hoth: the AT-AT spawner) keeps the linked entity at
// area +0x1250 (native area object, vtable exe+0x1fa7508, init = slot 2, exe+0x3a1890). Every reader
// asks exe+0xa922f0(spawner) for the spawner's last spawned entity (list at +0x148/+0x150) and takes
// its position from [entity+0x38] (component collection; a soldier has one like a vehicle). Our
// prefab has an area whose ObjectToFollow is a dummy spawner that never spawns; the area is marked
// by FollowObjectAttractRadius 9999 (data +0x28). While Follow is on, the dummy spawner's "last
// spawned entity" is the human's soldier.
namespace
{
std::atomic<uintptr_t> g_followSpawner{ 0 };
std::atomic<bool> g_followOn{ false };
std::atomic<long> g_followQueries{ 0 };

float FollowMarker(uintptr_t area)
{
    float v = 0;
    Rd(Q(area + 8) + 0x28, v);
    return v;
}

__int64 PreferredAreaInitHk(void* self, void* a2, void* a3, void* a4)
{
    static const auto trampoline = HookManager::Call(PreferredAreaInitHk);
    __int64 r = trampoline(self, a2, a3, a4);
    uintptr_t area = reinterpret_cast<uintptr_t>(self);
    if (FollowMarker(area) == 9999.0f)
    {
        uintptr_t spawner = Q(area + 0x1250);
        g_followSpawner = spawner;
        KYBER_LOG(LogLevel::Info, "[Follow] follow area " << Hex(area) << ", dummy spawner " << Hex(spawner)
                  << (spawner == 0 ? " (ObjectToFollow not linked!)" : ""));
    }
    return r;
}

void* LastSpawnedHk(void* spawner)
{
    static const auto trampoline = HookManager::Call(LastSpawnedHk);
    uintptr_t s = reinterpret_cast<uintptr_t>(spawner);
    if (s != 0 && s == g_followSpawner.load())
    {
        long n = ++g_followQueries;
        if (n <= 8)
        {
            KYBER_LOG(LogLevel::Info, "[Follow] query #" << n << " from " << ExeRel(reinterpret_cast<uintptr_t>(_ReturnAddress())));
        }
        if (!g_followOn.load())
        {
            return nullptr; // the dummy never spawns: nothing to follow
        }
        uintptr_t character = 0;
        FindPlayer("me", &character);
        return reinterpret_cast<void*>(character); // 0 while the human is dead
    }
    return trampoline(spawner);
}
} // namespace

// Auric.Follow [on|off]: bots in the follow area (all four on Clouds_04) walk after the local human.
void FollowCommand(ConsoleContext& cc)
{
    std::vector<std::string> args = Args(cc);
    bool on = args.empty() ? !g_followOn.load() : args[0] != "off";
    g_followOn = on;
    uintptr_t character = 0;
    FindPlayer("me", &character);
    KYBER_LOG(LogLevel::Info, "[Follow] " << (on ? "on" : "off") << ", dummy spawner " << Hex(g_followSpawner.load())
              << (g_followSpawner.load() == 0 ? " (no follow area seen yet: load a level with one)" : "")
              << ", human soldier " << Hex(character) << ", " << g_followQueries.load() << " queries so far");
    cc << "Follow " << (on ? "on" : "off");
}

// --- Auric.Count: call counter for any function ------------------------------------------------------
// Each counted address gets a generated thunk: it saves the argument registers (rcx, rdx, r8, r9 and
// xmm0-5 for __vectorcall) and rax/r10/r11 (helpers like __chkstk take arguments there), calls
// CountRecord(slot, return address, rcx), restores them and jumps to MinHook's trampoline. No signature
// needed; the original runs unchanged.
namespace {
constexpr int kCountSlots = 256;
constexpr int kCountCallers = 16;
constexpr size_t kThunkSize = 160; // thunk is 155 bytes

struct CountSlot
{
    uintptr_t target = 0;
    std::atomic<long long> calls{ 0 };
    std::atomic<uintptr_t> lastSelf{ 0 };
    std::atomic<uintptr_t> callers[kCountCallers] = {};
    std::atomic<long long> callerCalls[kCountCallers] = {};
};
CountSlot g_count[kCountSlots];
int g_countN = 0;
uint8_t* g_countThunks = nullptr;

void CountRecord(uint32_t slot, uintptr_t ret, uintptr_t self)
{
    CountSlot& s = g_count[slot];
    s.calls.fetch_add(1, std::memory_order_relaxed);
    s.lastSelf.store(self, std::memory_order_relaxed);
    for (int i = 0; i < kCountCallers; ++i)
    {
        uintptr_t c = s.callers[i].load(std::memory_order_relaxed);
        if (c == 0)
        {
            uintptr_t expected = 0;
            if (s.callers[i].compare_exchange_strong(expected, ret) || expected == ret)
            {
                s.callerCalls[i].fetch_add(1, std::memory_order_relaxed);
                return;
            }
            c = expected;
        }
        if (c == ret)
        {
            s.callerCalls[i].fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
}

void WriteCountThunk(uint8_t* p, uint32_t slot, void* trampoline)
{
    std::vector<uint8_t> c = {
        0x51, 0x52, 0x41, 0x50, 0x41, 0x51,                         // push rcx, rdx, r8, r9
        0x50, 0x41, 0x52, 0x41, 0x53,                               // push rax, r10, r11
        0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00,                   // sub rsp, 0x80 (rsp 16-aligned)
        0xF3, 0x0F, 0x7F, 0x44, 0x24, 0x20,                         // movdqu [rsp+0x20], xmm0
        0xF3, 0x0F, 0x7F, 0x4C, 0x24, 0x30,                         // movdqu [rsp+0x30], xmm1
        0xF3, 0x0F, 0x7F, 0x54, 0x24, 0x40,                         // movdqu [rsp+0x40], xmm2
        0xF3, 0x0F, 0x7F, 0x5C, 0x24, 0x50,                         // movdqu [rsp+0x50], xmm3
        0xF3, 0x0F, 0x7F, 0x64, 0x24, 0x60,                         // movdqu [rsp+0x60], xmm4
        0xF3, 0x0F, 0x7F, 0x6C, 0x24, 0x70,                         // movdqu [rsp+0x70], xmm5
        0xB9, 0, 0, 0, 0,                                           // mov ecx, slot
        0x48, 0x8B, 0x94, 0x24, 0xB8, 0x00, 0x00, 0x00,             // mov rdx, [rsp+0xb8] (return address)
        0x4C, 0x8B, 0x84, 0x24, 0xB0, 0x00, 0x00, 0x00,             // mov r8, [rsp+0xb0] (saved rcx)
        0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0,                         // mov rax, CountRecord
        0xFF, 0xD0,                                                 // call rax
        0xF3, 0x0F, 0x6F, 0x44, 0x24, 0x20,                         // movdqu xmm0, [rsp+0x20]
        0xF3, 0x0F, 0x6F, 0x4C, 0x24, 0x30,                         // movdqu xmm1, [rsp+0x30]
        0xF3, 0x0F, 0x6F, 0x54, 0x24, 0x40,                         // movdqu xmm2, [rsp+0x40]
        0xF3, 0x0F, 0x6F, 0x5C, 0x24, 0x50,                         // movdqu xmm3, [rsp+0x50]
        0xF3, 0x0F, 0x6F, 0x64, 0x24, 0x60,                         // movdqu xmm4, [rsp+0x60]
        0xF3, 0x0F, 0x6F, 0x6C, 0x24, 0x70,                         // movdqu xmm5, [rsp+0x70]
        0x48, 0x81, 0xC4, 0x80, 0x00, 0x00, 0x00,                   // add rsp, 0x80
        0x41, 0x5B, 0x41, 0x5A, 0x58,                               // pop r11, r10, rax
        0x41, 0x59, 0x41, 0x58, 0x5A, 0x59,                         // pop r9, r8, rdx, rcx
        0xFF, 0x25, 0x00, 0x00, 0x00, 0x00,                         // jmp [rip]
        0, 0, 0, 0, 0, 0, 0, 0,                                     // trampoline
    };
    auto put = [&](size_t at, uint64_t v, size_t n) { memcpy(&c[at], &v, n); };
    const size_t movEcx = 6 + 5 + 7 + 6 * 6;
    put(movEcx + 1, slot, 4);
    const size_t movRax = movEcx + 5 + 8 + 8;
    put(movRax + 2, reinterpret_cast<uint64_t>(&CountRecord), 8);
    put(c.size() - 8, reinterpret_cast<uint64_t>(trampoline), 8);
    memcpy(p, c.data(), c.size());
}

bool CountAdd(uintptr_t target, std::string& err)
{
    for (int i = 0; i < g_countN; ++i)
    {
        if (g_count[i].target == target)
        {
            return true;
        }
    }
    if (g_countN >= kCountSlots)
    {
        err = "all slots used";
        return false;
    }
    if (g_countThunks == nullptr)
    {
        g_countThunks = static_cast<uint8_t*>(VirtualAlloc(nullptr, kCountSlots * kThunkSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
        if (g_countThunks == nullptr)
        {
            err = "VirtualAlloc failed";
            return false;
        }
    }
    const int slot = g_countN;
    uint8_t* thunk = g_countThunks + slot * kThunkSize;
    void* trampoline = nullptr;
    MH_STATUS st = MH_CreateHook(reinterpret_cast<void*>(target), thunk, &trampoline);
    if (st != MH_OK)
    {
        err = std::string("MinHook create: ") + MH_StatusToString(st);
        return false;
    }
    WriteCountThunk(thunk, slot, trampoline);
    FlushInstructionCache(GetCurrentProcess(), thunk, kThunkSize);
    g_count[slot].target = target;
    g_countN = slot + 1;
    st = MH_EnableHook(reinterpret_cast<void*>(target));
    if (st != MH_OK)
    {
        err = std::string("MinHook enable: ") + MH_StatusToString(st);
        return false;
    }
    return true;
}

// The .pdata entry of a function start, or null if addr is not exactly the start of a primary (not
// chained) function entry.
PRUNTIME_FUNCTION FunctionAt(uintptr_t addr)
{
    DWORD64 base = 0;
    PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(addr, &base, nullptr);
    if (f == nullptr || base + f->BeginAddress != addr)
    {
        return nullptr;
    }
    const uint8_t* unwind = reinterpret_cast<const uint8_t*>(base + f->UnwindData);
    if ((unwind[0] >> 3) & UNW_FLAG_CHAININFO)
    {
        return nullptr;
    }
    return f;
}

// Every direct call (E8 rel32) inside the function that starts at func, to an exact function start
// within [lo, hi). Byte scan, so a stray E8 can produce a target, but only one that is a real function.
std::vector<uintptr_t> DirectCallees(uintptr_t func, uintptr_t lo, uintptr_t hi)
{
    std::vector<uintptr_t> out;
    PRUNTIME_FUNCTION f = FunctionAt(func);
    if (f == nullptr)
    {
        return out;
    }
    const uintptr_t end = g_imgLo + f->EndAddress;
    for (uintptr_t p = func; p + 5 <= end; ++p)
    {
        if (*reinterpret_cast<const uint8_t*>(p) != 0xE8)
        {
            continue;
        }
        const uintptr_t t = p + 5 + static_cast<intptr_t>(*reinterpret_cast<const int32_t*>(p + 1));
        if (t < lo || t >= hi || t == func || FunctionAt(t) == nullptr)
        {
            continue;
        }
        if (std::find(out.begin(), out.end(), t) == out.end())
        {
            out.push_back(t);
        }
    }
    return out;
}

bool ParseExeAddr(const std::string& a, uintptr_t& addr)
{
    bool ok = false;
    if (a.rfind("exe+", 0) == 0)
    {
        ok = ParseNum(a.substr(4), addr);
        addr += g_imgLo;
    }
    else
    {
        ok = ParseNum(a, addr);
    }
    return ok && InImage(addr);
}
} // namespace

void CountCommand(ConsoleContext& cc)
{
    InitImage();
    std::vector<std::string> args = Args(cc);
    if (!args.empty() && args[0] == "reset")
    {
        for (int i = 0; i < g_countN; ++i)
        {
            g_count[i].calls = 0;
            for (int k = 0; k < kCountCallers; ++k)
            {
                g_count[i].callerCalls[k] = 0;
            }
        }
        KYBER_LOG(LogLevel::Info, "[Count] counters reset (" << g_countN << " functions)");
        cc << "Count reset";
        return;
    }
    if (!args.empty() && args[0] == "off")
    {
        int removed = 0;
        for (int i = 0; i < g_countN; ++i)
        {
            void* t = reinterpret_cast<void*>(g_count[i].target);
            if (MH_DisableHook(t) == MH_OK && MH_RemoveHook(t) == MH_OK)
            {
                ++removed;
            }
            g_count[i].target = 0;
            g_count[i].calls = 0;
            g_count[i].lastSelf = 0;
            for (int k = 0; k < kCountCallers; ++k)
            {
                g_count[i].callers[k] = 0;
                g_count[i].callerCalls[k] = 0;
            }
        }
        KYBER_LOG(LogLevel::Info, "[Count] off: " << removed << " of " << g_countN << " hooks removed");
        g_countN = 0;
        cc << "Count off";
        return;
    }
    if (!args.empty() && args[0] == "calls")
    {
        // Auric.Count calls <func> [<lo> <hi>]: count every function <func> calls directly (default:
        // callees within 1 MB of <func>, which keeps out the CRT and engine-wide helpers).
        uintptr_t func = 0, lo = 0, hi = 0;
        if (args.size() < 2 || !ParseExeAddr(args[1], func) || FunctionAt(func) == nullptr)
        {
            KYBER_LOG(LogLevel::Warning, "[Count] calls: give the start of a function (exe+<off>), see .pdata");
            return;
        }
        lo = func > g_imgLo + 0x100000 ? func - 0x100000 : g_imgLo;
        hi = func + 0x100000;
        if (args.size() >= 4 && !(ParseExeAddr(args[2], lo) && ParseExeAddr(args[3], hi)))
        {
            KYBER_LOG(LogLevel::Warning, "[Count] calls: bad range (exe+<lo> exe+<hi>)");
            return;
        }
        int added = 0, failed = 0;
        std::vector<uintptr_t> callees = DirectCallees(func, lo, hi);
        for (uintptr_t t : callees)
        {
            std::string err;
            if (CountAdd(t, err))
            {
                ++added;
            }
            else
            {
                ++failed;
                KYBER_LOG(LogLevel::Warning, "[Count] " << ExeRel(t) << ": " << err);
            }
        }
        KYBER_LOG(LogLevel::Info, "[Count] calls " << ExeRel(func) << ": " << callees.size() << " callees in "
                  << ExeRel(lo) << ".." << ExeRel(hi) << ", " << added << " counting, " << failed << " failed ("
                  << g_countN << " of " << kCountSlots << " slots used)");
        cc << "Count: " << g_countN << " functions";
        return;
    }
    for (const std::string& a : args)
    {
        uintptr_t addr = 0;
        if (!ParseExeAddr(a, addr))
        {
            KYBER_LOG(LogLevel::Warning, "[Count] " << a << ": not an address in the exe (exe+<off> or 0x<addr>)");
            continue;
        }
        std::string err;
        if (CountAdd(addr, err))
        {
            KYBER_LOG(LogLevel::Info, "[Count] counting " << ExeRel(addr));
        }
        else
        {
            KYBER_LOG(LogLevel::Warning, "[Count] " << ExeRel(addr) << ": " << err);
        }
    }
    if (!args.empty())
    {
        cc << "Count: " << g_countN << " functions";
        return;
    }
    for (int i = 0; i < g_countN; ++i)
    {
        CountSlot& s = g_count[i];
        std::vector<std::pair<long long, uintptr_t>> by;
        for (int k = 0; k < kCountCallers; ++k)
        {
            uintptr_t c = s.callers[k].load();
            if (c != 0 && s.callerCalls[k].load() > 0)
            {
                by.push_back({ s.callerCalls[k].load(), c });
            }
        }
        std::sort(by.rbegin(), by.rend());
        std::ostringstream line;
        line << "[Count] " << ExeRel(s.target) << ": " << s.calls.load() << " calls";
        if (s.calls.load() > 0)
        {
            line << ", last this " << Hex(s.lastSelf.load()) << ", from";
            for (auto& [n, c] : by)
            {
                line << " " << (InImage(c) ? ExeRel(c) : Hex(c)) << " x" << n;
            }
        }
        KYBER_LOG(LogLevel::Info, line.str());
    }
    if (g_countN == 0)
    {
        KYBER_LOG(LogLevel::Warning, "Usage: Auric.Count exe+<off> [...] (start counting) | Auric.Count calls exe+<func> [exe+<lo> exe+<hi>]"
                  " (count all its direct callees) | Auric.Count (list) | Auric.Count reset | Auric.Count off");
    }
    cc << "Count: " << g_countN << " functions";
}

// --- Auric.Watch: who writes this address? ----------------------------------------------------------
// A hardware data breakpoint (Dr0, write, 1/2/4/8 bytes) in every thread of the game. The CPU raises a
// single-step exception right after the writing instruction; a vectored handler stores the instruction
// address, the value and a short call chain (unwound through .pdata) in a fixed buffer, and the game
// continues. Nothing is logged inside the handler; Auric.Watch lists the hits. Threads created after the
// command do not get the breakpoint. play.py tells cdb to pass single-step exceptions on (sxd sse).
namespace {
constexpr int kWatchHits = 32;
constexpr int kWatchFrames = 10;
struct WatchHit
{
    uintptr_t rip = 0;
    uint64_t value = 0;
    DWORD tid = 0;
    uintptr_t frames[kWatchFrames] = {};
};
WatchHit g_watchHits[kWatchHits];
std::atomic<long> g_watchN{ 0 };
std::atomic<long long> g_watchTotal{ 0 };
uintptr_t g_watchAddr = 0;
int g_watchLen = 4;
PVOID g_watchVeh = nullptr;

void WatchUnwind(const CONTEXT& from, uintptr_t* frames)
{
    __try
    {
        CONTEXT ctx = from;
        for (int k = 0; k < kWatchFrames; ++k)
        {
            DWORD64 base = 0;
            PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(ctx.Rip, &base, nullptr);
            if (f == nullptr)
            {
                ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp); // leaf function: return address on top
                ctx.Rsp += 8;
            }
            else
            {
                PVOID handlerData = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, f, &ctx, &handlerData, &establisher, nullptr);
            }
            frames[k] = ctx.Rip;
            if (ctx.Rip == 0)
            {
                break;
            }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

LONG CALLBACK WatchVeh(EXCEPTION_POINTERS* ep)
{
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || (ep->ContextRecord->Dr6 & 1) == 0)
    {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    CONTEXT* c = ep->ContextRecord;
    c->Dr6 = 0;
    g_watchTotal.fetch_add(1, std::memory_order_relaxed);
    const long i = g_watchN.fetch_add(1, std::memory_order_relaxed);
    if (i < kWatchHits)
    {
        WatchHit& h = g_watchHits[i];
        h.rip = c->Rip;
        h.tid = GetCurrentThreadId();
        h.value = 0;
        SafeCopy(&h.value, g_watchAddr, g_watchLen);
        WatchUnwind(*c, h.frames);
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

// Sets (on) or clears Dr0 in every thread but the calling one; runs on its own thread so that the
// console thread is covered too.
DWORD WINAPI WatchApplyThread(LPVOID param)
{
    const bool on = param != nullptr;
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE)
    {
        return 0;
    }
    DWORD n = 0;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te))
    {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self)
        {
            continue;
        }
        HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
        if (t == nullptr)
        {
            continue;
        }
        if (SuspendThread(t) != static_cast<DWORD>(-1))
        {
            CONTEXT c{};
            c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(t, &c))
            {
                c.Dr7 &= ~(1ull | (0xFull << 16)); // L0 off, RW0/LEN0 cleared
                c.Dr0 = 0;
                if (on)
                {
                    const DWORD64 len = g_watchLen == 1 ? 0 : g_watchLen == 2 ? 1 : g_watchLen == 8 ? 2 : 3;
                    c.Dr0 = g_watchAddr;
                    c.Dr7 |= 1ull | (1ull << 16) | (len << 18); // L0, RW0 = 01 (write), LEN0
                }
                if (SetThreadContext(t, &c))
                {
                    ++n;
                }
            }
            ResumeThread(t);
        }
        CloseHandle(t);
    }
    CloseHandle(snap);
    return n;
}

DWORD WatchApply(bool on)
{
    HANDLE th = CreateThread(nullptr, 0, &WatchApplyThread, on ? reinterpret_cast<LPVOID>(1) : nullptr, 0, nullptr);
    if (th == nullptr)
    {
        return 0;
    }
    WaitForSingleObject(th, 10000);
    DWORD n = 0;
    GetExitCodeThread(th, &n);
    CloseHandle(th);
    return n;
}
} // namespace

// Auric.Watch 0x<addr> [1|2|4|8] | Auric.Watch (list hits) | Auric.Watch off
void WatchCommand(ConsoleContext& cc)
{
    InitImage();
    std::vector<std::string> args = Args(cc);
    if (!args.empty() && args[0] == "off")
    {
        const DWORD n = WatchApply(false);
        g_watchAddr = 0;
        KYBER_LOG(LogLevel::Info, "[Watch] off (" << n << " threads cleared)");
        cc << "Watch off";
        return;
    }
    if (!args.empty())
    {
        uintptr_t addr = 0;
        int len = 4;
        if (!ParseNum(args[0], addr) || addr < 0x10000)
        {
            KYBER_LOG(LogLevel::Warning, "Usage: Auric.Watch 0x<addr> [1|2|4|8] | Auric.Watch | Auric.Watch off");
            return;
        }
        if (args.size() >= 2)
        {
            len = std::atoi(args[1].c_str());
        }
        if ((len != 1 && len != 2 && len != 4 && len != 8) || (addr & (len - 1)) != 0)
        {
            KYBER_LOG(LogLevel::Warning, "[Watch] length 1/2/4/8 and the address aligned to it");
            return;
        }
        if (g_watchVeh == nullptr)
        {
            g_watchVeh = AddVectoredExceptionHandler(1, &WatchVeh);
        }
        for (WatchHit& h : g_watchHits)
        {
            h = WatchHit{};
        }
        g_watchN = 0;
        g_watchTotal = 0;
        g_watchAddr = addr;
        g_watchLen = len;
        const DWORD n = WatchApply(true);
        KYBER_LOG(LogLevel::Info, "[Watch] watching writes to " << Hex(addr) << " (" << len << " bytes) in " << n << " threads");
        cc << "Watch " << Hex(addr);
        return;
    }
    const long n = std::min<long>(g_watchN.load(), kWatchHits);
    KYBER_LOG(LogLevel::Info, "[Watch] " << Hex(g_watchAddr) << ": " << g_watchTotal.load() << " writes, first " << n << ":");
    for (long i = 0; i < n; ++i)
    {
        const WatchHit& h = g_watchHits[i];
        std::ostringstream line;
        line << "[Watch] #" << i << " tid " << h.tid << " value " << Hex(h.value) << " after "
             << (InImage(h.rip) ? ExeRel(h.rip) : Hex(h.rip)) << " <-";
        for (uintptr_t f : h.frames)
        {
            if (f == 0)
            {
                break;
            }
            line << " " << (InImage(f) ? ExeRel(f) : Hex(f));
        }
        KYBER_LOG(LogLevel::Info, line.str());
    }
    cc << "Watch: " << g_watchTotal.load() << " writes";
}

// --- dead bot slots in the AI manager ---------------------------------------------------------------
// The BattleAI manager keeps one 0x40 byte slot per AI (up to 64): +0 position, +0x10 box center, +0x20 its soldier or
// vehicle. Every AI frame exe+0x3a80b0(mask, slots) reads the entities of all slots in the mask. On Desert_13_MP
// (2026-12-22) slots kept vehicles that were gone (ServerVehicleEntity, vtable exe+0x20af050): dead slots lay on the last
// stretch of the flight path of the background flyby pf_xwing_tie_flyby_01 (X-wings and TIEs with AI, about 1.9 km off the
// map). Crash at exe+0x3a814b, calling through the overwritten vtable. The function skips empty slots, so a dead one is
// emptied here.
namespace
{
constexpr size_t MAX_AI_SLOTS = 64;
struct SlotSeen
{
    uintptr_t entity, vtable;
};
SlotSeen g_slotSeen[MAX_AI_SLOTS];

// In an executable section of the exe (.text and "ctr", before .rdata)?
bool InCode(uintptr_t a)
{
    return a >= g_imgLo + 0x1000 && a < g_imgLo + 0x1F24000;
}

long g_deadSlots = 0;

void UpdateBotSlotsHk(uint64_t mask, uint8_t* slots)
{
    static const auto trampoline = HookManager::Call(UpdateBotSlotsHk);
    for (size_t i = 0; i < MAX_AI_SLOTS && slots != nullptr; ++i)
    {
        if ((mask >> i & 1) == 0)
        {
            continue;
        }
        uint8_t* slot = slots + i * 0x40;
        uintptr_t entity = *reinterpret_cast<uintptr_t*>(slot + 0x20);
        if (entity == 0)
        {
            continue;
        }
        // Freed memory: first the allocator's list pointer (may point into the exe's data: a second crash), the rest 0xAA.
        // Or already reused by another object, which looks valid but is of another type (crash exe+0x62305d, 2026-12-23).
        uintptr_t vtable = 0, method = 0, components = 0;
        uint8_t counts[2] = {};
        // A type that other slots have too is fine: a new soldier or vehicle at the old address.
        bool reused = g_slotSeen[i].entity == entity && Rd(entity, vtable) && vtable != g_slotSeen[i].vtable;
        for (size_t k = 0; k < MAX_AI_SLOTS && reused; ++k)
        {
            reused = k == i || g_slotSeen[k].vtable != vtable;
        }
        if (!reused && Plausible(entity) && Rd(entity, vtable) && InImage(vtable) && Rd(vtable + 0xb8, method) && InCode(method)
            && Rd(entity + 0x38, components) && Rd(components + 9, counts) && (counts[0] != 0xAA || counts[1] != 0xAA))
        {
            g_slotSeen[i] = { entity, vtable };
            continue;
        }
        float pos[3] = {};
        memcpy(pos, slot, sizeof(pos));
        *reinterpret_cast<uintptr_t*>(slot + 0x20) = 0;
        if (++g_deadSlots <= 50)
        {
            const bool seen = g_slotSeen[i].entity == entity;
            KYBER_LOG(LogLevel::Warning, "[BotSlots] slot " << i << ": entity " << Hex(entity) << " is gone (vtable now " << Hex(vtable)
                      << ", was " << (seen ? ExeRel(g_slotSeen[i].vtable) : "never seen alive") << "), last at x=" << pos[0] << " y=" << pos[1]
                      << " z=" << pos[2] << "; slot emptied (#" << g_deadSlots << ")");
        }
    }
    trampoline(mask, slots);
}
} // namespace

void InstallInspectHooks()
{
    InitImage(); // UpdateBotSlotsHk needs the image range from the first call on
    HookManager::CreateHook(HOOK_OFFSET(0x1403A80B0), UpdateBotSlotsHk);
    HookManager::CreateHook(HOOK_OFFSET(0x14103FDF0), CustomizeSoldierEventHk);
    HookManager::CreateHook(HOOK_OFFSET(0x1403A1890), PreferredAreaInitHk);
    HookManager::CreateHook(HOOK_OFFSET(0x140A922F0), LastSpawnedHk);
}
} // namespace Kyber
