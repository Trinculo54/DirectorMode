// Director Mode: the free-roam gate and its passive trace. Owner: spine (SPEC.txt section 17). What it does: SPEC.txt
// section 9 and _scratch\director\gate\GATE.txt (parts 0-5), unchanged in substance: R1-R12 read on the tick through
// the guarded readers (hooks\memory.inc), re-resolved every tick; the decision in GATE part 2's order, where an
// untrusted read can never pass; one log line per chord press with every read; Trace=1's line per change.
//
// Threads: gate_start on the worker thread (before any hook is on); gate_read, gate_trace and gate_log_chord on the
// game thread (the tick) only; gate_decide is pure apart from gate_on().
#include "director.hpp"

#include <windows.h>

#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace dm {
namespace {

#include "hooks/memory.inc"
#include "hooks/sites.inc"

// ---- the reads' addresses (GATE.txt part 0) -------------------------------------------------------------------------

constexpr uintptr_t VA_BLOCK      = 0x142CF73F0; // R3: the pause-entry block counter, i32 in .data (R3a-R3d)
constexpr uintptr_t VA_GC_PTR     = 0x1434B3678; // R4: the game-control lock (R4a-R4f)
constexpr uintptr_t VA_CFORZA_PTR = 0x1434ABA60; // R1: CForza* (R1a)
constexpr uintptr_t VT_CFORZA     = 0x142C47AE0;
constexpr uintptr_t VT_GM         = 0x142C5F8C8; // CGameManager (CForza+0x48, R1b)
constexpr uintptr_t VT_SIM        = 0x142C5FAE0; // ForzaSimulation (gm+0x98, R1d)
constexpr uintptr_t VT_UICTX      = 0x142CCAE20; // R5: EntityModel::UIContextModule (+0x60 the event context)
constexpr uintptr_t VA_INPUT_MGR  = 0x14365D7C8; // R6: CControllerManager* (R6a)
constexpr uintptr_t VT_INPUT_MGR  = 0x142E7A2E8;
constexpr uintptr_t VA_WATCH_PTR  = 0x1434D58C8; // R7: CWatchReplayComponent* (R7a)
constexpr uintptr_t VT_WATCH      = 0x142D38890;
constexpr uintptr_t VA_RM_PTR     = 0x14367C6C8; // R7: Replay::CReplayManager* (R7f), its stream map at +0x1A8 (R7c)
constexpr uintptr_t VT_RM         = 0x142EC43B8;
constexpr uintptr_t VA_RC_PTR     = 0x1434D5700; // R8: CRecordReplayComponent* (R8a)
constexpr uintptr_t VT_RC         = 0x142D37B00;
constexpr uintptr_t VT_SPLITVIEW  = 0x142C66188; // R9: view 0's classes
constexpr uintptr_t VT_SIMVIEW    = 0x142E6F570;
constexpr uintptr_t VT_FMULTICAM  = 0x142C6C840; // ForzaMultiCam (view+0x40, R9b)
constexpr uintptr_t VT_CMULTICAM  = 0x142E70080; // CMultiCam
constexpr uintptr_t VT_CAMPHOTO   = 0x142C6C578; // Camera::CCamPhotoMode
constexpr uintptr_t VT_CINEMATIC  = 0x142F3BAD0; // Cinematics::CinematicGameCamera
constexpr uintptr_t VT_FORZACAR   = 0x142C5CB80; // R10: ForzaCar (view+0x20, R10a)
constexpr uintptr_t VT_DYN_A      = 0x142EB4BB8; // CCarDynamics (D14-D16)
constexpr uintptr_t VT_DYN_B      = 0x142EB5E18; // its reference-counted form (D17-D19)
constexpr uintptr_t VA_TRACK_PTR  = 0x14365AD70; // R11: the track object, id at +0x8 (R11a, R11b)

// R6's owners (SPEC 9.1): the bits GateReads::owners carries per controller.
constexpr uint32_t kOwnerOurs    = 0xC7A24E5B; // Director Mode's own: left out
constexpr uint32_t kOwnerCarCtl  = 0x8D4D37FF; // PlayerCarControl: bit 1
constexpr uint32_t kOwnerWrapper = 0x6109A895; // PlayerCarControlWrapper: bit 2
constexpr uint32_t kOwnerCamera  = 0x8E6C3AE8; // CMultiCam (free and photo-mode cameras): bit 4
                                               // any other owner but the base entry's 0: bit 8

constexpr uint32_t kAllReads = GR_BLOCK | GR_LOCK | GR_GM | GR_RENDER | GR_CTX | GR_STACKS | GR_VIEWER | GR_STREAM |
                               GR_REC | GR_VIEW | GR_CAM | GR_CAR | GR_TRACK;

const char* const kRender[13] = {"Hidden",   "PreRace",      "ThreeTwoOne",   "Race",     "RaceWithCollidables",
                                 "PostRace", "Replay",       "PhotoMode",     "FrontEnd", "Splitscreen",
                                 "AutovistaLite", "CarMeet", "PlayerLOD0"};
const char* const kCtx[5] = {"MultiplayerEvent", "SingleplayerEvent", "SingleplayerFreeroam", "MultiplayerFreeroam",
                             "MultiplayerFreeroamRoadTrip"};

const char* const kNames[REFUSE_COUNT] = {"open",      "off",      "online",     "paused",   "photo mode", "replay",
                                          "rewind",    "loading",  "car meet",   "event",    "cutscene",   "busy",
                                          "not ready", "other world", "unknown", "no HUD layer", "still putting back",
                                          "stopped after a fault"};

// ---- the game's exe on disk (0.1.5) -------------------------------------------------------------------------------------
// Another mod hooking a function a row checks puts a jump over its first bytes in memory (CCBR 1.0.0 over R10b's
// getter, which kept Director Mode off), and the platform chains the hooks, so that's fine, but memory no longer says
// which build this is. Where memory differs, the row is checked against the exe on disk, as the platform checks its
// hooks (it refuses to hook code that differs from the disk, so a mod that patches the game by itself is still caught
// there). Without the exe, a jump out of the game followed by the expected bytes is taken as another mod's hook
// (site_hooked_jump). As WreckingBall 1.3.2.
constexpr uint32_t kExeSizeOfImage = 0x3A18000;
constexpr uint32_t kExeTimeStamp   = 0x565501ED; // 24 Nov 2015
HANDLE g_exe = INVALID_HANDLE_VALUE;
bool g_exe_tried;
IMAGE_SECTION_HEADER g_exe_secs[32];
unsigned g_exe_nsec;

bool open_exe_at(const wchar_t* dir) {
    if (!dir || !*dir) return false;
    wchar_t path[MAX_PATH + 64];
    std::swprintf(path, sizeof path / sizeof path[0], L"%ls\\forza_durango_release_final.exe", dir);
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    static char head[0x1000];
    DWORD got       = 0;
    const bool read = ReadFile(f, head, sizeof head, &got, nullptr) && got == sizeof head;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(head);
    const auto* nt  = read && dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0 && dos->e_lfanew < 0x800
                          ? reinterpret_cast<const IMAGE_NT_HEADERS64*>(head + dos->e_lfanew)
                          : nullptr;
    if (nt && nt->Signature == IMAGE_NT_SIGNATURE && nt->OptionalHeader.SizeOfImage == kExeSizeOfImage &&
        nt->OptionalHeader.ImageBase == kGameBase && nt->FileHeader.TimeDateStamp == kExeTimeStamp) {
        const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
        const unsigned n                = nt->FileHeader.NumberOfSections;
        if (n <= sizeof g_exe_secs / sizeof g_exe_secs[0] && reinterpret_cast<const char*>(sec + n) <= head + sizeof head) {
            std::memcpy(g_exe_secs, sec, n * sizeof *sec);
            g_exe_nsec = n;
            g_exe      = f;
            return true;
        }
    }
    CloseHandle(f);
    return false;
}
bool exe_open() {
    if (!g_exe_tried) {
        g_exe_tried    = true;
        PlatformOps* p = platform_ops();
        if (!(p && (open_exe_at(p->game_dir()) || open_exe_at(p->azimuth_dir()))))
            log_own("Director Mode's checks can't read the game's exe in the game folder, so code another mod has "
                    "hooked is told by its jump.");
    }
    return g_exe != INVALID_HANDLE_VALUE;
}
// A SiteReadFn over the exe on disk: the bytes at `p` (an address in the image at 0x140000000) as the file has them.
bool disk_read(const void* p, void* out, std::size_t n) {
    if (!exe_open()) return false;
    const uintptr_t va = reinterpret_cast<uintptr_t>(p);
    if (va < kGameBase) return false;
    const uint64_t rva = va - kGameBase;
    for (unsigned i = 0; i < g_exe_nsec; ++i) {
        const IMAGE_SECTION_HEADER& s = g_exe_secs[i];
        if (rva < s.VirtualAddress || rva + n > static_cast<uint64_t>(s.VirtualAddress) + s.SizeOfRawData) continue;
        const uint64_t off = s.PointerToRawData + (rva - s.VirtualAddress);
        OVERLAPPED ov{};
        ov.Offset     = static_cast<DWORD>(off);
        ov.OffsetHigh = static_cast<DWORD>(off >> 32);
        DWORD got     = 0;
        return ReadFile(g_exe, out, static_cast<DWORD>(n), &got, &ov) && got == n;
    }
    return false;
}
// Row r where memory differs: how it matched elsewhere, for the log, or nullptr. Another mod's hook changes code or a
// vtable slot, never a class name, so a class-name row that differs in memory is a real difference (1.0: before, the
// disk would also have vouched for the class names a relocated mapping failed).
const char* matched_elsewhere(const SiteRow& r) {
    if (r.kind == SK_RTTI) return nullptr;
    if (exe_open()) return site_match(r, disk_read, nullptr, 0) ? "the game's exe on disk matches" : nullptr;
    return site_match_hooked(r, site_read_guarded) ? "it starts with a jump out of the game, as a hook does" : nullptr;
}

// ---- state ------------------------------------------------------------------------------------------------------------

bool g_on;            // gate_start passed
bool g_sv_ok[SV_COUNT];
// Game thread only:
GateReads g_cache;    // this tick's reads (gate_read is asked by read_world, the session and the trace)
bool g_cache_ok;
bool g_startup_said;
// The car's last read, for "steady" (R10).
void* g_last_car;
void* g_last_dyn;
V3 g_last_pos;
uint64_t g_last_pos_ms;
double g_car_mps; // the last read's |velocity|, for the chord line
// What the last read said in words, for the trace and the chord line.
char g_stack_text[160];
char g_view_cls[64], g_cam_cls[96];

// ---- small helpers -----------------------------------------------------------------------------------------------------

struct InputEntry {
    uint32_t owner, mask;
};
struct InputDeque {
    void* proxy;
    void** map;
    uint64_t mapsize, off, size;
};
// One controller's stack (CamProbe mod_input.inc 398-529): false if it can't be read.
bool read_stack(void* ctrl, InputEntry* e, int& n) {
    n = 0;
    InputDeque h{};
    if (!rd_at(ctrl, 0x38, h)) return false;
    void* cont = nullptr;
    if (!rd(h.proxy, cont) || cont != static_cast<char*>(ctrl) + 0x38) return false;
    if (!h.map || h.mapsize < 1 || h.mapsize > 4096 || (h.mapsize & (h.mapsize - 1)) || h.size > 16) return false;
    for (uint64_t k = 0; k < h.size; ++k) {
        const uint64_t pos   = h.off + k;
        const uint64_t block = (pos >> 1) & (h.mapsize - 1);
        void* bp             = nullptr;
        if (!rd(h.map + block, bp) || !bp) return false;
        if (!rd(static_cast<char*>(bp) + (pos & 1) * sizeof(InputEntry), e[k])) return false;
    }
    n = static_cast<int>(h.size);
    return true;
}
const char* owner_word(uint32_t o) {
    return o == kOwnerCarCtl ? "car control" : o == kOwnerWrapper ? "car control wrapper" : o == kOwnerCamera ? "camera" : "owner";
}

// The state of stream `id` in the replay manager's stream map (CamProbe mod_timeworld.inc tw_stream_state): 1
// stopped, 2 recording, 3 playing; 0 not in the map; -1 the map couldn't be read.
int stream_state(void* rm, uint32_t id) {
    void* head = nullptr;
    void* node = nullptr;
    if (!ptr_at(rm, 0x1A8, head) || !ptr_at(head, 0x8, node)) return -1;
    void* res = head;
    for (int i = 0;; ++i) {
        if (i == 64) return -1;
        uint8_t nil = 1;
        if (!rd_at(node, 0x19, nil)) return -1;
        if (nil) break;
        uint32_t key = 0;
        void* next   = nullptr;
        if (!rd_at(node, 0x20, key)) return -1;
        if (key < id) {
            if (!ptr_at(node, 0x10, next)) return -1;
        } else {
            res = node;
            if (!ptr_at(node, 0x0, next)) return -1;
        }
        node = next;
    }
    if (res == head) return 0;
    uint32_t key  = 0;
    int32_t state = 0;
    if (!rd_at(res, 0x20, key) || !rd_at(res, 0x30, state)) return -1;
    return key == id ? state : 0;
}

// Class names by vtable, cached (the trace and the chord line).
struct ClsCache {
    const void* vt;
    char name[96];
};
ClsCache g_cls[32];
int g_cls_n;
const char* cls_of(const void* vt) {
    if (!vt) return "none";
    for (int i = 0; i < g_cls_n; ++i)
        if (g_cls[i].vt == vt) return g_cls[i].name;
    ClsCache& c = g_cls[g_cls_n < 32 ? g_cls_n++ : 31];
    c.vt        = vt;
    class_name_of_vt(vt, c.name, sizeof c.name);
    return c.name;
}

unsigned long long P(const void* p) { return static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(p)); }
bool T(const GateReads& r, uint32_t bit) { return (r.trusted & bit) != 0; }
bool render_ok(int32_t m) { return m == 3 || m == 4 || m == 6; }
const char* render_name(int32_t m) { return m >= 0 && m <= 12 ? kRender[m] : "?"; }
const char* ctx_name(uint32_t c) { return c <= 4 ? kCtx[c] : "?"; }
uint32_t all_owners(const GateReads& r) {
    uint32_t o = 0;
    for (uint32_t b : r.owners) o |= b;
    return o;
}

