// Director Mode: the real exe mapped, every site byte-checked, the mod started against the real platform DLL.
// Owner: spine (SPEC.txt sections 15 (d), 17). Run by tests/run_harness.sh as azimuth.exe in a folder laid out like an
// install (the preview 3 platform as d3dcompiler_47.dll, fh2-mods\DirectorMode.dll from a DIRECTOR_TESTS build, an
// ini with Trace=1, the game's exe copied under FH2\Mount):
//   azimuth.exe <forza_durango_release_final.exe>
// It maps the exe at 0x140000000 as Azimuth does (none of the game runs) and:
//  1. checks every row of hooks\sites.inc (the table the mod uses) against the mapped image;
//  2. loads the platform, waits for platform.log's "Director Mode is ready." and checks the start-up: registered
//     first, the HUD layer added, the rows, pages and hotkeys added, a "Private site:" line for K1-K3 and C1-C9, no hook
//     made before wait_for_code returned, nothing that "doesn't match", no crash;
//  3. cuts CControllerManager::Update short after the bytes its hook relocates (0x141075497 = C3, as CamProbe's
//     harness) and calls it 300 times: with every global still zero Director Mode stays closed; a REQ_TOGGLE (the
//     test-only export) is refused by the gate as not ready, with its verdict line; the put-back key's request logs
//     "Nothing to put back"; the Mods page's requests post their tip cards; DirectorMode.log has the D1 line and the gate's start-up line; the kept work is written and
//     read back;
//  4. leaves the folder for reading. It never starts the game or Azimuth.
// Against a platform without the HUD layer (released 2.8.0), 2 and 3 check the C1 path instead: the C1 line, the
// "won't open this session" line, no hook made, and the mode off through the ticks and requests.
// With DM_HARNESS_ONLINE=1 or held (0.1.6; run_harness.sh makes the game online with an FH2MP.dll stand-in), 2 checks
// online play instead: with the player's "Load when playing online" on, Director Mode says it's off and adds only its
// card's layer and key; without it, the platform holds it back. Neither hooks anything.
// With DM_HARNESS_HOOK=R10b in the environment (0.1.5), R10b's getter is hooked in the mapped image as CCBR 1.0.0
// hooks it, and 1 and 2 check that the row fails in memory, matches the exe on disk, is logged, and Director Mode
// still starts. Every run also checks the jump test of last resort (site_hooked_jump) on made-up bytes.
// With DM_HARNESS_BASE=<hex> (1.0), the exe is mapped there instead and its relocations applied, as Azimuth does under
// Proton (seen at 0x14690000, 0x18940000, 0x19D40000): every row must match in memory with no help from the exe on
// disk, and Director Mode starts and says the game is mapped away from its usual address.
// With DM_HARNESS_FOCUS=bad (SPEC 26; run_harness.sh changes one byte of its copy of the exe, where the renderer tests
// its depth-of-field override flag), row L2 fails in memory and on disk alike: 1 and 2 check that it alone fails, that
// the log says it turns off LENS's focus and aperture, and that Director Mode starts as ever with everything else on.
// It prints one line per case and "N cases, M failed", and exits 1 on any failure.
#include "director.hpp"

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

#include "hooks/sites.inc"

namespace fs = std::filesystem;
int g_cases = 0, g_fails = 0;

void check(bool ok, const char* what) {
    ++g_cases;
    if (!ok) ++g_fails;
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
}

std::string slurp(const fs::path& f) {
    std::ifstream in{f, std::ios::binary};
    return {std::istreambuf_iterator<char>(in), {}};
}
bool has(const std::string& s, const char* x) { return s.find(x) != std::string::npos; }
std::size_t at(const std::string& s, const char* x) { return s.find(x); }

char* g_image   = nullptr;
DWORD g_size    = 0;

