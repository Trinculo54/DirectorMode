// Director Mode: every call into the FH2 Mod Platform (D2), in this one file: the logs, the HUD layer, the MODS
// page's rows, the pages and the hotkeys, the title-screen notice and the save snapshot, Vista's interface (0.2.3),
// and PlatformOps (the ledger's view of the platform). Owner: spine (SPEC.txt section 17). What it does: SPEC.txt
// sections 3.8, 11.1, 12.3 and 14. When 2.9's APIs replace the private hooks, this file and ops.cpp are what change.
//
// Threads: adapter_init on fh2mod_init's thread. The logs, the HUD layer's calls and PlatformOps from any thread.
// The page, row and rebind callbacks run on the game's UI thread, the hotkeys' on a platform thread, the layer's
// on_status on the UI thread: none of them calls into the game; each only posts a request, sets an atomic or queues
// a file write. No __try in this file.
#include "director.hpp"
#include "vista_shots.h"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace dm {
namespace {

const FH2ModApi* g_api       = nullptr;
FH2Mod* g_mod                = nullptr;
const FH2HudInterface* g_hud = nullptr;
bool g_hud_added             = false;
const VistaShots* g_vista    = nullptr; // 0.2.3: Vista.Shots, once a play start has found it (game thread)
bool g_online                = false; // 0.1.6: started in online play (adapter_init_online): the key only says so
std::atomic<uint32_t> g_hud_seen{0}; // on_status's bits (the UI thread writes them)
LARGE_INTEGER g_qpf{}, g_t0{};
CRITICAL_SECTION g_log_cs;
bool g_log_cs_ok;
FILE* g_log = nullptr;
// platform.log gets at most 600 lines a minute from Director Mode (SPEC 12.3); the rest go to DirectorMode.log only.
uint64_t g_minute;
int g_minute_lines, g_minute_dropped;

constexpr const char* kPagePutBack = "PutBack";
constexpr const char* kPageTour    = "Tour";
constexpr const char* kPageControls = "Controls";
// Browsing MODS > Installed mods calls every page's on_open, so the put-back is on A on the page's row, not on
// opening it (restore DESIGN.txt question 1, settled 4 November: kPutBackOnOpen = false).
constexpr bool kPutBackOnOpen = false;

// Each action is a page of one row: A on the mod's list opens the page, and A on its row acts (the 0.1.3 dry run: a
// player took the first A for the action). The page can't change while it's on screen (the platform writes it when
// it opens), so the press is heard at once, the tip card confirms it once the game's HUD is back, and the row says
// "Done" the next times the page opens, until Director Mode opens again. All ASCII (the page is read as 1252).
const char* const kPutBackList = "Gives the camera, the pad, the game speed, time, weather, traffic and the game's HUD "
                                 "back. Use it if anything ever feels stuck. Open it, then press A on its row.";
const char* const kPutBackRow  = "Press A: put everything back";
const char* const kPutBackDesc = "Gives the camera, the pad, the game speed, time, weather, traffic and the game's HUD "
                                 "back. Your work is kept. You hear a sound, and back in the game the tip card says "
                                 "it's done.";
const char* const kPutBackDone = "Done: the camera, pad, game speed, time, weather, traffic and the game's HUD are "
                                 "back. Your work is kept.";
const char* const kTourList    = "Shows the tour on the tip card again, from its first step. Open it, then press A on "
                                 "its row.";
const char* const kTourRow     = "Press A: run the tour again";
const char* const kTourDesc    = "Shows the tour on the tip card again, from its first step, the next time you open "
                                 "Director Mode. You hear a sound, and back in the game the tip card says so.";
const char* const kTourDone    = "Done: the tour starts the next time you open Director Mode.";
const char* const kPageFooter  = "This page changes only when you open it again.";

uint64_t qpc_ms() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    if (!g_qpf.QuadPart) return 1;
    return static_cast<uint64_t>((t.QuadPart - g_t0.QuadPart) * 1000 / g_qpf.QuadPart) + 1;
}

void write_own(const char* line) {
    if (!g_log_cs_ok) return;
    EnterCriticalSection(&g_log_cs);
    if (g_log) {
        std::fprintf(g_log, "[%8.3f] %s\n", static_cast<double>(qpc_ms()) / 1000.0, line);
        std::fflush(g_log);
    }
    LeaveCriticalSection(&g_log_cs);
}