// "pause-entry block 0", or "pause-entry block unknown".
struct Line {
    char s[1400];
    std::size_t n;
};
DM_PRINTF(2, 3) void add(Line& l, const char* fmt, ...) {
    if (l.n >= sizeof l.s - 1) return;
    va_list ap;
    va_start(ap, fmt);
    const int k = std::vsnprintf(l.s + l.n, sizeof l.s - l.n, fmt, ap);
    va_end(ap);
    if (k > 0) l.n = l.n + static_cast<std::size_t>(k) < sizeof l.s ? l.n + static_cast<std::size_t>(k) : sizeof l.s - 1;
}

// ---- the trace's state ------------------------------------------------------------------------------------------------

struct TraceVals {
    bool have;
    bool block_t;
    int32_t block;
    bool lock_t;
    void* owner;
    uint32_t count;
    bool ctx_t;
    uint32_t ctx;
    void* ctx_module;
    bool render_t;
    int32_t render;
    bool rec_t;
    uint32_t rec_mode, rec_gen;
    bool viewer_t, viewer;
    int32_t stream;
    bool gm_t;
    uint8_t paused, stop, run, ready, skip;
    char stacks[160];
    char view[64], cam[96];
    void* car;
    bool car_sane;
    uint32_t track;
    bool track_t;
};
TraceVals g_tr;
uint64_t g_tr_sec;     // the second the trace's lines are counted in
int g_tr_lines;        // lines this second
int g_tr_dropped;      // and the ones not shown