// DM_HARNESS_HOOK=R10b (0.1.5): before the image is complete, put a hook over R10b's getter as CCBR 1.0.0 does (a
// jmp rel32 out of the game, the rest of the first instruction int3s), so the mod's start-up meets a row that memory
// fails and the exe on disk matches. Nothing calls the getter here; Director Mode only reads its offset.
bool g_hook_r10b = false;
constexpr uintptr_t kR10b = 0x140F62280;
uintptr_t g_want_base = 0; // DM_HARNESS_BASE (1.0); 0 = the exe's own base

// The exe's base relocations, as the loader applies them when the image isn't at its own base: every DIR64 entry
// gets `delta` added (the exe has only DIR64 entries, and padding).
int apply_relocations(char* base, const IMAGE_NT_HEADERS64* nt, uintptr_t delta) {
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    int n = 0;
    for (DWORD at = 0; at + sizeof(IMAGE_BASE_RELOCATION) <= dir.Size;) {
        const auto* blk = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(base + dir.VirtualAddress + at);
        if (blk->SizeOfBlock < sizeof *blk) break;
        const auto* e    = reinterpret_cast<const WORD*>(blk + 1);
        const DWORD cnt  = (blk->SizeOfBlock - sizeof *blk) / sizeof(WORD);
        for (DWORD i = 0; i < cnt; ++i) {
            if ((e[i] >> 12) != IMAGE_REL_BASED_DIR64) continue;
            auto* slot = reinterpret_cast<uint64_t*>(base + blk->VirtualAddress + (e[i] & 0xFFF));
            *slot += delta;
            ++n;
        }
        at += blk->SizeOfBlock;
    }
    return n;
}

char* map_game(const wchar_t* path) {
    std::ifstream in{path, std::ios::binary};
    std::vector<char> file((std::istreambuf_iterator<char>(in)), {});
    if (file.size() < 4096) return nullptr;
    auto* dos  = reinterpret_cast<IMAGE_DOS_HEADER*>(file.data());
    auto* nt   = reinterpret_cast<IMAGE_NT_HEADERS64*>(file.data() + dos->e_lfanew);
    const uintptr_t want = g_want_base ? g_want_base : nt->OptionalHeader.ImageBase;
    auto* base = static_cast<char*>(VirtualAlloc(reinterpret_cast<void*>(want),
                                                 nt->OptionalHeader.SizeOfImage, MEM_RESERVE | MEM_COMMIT,
                                                 PAGE_READWRITE));
    if (!base) return nullptr;
    g_size    = nt->OptionalHeader.SizeOfImage;
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i)
        std::memcpy(base + sec[i].VirtualAddress, file.data() + sec[i].PointerToRawData,
                    std::min(sec[i].SizeOfRawData, sec[i].Misc.VirtualSize ? sec[i].Misc.VirtualSize : sec[i].SizeOfRawData));
    if (reinterpret_cast<uintptr_t>(base) != nt->OptionalHeader.ImageBase)
        std::printf("     (mapped at 0x%llX: %d relocations applied)\n", static_cast<unsigned long long>(want),
                    apply_relocations(base, nt, reinterpret_cast<uintptr_t>(base) - nt->OptionalHeader.ImageBase));
    if (g_hook_r10b) { // the headers go in last, so the platform can't see the image as ready before this
        unsigned char* p    = reinterpret_cast<unsigned char*>(base + (kR10b - 0x140000000ull));
        const int32_t rel   = static_cast<int32_t>(static_cast<intptr_t>(0x13FF00000ll) - static_cast<intptr_t>(kR10b + 5));
        p[0]                = 0xE9;
        std::memcpy(p + 1, &rel, 4);
        p[5]                = 0xCC; // "8B 81 08 4D 00 00 C3": the first instruction's last byte; the ret stays
    }
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const DWORD c = sec[i].Characteristics;
        const DWORD prot = c & IMAGE_SCN_MEM_EXECUTE ? PAGE_EXECUTE_READ : c & IMAGE_SCN_MEM_WRITE ? PAGE_READWRITE
                                                                                                 : PAGE_READONLY;
        DWORD old = 0;
        VirtualProtect(base + sec[i].VirtualAddress, std::max(sec[i].Misc.VirtualSize, sec[i].SizeOfRawData), prot, &old);
    }
    // Unwind data, as Azimuth registers it, so exceptions inside game code reach the mods' handlers.
    const auto& pdata = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    RtlAddFunctionTable(reinterpret_cast<PRUNTIME_FUNCTION>(base + pdata.VirtualAddress),
                        pdata.Size / sizeof(RUNTIME_FUNCTION), reinterpret_cast<DWORD64>(base));
    std::memcpy(base, file.data(), nt->OptionalHeader.SizeOfHeaders);
    DWORD old = 0;
    VirtualProtect(base, nt->OptionalHeader.SizeOfHeaders, PAGE_READONLY, &old);
    return base;
}