void write_both(const char* line) {
    write_own(line);
    if (!g_api || !g_mod) return;
    bool send          = true;
    int dropped        = 0;
    const uint64_t min = qpc_ms() / 60000;
    if (g_log_cs_ok) EnterCriticalSection(&g_log_cs);
    if (min != g_minute) {
        dropped          = g_minute_dropped;
        g_minute         = min;
        g_minute_lines   = 0;
        g_minute_dropped = 0;
    }
    if (++g_minute_lines > 600) {
        ++g_minute_dropped;
        send = false;
    }
    if (g_log_cs_ok) LeaveCriticalSection(&g_log_cs);
    if (dropped) {
        char l[160];
        std::snprintf(l, sizeof l, "Director Mode: %d more lines in the last minute went to DirectorMode.log only.",
                      dropped);
        g_api->log(g_mod, l);
    }
    if (send) g_api->log(g_mod, line);
}

// ---- PlatformOps -------------------------------------------------------------------------------------------------------

class Adapter final : public PlatformOps {
public:
    uint32_t api_version() override { return g_api ? g_api->api_version : 0; }
    bool playing_online() override {
        return g_api && g_api->api_version >= 9 && g_api->playing_online && g_api->playing_online() != 0;
    }
    uintptr_t game_base() override {
        return g_api && g_api->game_base ? reinterpret_cast<uintptr_t>(g_api->game_base()) : 0;
    }
    void log(const char* line) override { write_both(line); }
    uint64_t now_ms() override { return qpc_ms(); }
    void* hook_function(const char* name, uintptr_t rva, void* detour, void** original) override {
        const uintptr_t base = game_base();
        if (!base || !g_api || g_api->api_version < 3) return nullptr;
        return g_api->hook_function(g_mod, name, reinterpret_cast<void*>(base + rva), detour, original);
    }
    void* hook_call(const char* name, uintptr_t rva, void* detour, void** original) override {
        const uintptr_t base = game_base();
        if (!base || !g_api || g_api->api_version < 3) return nullptr;
        return g_api->hook_call(g_mod, name, reinterpret_cast<void*>(base + rva), detour, original);
    }
    void* hook_instruction(const char* name, uintptr_t rva, InstrFn fn, void* user) override {
        const uintptr_t base = game_base();
        if (!base || !g_api || g_api->api_version < 7 || !g_api->hook_instruction) return nullptr;
        return g_api->hook_instruction(g_mod, name, reinterpret_cast<void*>(base + rva), fn, user);
    }
    int enable_all() override { return g_api ? g_api->enable_hooks(g_mod, nullptr) : 0; }
    int disable_all() override { return g_api ? g_api->disable_hooks(g_mod, nullptr) : 0; }
    int hold_game_hud(int hold) override { return g_hud && g_hud_added ? g_hud->hold_game_hud(g_mod, hold) : 0; }
    uint32_t hud_status() override { return g_hud && g_hud_added ? g_hud->hud_status(g_mod) : 0; }
    const wchar_t* game_dir() override { return g_api ? g_api->game_dir : nullptr; }
    const wchar_t* azimuth_dir() override { return g_api ? g_api->azimuth_dir : nullptr; }
};
Adapter g_adapter;

// ---- the callbacks (UI thread and the hotkeys' platform thread): requests only, never a game call ---------------

void on_status(void*, uint32_t status) { g_hud_seen.store(status, std::memory_order_release); }

void set_one_row(const char* page, const char* key, const char* label, const char* value, const char* desc) {
    FH2PageRow row{};
    row.size        = sizeof row;
    row.key         = key;
    row.label       = label;
    row.value       = value;
    row.description = desc;
    row.footer      = kPageFooter;
    g_api->set_page_rows(g_mod, page, &row, 1);
}

// A pressed on the row: "Done" until Director Mode opens again, as session_opens() at the press. Opening MODS >
// Installed mods writes every page (and calls on_open for each), so a one-shot flag would be spent before the player
// opened the page again.
constexpr uint32_t kNever = 0xFFFFFFFFu;
std::atomic<uint32_t> g_put_at{kNever}, g_tour_at{kNever};