DM_PRINTF(1, 2) void trace_line(const char* fmt, ...) {
    const uint64_t sec = now_ms() / 1000;
    if (sec != g_tr_sec) {
        if (g_tr_dropped) log_own("gate trace: %d more changes in the last second, not shown.", g_tr_dropped);
        g_tr_sec     = sec;
        g_tr_lines   = 0;
        g_tr_dropped = 0;
    }
    if (g_tr_lines >= 20) {
        ++g_tr_dropped;
        return;
    }
    ++g_tr_lines;
    char line[600];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    log_own("%s", line);
}

const char* tracks_name(uint32_t t) { return t == kTrackMainland ? "mainland" : t == kTrackStorm ? "Storm Island" : "another world"; }

} // namespace

// ---- start-up ----------------------------------------------------------------------------------------------------------

bool gate_start() {
    g_on = false;
    PlatformOps* p = platform_ops();
    if (!p) return false;
    g_base = reinterpret_cast<char*>(p->game_base());
    if (!g_base) return false;
    for (bool& b : g_sv_ok) b = true;
    int codes = 0, refs = 0, names = 0, codes_ok = 0, refs_ok = 0, names_ok = 0, elsewhere = 0;
    bool gate_said = false;
    for (int i = 0; i < kSiteCount; ++i) {
        const SiteRow& r = kSites[i];
        int& total       = r.kind == SK_REF ? refs : r.kind == SK_RTTI ? names : codes;
        int& good        = r.kind == SK_REF ? refs_ok : r.kind == SK_RTTI ? names_ok : codes_ok;
        ++total;
        char got[200];
        if (site_match(r, site_read_guarded, got, sizeof got, base_delta())) {
            ++good;
            continue;
        }
        if (const char* how = matched_elsewhere(r)) {
            ++good;
            ++elsewhere;
            log_line("Director Mode's check %s: %s at 0x%llX is changed in memory (found %s), most likely by another "
                     "mod's hook; %s, so it counts as matching.",
                     r.id, r.what, static_cast<unsigned long long>(r.va), got[0] ? got : "something else", how);
            continue;
        }
        g_sv_ok[r.serves] = false;
        if (r.serves == SV_GATE) {
            if (!gate_said)
                log_line("Director Mode is off: the free-roam check doesn't match this game (%s at game+0x%llX).", r.what,
                         static_cast<unsigned long long>(r.va - kGameBase));
            gate_said = true;
            log_own("Director Mode's check %s (%s at 0x%llX) found %s.", r.id, r.what,
                    static_cast<unsigned long long>(r.va), got[0] ? got : "something else");
        } else
            log_line("Director Mode's check %s: %s at 0x%llX doesn't match the game (found %s); that turns off %s.", r.id,
                     r.what, static_cast<unsigned long long>(r.va), got[0] ? got : "something else",
                     site_serves_text(r.serves));
    }
    bool fatal = false;
    for (int s = 0; s < SV_COUNT; ++s) fatal = fatal || (!g_sv_ok[s] && site_fatal(s));
    if (codes_ok == codes && refs_ok == refs && names_ok == names && elsewhere)
        log_line("Director Mode's checks: %d code sites, %d references and %d class names match the game (%d of them "
                 "changed in memory by another mod).",
                 codes, refs, names, elsewhere);
    else if (codes_ok == codes && refs_ok == refs && names_ok == names)
        log_line("Director Mode's checks: %d code sites, %d references and %d class names match the game.", codes, refs,
                 names);
    else
        log_line("Director Mode's checks: %d of %d code sites, %d of %d references and %d of %d class names match the "
                 "game; the lines above say what that turns off.",
                 codes_ok, codes, refs_ok, refs, names_ok, names);
    g_on = !fatal;
    if (fatal && !gate_said)
        log_line("Director Mode is off: a part it can't do without doesn't match this game (the lines above say which).");
    return g_on;
}

