// Director Mode: K1, the tick: CControllerManager::Update 0x141075490 (hook_function, essential). Owner: spine
// (SPEC.txt sections 4.1 and 13.1). Included by ops.cpp, inside its anonymous namespace, after camfix.inc.
//
// CControllerManager::Update(this, float dt) runs once per main-loop iteration, paused or not, called by
// CForza::Update at 0x140226893 (K1b) before the game update, so whatever the tick does lands before the frame it
// changes (CamProbe sessions 1-6). Each tick: the game's own Update first, unguarded (its exceptions must reach its
// own handlers); then the camera-index ring for B4 (camfix.inc); then the ledger (dm::tick_guarded, its own guard);
// then the director's frame (main.cpp's session_tick, through a guard of its own and this one).
//
// Off switch: g_on[HOOK_TICK]. A fault caught in this module's own work (the ring) turns only the ring off; the
// ledger and the frame have guards of their own, so the tick keeps running and can always put everything back.
// Heartbeat: g_hb[HOOK_TICK]. Manifest: K1 in sites.inc. Replaced by: a frame callback on the game thread (#3).

constexpr uintptr_t VA_TICK = 0x141075490; // CControllerManager::Update (K1; called at 0x140226893, K1b)

using TickFn = void (*)(void* manager, float dt);
TickFn o_tick;
std::atomic<void (*)()> g_frame{nullptr}; // the director's frame (ops_set_frame)
bool g_key_was;                            // the put-back key was down last tick
bool g_ring_on = true;                     // the B4 ring (off after a caught fault)

bool game_in_front() {
    HWND w    = GetForegroundWindow();
    DWORD pid = 0;
    if (w) GetWindowThreadProcessId(w, &pid);
    return pid == GetCurrentProcessId();
}

// The put-back key (Ctrl+Backspace by default: [Keys] PutBackKey, PutBackKeyMods), seen by the tick itself so it
// works even if the platform's hotkey thread doesn't (SPEC 3.7).
bool put_back_key_down() {
    const Settings& s = settings();
    if (!s.back_vk) return false;
    if (!(GetAsyncKeyState(static_cast<int>(s.back_vk)) & 0x8000)) return false;
    const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0, shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0,
               alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    return ctrl == ((s.back_mods & 1) != 0) && shift == ((s.back_mods & 2) != 0) && alt == ((s.back_mods & 4) != 0);
}

void ring_body(void*) { camfix_ring_step(); }
struct FrameCall {
    void (*fn)();
};
void frame_body(void* c) { static_cast<FrameCall*>(c)->fn(); }

void d_tick(void* manager, float dt) {
    o_tick(manager, dt); // the game's own first, unguarded
    if (!ready() || !g_on[HOOK_TICK].load(std::memory_order_relaxed)) return;
    g_hb[HOOK_TICK].fetch_add(1, std::memory_order_relaxed);
    unsigned long code = 0;
    if (g_ring_on && !guard(ring_body, nullptr, &code)) {
        g_ring_on = false;
        log_line("Director Mode's camera-index ring failed (exception 0x%08lX, caught), so putting back the car camera "
                 "the chord's RB changed is off for the rest of the session.",
                 code);
    }
    const bool front = game_in_front();
    const bool key   = front && put_back_key_down();
    TickInfo t{front, key && !g_key_was, input_leave_held()};
    g_key_was = key;
    tick_guarded(t);
    if (void (*fn)() = g_frame.load(std::memory_order_acquire)) {
        FrameCall fc{fn};
        if (!guard(frame_body, &fc, &code)) {
            g_frame.store(nullptr, std::memory_order_release);
            log_line("Director Mode's frame failed (exception 0x%08lX, caught outside its own guard), so it puts "
                     "everything back and stays closed for the rest of the session.",
                     code);
            put_back(WHY_FAULT);
        }
    }
}

bool make_tick_hook() {
    g_made[HOOK_TICK] = platform_ops()->hook_function("CControllerManager::Update (Director Mode's tick)",
                                                      VA_TICK - kGameBase, reinterpret_cast<void*>(&d_tick),
                                                      reinterpret_cast<void**>(&o_tick)) != nullptr;
    return g_made[HOOK_TICK];
}