bool done_since(const std::atomic<uint32_t>& at) { return at.load() == session_opens(); }
bool dm_closed() {
    const int m = mode();
    return m == MODE_IDLE || m == MODE_OFF;
}

void put_back_rows() {
    const bool done = done_since(g_put_at);
    set_one_row(kPagePutBack, "PutBack", kPutBackRow,
                done ? "Done" : dm_closed() ? "Nothing held" : "Director Mode is open", done ? kPutBackDone : kPutBackDesc);
}
void tour_rows() {
    const bool done = done_since(g_tour_at);
    set_one_row(kPageTour, "Tour", kTourRow, done ? "Done" : nullptr, done ? kTourDone : kTourDesc);
}

// MODS > Saved cinematics (1.0): a row per used slot; A plays it once the menu closes (session_watch). Rebuilt each
// time the page is written, from the slots as they are (they only change on SAVED, with Director Mode open).
constexpr const char* kPageSaved = "Saved";
std::atomic<int> g_watch_at{0}; // the slot A was pressed on, until Director Mode opens again
std::atomic<uint32_t> g_watch_opens{kNever};
void saved_rows() {
    static FH2PageRow rows[kMaxSlots];
    static char text[kMaxSlots][3][112];
    static char keys[kMaxSlots][8];
    uint32_t n         = 0;
    const int count    = saved_count();
    const int pressed  = g_watch_opens.load() == session_opens() ? g_watch_at.load() : 0;
    for (int i = 0; i < count && i < kMaxSlots; ++i) {
        const SlotInfo& s = saved_slot(i);
        if (!s.used) continue;
        FH2PageRow& r = rows[n];
        r             = FH2PageRow{};
        r.size        = sizeof r;
        std::snprintf(keys[n], sizeof keys[n], "S%d", i + 1);
        std::snprintf(text[n][0], sizeof text[n][0], "Slot %d: %.20s", i + 1, s.name);
        const float len = shot_length(s.shot);
        if (pressed == i + 1) std::snprintf(text[n][1], sizeof text[n][1], "Plays when the menu closes");
        else std::snprintf(text[n][1], sizeof text[n][1], "%d:%02d", static_cast<int>(len) / 60, static_cast<int>(len) % 60);
        std::snprintf(text[n][2], sizeof text[n][2], "Press A: watch it round your car when the menu closes. Made %s.",
                      s.made);
        r.key         = keys[n];
        r.label       = text[n][0];
        r.value       = text[n][1];
        r.description = text[n][2];
        r.footer      = kPageFooter;
        ++n;
    }
    if (!n) {
        set_one_row(kPageSaved, "None", "No saved cinematics yet", nullptr,
                    "Save one on Director Mode's SAVED tab: open it, then LB to SAVED, then A.");
        return;
    }
    g_api->set_page_rows(g_mod, kPageSaved, rows, n);
}

// The title screen's WATCH A CINEMATIC (1.0; S11): the used slots as they were at this launch (the platform copies
// the list in fh2mod_init). X if it's free, else the platform's next. A pick starts the game; the session plays the
// slot once it's in free roam with the car still.
int g_title_slot[kMaxSlots]; // the list's positions to slot numbers
int title_choose(void*, const char*, uint32_t choice) {
    if (choice < static_cast<uint32_t>(kMaxSlots) && g_title_slot[choice] > 0) session_watch(g_title_slot[choice]);
    return FH2_TITLE_START;
}
void add_title_list() {
    if (!g_hud_added) { // it could never open to play one
        log_line("Director Mode has no HUD layer this session, so the title screen has no WATCH A CINEMATIC.");
        return;
    }
    static char text[kMaxSlots][48];
    static const char* choices[kMaxSlots];
    uint32_t n = 0;
    for (int i = 0; i < saved_count() && i < kMaxSlots; ++i) {
        const SlotInfo& s = saved_slot(i);
        if (!s.used) continue;
        const float len = shot_length(s.shot);
        std::snprintf(text[n], sizeof text[n], "Slot %d - %.20s - %d:%02d", i + 1, s.name, static_cast<int>(len) / 60,
                      static_cast<int>(len) % 60);
        choices[n]        = text[n];
        g_title_slot[n++] = i + 1;
    }
    if (!n) {
        log_line("Director Mode has no saved cinematics yet, so the title screen has no WATCH A CINEMATIC.");
        return;
    }
    FH2TitleEntry e{};
    e.size         = sizeof e;
    e.key          = "Watch";
    e.label        = "Watch a cinematic";
    e.button       = FH2_BUTTON_X;
    e.choices      = choices;
    e.choice_count = n;
    e.on_choose    = title_choose;
    e.list_title   = "Watch a cinematic";
    e.list_message = "It plays round your car once you're in free roam with the car standing still.";
    if (g_api->add_title_entry(g_mod, &e))
        log_line("The title screen's WATCH A CINEMATIC lists %u saved cinematic%s.", n, n == 1 ? "" : "s");
    else log_line("Director Mode couldn't add its title-screen entry (the line above says why).");
}