bool gate_on() { return g_on; }

bool gate_site_check(int i) {
    if (i < 0 || i >= kSiteCount) return false;
    return site_match(kSites[i], site_read_guarded, nullptr, 0, base_delta()) || matched_elsewhere(kSites[i]) != nullptr;
}

void gate_disk_done() {
    if (g_exe != INVALID_HANDLE_VALUE) CloseHandle(g_exe);
    g_exe       = INVALID_HANDLE_VALUE;
    g_exe_tried = true; // later checks (none expected) fall back to the jump test
}

// ---- the reads ------------------------------------------------------------------------------------------------------------

bool gate_read(GateReads& r) {
    if (!g_base) {
        r = GateReads{};
        return false;
    }
    const uint64_t tick = ticks();
    if (g_cache_ok && tick && g_cache.tick == tick) {
        r = g_cache;
        return r.trusted != 0;
    }
    r       = GateReads{};
    r.tick  = tick;
    // R12: online play (the platform says it, API 9).
    if (PlatformOps* p = platform_ops()) r.online = p->api_version() >= 9 && p->playing_online();
    // R3: the pause-entry block, in the exe's own .data.
    int32_t block = 0;
    if (rd(VA<void>(VA_BLOCK), block) && block >= -16 && block <= 64) {
        r.block = block;
        r.trusted |= GR_BLOCK;
    }
    // R4: the game-control lock, a never-freed object.
    void* gc = nullptr;
    if (ptr_at(VA<void>(VA_GC_PTR), 0, gc)) {
        void* owner    = nullptr;
        uint32_t count = 0;
        if (rd_at(gc, 0x0, owner) && rd_at(gc, 0x8, count)) {
            r.gc_owner = owner;
            r.gc_count = count;
            r.trusted |= GR_LOCK;
        }
    }
    // R1: the game manager and its flags.
    void* p = nullptr;
    if (ptr_at(VA<void>(VA_CFORZA_PTR), 0, p) && vtable_is(p, VT_CFORZA)) {
        r.forza = p;
        if (ptr_at(r.forza, 0x48, p) && vtable_is(p, VT_GM) && read_ok(static_cast<char*>(p) + 0x28, r.gm_flags, 16) &&
            rd_at(p, 0x48, r.speed) && rd_at(p, 0x40, r.clock)) {
            r.gm = p;
            r.trusted |= GR_GM;
        }
    }
    // R2: the simulation and its render mode.
    if (r.gm && ptr_at(r.gm, 0x98, p) && vtable_is(p, VT_SIM)) {
        r.sim = p;
        int32_t m = -1;
        if (rd_at(r.sim, 0x3CC, m) && m >= 0 && m <= 12) {
            r.render = ops_render_under(r.sim, m); // 0.3.5: not Director Mode's own 7 (the full-detail car)
            r.trusted |= GR_RENDER;
        }
    }
    // R5: the event context, by the module walk.
    {
        const uintptr_t vts[1] = {VT_UICTX};
        void* mods[1]          = {};
        uint32_t c             = 99;
        if (find_modules(vts, 1, mods) && mods[0] && rd_at(mods[0], 0x60, c) && c <= 4) {
            r.ctx_module = mods[0];
            r.ctx        = c;
            r.trusted |= GR_CTX;
        }
    }
    // R6: the controllers' input-context stacks.
    g_stack_text[0] = 0;
    {
        void* mgr = nullptr;
        if (ptr_at(VA<void>(VA_INPUT_MGR), 0, mgr) && vtable_is(mgr, VT_INPUT_MGR)) {
            bool all = true;
            Line t{};
            for (int c = 0; c < 8; ++c) {
                InputEntry e[16];
                int n = 0;
                if (!read_stack(static_cast<char*>(mgr) + 0x10 + c * 0x1300, e, n)) {
                    all = false;
                    continue;
                }
                uint32_t bits = 0;
                Line one{};
                for (int k = 0; k < n; ++k) {
                    const uint32_t o = e[k].owner;
                    if (o == kOwnerOurs) {
                        add(one, "[Director Mode]");
                        continue;
                    }
                    if (o == 0) {
                        add(one, "[base]");
                        continue;
                    }
                    bits |= o == kOwnerCarCtl ? 1u : o == kOwnerWrapper ? 2u : o == kOwnerCamera ? 4u : 8u;
                    add(one, "[%s %08X: %X]", owner_word(o), o, e[k].mask);
                }
                r.owners[c] = bits;
                if (c == 0) add(t, "%s", one.s);
                else if (std::strcmp(one.s, t.s) != 0 && !std::strstr(t.s, " (c")) add(t, " (c%d: %s)", c, one.s);
            }
            if (all) r.trusted |= GR_STACKS;
            std::snprintf(g_stack_text, sizeof g_stack_text, "%s", t.s);
        }
    }
    // R8: the replay recorder: its mode and the main stream's id.
    if (ptr_at(VA<void>(VA_RC_PTR), 0, p) && vtable_is(p, VT_RC)) {
        uint32_t mode = 9, gen = 0;
        if (rd_at(p, 0x10, mode) && rd_at(p, 0x14, gen) && mode <= 1) {
            r.rc       = p;
            r.rec_mode = mode;
            r.rec_gen  = gen;
            r.trusted |= GR_REC;
        }
    }
    // R7: the replay viewer, and the main stream's state.
    {
        void* watch = nullptr;
        if (rd(VA<void>(VA_WATCH_PTR), watch)) {
            uint32_t id = 0;
            if (!watch) {
                r.viewer = false;
                r.trusted |= GR_VIEWER;
            } else if (vtable_is(watch, VT_WATCH) && rd_at(watch, 0x40, id)) {
                r.viewer = id != 0;
                r.trusted |= GR_VIEWER;
            }
        }
        void* rm = nullptr;
        if (r.rc && ptr_at(VA<void>(VA_RM_PTR), 0, rm) && vtable_is(rm, VT_RM)) {
            const int s = stream_state(rm, r.rec_gen);
            if (s >= 0) {
                r.stream_state = s;
                r.trusted |= GR_STREAM;
            }
        }
    }
    // R9: view 0, its camera director and the active camera.
    g_view_cls[0] = g_cam_cls[0] = 0;
    if (r.sim) {
        void* vb = nullptr;
        void* ve = nullptr;
        if (rd_at(r.sim, 0x2D0, vb) && rd_at(r.sim, 0x2D8, ve)) {
            bool ok = true;
            if (vb && ve > vb) {
                void* v0 = nullptr;
                ok       = rd(vb, v0);
                r.view0  = v0;
            }
            if (ok) {
                r.trusted |= GR_VIEW;
                if (r.view0) {
                    r.view0_vt = const_cast<void*>(vtable_of(r.view0));
                    std::snprintf(g_view_cls, sizeof g_view_cls, "%s", cls_of(r.view0_vt));
                    void* mc = nullptr;
                    if (ptr_at(r.view0, 0x40, mc) && (vtable_is(mc, VT_FMULTICAM) || vtable_is(mc, VT_CMULTICAM))) {
                        void* c0 = nullptr;
                        if (vtable_is(r.view0, VT_SIMVIEW) || (rd_at(r.view0, 0xC0, c0) && c0 == mc)) r.mc = mc;
                    }
                    void* cam = nullptr;
                    if (r.mc && rd_at(r.mc, 0x208, cam)) {
                        r.cam    = cam;
                        r.cam_vt = cam ? const_cast<void*>(vtable_of(cam)) : nullptr;
                        if (!cam || r.cam_vt) r.trusted |= GR_CAM;
                        std::snprintf(g_cam_cls, sizeof g_cam_cls, "%s", cam ? cls_of(r.cam_vt) : "none");
                    } else if (!r.mc)
                        r.trusted |= GR_CAM; // no camera director: LOADING says why
                }
            }
        }
    }
    // R10: the player's car.
    if (T(r, GR_VIEW)) {
        bool ok   = true;
        void* car = nullptr;
        if (r.view0 && ptr_at(r.view0, 0x20, car) && vtable_is(car, VT_FORZACAR)) {
            r.car       = car;
            int32_t kind = -1;
            void* dyn   = nullptr;
            ok          = rd_at(car, 0x4D08, kind);
            r.car_kind  = kind;
            if (ok && ptr_at(car, 0x4C08, dyn) && (vtable_is(dyn, VT_DYN_A) || vtable_is(dyn, VT_DYN_B))) {
                r.dyn       = dyn;
                float pos[4] = {}, vel[4] = {};
                if (read_ok(static_cast<char*>(dyn) - 0x390, pos, sizeof pos) &&
                    read_ok(static_cast<char*>(dyn) - 0x350, vel, sizeof vel)) {
                    r.car_pos = V3{pos[0], pos[1], pos[2]};
                    const V3 v{vel[0], vel[1], vel[2]};
                    const bool fin = finite3(r.car_pos) && finite3(v);
                    const bool in  = fin && std::fabs(r.car_pos.x) < 20000 && std::fabs(r.car_pos.z) < 20000 &&
                                    r.car_pos.y > -1000 && r.car_pos.y < 5000;
                    const uint64_t ms = now_ms();
                    const double dt   = g_last_pos_ms && ms > g_last_pos_ms ? (ms - g_last_pos_ms) / 1000.0 : 0;
                    const bool steady = in && g_last_car == car && g_last_dyn == dyn && g_last_pos_ms &&
                                        len(r.car_pos - g_last_pos) <= len(v) * dt + 1.0;
                    r.car_sane = steady;
                    g_car_mps  = fin ? len(v) : 0;
                    g_last_pos = r.car_pos;
                    g_last_pos_ms = ms;
                }
            }
        } else if (r.view0 && !ptr_at(r.view0, 0x20, car)) ok = true; // no car: NOT_READY says why
        g_last_car = r.car;
        g_last_dyn = r.dyn;
        if (!r.dyn) g_last_pos_ms = 0;
        if (ok) r.trusted |= GR_CAR;
    }
    // R11: the track.
    void* trk = nullptr;
    uint32_t id = 0;
    if (ptr_at(VA<void>(VA_TRACK_PTR), 0, trk) && rd_at(trk, 0x8, id)) {
        r.track = id;
        r.trusted |= GR_TRACK;
    }

    g_cache    = r;
    g_cache_ok = true;
    if (!g_startup_said) {
        g_startup_said = true;
        Line l{};
        add(l, "Director Mode's gate: start-up values: pause-entry block ");
        if (T(r, GR_BLOCK)) add(l, "%d", r.block);
        else add(l, "unknown");
        add(l, ", game control %s", !T(r, GR_LOCK) ? "unknown" : r.gc_owner ? "held" : "free");
        if (T(r, GR_CTX)) add(l, ", event context %u (%s)", r.ctx, ctx_name(r.ctx));
        else add(l, ", event context unknown");
        add(l, ", replay mode %s.", !T(r, GR_REC) ? "unknown" : r.rec_mode ? "memory" : "files");
        log_line("%s", l.s);
    }
    return r.trusted != 0;
}

