// Director Mode: the exe harness's stand-in for FH2MP.dll (tests/run_harness.sh with DM_HARNESS_ONLINE set). The
// platform counts the game as online when a file of that name is in fh2-mods and FH2MP_TOKEN is set (its
// detect_online); this one exports nothing, so the platform loads it and moves on. Never in a drop.
#include <windows.h>

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    (void)instance;
    (void)reason;
    (void)reserved;
    return TRUE;
}