void page_open(void*, const char* page) {
    if (!page) return;
    if (!std::strcmp(page, kPagePutBack)) {
        if (kPutBackOnOpen) request_put_back(WHY_PAGE, true);
        put_back_rows();
    } else if (!std::strcmp(page, kPageTour))
        tour_rows();
    else if (!std::strcmp(page, kPageSaved))
        saved_rows();
}
void page_select(void*, const char* page, const char* row) {
    if (!page || !row) return;
    if (!std::strcmp(page, kPagePutBack) && !std::strcmp(row, "PutBack")) {
        request_put_back(WHY_PAGE, true); // the menu is up: B1's hand-back ran, and the tick runs while paused
        session_request(REQ_PAGE_PUT_BACK); // its tip card, once the mode is closed
        g_put_at.store(session_opens());
        set_one_row(kPagePutBack, "PutBack", kPutBackRow, "Done", kPutBackDone);
        hud_sound(FH2_SOUND_INFO); // the press is heard at once; the page shows "Done" when it's next written
    } else if (!std::strcmp(page, kPageSaved) && row[0] == 'S') {
        const int slot = std::atoi(row + 1);
        if (slot >= 1 && slot <= kMaxSlots && saved_slot(slot - 1).used) {
            session_watch(slot);
            g_watch_at.store(slot);
            g_watch_opens.store(session_opens());
            hud_sound(FH2_SOUND_INFO);
            log_line("MODS > Saved cinematics: slot %d plays once the menu closes.", slot);
        }
    } else if (!std::strcmp(page, kPageTour) && !std::strcmp(row, "Tour")) {
        session_request(REQ_TOUR_RESET);
        g_tour_at.store(session_opens());
        set_one_row(kPageTour, "Tour", kTourRow, "Done", kTourDone);
        hud_sound(FH2_SOUND_INFO);
    }
}

void on_setting(void*, const char* key, int value) {
    if (!key) return;
    char v[16];
    if (!std::strcmp(key, "Feel")) {
        static const char* const kFeel[] = {"Smooth", "Normal", "Snappy"};
        const int f = value < 0 ? 0 : value > 2 ? 2 : value;
        live_feel().store(f);
        session_request(REQ_FEEL);
        store_save_key("DirectorMode", "CameraFeel", kFeel[f]);
    } else if (!std::strcmp(key, "Tips")) {
        const int on = value == 0 ? 1 : 0; // the row's choices are On, Off
        live_tips().store(on);
        session_request(REQ_TIPS);
        std::snprintf(v, sizeof v, "%d", on);
        store_save_key("DirectorMode", "Tips", v);
    } else if (!std::strcmp(key, "Look")) { // 1.0
        const int inv = value == 1 ? 1 : 0; // Normal, Inverted
        live_look().store(inv);
        std::snprintf(v, sizeof v, "%d", inv);
        store_save_key("DirectorMode", "InvertLook", v);
    } else if (!std::strcmp(key, "Notes")) { // 1.0
        const int on = value == 1 ? 1 : 0; // Off, On
        live_notes().store(on);
        std::snprintf(v, sizeof v, "%d", on);
        store_save_key("DirectorMode", "SessionNotes", v);
    } else if (!std::strcmp(key, "Tools")) { // 1.0
        const int adv = value == 1 ? 1 : 0; // Basic, Advanced
        live_tools().store(adv);
        session_request(REQ_TOOLS);
        store_save_key("DirectorMode", "Tools", adv ? "Advanced" : "Basic");
    }
}