// ---- the decision (GATE part 2: first match wins, best message first) -------------------------------------------------

Refusal gate_decide(const GateReads& r) {
    if (!g_on) return REFUSE_OFF;
    if (r.online) return REFUSE_ONLINE;
    if (!T(r, GR_GM)) return REFUSE_NOT_READY;
    const uint8_t* f = r.gm_flags; // [0] paused, [1] stop-sim, [3] update on, [4] ready, [15] skipped
    if (!f[3] || f[15] || !f[4]) return REFUSE_LOADING;
    if (f[0]) {
        if (T(r, GR_CAM) && r.cam_vt == VA<void>(VT_CAMPHOTO)) return REFUSE_PHOTO;
        if (T(r, GR_VIEWER) && r.viewer) return REFUSE_REPLAY;
        return REFUSE_PAUSED;
    }
    const uint32_t owners = all_owners(r);
    if ((T(r, GR_CAM) && r.cam_vt == VA<void>(VT_CAMPHOTO)) || (T(r, GR_RENDER) && r.render == 7) ||
        (T(r, GR_STACKS) && (owners & 4u)))
        return REFUSE_PHOTO;
    if (T(r, GR_VIEWER) && r.viewer) return REFUSE_REPLAY;
    if (r.speed < 0 || (T(r, GR_STREAM) && r.stream_state == 3)) return REFUSE_REWIND;
    if (T(r, GR_RENDER) && r.render == 11) return REFUSE_CAR_MEET;
    if (T(r, GR_CTX) && (r.ctx == 0 || r.ctx == 3 || r.ctx == 4)) return REFUSE_ONLINE;
    if ((T(r, GR_CTX) && r.ctx == 1) || (T(r, GR_REC) && r.rec_mode == 0)) return REFUSE_EVENT;
    if (T(r, GR_CAM) && r.cam_vt && r.cam_vt == VA<void>(VT_CINEMATIC)) return REFUSE_CUTSCENE;
    if (T(r, GR_VIEW) && (!r.view0 || !r.mc || !r.cam)) return REFUSE_LOADING;
    if ((T(r, GR_LOCK) && r.gc_owner) || (T(r, GR_BLOCK) && r.block > 0) || (T(r, GR_STACKS) && (owners & 3u)) ||
        (T(r, GR_RENDER) && !render_ok(r.render)))
        return REFUSE_BUSY;
    if (T(r, GR_VIEW) && r.view0_vt != VA<void>(VT_SPLITVIEW)) return REFUSE_BUSY; // events may use MultiCamView: U7
    if (T(r, GR_CAR) && (!r.car || r.car_kind != 0 || !r.dyn || !r.car_sane)) return REFUSE_NOT_READY;
    if (T(r, GR_TRACK) && r.track != kTrackMainland && r.track != kTrackStorm) return REFUSE_OTHER_WORLD;
    if ((r.trusted & kAllReads) != kAllReads) return REFUSE_UNKNOWN;
    return REFUSE_NONE;
}

