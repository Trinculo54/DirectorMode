// Director Mode: session notes for testers (1.0; the design's "collecting it without telemetry"). Owner: spine. Off by
// default: the Mods page's Session notes row or SessionNotes=1 in DirectorMode.ini turns them on, live.
//
// fh2-mods\DirectorMode\session-notes.txt gets one plain sentence per thing the player does, timed from the game's
// start ("0:00:12 Opened Director Mode (pad chord)."), and a summary each time Director Mode closes. No player names,
// gamertags, paths or positions. Each line is written as it happens (WriteFile, appended): Azimuth ends the game with
// TerminateProcess and nothing runs at exit, but a written line is the system's to keep by then. Nothing is sent
// anywhere; the README says where the file is, and testers paste it into their report if they choose to.
//
// Game thread only (the session, the tabs and the tip card call it), except notes_init and live_notes.
#include "director.hpp"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace dm {
namespace {

std::atomic<int> g_live{0};
wchar_t g_path[MAX_PATH];
HANDLE g_file = INVALID_HANDLE_VALUE;
bool g_failed;        // couldn't open it: said once, then quiet
uint64_t g_t0;        // the game's start, for the times
bool g_headed;        // this launch's first line is written
int g_count[NC_COUNT];
uint64_t g_first_still, g_first_play; // ms since g_t0, 0 not yet

bool open_file() {
    if (g_file != INVALID_HANDLE_VALUE) return true;
    if (g_failed || !g_path[0]) return false;
    g_file = CreateFileW(g_path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_file == INVALID_HANDLE_VALUE) {
        g_failed = true;
        log_line("Director Mode couldn't open session-notes.txt (error %lu), so it writes no session notes this time.",
                 GetLastError());
        return false;
    }
    return true;
}

void write_line(const char* text) {
    if (!open_file()) return;
    DWORD wrote = 0;
    WriteFile(g_file, text, static_cast<DWORD>(std::strlen(text)), &wrote, nullptr);
}

void hms(uint64_t ms, char* out, std::size_t n) {
    const uint64_t s = ms / 1000;
    std::snprintf(out, n, "%u:%02u:%02u", static_cast<unsigned>(s / 3600), static_cast<unsigned>(s / 60 % 60),
                  static_cast<unsigned>(s % 60));
}

} // namespace

std::atomic<int>& live_notes() { return g_live; }

void notes_init(const wchar_t* work_dir, int on) {
    g_t0 = now_ms();
    g_live.store(on ? 1 : 0);
    if (work_dir && work_dir[0]) std::swprintf(g_path, MAX_PATH, L"%ls\\session-notes.txt", work_dir);
}

bool notes_on() { return g_live.load(std::memory_order_relaxed) != 0; }

void notes_event(const char* fmt, ...) {
    if (!notes_on()) return;
    char line[400];
    char t[16];
    if (!g_headed) {
        g_headed = true;
        SYSTEMTIME st{};
        GetLocalTime(&st);
        std::snprintf(line, sizeof line,
                      "\r\n---- Director Mode %s, session notes of %04u-%02u-%02u %02u:%02u (times from the game's "
                      "start) ----\r\n",
                      DM_VERSION, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
        write_line(line);
    }
    hms(now_ms() - g_t0, t, sizeof t);
    int k = std::snprintf(line, sizeof line, "%s ", t);
    va_list ap;
    va_start(ap, fmt);
    if (k > 0 && k < static_cast<int>(sizeof line)) k += std::vsnprintf(line + k, sizeof line - k, fmt, ap);
    va_end(ap);
    if (k < 0) return;
    if (k > static_cast<int>(sizeof line) - 3) k = static_cast<int>(sizeof line) - 3;
    line[k++] = '\r';
    line[k++] = '\n';
    line[k]   = 0;
    write_line(line);
}

void notes_count(NoteCount c) {
    if (c < 0 || c >= NC_COUNT) return;
    ++g_count[c];
    const uint64_t at = now_ms() - g_t0;
    if (c == NC_STILL && !g_first_still) g_first_still = at ? at : 1;
    if (c == NC_PLAY && !g_first_play) g_first_play = at ? at : 1;
}

void notes_change(int what, int a) {
    switch (what) {
    case UNDO_KEY_ADDED: notes_count(NC_KEY); notes_event("Added key %d.", a); break;
    case UNDO_KEY_REPLACED: notes_event("Replaced key %d.", a); break;
    case UNDO_KEY_DELETED: notes_event("Deleted key %d.", a); break;
    case UNDO_RECIPE_KEPT: notes_event("Kept a recipe as the shot."); break;
    case UNDO_LENGTH: notes_event("Made the shot shorter or longer while it played."); break;
    case UNDO_LOOK: notes_event("Changed SCENE's look."); break;
    case UNDO_TRAFFIC: notes_event("Changed SCENE's traffic."); break;
    case UNDO_TIME: notes_event("Changed SCENE's time."); break;
    case UNDO_WEATHER: notes_event("Changed SCENE's weather."); break;
    case UNDO_CLOCK: notes_event("Changed SCENE's clock."); break;
    case UNDO_SPEED: notes_event("Changed SCENE's game speed."); break;
    case UNDO_LEAVE: notes_event("Changed SCENE's When you leave."); break;
    case UNDO_SLOT_SAVED: notes_count(NC_SAVE); notes_event("Saved into slot %d.", a); break;
    case UNDO_SLOT_REPLACED: notes_count(NC_SAVE); notes_event("Replaced slot %d.", a); break;
    case UNDO_SLOT_DELETED: notes_event("Emptied slot %d.", a); break;
    case UNDO_KEY_TIME: notes_event("Changed key %d's time.", a); break;
    case UNDO_KEY_MOTION: notes_event("Changed key %d's motion.", a); break;
    case UNDO_TAKE_KEPT: notes_event("Kept a drive as take %d.", a); break;
    case UNDO_TAKE_DELETED: notes_event("Deleted take %d.", a); break;
    default: break;
    }
}

void notes_summary(bool stuck) {
    if (!notes_on()) return;
    char still[16] = "not yet", play[16] = "not yet";
    if (g_first_still) hms(g_first_still, still, sizeof still);
    if (g_first_play) hms(g_first_play, play, sizeof play);
    notes_event("So far: opened %d time%s; first clean frame at %s; first played shot at %s; %d key%s added; %d "
                "play%s; %d Action%s; undo %d, redo %d; back to the car %d time%s; %d slot%s saved; %d refusal%s; %s.",
                g_count[NC_OPEN], g_count[NC_OPEN] == 1 ? "" : "s", still, play, g_count[NC_KEY],
                g_count[NC_KEY] == 1 ? "" : "s", g_count[NC_PLAY], g_count[NC_PLAY] == 1 ? "" : "s", g_count[NC_ACTION],
                g_count[NC_ACTION] == 1 ? "" : "s", g_count[NC_UNDO], g_count[NC_REDO], g_count[NC_BACK],
                g_count[NC_BACK] == 1 ? "" : "s", g_count[NC_SAVE], g_count[NC_SAVE] == 1 ? "" : "s",
                g_count[NC_REFUSAL], g_count[NC_REFUSAL] == 1 ? "" : "s",
                stuck ? "something was still held when it closed (DirectorMode.log says what)" : "nothing stuck");
}

} // namespace dm