void on_hotkey(void*, const char* key) {
    if (!key) return;
    if (!std::strcmp(key, "Open")) {
        // With Director Mode off nothing runs on the game thread to show why, so the refusal goes up from here
        // (SPEC 4.1; the layer's calls are any-thread).
        if (g_online) { // 0.1.6: nothing started (adapter_init_online), so the key only says why
            if (hud_present()) ui_refuse_off(REFUSE_ONLINE);
            log_line("Director Mode is off in online play, so its key only says so.");
        } else if (mode() == MODE_OFF) {
            if (hud_present()) ui_refuse_off();
            log_line("Director Mode is off, so its key does nothing (the lines above say why).");
        } else session_request(REQ_TOGGLE);
    } else if (!std::strcmp(key, "PutBack"))
        request_put_back(WHY_KEY, false); // posts, and gives back what's safe from here if the tick has stopped
}

void on_rebind(void*, const char* key, uint32_t vk, uint32_t mods, uint32_t pad) {
    if (!key) return;
    char a[16], b[16], c[16];
    std::snprintf(a, sizeof a, "%u", vk);
    std::snprintf(b, sizeof b, "%u", mods);
    std::snprintf(c, sizeof c, "%u", pad);
    if (!std::strcmp(key, "Open")) {
        input_set_chord(pad, vk, mods);
        store_save_key("Keys", "OpenKey", a);
        store_save_key("Keys", "OpenKeyMods", b);
        store_save_key("Keys", "OpenPad", c);
        log_line("Director Mode's open key is now %u (modifiers %u) and its chord 0x%X; saved to DirectorMode.ini.", vk,
                 mods, pad);
    } else if (!std::strcmp(key, "PutBack")) {
        store_save_key("Keys", "PutBackKey", a);
        store_save_key("Keys", "PutBackKeyMods", b);
        log_line("Director Mode's put-back key is now %u (modifiers %u); saved to DirectorMode.ini. The game's own "
                 "frame keeps watching the old one until the next launch.",
                 vk, mods);
    }
}

// ---- adding everything in fh2mod_init (SPEC 14) --------------------------------------------------------------------

void add_open_hotkey() {
    const Settings& s = settings();
    FH2Hotkey open{};
    open.size      = sizeof open;
    open.key       = "Open";
    open.label     = "Director Mode";
    open.vk        = s.open_vk;
    open.modifiers = s.open_mods;
    open.pad_chord = s.open_pad;
    open.on_press  = on_hotkey;
    open.on_rebind = on_rebind;
    if (!g_api->add_hotkey(g_mod, &open)) log_line("Director Mode couldn't add its hotkey (the line above says why).");
}

