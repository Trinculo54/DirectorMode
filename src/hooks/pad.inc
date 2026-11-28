// Director Mode: K2, the pad read: the ReadPad call at 0x141075580 in CControllerManager::Update (hook_call,
// optional). Owner: spine (SPEC.txt sections 5.1 and 13.1). Included by ops.cpp, inside its anonymous namespace.
//
// Update calls ReadPad(slot, id, XINPUT_STATE*) for each of the 8 pad slots every frame (0x141075577:
// lea r8,[rbp-40h] ... call ... sete, K2; ReadPad 0x14106C320, K2b). The detour is a plain pass-through (CamProbe
// mod_input.inc 561-576: no __try round the original, so a C++/CX exception from ReadPad reaches Update's own
// handlers) that keeps a copy of what the game read, stamped with this tick's number. The director reads the chord
// and its controls from it (B4: what the game itself saw, so the chord can't be missed or seen twice), on the game
// thread in the tick right after.
//
// Off: [Off switches] PadRead=0 or a failed check (K2, K2b): ops_pad reads the controller's own copy at +0xBC
// instead (D6). Off switch: g_on[HOOK_PAD] (nothing in the detour can fault: its one read of the game's buffer is
// guarded). Heartbeat: g_hb[HOOK_PAD], once per frame (slot 0). Manifest: K2. Replaced by: input capture with
// guaranteed release (2.9.x).

constexpr uintptr_t VA_READPAD_CALL = 0x141075580; // E8 9B 6D FF FF -> ReadPad 0x14106C320

using ReadPadFn = uint32_t (*)(uint32_t slot, uint64_t id, void* out);
ReadPadFn o_readpad;

struct PadCap {
    PadState s;
    uint32_t ret;  // ReadPad's result: 0 = the pad was read (XInputGetState's ERROR_SUCCESS)
    uint64_t tick; // the tick this read belongs to (the ledger's tick number after this frame's increment)
};
PadCap g_pad_cap[8]; // written inside Update, read by the director in the tick right after (same thread)

uint32_t d_readpad(uint32_t slot, uint64_t id, void* out) {
    const uint32_t r = o_readpad(slot, id, out);
    if (!ready() || !g_on[HOOK_PAD].load(std::memory_order_relaxed) || slot >= 8) return r;
    PadState s{};
    if (rd(out, s)) {
        g_pad_cap[slot].s    = s;
        g_pad_cap[slot].ret  = r;
        g_pad_cap[slot].tick = ticks() + 1; // the tick that runs after this Update
    }
    if (slot == 0) g_hb[HOOK_PAD].fetch_add(1, std::memory_order_relaxed);
    return r;
}

bool make_pad_hook() {
    g_made[HOOK_PAD] = platform_ops()->hook_call("ReadPad call in CControllerManager::Update (Director Mode's pad)",
                                                 VA_READPAD_CALL - kGameBase, reinterpret_cast<void*>(&d_readpad),
                                                 reinterpret_cast<void**>(&o_readpad)) != nullptr;
    return g_made[HOOK_PAD];
}
