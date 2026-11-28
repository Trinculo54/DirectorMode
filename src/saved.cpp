// Director Mode: SAVED (1.0), the cinematic slots. Owner: screens. A slot keeps a shot and its scene in a file of its
// own, and plays round the car wherever it is next, on Director Mode's own camera (the same evaluator as SHOT's
// playback, so a saved shot plays exactly as it previewed).
//
// Files: fh2-mods\DirectorMode\slots\slot-NN.txt: Version=1, Name, Made, then work.txt's Scene and Key lines (the same
// text, store_shot_lines and store_parse_shot). An overwritten or deleted slot's file is moved to slot-NN.bak.txt
// first, so nothing is ever deleted. The writer thread writes them (store_write_file, store_move_file, in order);
// the slots are read once, in fh2mod_init (saved_load), and kept in memory. The first launch of 1.0 (no slots folder
// yet) writes slot 1's sample, the ORBIT recipe in golden hour.
//
// SAVED's controls (game thread): the d-pad up and down choose a slot; A saves the shot and scene into an empty slot;
// on a used one A tapped makes the slot's shot your shot and goes to SHOT (as RECIPES' A keeps a recipe; your scene
// stays yours), A held replaces the slot and X held deletes it; X undoes and Ctrl+Shift+Z redoes any of them (the
// session's, through saved_snapshot and saved_apply, or the shot's own entry); Y plays the slot (the session shows
// SHOT's playing screen with the slot's shot and scene, then comes back); B leaves. The camera flies as on SCENE.
#include "director.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <cwchar>

namespace dm {
namespace {

SlotInfo g_slots[kMaxSlots];
int g_count = kDefaultSlots;
int g_sel   = 0;
wchar_t g_dir[MAX_PATH];

int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void slot_path(int i, const wchar_t* ext, wchar_t* out) {
    std::swprintf(out, MAX_PATH, L"%ls\\slot-%02d%ls", g_dir, i + 1, ext);
}

// The short names of SCENE's looks 1-7 (ui.cpp's kLookNames without the time and weather): a slot's name.
const char* const kLookShort[8] = {"", "Golden hour", "Midday", "Overcast", "Dusk", "Night", "Storm", "Dawn"};

// A slot's name from its scene: the look, else the time, else "As it was". ASCII: the title screen's list and the Mods
// page show it too.
void name_for(const SceneValues& v, char* out, std::size_t n) {
    if (v.look >= 1 && v.look <= 7) std::snprintf(out, n, "%s", kLookShort[v.look]);
    else if (v.time_min >= 0) std::snprintf(out, n, "%02d:%02d", v.time_min / 60, v.time_min % 60);
    else std::snprintf(out, n, "As it was");
}

void made_now(char* out, std::size_t n) {
    static const char* const kMon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    SYSTEMTIME t{};
    GetLocalTime(&t);
    std::snprintf(out, n, "%u %s %u %02u:%02u", t.wDay, kMon[(t.wMonth + 11) % 12], t.wYear, t.wHour, t.wMinute);
}

// Copies `src` into `out` keeping printable ASCII only (a hand-edited file can't put anything else on screen).
void ascii_copy(char* out, std::size_t n, const char* src) {
    std::size_t k = 0;
    for (; src && *src && k + 1 < n; ++src)
        if (*src >= 0x20 && *src < 0x7F) out[k++] = *src;
    out[k] = 0;
}

void write_slot(int i) {
    const SlotInfo& s = g_slots[i];
    static char text[8192];
    int k = std::snprintf(text, sizeof text,
                          "; Director Mode's saved cinematic, slot %d. SAVED and the title screen read it; delete it "
                          "(or empty the slot in SAVED) to free the slot.\r\nVersion=1\r\nName=%s\r\nMade=%s\r\n",
                          i + 1, s.name, s.made);
    if (k < 0) return;
    store_shot_lines(s.shot, s.scene, text + k, sizeof text - static_cast<std::size_t>(k));
    wchar_t path[MAX_PATH];
    slot_path(i, L".txt", path);
    store_write_file(path, text);
}

// The slot's file goes to its .bak (replacing an older backup): the slot is empty or about to be rewritten.
void back_up_slot(int i) {
    wchar_t from[MAX_PATH], to[MAX_PATH];
    slot_path(i, L".txt", from);
    slot_path(i, L".bak.txt", to);
    store_move_file(from, to);
}

bool read_slot(int i, SlotInfo& s) {
    wchar_t path[MAX_PATH];
    slot_path(i, L".txt", path);
    static char text[16384], copy[16384];
    std::size_t got = 0;
    if (!store_read_text(path, text, sizeof text, got)) return false;
    std::memcpy(copy, text, got + 1);
    s = SlotInfo{};
    for (char* line = std::strtok(copy, "\r\n"); line; line = std::strtok(nullptr, "\r\n")) {
        if (!std::strncmp(line, "Name=", 5)) ascii_copy(s.name, sizeof s.name, line + 5);
        else if (!std::strncmp(line, "Made=", 5)) ascii_copy(s.made, sizeof s.made, line + 5);
    }
    const char* why = nullptr;
    if (!store_parse_shot(text, s.shot, s.scene, why) || s.shot.count < 2) {
        log_line("Director Mode's slot %d (slot-%02d.txt) can't be used (%s), so SAVED shows it empty; the file is left "
                 "as it is.",
                 i + 1, i + 1, why ? why : "it holds fewer than 2 keys");
        s = SlotInfo{};
        return false;
    }
    if (!s.name[0]) name_for(s.scene, s.name, sizeof s.name);
    s.used = true;
    return true;
}

void make_sample() {
    SlotInfo& s = g_slots[0];
    s           = SlotInfo{};
    RecipeAdjust a{};
    a.radius_scale = 1.0;
    recipe_keys(recipe(GROUP_MOVES, 0), a, s.shot); // ORBIT
    s.scene          = SceneValues{1, 0, 18 * 60 + 30, WX_CLEAR, 0, 0, 0}; // Golden hour: 18:30, clear
    std::snprintf(s.name, sizeof s.name, "Sample: Golden orbit");
    made_now(s.made, sizeof s.made);
    s.used = s.shot.count >= 2;
    if (s.used) write_slot(0);
}

} // namespace

// ---- public ----------------------------------------------------------------------------------------------------------

void saved_load(const wchar_t* work_dir) {
    g_count = clampi(settings().slot_count, 1, kMaxSlots);
    for (SlotInfo& s : g_slots) s = SlotInfo{};
    g_sel = 0;
    if (!work_dir || !work_dir[0]) return;
    std::swprintf(g_dir, MAX_PATH, L"%ls\\slots", work_dir);
    const DWORD attr = GetFileAttributesW(g_dir);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        CreateDirectoryW(g_dir, nullptr);
        make_sample();
        log_line("Director Mode made its slots folder (fh2-mods\\DirectorMode\\slots) with a sample in slot 1.");
    }
    int used = 0;
    for (int i = 0; i < kMaxSlots; ++i) {
        if (g_slots[i].used) {
            ++used;
            continue;
        }
        used += read_slot(i, g_slots[i]) ? 1 : 0;
    }
    int beyond = 0;
    for (int i = g_count; i < kMaxSlots; ++i) beyond += g_slots[i].used ? 1 : 0;
    log_line("SAVED: %d slots, %d of them used.%s", g_count, used - beyond,
             beyond ? " Slots past SlotCount in DirectorMode.ini are kept but not shown." : "");
}