// The site table's reader here: the image is mapped by this program, so a bounds check and a copy. `p` is an address
// as linked (0x14...), moved to where the image is.
bool plain_read(const void* p, void* out, std::size_t n) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    if (!g_image || a < 0x140000000ull || a - 0x140000000ull + n > g_size) return false;
    std::memcpy(out, g_image + (a - 0x140000000ull), n);
    return true;
}
uintptr_t delta() { return reinterpret_cast<uintptr_t>(g_image) - 0x140000000ull; }

std::string wait_for(const fs::path& file, const char* line, int seconds, const char* or_line = nullptr) {
    std::string log;
    for (int i = 0; i < seconds * 10; ++i) {
        log = slurp(file);
        if (has(log, line) || (or_line && has(log, or_line))) break;
        Sleep(100);
    }
    return log;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: azimuth.exe <forza_durango_release_final.exe>\n");
        return 2;
    }
    wchar_t exe_path[MAX_PATH] = L"";
    MultiByteToWideChar(CP_ACP, 0, argv[1], -1, exe_path, MAX_PATH);
    const char* hook_env = std::getenv("DM_HARNESS_HOOK");
    g_hook_r10b          = hook_env && std::strcmp(hook_env, "R10b") == 0;
    if (g_hook_r10b) std::printf("     (DM_HARNESS_HOOK=R10b: a hook over R10b's getter, as CCBR 1.0.0 makes)\n");
    if (const char* b = std::getenv("DM_HARNESS_BASE")) g_want_base = std::strtoull(b, nullptr, 16);
    const char* focus_env = std::getenv("DM_HARNESS_FOCUS");
    const bool focus_bad  = focus_env && std::strcmp(focus_env, "bad") == 0;
    if (focus_bad) std::printf("     (DM_HARNESS_FOCUS=bad: the copy of the exe has one depth-of-field site changed)\n");
    const uintptr_t expect_base = g_want_base ? g_want_base : 0x140000000ull;
    // 2 (first half). The platform first, as Azimuth loads it before it maps the game.
    HMODULE platform = LoadLibraryW(L"d3dcompiler_47.dll");
    check(platform != nullptr, "the platform DLL loads as d3dcompiler_47.dll");
    Sleep(500);
    g_image = map_game(exe_path);
    {
        char what[80];
        std::snprintf(what, sizeof what, "the exe is mapped at 0x%llX", static_cast<unsigned long long>(expect_base));
        check(reinterpret_cast<uintptr_t>(g_image) == expect_base, what);
    }
    if (!g_image) return 1;

    // 1. Every row of the site table against the mapped image.
    int codes = 0, refs = 0, names = 0, bad = 0, focus_rows = 0, bad_l2 = 0;
    for (int i = 0; i < kSiteCount; ++i) {
        const SiteRow& r = kSites[i];
        char got[200];
        const bool ok = site_match(r, plain_read, got, sizeof got, delta());
        (r.kind == SK_REF ? refs : r.kind == SK_RTTI ? names : codes) += 1;
        focus_rows += r.serves == SV_FOCUS;
        if (!ok) {
            ++bad;
            bad_l2 += r.serves == SV_FOCUS && r.kind == SK_CODE && std::strcmp(r.id, "L2") == 0;
            std::printf("     site %s (%s) at 0x%llX: found %s\n", r.id, r.what, static_cast<unsigned long long>(r.va),
                        got);
        }
    }
    char line[200];
    std::snprintf(line, sizeof line, "every site matches the mapped exe (%d code sites, %d references, %d class names; %d bad)",
                  codes, refs, names, bad);
    check(focus_rows == 21 && !site_fatal(SV_FOCUS), "the depth of field has its 21 rows, and none of them is fatal");
    if (focus_bad)
        check(bad == 1 && bad_l2 == 1, "with one depth-of-field site changed: L2 alone doesn't match, in memory or on disk");
    else if (!g_hook_r10b) check(bad == 0, line);
    else {
        int r10b = -1;
        for (int i = 0; i < kSiteCount; ++i)
            if (std::strcmp(kSites[i].id, "R10b") == 0) r10b = i;
        check(bad == 1 && r10b >= 0 && !site_match(kSites[r10b], plain_read, nullptr, 0, delta()) &&
                  site_match_hooked(kSites[r10b], plain_read),
              "with the hook: R10b alone fails in memory, and the jump test takes it as a hook");
    }
    // 1b. The jump test of last resort (0.1.5) on its own: a jump out of the game, then the expected bytes or int3s.
    {
        const unsigned char want[7] = {0x8B, 0x81, 0x08, 0x4D, 0x00, 0x00, 0xC3};
        unsigned char hook[7]       = {0xE9, 0, 0, 0, 0, 0xCC, 0xC3};
        const int32_t out_rel = static_cast<int32_t>(static_cast<intptr_t>(0x13FF00000ll) - static_cast<intptr_t>(kR10b + 5));
        std::memcpy(hook + 1, &out_rel, 4);
        unsigned char kept[7], into[7], other[7];
        std::memcpy(kept, hook, 7);
        kept[5] = 0x00; // the overwritten instruction's own byte left as it was
        std::memcpy(into, hook, 7);
        const int32_t in_rel = 0x100; // a jump to game code: not another mod's hook
        std::memcpy(into + 1, &in_rel, 4);
        std::memcpy(other, hook, 7);
        other[6] = 0x90; // a byte after the jump that's neither the game's nor an int3
        const unsigned char far_jmp[7] = {0xFF, 0x25, 0, 0, 0, 0, 0xC3};
        check(site_hooked_jump(hook, want, 7, kR10b) && site_hooked_jump(kept, want, 7, kR10b) &&
                  !site_hooked_jump(into, want, 7, kR10b) && !site_hooked_jump(other, want, 7, kR10b) &&
                  !site_hooked_jump(far_jmp, want, 7, kR10b) && !site_hooked_jump(hook, want, 5, kR10b),
              "the jump test: out of the game with the rest kept or int3s; not into the game, not other bytes, not "
              "another jump, not a 5-byte row");
    }

    // 2. The mod's start-up, against the real platform.
    const fs::path plog_path = fs::path("fh2-mods") / "platform.log";
    const fs::path dlog_path = fs::path("fh2-mods") / "DirectorMode.log";
    // Online play (0.1.6, run_harness.sh's DM_HARNESS_ONLINE): "1", the player has switched "Load when playing online"
    // on, so Director Mode is started and only says it's off (adapter_init_online); "held", the platform holds it back
    // and its fh2mod_init returns at once. Neither makes a hook or gets ready, and nothing below applies.
    const char* online_env = std::getenv("DM_HARNESS_ONLINE");
    const bool online_on   = online_env && std::strcmp(online_env, "1") == 0;
    const bool online_held = online_env && std::strcmp(online_env, "held") == 0;
    if (online_on || online_held) {
        const std::string plog = wait_for(plog_path, online_on ? "Director Mode stays off" : "doesn't run in online play", 30);
        std::printf("---- platform.log\n%s----\n", plog.c_str());
        check(has(plog, "started from the FH2MP launcher (online play)"), "online: the platform counts the game as online");
        check(!has(plog, "Director Mode is ready.") && !has(plog, "[Director Mode] hooked") &&
                  !has(plog, "[Director Mode] Director Mode's checks"),
              "online: no hook, no checks, never ready");
        if (online_on) {
            check(has(plog, "[Director Mode] Director Mode stays off: it's for offline play, and this game was started "
                            "from FH2MP's launcher (online play)."),
                  "online, loaded by the player's choice: it says it stays off, and why");
            check(!has(plog, "couldn't add its HUD layer") && !has(plog, "couldn't add its hotkey") &&
                      !has(plog, "couldn't add its Put everything back now page"),
                  "online: the layer for its card and the open key added, and no pages tried");
            const std::string dlog = slurp(dlog_path);
            check(has(dlog, "This is a private test build: don't share") && has(dlog, "Director Mode stays off"),
                  "online: DirectorMode.log has the D1 line and the reason");
        } else {
            check(has(plog, "doesn't run in online play (its author says so), so it isn't started") &&
                      !has(plog, "[Director Mode] Director Mode stays off"),
                  "online, held back by the platform: not started, nothing of its own");
        }
        std::printf("%d cases, %d failed\n", g_cases, g_fails);
        return g_fails ? 1 : 0;
    }
    // Against a platform without the HUD layer (released 2.8.0: run_harness.sh's fourth argument), the mod's C1 path
    // is checked instead: no layer, so no hooks, and it stays closed (main.cpp's worker).
    std::string plog = wait_for(plog_path, "Director Mode is ready.", 30, "there's no HUD layer for its bar");
    std::printf("---- platform.log\n%s----\n", plog.c_str());
    const bool nohud = has(plog, "HUD layer missing");
    if (nohud) std::printf("     (a platform without the HUD layer: checking the C1 path)\n");
    if (!nohud)
        check(has(plog, "[Director Mode] Director Mode is ready."), "platform.log says \"Director Mode is ready.\"");
    else
        check(has(plog, "[Director Mode] Director Mode won't open this session: there's no HUD layer for its bar, so it "
                        "makes none of its hooks.") &&
                  !has(plog, "Director Mode is ready."),
              "without the HUD layer: it says it won't open, and doesn't start");
    {
        const std::size_t first = at(plog, "[Director Mode]");
        const std::size_t reg   = at(plog, "[Director Mode] " DM_VERSION " registered");
        check(first != std::string::npos && first == reg, "register_mod is Director Mode's first call");
    }
    if (!nohud)
        check(!has(plog, "couldn't add its HUD layer") && has(plog, "HUD layer found v1"), "the HUD layer is found and added");
    else
        check(has(plog, "found no HUD layer on this platform"), "without the HUD layer: the C1 line");
    check(!has(plog, "couldn't add its Camera feel row") && !has(plog, "couldn't add its Tips row"), "both rows added");
    check(!has(plog, "couldn't add its Put everything back now page") && !has(plog, "couldn't add its Run the tour again page") &&
              !has(plog, "couldn't add its Controls page"),
          "the three pages added");
    check(!has(plog, "couldn't add its hotkey") && !has(plog, "couldn't add its put-back key"), "both hotkeys added");
    if (!nohud) {
        static const char* const kIds[] = {"K1", "K2", "K3", "C1", "C2", "C3", "C4", "C5", "C6", "C7", "C8", "C9"};
        bool all = true;
        for (const char* id : kIds) {
            char want[48];
            std::snprintf(want, sizeof want, "Private site: %s ", id);
            if (!has(plog, want)) {
                all = false;
                std::printf("     no \"%s\" line\n", want);
            }
        }
        check(all, "a \"Private site:\" line for K1-K3 and C1-C9");
        check(has(plog, "after three failed tries a plain in-place write") &&
                  has(plog, "after three failed tries the plain store to +0x48"),
              "the C2 and C3 lines name their plain-write fallbacks");
        // SPEC 26: the depth of field's site, on unless one of its rows failed.
        const std::size_t c15 = at(plog, "Private site: C15 the renderer's depth-of-field override at 0x140FA5E52");
        const std::string c15_line = c15 == std::string::npos ? "" : plog.substr(c15, plog.find('\n', c15) - c15);
        check(!c15_line.empty() && has(c15_line, "(off: its check failed)") == focus_bad,
              focus_bad ? "the depth of field's \"Private site:\" line says it's off: its check failed"
                        : "a \"Private site:\" line for the depth of field (C15), not off");
    }
    {
        const std::size_t ready  = at(plog, "[Director Mode] The game's code is ready");
        const std::size_t hooked = at(plog, "[Director Mode] hooked");
        check(ready != std::string::npos && (hooked == std::string::npos || hooked > ready),
              "no hook made before wait_for_code returned");
        if (!nohud) check(hooked != std::string::npos, "the hooks were made");
        else check(hooked == std::string::npos, "without the HUD layer: no hook made at all");
    }
    if (!focus_bad) check(!has(plog, "doesn't match"), "nothing \"doesn't match\"");
    else {
        int n = 0;
        for (std::size_t p = plog.find("doesn't match"); p != std::string::npos; p = plog.find("doesn't match", p + 1)) ++n;
        char want[160];
        std::snprintf(want, sizeof want, "Director Mode's checks: %d of %d code sites, %d of %d references and %d of %d class names",
                      codes - 1, codes, refs, refs, names, names);
        check(n == 1 &&
                  has(plog, "Director Mode's check L2: the depth of field's override flag (rt+0x5AE) at 0x140FA5E52 doesn't "
                            "match the game (found 41 80 BE AF 05 00 00 00); that turns off LENS's focus and aperture (its "
                            "two rows are grey).") &&
                  has(plog, want) && (nohud || has(plog, "[Director Mode] Director Mode is ready.")),
              "with one depth-of-field site changed: one line says so and what it turns off, and Director Mode starts");
    }
    check(!has(plog, "CRASH") && !has(plog, "crashed"), "no crash line");
    check(has(plog, "Director Mode's checks: ") && has(plog, "match the game"), "the checks' summary line");
    if (g_hook_r10b)
        check(has(plog, "Director Mode's check R10b: the car's kind at 0x140F62280 is changed in memory (found E9 ") &&
                  has(plog, "the game's exe on disk matches, so it counts as matching.") &&
                  has(plog, "(1 of them changed in memory by another mod)") &&
                  has(plog, "[Director Mode] Director Mode is ready."),
              "with the hook over R10b: matched on the exe on disk, logged, and Director Mode starts");
    if (g_want_base) {
        char want[96];
        std::snprintf(want, sizeof want, "[Director Mode] The game's code is ready at 0x%llX,",
                      static_cast<unsigned long long>(g_want_base));
        check(has(plog, want) && has(plog, "The game is mapped away from its usual 0x140000000 (Proton and Wine do this)"),
              "relocated: the base is logged, and said to be allowed for");
        char all[160];
        std::snprintf(all, sizeof all, "Director Mode's checks: %d code sites, %d references and %d class names match the game%s",
                      codes, refs, names, g_hook_r10b ? " (1 of them changed in memory by another mod)." : ".");
        check((focus_bad || has(plog, all)) && (g_hook_r10b || !has(plog, "is changed in memory")),
              "relocated: every row matches in memory, none vouched for by the exe on disk but a hooked one");
        if (has(plog, "media overrides: the game's code isn't what this build expects; left alone"))
            std::printf("     (relocated: the platform leaves the media overrides alone, as PR #17 reports)\n");
    }

    // 3. Ticks through the hooked CControllerManager::Update, cut short after the two instructions the hook relocates
    // (mov rax,rsp; mov [rax+8],rcx): calling it goes through Director Mode's tick and straight back.
    DWORD old = 0;
    VirtualProtect(g_image + 0x1075497, 1, PAGE_EXECUTE_READWRITE, &old);
    g_image[0x1075497] = static_cast<char>(0xC3);
    VirtualProtect(g_image + 0x1075497, 1, old, &old);
    FlushInstructionCache(GetCurrentProcess(), g_image + 0x1075497, 1);
    HMODULE mod = GetModuleHandleW(L"DirectorMode.dll");
    auto request = reinterpret_cast<int (*)(int)>(GetProcAddress(mod, "director_test_request"));
    auto mode    = reinterpret_cast<int (*)()>(GetProcAddress(mod, "director_test_mode"));
    auto work    = reinterpret_cast<int (*)(int)>(GetProcAddress(mod, "director_test_work"));
    check(request && mode && work, "the test-only exports are there (a DIRECTOR_TESTS build)");
    if (!request || !mode || !work) {
        std::printf("%d cases, %d failed\n", g_cases, g_fails);
        return 1;
    }
    using UpdateFn = void (*)(void* manager, float dt);
    auto update    = reinterpret_cast<UpdateFn>(g_image + 0x1075490);
    static char fake_manager[0x10000];
    auto ticks = [&](int n) {
        for (int i = 0; i < n; ++i) {
            update(fake_manager, 1.0f / 60);
            Sleep(1);
        }
    };
    ticks(60);
    if (nohud) {
        // No hooks: the calls run the game's own Update (cut short) and nothing of Director Mode's.
        check(mode() == dm::MODE_OFF, "without the HUD layer: still off after 60 ticks");
        request(dm::REQ_TOGGLE);
        request(100);
        ticks(240);
        check(mode() == dm::MODE_OFF, "without the HUD layer: a toggle and the put-back key leave it off");
    } else {
        check(mode() == dm::MODE_IDLE, "after 60 ticks with every global zero Director Mode is ready and closed");
        request(dm::REQ_TOGGLE);
        ticks(60);
        check(mode() == dm::MODE_IDLE, "a toggle with no game world leaves it closed");
        std::string dlog = slurp(dlog_path);
        check(has(dlog, "Director Mode's gate (key or platform chord)") && has(dlog, "Verdict: refuse, not ready"),
              "the gate refused the toggle as not ready, with its verdict line");
        request(100);
        ticks(30);
        dlog = slurp(dlog_path);
        check(has(dlog, "Nothing to put back (you pressed Ctrl+Backspace)."),
              "the put-back key's request: nothing to put back");
        // The Mods page's actions (0.1.4): with the mode closed, each posts its tip card (which waits for a HUD the
        // harness never shows).
        request(dm::REQ_TOUR_RESET);
        request(dm::REQ_PAGE_PUT_BACK);
        ticks(10);
        dlog = slurp(dlog_path);
        check(has(dlog, "The tour starts again from step 1.") &&
                  has(dlog, "the tip card says the tour starts the next time Director Mode opens.") &&
                  has(dlog, "the tip card says everything is back."),
              "the Mods page's requests: the tour reset, and both tip cards posted");
        ticks(140);
        check(mode() == dm::MODE_IDLE, "still closed after 300 ticks");
        check(has(dlog, "Director Mode's gate: start-up values: pause-entry block 1"),
              "DirectorMode.log has the gate's start-up line");
    }
    const std::string dlog = slurp(dlog_path);
    check(has(dlog, "This is a private test build: don't share") && has(dlog, "platform.log and the copies in fh2-mods"),
          "DirectorMode.log has the D1 line, naming platform.log and its copies");
    check(work(0) == 1, "the kept work is written (work.tmp renamed to work.txt)");
    check(work(1) == 1, "the kept work reads back as it was");
    const std::string wtxt = slurp(fs::path("fh2-mods") / "DirectorMode" / "work.txt");
    // FirstLaunchDone stays 0: the harness never reaches free roam, so the first launch's notice keeps showing.
    check(has(wtxt, "Version=1") && has(wtxt, "FirstLaunchDone=0") && has(wtxt, "Keys="), "work.txt has its fields");
    check(!fs::exists(fs::path("fh2-mods") / "DirectorMode" / "work.tmp"), "no work.tmp left behind");
    const std::string ini = slurp(fs::path("fh2-mods") / "DirectorMode.ini");
    check(has(ini, "Trace=1"), "the harness's ini (Trace=1) was used, not overwritten");
    plog = slurp(plog_path);
    check(!has(plog, "failed (exception"), "no fault caught in Director Mode's frame or hooks");
    // 1.0: SAVED's slots folder, made on the first start with the sample (ORBIT in golden hour) in slot 1.
    const fs::path slot1 = fs::path("fh2-mods") / "DirectorMode" / "slots" / "slot-01.txt";
    for (int i = 0; i < 50 && !fs::exists(slot1); ++i) Sleep(100);
    const std::string s1 = slurp(slot1);
    check(has(s1, "Version=1") && has(s1, "Name=Sample: Golden orbit") && has(s1, "Keys=3") &&
              has(s1, "Scene=1,0,1110,1,0,0,0") && !fs::exists(fs::path("fh2-mods") / "DirectorMode" / "slots" / "slot-01.txt.tmp"),
          "SAVED: the slots folder has the sample in slot 1, written whole");
    check(has(plog, "SAVED: 10 slots, 1 of them used."), "SAVED: the start-up line counts the sample");
    // 1.0: the session notes, off unless asked for (DM_HARNESS_NOTES=1 turns them on in the ini).
    {
        const fs::path notes = fs::path("fh2-mods") / "DirectorMode" / "session-notes.txt";
        const char* ne       = std::getenv("DM_HARNESS_NOTES");
        if (ne && std::strcmp(ne, "1") == 0) {
            const std::string nt = slurp(notes);
            check(has(nt, "session notes of") && has(nt, "Refused: \"") && !has(nt, ":\\") && !has(nt, "Mount"),
                  "session notes: a header and the gate's refusal in the card's words, and no paths");
        } else
            check(!fs::exists(notes), "session notes are off by default: no session-notes.txt");
    }
    check((nohud ? has(plog, "Director Mode has no HUD layer this session, so the title screen has no WATCH A CINEMATIC.")
                 : has(plog, "The title screen's WATCH A CINEMATIC lists 1 saved cinematic.")) &&
              !has(plog, "couldn't add its title-screen entry") && !has(plog, "couldn't add its Saved cinematics page"),
          "the title screen's list and MODS > Saved cinematics are added, with the sample");
    // 0.3.0: TAKES is in every build. Its two game files are claimed at start-up through set_file (nothing of the
    // mod's own goes under the game's folders by path), its folder for kept takes is made, and with no drive and no
    // kept take there is nothing else to say.
    check(has(plog, "TAKES: the take's files are claimed at start-up, as placeholders: Cinematics/CarRecordings/dm_take.fcx "
                    "written, Cinematics/Global/DirectorMode/take.xml written") &&
              fs::is_directory(fs::path("fh2-mods") / "DirectorMode" / "takes") && !has(plog, "kept take") &&
              !has(plog, "Takes=0") && !has(plog, "[Takes] has"),
          "TAKES: both files claimed as placeholders, the takes folder made, every switch at its default");
    std::printf("---- DirectorMode.log\n%s----\n", slurp(dlog_path).c_str());
    std::printf("%d cases, %d failed\n", g_cases, g_fails);
    std::fflush(stdout);
    // Azimuth ends the game with TerminateProcess: no DLL_PROCESS_DETACH, nothing at exit (the platform's docs).
    TerminateProcess(GetCurrentProcess(), g_fails ? 1 : 0);
    return g_fails ? 1 : 0;
}