const char* refusal_name(Refusal v) { return v >= 0 && v < REFUSE_COUNT ? kNames[v] : "?"; }

// ---- the chord's line (SPEC 9.4) -------------------------------------------------------------------------------------

void gate_log_chord(const GateReads& r, Refusal v, const char* source) {
    Line l{};
    add(l, "Director Mode's gate (%s): ", source ? source : "chord");
    if (T(r, GR_GM))
        add(l, "paused %u (stop-sim %u, update on %u, ready %u, skipped %u), speed %.2f; ", r.gm_flags[0], r.gm_flags[1],
            r.gm_flags[3], r.gm_flags[4], r.gm_flags[15], r.speed);
    else add(l, "no game manager; ");
    if (T(r, GR_BLOCK)) add(l, "block %d; ", r.block);
    else add(l, "block unknown; ");
    if (!T(r, GR_LOCK)) add(l, "game control unknown; ");
    else if (r.gc_owner) add(l, "game control held (owner 0x%llX, count %u); ", P(r.gc_owner), r.gc_count);
    else add(l, "game control free; ");
    if (T(r, GR_CTX)) add(l, "context %u; ", r.ctx);
    else add(l, "context unknown; ");
    if (T(r, GR_RENDER)) add(l, "render %d (%s); ", r.render, render_name(r.render));
    else add(l, "render unknown; ");
    add(l, "replay %s", !T(r, GR_REC) ? "unknown" : r.rec_mode ? "memory" : "files");
    if (T(r, GR_STREAM))
        add(l, ", stream %u %s", r.rec_gen,
            r.stream_state == 2 ? "recording" : r.stream_state == 3 ? "playing" : r.stream_state == 1 ? "stopped" : "not found");
    add(l, ", viewer %s; ", !T(r, GR_VIEWER) ? "unknown" : r.viewer ? "open" : "closed");
    if (!T(r, GR_STACKS)) add(l, "stacks unknown; ");
    else if (!all_owners(r)) add(l, "stacks clean; ");
    else add(l, "stacks %s; ", g_stack_text);
    if (!T(r, GR_VIEW)) add(l, "view 0 unknown; ");
    else if (!r.view0) add(l, "no view 0; ");
    else add(l, "view 0 %s, camera %s; ", g_view_cls[0] ? g_view_cls : "?", g_cam_cls[0] ? g_cam_cls : "none");
    if (!T(r, GR_CAR)) add(l, "car unknown; ");
    else if (!r.car) add(l, "no car; ");
    else
        add(l, "car 0x%llX kind %d at (%.1f, %.1f, %.1f), %.1f m/s, %s; ", P(r.car), r.car_kind, r.car_pos.x, r.car_pos.y,
            r.car_pos.z, g_car_mps, r.car_sane ? "steady" : "not steady");
    if (T(r, GR_TRACK)) add(l, "track %u. ", r.track);
    else add(l, "track unknown. ");
    if (v == REFUSE_NONE) add(l, "Verdict: open.");
    else {
        add(l, "Verdict: refuse, %s", refusal_name(v));
        // Every other read that would also refuse, so a wrong verdict can be traced.
        Line also{};
        if (T(r, GR_LOCK) && r.gc_owner && v != REFUSE_BUSY) add(also, "%sgame control held", also.n ? ", " : "");
        if (T(r, GR_BLOCK) && r.block > 0 && v != REFUSE_BUSY) add(also, "%spause-entry block %d", also.n ? ", " : "", r.block);
        if (T(r, GR_RENDER) && !render_ok(r.render) && v != REFUSE_CAR_MEET && v != REFUSE_BUSY && v != REFUSE_PHOTO)
            add(also, "%srender mode %d", also.n ? ", " : "", r.render);
        if (T(r, GR_CTX) && r.ctx != 2 && v != REFUSE_EVENT && v != REFUSE_ONLINE) add(also, "%scontext %u", also.n ? ", " : "", r.ctx);
        const uint32_t untrusted = kAllReads & ~r.trusted;
        if (untrusted && v != REFUSE_UNKNOWN) add(also, "%s%s unreadable", also.n ? ", " : "", "some reads");
        if (v == REFUSE_UNKNOWN) add(l, " (reads not trusted: bits 0x%X)", untrusted);
        else if (also.n) add(l, " (also %s)", also.s);
        char shown[160];
        if (ui_refusal_text(v, shown, sizeof shown)) add(l, ". Shown: '%s'", shown);
        else add(l, ". Shown: nothing (logged only).");
    }
    log_line("%s", l.s);
}