int saved_count() { return g_count; }
const SlotInfo* saved_slots() { return g_slots; }
const SlotInfo& saved_slot(int i) { return g_slots[clampi(i, 0, kMaxSlots - 1)]; }
int saved_selected() { return g_sel; }
int saved_used() {
    int n = 0;
    for (int i = 0; i < g_count; ++i) n += g_slots[i].used ? 1 : 0;
    return n;
}

void saved_enter(const Frame& f) {
    (void)f;
    // On the first empty slot (S8), else where it was.
    for (int i = 0; i < g_count; ++i)
        if (!g_slots[i].used) {
            g_sel = i;
            return;
        }
    g_sel = clampi(g_sel, 0, g_count - 1);
}

void saved_snapshot(int slot, UndoEntry& e) {
    const int i   = clampi(slot, 0, kMaxSlots - 1);
    e.slot        = i;
    e.slot_used   = g_slots[i].used;
    e.shot        = g_slots[i].shot;
    e.scene       = g_slots[i].scene;
    std::memcpy(e.slot_name, g_slots[i].name, sizeof e.slot_name);
    std::memcpy(e.slot_made, g_slots[i].made, sizeof e.slot_made);
}

void saved_apply(const UndoEntry& e) {
    const int i  = clampi(e.slot, 0, kMaxSlots - 1);
    SlotInfo& s  = g_slots[i];
    const bool was = s.used;
    if (was) back_up_slot(i);
    s = SlotInfo{};
    if (e.slot_used) {
        s.used  = true;
        s.shot  = e.shot;
        s.scene = e.scene;
        std::memcpy(s.name, e.slot_name, sizeof s.name);
        std::memcpy(s.made, e.slot_made, sizeof s.made);
        s.name[sizeof s.name - 1] = s.made[sizeof s.made - 1] = 0;
        write_slot(i);
    }
    g_sel = i < g_count ? i : g_sel;
    log_line("SAVED: slot %d is %s again.", i + 1, e.slot_used ? "as it was" : "empty");
}