void add_rows_pages_keys() {
    const Settings& s = settings();
    // Settings > MODS: Camera feel and Tips (FH2_SETTING_CHOICE, API 9).
    static const char* const kFeel[] = {"Smooth", "Normal", "Snappy"};
    static const char* const kOnOff[] = {"On", "Off"};
    FH2Setting feel{};
    feel.size         = sizeof feel;
    feel.key          = "Feel";
    feel.label        = "Camera feel";
    feel.description  = "How the camera eases into your stick moves. Smooth suits slow, filmic moves; Snappy follows "
                        "the sticks closely.";
    feel.value        = s.feel;
    feel.on_change    = on_setting;
    feel.kind         = FH2_SETTING_CHOICE;
    feel.choices      = kFeel;
    feel.choice_count = 3;
    if (!g_api->add_setting(g_mod, &feel)) log_line("Director Mode couldn't add its Camera feel row (the line above says why).");
    // 1.0: Look and Tools (S12's order: Camera feel, Look, Tools, Tips).
    static const char* const kLook[]  = {"Normal", "Inverted"};
    static const char* const kTools[] = {"Basic", "Advanced"};
    FH2Setting look{};
    look.size         = sizeof look;
    look.key          = "Look";
    look.label        = "Look";
    look.description  = "Inverted turns the right stick's and the mouse's up and down round.";
    look.value        = s.invert_look ? 1 : 0;
    look.on_change    = on_setting;
    look.kind         = FH2_SETTING_CHOICE;
    look.choices      = kLook;
    look.choice_count = 2;
    if (!g_api->add_setting(g_mod, &look)) log_line("Director Mode couldn't add its Look row (the line above says why).");
    FH2Setting tools{};
    tools.size         = sizeof tools;
    tools.key          = "Tools";
    tools.label        = "Tools";
    tools.description  = "Advanced adds the LENS tab (zoom and roll on the pad) and the keys [ ] to roll and \\ to "
                         "level the picture.";
    tools.value        = s.tools ? 1 : 0;
    tools.on_change    = on_setting;
    tools.kind         = FH2_SETTING_CHOICE;
    tools.choices      = kTools;
    tools.choice_count = 2;
    if (!g_api->add_setting(g_mod, &tools)) log_line("Director Mode couldn't add its Tools row (the line above says why).");
    FH2Setting tips{};
    tips.size         = sizeof tips;
    tips.key          = "Tips";
    tips.label        = "Tips";
    tips.description  = "The tour and the tips on the tip card, each shown once. Refusals and confirmations always "
                        "show.";
    tips.value        = s.tips ? 0 : 1;
    tips.on_change    = on_setting;
    tips.kind         = FH2_SETTING_CHOICE;
    tips.choices      = kOnOff;
    tips.choice_count = 2;
    if (!g_api->add_setting(g_mod, &tips)) log_line("Director Mode couldn't add its Tips row (the line above says why).");
    static const char* const kOffOn[] = {"Off", "On"};
    FH2Setting notes{};
    notes.size         = sizeof notes;
    notes.key          = "Notes";
    notes.label        = "Session notes";
    notes.description  = "For testers: writes what you do in Director Mode to fh2-mods\\DirectorMode\\session-notes.txt, "
                         "with times but no names or places. Nothing is sent anywhere.";
    notes.value        = s.session_notes ? 1 : 0;
    notes.on_change    = on_setting;
    notes.kind         = FH2_SETTING_CHOICE;
    notes.choices      = kOffOn;
    notes.choice_count = 2;
    if (!g_api->add_setting(g_mod, &notes))
        log_line("Director Mode couldn't add its Session notes row (the line above says why).");

    // The pages, in S12's order (1.0): Saved cinematics, Controls, Run the tour again, Put everything back now.
    FH2Page sav{};
    sav.size        = sizeof sav;
    sav.key         = kPageSaved;
    sav.title       = "Saved cinematics";
    sav.label       = "Saved cinematics";
    sav.description = "Your saved cinematics. Press A on one to watch it round your car once the menu closes.";
    sav.on_open     = page_open;
    sav.on_select   = page_select;
    if (g_api->add_page(g_mod, &sav)) saved_rows();
    else log_line("Director Mode couldn't add its Saved cinematics page (the line above says why).");
    FH2Page ctl{};
    ctl.size        = sizeof ctl;
    ctl.key         = kPageControls;
    ctl.title       = "Controls";
    ctl.label       = "Controls";
    ctl.description = "Every button and key Director Mode uses, on each of its tabs.";
    if (g_api->add_page(g_mod, &ctl)) {
        static FH2PageRow rows[96];
        const int n = ui_controls_page(rows, 96);
        if (n > 0) g_api->set_page_rows(g_mod, kPageControls, rows, static_cast<uint32_t>(n));
        else log_line("Director Mode's Controls page has no rows.");
    } else log_line("Director Mode couldn't add its Controls page (the line above says why).");
    FH2Page put{};
    put.size        = sizeof put;
    put.key         = kPagePutBack;
    put.title       = "Put everything back now";
    put.label       = "Put everything back now";
    put.description = kPutBackList;
    put.on_open     = page_open;
    put.on_select   = page_select;
    if (g_api->add_page(g_mod, &put)) put_back_rows();
    else log_line("Director Mode couldn't add its Put everything back now page (the line above says why).");
    FH2Page tour{};
    tour.size        = sizeof tour;
    tour.key         = kPageTour;
    tour.title       = "Run the tour again";
    tour.label       = "Run the tour again";
    tour.description = kTourList;
    tour.on_open     = page_open;
    tour.on_select   = page_select;
    if (g_api->add_page(g_mod, &tour)) tour_rows();
    else log_line("Director Mode couldn't add its Run the tour again page (the line above says why).");

    // The hotkeys (API 9): open and leave; put everything back (no chord: the pad may be what's stuck).
    add_open_hotkey();
    FH2Hotkey back{};
    back.size      = sizeof back;
    back.key       = "PutBack";
    back.label     = "Put everything back";
    back.vk        = s.back_vk;
    back.modifiers = s.back_mods;
    back.pad_chord = 0;
    back.on_press  = on_hotkey;
    back.on_rebind = on_rebind;
    if (!g_api->add_hotkey(g_mod, &back))
        log_line("Director Mode couldn't add its put-back key (the line above says why); the game's own frame still "
                 "watches Ctrl+Backspace.");
    add_title_list();
}

} // namespace