// ---- the passive trace (SPEC 9.5; GATE part 5's lines) -----------------------------------------------------------------

void gate_trace(const GateReads& r) {
    TraceVals n{};
    n.have      = true;
    n.block_t   = T(r, GR_BLOCK);
    n.block     = r.block;
    n.lock_t    = T(r, GR_LOCK);
    n.owner     = r.gc_owner;
    n.count     = r.gc_count;
    n.ctx_t     = T(r, GR_CTX);
    n.ctx       = r.ctx;
    n.ctx_module = r.ctx_module;
    n.render_t  = T(r, GR_RENDER);
    n.render    = r.render;
    n.rec_t     = T(r, GR_REC);
    n.rec_mode  = r.rec_mode;
    n.rec_gen   = r.rec_gen;
    n.viewer_t  = T(r, GR_VIEWER);
    n.viewer    = r.viewer;
    n.stream    = T(r, GR_STREAM) ? r.stream_state : -1;
    n.gm_t      = T(r, GR_GM);
    n.paused    = r.gm_flags[0];
    n.stop      = r.gm_flags[1];
    n.run       = r.gm_flags[3];
    n.ready     = r.gm_flags[4];
    n.skip      = r.gm_flags[15];
    std::snprintf(n.stacks, sizeof n.stacks, "%s", T(r, GR_STACKS) ? (g_stack_text[0] ? g_stack_text : "[empty]") : "unknown");
    std::snprintf(n.view, sizeof n.view, "%s", !T(r, GR_VIEW) ? "unknown" : r.view0 ? g_view_cls : "none");
    std::snprintf(n.cam, sizeof n.cam, "%s", g_cam_cls[0] ? g_cam_cls : "none");
    n.car       = r.car;
    n.car_sane  = r.car_sane;
    n.track_t   = T(r, GR_TRACK);
    n.track     = r.track;
    const TraceVals& o = g_tr;
    if (!o.have) {
        g_tr = n;
        return;
    }
    char a[32], b[32];
    if (n.block_t != o.block_t || n.block != o.block) {
        std::snprintf(a, sizeof a, o.block_t ? "%d" : "unknown", o.block);
        std::snprintf(b, sizeof b, n.block_t ? "%d" : "unknown", n.block);
        trace_line("gate trace: pause-entry block %s -> %s.", a, b);
    }
    if (n.lock_t != o.lock_t || (n.owner != nullptr) != (o.owner != nullptr) || (n.owner && n.owner != o.owner)) {
        const char* was = !o.lock_t ? "unknown" : o.owner ? "held" : "free";
        if (n.lock_t && n.owner) trace_line("gate trace: game control %s -> held (owner 0x%llX, count %u).", was, P(n.owner), n.count);
        else trace_line("gate trace: game control %s -> %s.", was, n.lock_t ? "free" : "unknown");
    }
    if (n.ctx_t != o.ctx_t || n.ctx != o.ctx) {
        if (o.ctx_t && n.ctx_t)
            trace_line("gate trace: event context %u (%s) -> %u (%s).", o.ctx, ctx_name(o.ctx), n.ctx, ctx_name(n.ctx));
        else trace_line("gate trace: event context %s -> %s.", o.ctx_t ? ctx_name(o.ctx) : "unknown", n.ctx_t ? ctx_name(n.ctx) : "unknown");
    }
    if (n.ctx_module != o.ctx_module && n.ctx_module && o.ctx_module)
        trace_line("gate trace: UIContextModule at 0x%llX -> 0x%llX (the module was rebuilt).", P(o.ctx_module), P(n.ctx_module));
    if (n.render_t != o.render_t || n.render != o.render) {
        if (o.render_t && n.render_t)
            trace_line("gate trace: render mode %d (%s) -> %d (%s).", o.render, render_name(o.render), n.render,
                       render_name(n.render));
        else trace_line("gate trace: render mode %s -> %s.", o.render_t ? render_name(o.render) : "unknown", n.render_t ? render_name(n.render) : "unknown");
    }
    if (n.rec_t != o.rec_t || n.rec_mode != o.rec_mode || n.rec_gen != o.rec_gen) {
        auto mode = [](const TraceVals& v) { return !v.rec_t ? "unknown" : v.rec_mode ? "memory (open world)" : "files (race)"; };
        trace_line("gate trace: replay mode %s -> %s; stream %u -> %u.", mode(o), mode(n), o.rec_gen, n.rec_gen);
    }
    if (n.viewer_t && o.viewer_t && n.viewer != o.viewer)
        trace_line("gate trace: View replay %s (stream %u).", n.viewer ? "opened" : "closed", n.rec_gen);
    if (n.stream != o.stream)
        trace_line("gate trace: the main stream's state %d -> %d (2 recording, 3 playing).", o.stream, n.stream);
    if (n.gm_t != o.gm_t || n.paused != o.paused || n.run != o.run || n.ready != o.ready || n.skip != o.skip ||
        n.stop != o.stop)
        trace_line("gate trace: paused %s -> %s (stop-sim %u; update on %u, ready %u, skipped %u); speed %.2f.",
                   !o.gm_t ? "unknown" : o.paused ? "yes" : "no", !n.gm_t ? "unknown" : n.paused ? "yes" : "no", n.stop,
                   n.run, n.ready, n.skip, r.speed);
    if (std::strcmp(n.stacks, o.stacks) != 0) trace_line("gate trace: stacks c0-c7 %s -> %s.", o.stacks, n.stacks);
    if (std::strcmp(n.view, o.view) != 0 || std::strcmp(n.cam, o.cam) != 0)
        trace_line("gate trace: view 0 %s, camera %s -> view 0 %s, camera %s.", o.view, o.cam, n.view, n.cam);
    if (n.car != o.car || n.track_t != o.track_t || n.track != o.track) {
        Line l{};
        add(l, "gate trace: ");
        if (n.car != o.car) add(l, "car 0x%llX -> 0x%llX (%s)", P(o.car), P(n.car), !n.car ? "no car" : !o.car ? "a car" : "a different car");
        if (n.track_t != o.track_t || n.track != o.track)
            add(l, "%strack %u (%s) -> %u (%s)", n.car != o.car ? "; " : "", o.track, tracks_name(o.track), n.track,
                tracks_name(n.track));
        add(l, ".");
        trace_line("%s", l.s);
    }
    if (o.car_sane && !n.car_sane && n.car)
        trace_line("gate trace: car position not sane: (%.1f, %.1f, %.1f).", r.car_pos.x, r.car_pos.y, r.car_pos.z);
    g_tr = n;
}

} // namespace dm