void saved_frame(const Frame& f, TabOut& out) {
    out              = TabOut{};
    const Buttons& b = f.in.b;
    const int n      = g_count;
    g_sel            = clampi(g_sel, 0, n - 1);
    SlotInfo& s      = g_slots[g_sel];
    out.hold_mask    = bit(BTN_R3) | (s.used ? bit(BTN_A) | bit(BTN_X) | bit(BTN_Y) : 0u); // Y held: Action
    const uint32_t ud = b.pressed | b.repeat;
    if (ud & bit(BTN_UP)) g_sel = (g_sel + n - 1) % n;
    else if (ud & bit(BTN_DOWN)) g_sel = (g_sel + 1) % n;
    if (ud & (bit(BTN_UP) | bit(BTN_DOWN))) return; // the slot changed: the other buttons act next tick on the new one
    const Shot& now = shot_get();
    auto save_here = [&](int what) {
        if (now.count < 2) {
            tip_post(TIP_SAVE_REFUSED, static_cast<int>(now.count)); // a refusal: the ERROR sound with it
            return;
        }
        UndoEntry e{};
        e.kind = UNDO_SLOT;
        e.what = what;
        e.a    = g_sel + 1;
        saved_snapshot(g_sel, e);
        undo_push_change(e);
        if (s.used) back_up_slot(g_sel);
        s       = SlotInfo{};
        s.used  = true;
        s.shot  = now;
        s.scene = scene_get();
        s.scene.speed = 0;
        name_for(s.scene, s.name, sizeof s.name);
        made_now(s.made, sizeof s.made);
        write_slot(g_sel);
        hud_pulse();
        hud_sound(FH2_SOUND_SHUTTER);
        tip_post(what == UNDO_SLOT_SAVED ? TIP_SAVED : TIP_SLOT_REPLACED, g_sel + 1);
        log_line("SAVED: slot %d %s: %u keys, %.1f s, \"%s\".", g_sel + 1, what == UNDO_SLOT_SAVED ? "saved" : "replaced",
                 s.shot.count, shot_length(s.shot), s.name);
    };
    if (!s.used) {
        if (b.pressed & bit(BTN_A)) save_here(UNDO_SLOT_SAVED);
        if ((b.pressed & bit(BTN_Y)) || f.in.action) tip_post(TIP_SLOT_EMPTY, g_sel + 1);
    } else {
        if (b.held & bit(BTN_A)) save_here(UNDO_SLOT_REPLACED);
        else if ((b.tapped & bit(BTN_A)) && shot_keep(s.shot, g_sel + 1)) {
            // The slot's shot is your shot now, to work on or to play round a take (TAKES' Your shot). The shot you had
            // is one undo away, and the slot itself is untouched.
            // 0.3.8: the slot's scene comes with it, as when the slot plays (GAME SPEED and WHEN YOU LEAVE stay yours):
            // on 12 November the look was set by hand after this. The same undo entry holds the scene before.
            UndoEntry e{};
            if (undo_pop(e)) {
                e.scene = scene_get();
                undo_push_entry(e);
            }
            SceneValues v = s.scene;
            v.speed       = scene_get().speed;
            v.leave       = scene_get().leave;
            scene_set(v, "a saved slot's scene, with its shot");
            hud_pulse();
            hud_sound(FH2_SOUND_SHUTTER);
            tip_post(TIP_SLOT_OPENED, g_sel + 1);
            out.to_shot = true;
            notes_event("Made slot %d the shot.", g_sel + 1);
            log_line("SAVED: slot %d is your shot now: %u keys, %.1f s, \"%s\".", g_sel + 1, s.shot.count,
                     shot_length(s.shot), s.name);
        }
        if (b.held & bit(BTN_X)) {
            UndoEntry e{};
            e.kind = UNDO_SLOT;
            e.what = UNDO_SLOT_DELETED;
            e.a    = g_sel + 1;
            saved_snapshot(g_sel, e);
            undo_push_change(e);
            back_up_slot(g_sel);
            s = SlotInfo{};
            tip_post(TIP_SLOT_DELETED, g_sel + 1);
            log_line("SAVED: slot %d emptied (its file is kept as slot-%02d.bak.txt).", g_sel + 1, g_sel + 1);
        }
        if ((b.held & bit(BTN_Y)) || f.in.action) {
            out.play_slot = g_sel + 1;
            out.action    = true;
        } else if ((b.pressed | b.tapped) & bit(BTN_Y)) out.play_slot = g_sel + 1;
    }
    if (b.pressed & bit(BTN_B)) out.leave = true;
    // The camera, as on SCENE.
    if (b.held & bit(BTN_R3)) cam_back_to_car(f.car);
    else if (b.tapped & bit(BTN_R3)) cam_set_follow(!cam().follow, f.car);
    if ((b.pressed | b.tapped) & bit(BTN_L3)) cam_cycle_speed(+1);
    if (f.in.speed_step < 0) cam_cycle_speed(-1);
    else if (f.in.speed_step > 0) cam_cycle_speed(+2);
    cam_fly(f);
}

} // namespace dm