// ---- public ------------------------------------------------------------------------------------------------------------

namespace {
// The start of both inits: the clock, DirectorMode.log, the HUD layer's interface and the first two lines.
void begin_session(const FH2ModApi* a, FH2Mod* m, const wchar_t* fh2mods_dir) {
    g_api = a;
    g_mod = m;
    QueryPerformanceFrequency(&g_qpf);
    QueryPerformanceCounter(&g_t0);
    InitializeCriticalSection(&g_log_cs);
    g_log_cs_ok = true;
    // DirectorMode.log in fh2-mods, the previous session's kept as DirectorMode.previous.log (SPEC 12.3).
    if (fh2mods_dir && fh2mods_dir[0]) {
        wchar_t path[MAX_PATH], prev[MAX_PATH];
        std::swprintf(path, MAX_PATH, L"%ls\\DirectorMode.log", fh2mods_dir);
        std::swprintf(prev, MAX_PATH, L"%ls\\DirectorMode.previous.log", fh2mods_dir);
        if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) MoveFileExW(path, prev, MOVEFILE_REPLACE_EXISTING);
        g_log = _wfopen(path, L"w");
    }
    // The HUD layer (fh2mod_hud.h): offered before any mod starts, so it's there in fh2mod_init.
    if (a && a->api_version >= 2 && a->get_interface)
        g_hud = static_cast<const FH2HudInterface*>(a->get_interface(FH2_HUD_INTERFACE, FH2_HUD_INTERFACE_VERSION));
    if (g_hud && g_hud->size < sizeof(FH2HudInterface)) g_hud = nullptr;
    const char* session = a && a->api_version >= 9 && a->session_id ? a->session_id() : "?";
    log_line("Director Mode %s (test build), platform %s (API %u), HUD layer %s, session %s.", DM_VERSION,
             a && a->platform_version ? a->platform_version : "?", a ? a->api_version : 0u,
             g_hud ? "found v1" : "missing", session ? session : "?");
    log_line("This is a private test build: don't share its clips or screenshots anywhere public. Its lines are in "
             "DirectorMode.log, platform.log and the copies in fh2-mods\\platform-logs, so don't post any of those "
             "publicly while you test it; send logs only to the person who gave it to you.");
}
} // namespace

// Online play (0.1.6). The platform only starts an offline-only mod online when the player has switched its "Load when
// playing online" row on; Director Mode still can't run there (freezing the world in a shared session: D5), but it
// used to stop without a word, so F3 seemed broken (the first tester's log, 6 November). Now the title screen and
// the key say why and what to do.
void adapter_init_online(const FH2ModApi* a, FH2Mod* m, const wchar_t* fh2mods_dir) {
    g_online = true;
    begin_session(a, m, fh2mods_dir);
    log_line("Director Mode stays off: it's for offline play, and this game was started from FH2MP's launcher "
             "(online play). Its key and the title screen say so; start the game without FH2MP's launcher to use it.");
    store_load(fh2mods_dir); // the ini's keys, for the open key's binding
    if (g_hud) {
        FH2HudLayer layer{};
        layer.size      = sizeof layer;
        layer.parts     = FH2_HUD_PART_TIP; // the refusal's card alone
        layer.lease_ms  = 10000;
        layer.on_status = on_status;
        g_hud_added     = g_hud->add_hud_layer(g_mod, &layer) == 1;
        if (!g_hud_added) log_line("Director Mode couldn't add its HUD layer (the line above says why), so its key only logs.");
    }
    add_open_hotkey();
    a->set_notice(m, "DIRECTOR MODE IS OFF IN ONLINE PLAY\nSTART WITHOUT FH2MP'S LAUNCHER");
}

bool adapter_init(const FH2ModApi* a, FH2Mod* m, const wchar_t* fh2mods_dir) {
    begin_session(a, m, fh2mods_dir);
    store_load(fh2mods_dir);
    notes_init(store_dir(), settings().session_notes); // 1.0: session notes (off unless asked for)
    saved_load(store_dir()); // 1.0: SAVED's slots
    input_set_chord(settings().open_pad, settings().open_vk, settings().open_mods);
    if (g_hud) {
        FH2HudLayer layer{};
        layer.size      = sizeof layer;
        layer.parts     = FH2_HUD_PART_BAR | FH2_HUD_PART_CHIPS | FH2_HUD_PART_TIP | FH2_HUD_PART_PANEL |
                      FH2_HUD_PART_COUNTDOWN;
        layer.lease_ms  = 10000;
        layer.on_status = on_status;
        g_hud_added     = g_hud->add_hud_layer(g_mod, &layer) == 1;
        if (!g_hud_added) log_line("Director Mode couldn't add its HUD layer (the line above says why), so it stays closed.");
    } else
        log_line("Director Mode found no HUD layer on this platform (another mod's zip may have put released 2.8.0 back), "
                 "so it stays closed. Copy the RC's two platform files again.");
    add_rows_pages_keys();
    // The title-screen notice (C1 every launch while the layer is missing; the first launch's otherwise).
    if (!g_hud_added) a->set_notice(m, "DIRECTOR MODE IS OFF: NO HUD LAYER\nINSTALL ITS PLATFORM FILES AGAIN");
    else if (!progress().first_launch_done) // marked done by the session once free roam is reached (main.cpp)
        a->set_notice(m, "DIRECTOR MODE: LB+RB+X OR F3\nIN FREE ROAM");
    else a->set_notice(m, ""); // the platform keeps notices in fh2-mods\notices\, so the old one is cleared
    if (a->request_save_snapshot && !a->request_save_snapshot(m, "Director Mode test build", 10))
        log_line("Director Mode asked for a copy of the saves, but the platform won't make one (the line above says why).");
    return true;
}

const FH2ModApi* api() { return g_api; }
void* adapter_wait_for_code() { return g_api && g_api->wait_for_code ? g_api->wait_for_code(0xFFFFFFFFu) : nullptr; }
FH2Mod* mod() { return g_mod; }
PlatformOps* platform_ops() { return &g_adapter; }
uint64_t now_ms() { return qpc_ms(); }

void log_line(const char* fmt, ...) {
    char line[1600];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    write_both(line);
}
void log_own(const char* fmt, ...) {
    char line[1600];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    write_own(line);
}

bool hud_present() { return g_hud && g_hud_added; }
uint32_t hud_bits() { return hud_present() ? g_hud->hud_status(g_mod) : 0; }
uint32_t hud_status_seen() { return g_hud_seen.load(std::memory_order_acquire); }
bool hud_set(const FH2HudState& s) { return hud_present() && g_hud->set_hud_state(g_mod, &s) == 1; }
bool hud_show(uint32_t parts) { return hud_present() && g_hud->show_hud_layer(g_mod, parts) == 1; }
bool hud_value(int which, float v) { return hud_present() && g_hud->set_hud_value(g_mod, which, v) == 1; }
bool hud_pulse() { return hud_present() && g_hud->pulse_hud(g_mod, FH2_HUD_PULSE_SHUTTER) == 1; }
bool hud_sound(uint32_t sound) { return hud_present() && g_hud->play_ui_sound(g_mod, sound) == 1; }

// Vista (vista_shots.h) brings a car's cards in at set moments of a camera move, and Director Mode moves the camera.
// Without Vista, or with one whose interface is older than this build knows, nothing happens and nothing is logged.
void vista_find() {
    if (g_vista || !g_api || g_api->api_version < 2 || !g_api->get_interface) return;
    const auto* v =
        static_cast<const VistaShots*>(g_api->get_interface(VISTA_SHOTS_INTERFACE, VISTA_SHOTS_INTERFACE_VERSION));
    if (!v || v->size < sizeof(VistaShots) || !v->shot) return;
    g_vista = v;
    log_line("Vista is installed: Director Mode tells it which shot is playing, so its cards can come in on cue.");
}
void vista_shot(uint32_t id, const char* name, float at, float length, uint32_t flags) {
    if (g_vista) g_vista->shot(id, name, at, length, flags);
}

} // namespace dm
