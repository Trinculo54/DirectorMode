// Director Mode: every byte check, rip-relative reference and class name it relies on, in one table (SPEC.txt
// sections 9.1 and 13; D2's manifest of sites). Owner: spine. The same table is used by the mod (gate.cpp checks
// every row at start-up, ops.cpp re-checks the rows of each module before it makes that module's hooks) and by
// tests\exe_harness.cpp against the real exe mapped as Azimuth maps it. Include it inside an anonymous namespace,
// after <cstddef>, <cstdint>, <cstdio> and <cstring>.
//
// Every address is for forza_durango_release_final.exe of 24 Nov 2015 (TimeDateStamp 0x565501ED), as linked at
// 0x140000000. 1.0: the loader may map it elsewhere (Proton and Wine do), which moves every pointer stored in the
// image by the same amount (the exe's relocations are all in data, none in code), so the pointer and class-name rows
// are compared with that amount taken off (site_match's `delta`). The rows come from _scratch\director\gate\work\checks.py (GATE.txt R1-R11, plus the three map-walk
// sites GATE's R7 cites from CamProbe and the replay manager's reader) and _scratch\director\spec\checks.py
// (section 13: K, C, D and F rows). Both scripts reported ALL OK against the exe on disk on 4 November 2026.

// What a row serves. A failed row turns off only what it serves; the fatal ones keep Director Mode off.
enum SiteServes : uint8_t {
    SV_GATE,    // the free-roam gate's own reads (GATE.txt part 0): fatal
    SV_CHAIN,   // the chain from the CForza global to the game manager, its simulation and the clock: fatal
    SV_TICK,    // K1: the game-thread tick: fatal
    SV_CAMERA,  // K3: the camera override: fatal
    SV_MASK,    // C1/C2 and the context stacks: the pad mask: fatal
    SV_SPEED,   // C3: the game speed: fatal
    SV_CAR,     // the car's dynamics reads (position, rows, velocity): fatal
    SV_PAD,     // K2: the game's own pad read (off: the controllers' copy is read)
    SV_PADCOPY, // the controllers' copy of the pad and the pad used last
    SV_TRAFFIC, // C4-C6: SCENE's traffic row
    SV_WEATHER, // C7: SCENE's weather row
    SV_TIME,    // C8: SCENE's time and clock rows
    SV_CAMFIX,  // C9: putting back the car camera the chord's RB changed (B4)
    SV_LABELS,  // C10 (1.0): hiding the drivatars' name tags while open
    SV_LINE,    // C11 (1.0): hiding the racing line while open
    SV_RECORDER, // T1 (1.0 TAKES): the recorder (the game's packet builder, the physics world's bounds)
    SV_TAKES,    // T2, T3 (1.0 TAKES): playing a take (the file check, the cinematic test scene)
    SV_FOCUS,    // L1-L19 (SPEC 26): LENS's focus and aperture, the renderer's depth-of-field override
    SV_DETAIL,   // C16 (0.3.5): the full-detail car while open (photo mode's render settings)
    SV_NEAR,     // K4 (0.3.6): the near clip for a camera close to the car (a cabin shot)
    SV_COUNT
};

inline bool site_fatal(int sv) {
    return sv == SV_GATE || sv == SV_CHAIN || sv == SV_TICK || sv == SV_CAMERA || sv == SV_MASK || sv == SV_SPEED ||
           sv == SV_CAR;
}

// What turns off when a row of that kind fails, for the log: "that turns off <this>".
inline const char* site_serves_text(int sv) {
    switch (sv) {
    case SV_GATE: return "the free-roam check, so Director Mode stays off";
    case SV_CHAIN: return "Director Mode's reads of the game manager, so it stays off";
    case SV_TICK: return "Director Mode's frame, so it stays off";
    case SV_CAMERA: return "the camera override, so Director Mode stays off";
    case SV_MASK: return "the pad mask, so Director Mode stays off";
    case SV_SPEED: return "the frozen world, so Director Mode stays off";
    case SV_CAR: return "Director Mode's reads of the car, so it stays off";
    case SV_PAD: return "the game's own pad read (the controllers' copy is read instead)";
    case SV_PADCOPY: return "the controllers' copy of the pad (only the game's own pad read is used)";
    case SV_TRAFFIC: return "SCENE's traffic row";
    case SV_WEATHER: return "SCENE's weather row";
    case SV_TIME: return "SCENE's time and clock rows";
    case SV_CAMFIX: return "putting back the car camera the chord's RB changed";
    case SV_LABELS: return "hiding the name tags (they stay on screen)";
    case SV_LINE: return "hiding the racing line (it stays on screen)";
    case SV_RECORDER: return "the recorder, so there are no drives to play back";
    case SV_TAKES: return "playing drives back";
    case SV_FOCUS: return "LENS's focus and aperture (its two rows are grey)";
    case SV_DETAIL: return "the full-detail car while Director Mode is open (the car keeps its driving detail)";
    case SV_NEAR: return "the close near clip (in a cabin, what is nearest the camera is cut away)";
    default: return "?";
    }
}

enum SiteKind : uint8_t {
    SK_CODE, // `hex` is the bytes at `va` (code, or an 8-byte pointer stored in the image)
    SK_CALL, // an E8 rel32 at `va` calls `target`
    SK_REF,  // the rip-relative instruction at `va` (disp32 at +disp_at, `len` bytes long) refers to `target`
    SK_RTTI, // the vtable at `va` has MSVC RTTI naming the class `hex` (nullptr: any readable name)
    SK_PTR   // 1.0: the 8-byte pointer stored at `va` (a vtable slot) points at `target`, wherever the image is mapped
};

struct SiteRow {
    const char* id;
    uint8_t serves;
    uint8_t kind;
    uintptr_t va;
    const char* hex;
    uintptr_t target;
    uint8_t disp_at, len;
    const char* what;
};

#define DM_CODE(id, sv, va, hex, what) {id, sv, SK_CODE, va, hex, 0, 0, 0, what}
#define DM_REF(id, sv, va, at, ln, tgt, what) {id, sv, SK_REF, va, nullptr, tgt, at, ln, what}
#define DM_RTTI(id, sv, vt, name, what) {id, sv, SK_RTTI, vt, name, 0, 0, 0, what}
#define DM_PTR(id, sv, va, tgt, what) {id, sv, SK_PTR, va, nullptr, tgt, 0, 0, what}

const SiteRow kSites[] = {
    // ---- the gate's own (GATE.txt part 0; gate\work\checks.py) ----------------------------------------------------
    DM_CODE("R1a", SV_GATE, 0x14026CE5C, "48 8B 0D FD EB 23 03", "the CForza global's reader"),
    DM_CODE("R1b", SV_GATE, 0x14021DFC0, "48 8B 41 48 C3", "CForza::GetGameManager"),
    DM_CODE("R1c", SV_GATE, 0x140FC917D, "40 38 6F 28 74 4C 40 38 6F 29 74 46", "the game manager's paused bytes"),
    DM_CODE("R1d", SV_GATE, 0x1402E1520, "48 8B 81 98 00 00 00 C3", "the game manager's simulation getter"),
    DM_CODE("R2a", SV_GATE, 0x140F9B0F0, "8B 81 CC 03 00 00 C3", "the render mode getter"),
    DM_CODE("R2b", SV_GATE, 0x140FAF8EB, "48 8B CB 89 BB CC 03 00 00 89 B3 D0 03 00 00 48 8B 5C 24 30",
            "the render mode setter"),
    DM_CODE("R3a", SV_GATE, 0x14096489F, "83 3D 4A 2B 39 02 00 0F 8F", "pause-entry block"),
    DM_CODE("R3b", SV_GATE, 0x1408627F0, "FF 05 FA 4B 49 02", "pause-entry block (raised)"),
    DM_CODE("R3c", SV_GATE, 0x140868030, "FF 0D BA F3 48 02 75 0C", "pause-entry block (lowered)"),
    DM_CODE("R3d", SV_GATE, 0x1409635A3, "83 3D 46 3E 39 02 00 7F", "pause-entry block (the map's reader)"),
    DM_CODE("R4a", SV_GATE, 0x14021B93A, "48 89 05 37 7D 29 03", "game control (made)"),
    DM_CODE("R4b", SV_GATE, 0x1402E77B0, "33 C0 48 39 01 0F 95 C0 C3", "game control (IsGameControlled)"),
    DM_CODE("R4c", SV_GATE, 0x1402CA9F0, "4C 8B 09 4D 85 C9 74 18 4C 3B CA 74 13", "game control (taken)"),
    DM_CODE("R4d", SV_GATE, 0x1402F04E0, "48 39 11 75 18 FF 49 08 83 79 08 00 7F 0F", "game control (released)"),
    DM_CODE("R4e", SV_GATE, 0x1402FBB54, "48 8B 05 1D 7B 1B 03 48 83 38 00", "game control (the simulation's test)"),
    DM_CODE("R4f", SV_GATE, 0x14088DBDD, "48 8B 35 94 5A C2 02", "game control (GameControlWrapper)"),
    DM_CODE("R5a", SV_GATE, 0x140921215, "48 8B 0D 24 FD B9 02", "the WorldManager global's reader"),
    DM_CODE("R5b", SV_GATE, 0x14021D7C0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 01 49",
            "the world's module list"),
    DM_CODE("R5c", SV_GATE, 0x1406E11AD, "C7 47 60 02 00 00 00", "event context (UIContextModule's default)"),
    DM_CODE("R5d", SV_GATE, 0x1413321C0, "8B 41 60 C3", "event context (its getter)"),
    DM_CODE("R5e", SV_GATE, 0x1406F5C90, "89 51 60 C3", "event context (its setter)"),
    DM_CODE("R5f", SV_GATE, 0x140DC8A9D, "48 8B 4C 24 30 E8 19 97 56 00 83 CF FF 83 F8 01",
            "event context (the Settings page's use)"),
    DM_CODE("R5g", SV_GATE, 0x1400B8B3A, "4C 8D 05 1F B9 DB 01 BA 01 00 00 00", "event context (its names)"),
    DM_CODE("R6a", SV_GATE, 0x14022688C, "48 8B 0D 35 6F 43 03", "the controller manager's global"),
    DM_CODE("R6b", SV_GATE, 0x1408EB3FE, "BA C0 00 00 00", "PlayerCarControl's mask"),
    DM_CODE("R6c", SV_GATE, 0x1408EB3F7, "44 8B 05 F2 3A BE 02", "PlayerCarControl's owner"),
    DM_CODE("R7a", SV_GATE, 0x140B6B55A, "48 8B 0D 67 A3 96 02", "the replay viewer's reader"),
    DM_CODE("R7b", SV_GATE, 0x1409A70E0, "8B 53 40", "the replay viewer's stream id"),
    DM_CODE("R7c", SV_GATE, 0x1413C8E39, "48 8B 81 A8 01 00 00", "the replay manager's stream map"),
    DM_CODE("R7d", SV_GATE, 0x1413C8E60, "41 39 50 20", "the stream map's key"),
    DM_CODE("R7e", SV_GATE, 0x1413CAC28, "83 7B 30 03", "the stream's state"),
    DM_CODE("R7f", SV_GATE, 0x140FC7DD4, "48 8B 0D ED 48 6B 02", "the replay manager's reader"),
    DM_CODE("R8a", SV_GATE, 0x14099A7AC, "48 89 3D 4D AF B3 02", "the replay recorder's global"),
    DM_CODE("R8b", SV_GATE, 0x14099FF26, "83 79 10 01", "replay mode (open world, tested)"),
    DM_CODE("R8c", SV_GATE, 0x14099FF3A, "C7 43 10 01 00 00 00", "replay mode (open world, set)"),
    DM_CODE("R8d", SV_GATE, 0x14099FF76, "83 79 10 00", "replay mode (race, tested)"),
    DM_CODE("R8e", SV_GATE, 0x14099FF8A, "C7 43 10 00 00 00 00", "replay mode (race, set)"),
    DM_CODE("R8f", SV_GATE, 0x140FC55FA, "48 8B 59 78", "the game manager's components"),
    DM_CODE("R8g", SV_GATE, 0x1408FC3AF, "48 FF 62 40", "PrepareForRaceMode"),
    DM_CODE("R8h", SV_GATE, 0x1408EBB7F, "48 FF 62 38", "PrepareForOpenWorldMode"),
    DM_CODE("R9a", SV_GATE, 0x140F9A9E0, "48 8B 9E D0 02 00 00 48 3B 9E D8 02 00 00", "the simulation's views"),
    DM_CODE("R9b", SV_GATE, 0x140FDC2A7, "48 8B 49 40", "the view's camera director"),
    DM_CODE("R9c", SV_GATE, 0x140FE61FC, "48 8B 89 08 02 00 00", "the camera director's active camera"),
    DM_CODE("R10a", SV_GATE, 0x14021DFB0, "48 8B 41 20 48 89 02 48 8B C2 C3", "the view's car"),
    DM_CODE("R10b", SV_GATE, 0x140F62280, "8B 81 08 4D 00 00 C3", "the car's kind"),
    DM_CODE("R10c", SV_GATE, 0x140F605D0, "48 8B 81 08 4C 00 00 C3", "the car's dynamics"),
    DM_CODE("R11a", SV_GATE, 0x140963577, "48 8B 0D F2 77 CF 02", "the track's reader"),
    DM_CODE("R11b", SV_GATE, 0x1409247B0, "8B 41 08 C3", "the track id's getter"),
    DM_CODE("R11c", SV_GATE, 0x140963589, "3D 25 02 00 00", "the Storm Island test"),
    DM_REF("R1a", SV_GATE, 0x14026CE5C, 3, 7, 0x1434ABA60, "the CForza global"),
    DM_REF("R3a", SV_GATE, 0x14096489F, 2, 7, 0x142CF73F0, "pause-entry block"),
    DM_REF("R3b", SV_GATE, 0x1408627F0, 2, 6, 0x142CF73F0, "pause-entry block (raised)"),
    DM_REF("R3c", SV_GATE, 0x140868030, 2, 6, 0x142CF73F0, "pause-entry block (lowered)"),
    DM_REF("R3d", SV_GATE, 0x1409635A3, 2, 7, 0x142CF73F0, "pause-entry block (the map's reader)"),
    DM_REF("R4a", SV_GATE, 0x14021B93A, 3, 7, 0x1434B3678, "game control's global"),
    DM_REF("R4e", SV_GATE, 0x1402FBB54, 3, 7, 0x1434B3678, "game control's global (the simulation)"),
    DM_REF("R4f", SV_GATE, 0x14088DBDD, 3, 7, 0x1434B3678, "game control's global (GameControlWrapper)"),
    DM_REF("R5a", SV_GATE, 0x140921215, 3, 7, 0x1434C0F40, "the WorldManager global"),
    DM_REF("R6a", SV_GATE, 0x14022688C, 3, 7, 0x14365D7C8, "the controller manager's global"),
    DM_REF("R6c", SV_GATE, 0x1408EB3F7, 3, 7, 0x1434CEEF0, "PlayerCarControl's owner global"),
    DM_REF("R7a", SV_GATE, 0x140B6B55A, 3, 7, 0x1434D58C8, "the replay viewer's global"),
    DM_REF("R7f", SV_GATE, 0x140FC7DD4, 3, 7, 0x14367C6C8, "the replay manager's global"),
    DM_REF("R8a", SV_GATE, 0x14099A7AC, 3, 7, 0x1434D5700, "the replay recorder's global"),
    DM_REF("R11a", SV_GATE, 0x140963577, 3, 7, 0x14365AD70, "the track's global"),
    DM_RTTI("V1", SV_GATE, 0x142C47AE0, ".?AVCForza@@", "CForza"),
    DM_RTTI("V2", SV_GATE, 0x142C5F8C8, ".?AVCGameManager@@", "CGameManager"),
    DM_RTTI("V3", SV_GATE, 0x142C5FAE0, ".?AVForzaSimulation@@", "ForzaSimulation"),
    DM_RTTI("V4", SV_GATE, 0x142CCAE20, ".?AVUIContextModule@EntityModel@@", "UIContextModule"),
    DM_RTTI("V5", SV_GATE, 0x142CD1F20, ".?AVWorldManager@EntityModel@@", "EntityModel::WorldManager"),
    DM_RTTI("V6", SV_GATE, 0x142E7A2E8, ".?AVCControllerManager@@", "CControllerManager"),
    DM_RTTI("V7", SV_GATE, 0x142D38890, ".?AVCWatchReplayComponent@@", "CWatchReplayComponent"),
    DM_RTTI("V8", SV_GATE, 0x142D37B00, ".?AVCRecordReplayComponent@@", "CRecordReplayComponent"),
    DM_RTTI("V9", SV_GATE, 0x142C66188, ".?AVSplitView@@", "SplitView"),
    DM_RTTI("V10", SV_GATE, 0x142E6E890, ".?AVMultiCamView@@", "MultiCamView"),
    DM_RTTI("V11", SV_GATE, 0x142C6C840, ".?AVForzaMultiCam@Camera@@", "ForzaMultiCam"),
    DM_RTTI("V12", SV_GATE, 0x142E70080, ".?AVCMultiCam@Camera@@", "CMultiCam"),
    DM_RTTI("V13", SV_GATE, 0x142C6C578, ".?AVCCamPhotoMode@Camera@@", "CCamPhotoMode"),
    DM_RTTI("V14", SV_GATE, 0x142F3BAD0, ".?AVCinematicGameCamera@Cinematics@@", "CinematicGameCamera"),
    DM_RTTI("V15", SV_GATE, 0x142C5CB80, ".?AVForzaCar@@", "ForzaCar"),
    DM_RTTI("V16", SV_GATE, 0x142D1EA30, ".?AVSetCurrentPlayerEventContext@States@@", "SetCurrentPlayerEventContext"),
    DM_RTTI("V17", SV_GATE, 0x142CFA498, ".?AVBlockPauseEntryWrapper@States@@", "BlockPauseEntryWrapper"),
    DM_RTTI("V18", SV_GATE, 0x142D00B48, ".?AVGameControlWrapper@States@@", "GameControlWrapper"),
    DM_RTTI("V19", SV_GATE, 0x142D2F6F8, ".?AVWaitForPause@States@@", "WaitForPause"),
    DM_RTTI("V20", SV_GATE, 0x142D16F90, ".?AVPlayerCarControl@States@@", "PlayerCarControl"),
    DM_RTTI("V21", SV_GATE, 0x142EC43B8, ".?AVCReplayManager@Replay@@", "CReplayManager"),

    // ---- section 13.1: the private hooks ----------------------------------------------------------------------------
    DM_CODE("K1", SV_TICK, 0x141075490, "48 8B C4 48 89 48 08 55 56 57 41 54 41 55 41 56 41 57 48 8D A8 B8 FE FF",
            "CControllerManager::Update"),
    {"K1b", SV_TICK, SK_CALL, 0x140226893, nullptr, 0x141075490, 0, 5, "CForza::Update's call of the tick"},
    DM_CODE("K2", SV_PAD, 0x141075577, "4C 8D 45 C0 4C 03 C0 8B CF E8 9B 6D FF FF 85 C0 0F 94 C0",
            "the ReadPad call in CControllerManager::Update"),
    DM_CODE("K2b", SV_PAD, 0x14106C320, "48 8B C4 55 41 54 41 55 41 56 41 57 48 8D 68 A1 48 81 EC B0 00 00 00 48",
            "ReadPad"),
    DM_CODE("K3", SV_CAMERA, 0x140FE61C0, "48 89 6C 24 18 56 41 54 41 55 41 56 41 57 48 81 EC 90 00 00 00 C5 F8 29",
            "CMultiCam::PostUpdate"),
    DM_CODE("K3b", SV_CAMERA, 0x140FE61F4, "C5 F8 28 B9 20 02 00 00", "PostUpdate's read of +0x220"),
    DM_CODE("K3c", SV_CAMERA, 0x140FE6257, "C5 F8 29 96 30 02 00 00", "PostUpdate's velocity +0x230"),
    DM_CODE("K3d", SV_CAMERA, 0x140FE628A, "4C 8D B6 60 02 00 00", "PostUpdate's view matrix +0x260"),
    DM_CODE("K3e", SV_CAMERA, 0x140FE62D4, "C5 FA 11 86 A0 02 00 00", "PostUpdate's field of view +0x2A0"),
    DM_CODE("K3f", SV_CAMERA, 0x140FE62E5, "4C 8D BE A8 02 00 00", "PostUpdate's position +0x2A8"),
    DM_CODE("K3g", SV_CAMERA, 0x140FC6816, "48 8B 81 C0 00 00 00 48 8B D9 80 B8 19 02 00 00 00",
            "MultiCamView's cut flag through +0xC0"),
    // K4 (0.3.6): the near clip. The view asks its camera director (slot 40), which passes the question to the game's
    // active camera, and hands the answer to the renderer as its z clip.
    DM_CODE("K4", SV_NEAR, 0x140FE2F60, "48 8B 89 08 02 00 00 48 8B 01 48 FF A0 40 01 00 00",
            "the camera directors' near-clip forwarder"),
    DM_PTR("K4b", SV_NEAR, 0x142C6C980, 0x140FE2F60, "ForzaMultiCam's vtable slot 40"),
    DM_PTR("K4c", SV_NEAR, 0x142E701C0, 0x140FE2F60, "CMultiCam's vtable slot 40"),
    DM_CODE("K4d", SV_NEAR, 0x140FDD4E9, "FF 90 40 01 00 00 48 8B CF C5 F8 28 D6 C5 F8 28 C8 FF 96 78 01 00 00",
            "the view's read of the near clip, passed on as the renderer's z clip"),

    // ---- section 13.2: direct calls -----------------------------------------------------------------------------------
    DM_CODE("C1", SV_MASK, 0x141073090, "48 83 EC 28 89 54 24 34 48 8D 54 24 30 48 83 C1 38 44 89 44 24 30 E8 05",
            "PushContext"),
    DM_CODE("C2", SV_MASK, 0x141072F60, "40 55 48 83 EC 50 8B EA 85 D2 75 2E 48 8B 41 58 48 85 C0 0F 84 0E 01 00",
            "PopContext"),
    DM_CODE("C3", SV_SPEED, 0x1402F6800, "40 53 48 83 EC 20 48 8B D9 E8 82 15 CD 00 E8 7D 09 03 00 C5 FA 10 4B 48",
            "CGameManager::SetGameSpeed"),
    DM_CODE("C3b", SV_SPEED, 0x140FC7D90, "C5 FA 10 1D E0 B8 39 01 C5 FA 10 05 EC B7 39 01 C5 D8 57 E4 C5 F8 2F CC",
            "GameManagerBase::SetGameSpeed"),
    DM_PTR("C3c", SV_SPEED, 0x142C5F950, 0x1402F6800, "CGameManager's vtable slot 17"),
    // What the plain in-place write of the speed (give_back_plain, after three failed give-backs) stands in for: the
    // store, and the tail jump to an empty stub, so SetGameSpeed with the sign kept is exactly that one store.
    DM_CODE("C3d", SV_SPEED, 0x140FC7DCB, "C5 FA 11 49 48", "GameManagerBase::SetGameSpeed's store to +0x48"),
    DM_CODE("C3e", SV_SPEED, 0x1402F6820, "E9 1B 4C EE FF", "CGameManager::SetGameSpeed's tail jump to its stub"),
    DM_CODE("C3f", SV_SPEED, 0x1401DB440, "C2 00 00", "the empty stub SetGameSpeed passes the speed to"),
    DM_CODE("C4", SV_TRAFFIC, 0x1407257A0, "40 53 48 83 EC 20 44 0F B6 C2 48 8D 51 70 48 8B D9 E8 7A 50 FF FF 48 8B",
            "CarSpawnModule::DespawnFestival"),
    DM_CODE("C5", SV_TRAFFIC, 0x1407257E0, "40 53 48 83 EC 20 44 0F B6 C2 48 8D 51 60 48 8B D9 E8 3A 50 FF FF 48 8B",
            "CarSpawnModule::DespawnTraffic"),
    DM_CODE("C6", SV_TRAFFIC, 0x1407258E0, "41 B0 01 41 0F B6 D0 E9 24 FF FF FF", "CarSpawnModule::InstantSpawnBoth"),
    DM_CODE("C6b", SV_TRAFFIC, 0x14092ECA3, "40 88 B0 DC 01 00 00", "SetSpawnMode's store of +0x1DC"),
    DM_CODE("C6c", SV_TRAFFIC, 0x14072A670, "F6 81 DC 01 00 00 02", "the spawn update's test of +0x1DC"),
    DM_CODE("C6d", SV_TRAFFIC, 0x140725826, "41 0F B6 F8 0F B6 F2 48 8B D9 0F 84 98 00 00 00",
            "the instant spawn's test of +0x1A0"),
    DM_CODE("C7", SV_WEATHER, 0x141981860, "40 53 48 81 EC A0 00 00 00 C5 F8 10 81 E0 00 00 00 C5 F8 10 89 F0 00 00",
            "Weather::SetControl"),
    DM_CODE("C7b", SV_WEATHER, 0x141981BC0, "48 8B C4 48 83 EC 68 C5 FA 10 49 18 C5 F8 57 C0 48 8D 50 B8 C5 FA 11 40",
            "Weather::FreezeCurrent"),
    DM_CODE("C7c", SV_WEATHER, 0x141981900, "80 B9 E0 00 00 00 00 74 5C 4C 63 81 E4 00 00 00 48 8B 89 58 01 00 00 45",
            "SetControl's preset path"),
    DM_CODE("C7d", SV_WEATHER, 0x14198530B, "48 63 4A 64 8B 42 60 89 84 8F A8 00 00 00 48 63 4A 64 8B 42 60 89",
            "the weather's preset slots"),
    DM_CODE("C7e", SV_WEATHER, 0x14197F098, "48 8D 05 81 58 5E 01", "WeatherManager's vtable in its constructor"),
    DM_CODE("C8", SV_TIME, 0x14197AEC0, "40 53 48 83 EC 20 80 79 25 00 48 8B D9 75 0A 45 85 C0 75 12 C5 FA 11 49",
            "TOD::SetTime"),
    DM_CODE("C8b", SV_TIME, 0x14197B1AC, "80 79 24 00 C5 FA 10 3D 1C BF 97 00 75 57 C5 FA 10 51 10 C5 F2 59 41 18",
            "TOD::Update's fields"),
    DM_CODE("C8c", SV_TIME, 0x14093CA20, "80 78 27 00 75 03 88 58 24", "StopTimeOfDay's lock"),
    DM_CODE("C9", SV_CAMFIX, 0x140FE5780, "40 53 57 41 56 48 83 EC 20 48 8B 81 90 01 00 00 4C 63 F2 48 8B F9 48 2B",
            "CMultiCam::SetActiveCamera"),
    DM_CODE("C9b", SV_CAMFIX, 0x140FE5798, "81 88 01 00 00 49 8B DE 48 C1 F8 06 4C 3B F0 0F 83 32 02 00 00 48 8B 81",
            "SetActiveCamera's bounds check"),
    DM_CODE("C9c", SV_CAMFIX, 0x140FE2AE0, "48 83 EC 58 48 8D 54 24 20 48 83 C1 30 E8 DE A7 4A FF 48 8D 54 24 38 41",
            "IMultiCam::GetCurrentIndex"),
    DM_CODE("C9d", SV_CAMFIX, 0x140FE5985, "48 8B 58 28", "SetActiveCamera's read of App+0x28"),
    DM_CODE("C9e", SV_CAMFIX, 0x140FACE70, "48 8B 89 C0 00 00 00 48 8B 01 48 FF A0 B0",
            "the render-side setter SetActiveCamera calls"),
    // 1.0: the name tags (CamProbe timeworld.md 3.9, P10 step 6) and the racing line (3.10 as corrected in Session 3,
    // P10 step 7, through SplitView's wrapper in free roam).
    DM_CODE("C10", SV_LABELS, 0x14047DD40, "C6 41 70 01 C3", "HackHideCarLabels (the name tags' flag +0x70 = 1)"),
    DM_CODE("C10b", SV_LABELS, 0x1418E1F60, "C6 41 70 00 C3", "HackShowCarLabels (the flag +0x70 = 0)"),
    DM_CODE("C10c", SV_LABELS, 0x14046A578, "44 38 61 70", "where name tags are made: the test of the flag +0x70"),
    DM_PTR("C10d", SV_LABELS, 0x142C818C8, 0x140478630, "CarLabelModule's vtable slot 1"),
    DM_CODE("C11", SV_LINE, 0x140FDBC20, "40 53 48 83 EC 20 48 8B D9 0F B6 CA 84 D2 74 1C FF C9 74 0C C7 83 88 00",
            "SimulationView::SetRacingLineMode"),
    DM_PTR("C11b", SV_LINE, 0x142E6F5B8, 0x140FDBC20, "SimulationView's vtable slot 9"),
    DM_PTR("C11c", SV_LINE, 0x142E6E8D8, 0x140FDBC20, "MultiCamView's vtable slot 9"),
    DM_PTR("C11d", SV_LINE, 0x142C661D0, 0x14034EC00, "SplitView's vtable slot 9"),
    DM_CODE("C11e", SV_LINE, 0x14034EC00, "48 89 5C 24 08 57 48 83 EC 20 0F B6 FA 48 8B D9 E8 5B E4 F1 00 4C 8B 00",
            "SplitView's racing-line wrapper"),
    DM_CODE("C11f", SV_LINE, 0x14034EC4D,
            "83 F8 01 75 14 B2 02 48 8B CB 48 8B 5C 24 30 48 83 C4 20 5F E9 BA CF C8 00 40 0F B6 D7 48 8B CB 48 8B 5C "
            "24 30 48 83 C4 20 5F E9 A4 CF C8 00",
            "the wrapper's two jumps into SetRacingLineMode"),
    // 0.3.5: the full-detail car. The driving render settings keep the player's car off its top model
    // (renderscenarios\Global.xml: CarFocusLODMinMax min 1); photo mode's allow it (PhotoMode.xml: min 0). Photo mode's
    // own switch 0x1403227B0 reads the render mode, calls the setter with (sim, 7, 0), and with the mode it read
    // afterwards (C16c, C16d): Director Mode makes the same two calls. The setter's three callers all pass flag 0.
    DM_CODE("C16", SV_DETAIL, 0x140FAF8B0,
            "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 41 8B F0 8B FA 48 8B D9 E8 74 60 2E FF 80 B8 BE 25",
            "ForzaSimulation's render mode setter"),
    DM_CODE("C16b", SV_DETAIL, 0x140F908D0,
            "40 55 53 56 57 41 56 41 57 48 8B EC 48 83 EC 78 48 C7 45 A8 FE FF FF FF 48 8B F9 48 8B 05 06 EC",
            "the render settings loader the setter ends in"),
    DM_CODE("C16c", SV_DETAIL, 0x1403227F3, "45 33 C0 48 8B CB 41 8D 50 07 89 86 48 0C 00 00 E8 A8 D0 C8 00",
            "photo mode's own call of the setter on opening: (sim, 7, 0)"),
    DM_CODE("C16d", SV_DETAIL, 0x140322844, "8B 96 48 0C 00 00 45 33 C0 48 8B C8 E8 5B D0 C8 00",
            "photo mode's own call of the setter on closing: (sim, the mode before, 0)"),
    DM_CODE("C16e", SV_DETAIL, 0x140F9098F, "41 B8 09 00 00 00 48 8D 15 9C 9A E7 00",
            "the loader's case for mode 7: the settings named PhotoMode"),

    // ---- section 13.3: reads besides the gate's ---------------------------------------------------------------------
    DM_CODE("D1", SV_CHAIN, 0x1403227C9, "48 8B 0D 90 92 18 03", "a reader of the CForza global"),
    DM_CODE("D2", SV_CHAIN, 0x140FC92A6, "4C 8B 77 10", "the game manager's simulation at +0x10"),
    DM_CODE("D3", SV_MASK, 0x14106A59B, "48 8D 05 46 FD E0 01", "CControllerManager's vtable in its constructor"),
    DM_CODE("D4", SV_MASK, 0x14126CE90, "48 8B 01 4C 8B 41 18 48 C7 42 08 00 00 00 00 48 89 02 4C 89",
            "the context deque's begin()"),
    DM_CODE("D5", SV_MASK, 0x14106F07F,
            "48 8B 50 10 49 8B 41 10 48 FF C8 48 8B CA 83 E2 01 48 D1 E9 48 23 C8 49 8B 41 08 48 8B 04 C8 8B 44 D0 04 "
            "44 0F A3 F8",
            "the context deque's front entry"),
    DM_CODE("D6", SV_PADCOPY, 0x1410744AE, "C5 F8 11 47 4C", "the controller's copy of the pad at +0xBC"),
    DM_CODE("D7", SV_PADCOPY, 0x141075CFA, "49 89 9D 28 AB 00 00", "the pad used last at +0xAB28"),
    DM_CODE("D8", SV_PADCOPY, 0x14107596B, "0F B6 43 04 C6 43 04 01", "the controller's connected flag"),
    DM_CODE("D9", SV_CAR, 0x140F605D0, "48 8B 81 08 4C 00 00 C3", "the car's dynamics at +0x4C08"),
    DM_CODE("D10", SV_CAR, 0x1412CD150, "C5 F8 28 81 70 FC FF FF 48 8B C2 C5 F8 29 02 C3",
            "the car's position at dyn-0x390"),
    DM_CODE("D11", SV_CAR, 0x1412CBEB0, "48 8B C2 48 8D 91 80 FC FF FF 48 8B C8 E9 CE B7 F8 FF",
            "the car's rotation rows at dyn-0x380"),
    DM_CODE("D12", SV_CAR, 0x1412CDCF0, "C5 F8 28 81 B0 FC FF FF 48 8B C2 C5 F8 29 02 C3",
            "the car's velocity at dyn-0x350"),
    DM_CODE("D13", SV_CAR, 0x1412D641D, "C4 E3 79 40 89 A0 FC FF FF 7F", "row 2 is the car's forward axis"),
    DM_PTR("D14", SV_CAR, 0x142EB4E28, 0x1412CD150, "CCarDynamics vtable A slot 0x270"),
    DM_PTR("D15", SV_CAR, 0x142EB4E98, 0x1412CBEB0, "CCarDynamics vtable A slot 0x2E0"),
    DM_PTR("D16", SV_CAR, 0x142EB4E40, 0x1412CDCF0, "CCarDynamics vtable A slot 0x288"),
    DM_PTR("D17", SV_CAR, 0x142EB6088, 0x1412CD150, "CCarDynamics vtable B slot 0x270"),
    DM_PTR("D18", SV_CAR, 0x142EB60F8, 0x1412CBEB0, "CCarDynamics vtable B slot 0x2E0"),
    DM_PTR("D19", SV_CAR, 0x142EB60A0, 0x1412CDCF0, "CCarDynamics vtable B slot 0x288"),
    DM_CODE("D20", SV_TIME, 0x1402E1F90, "48 8B 81 80 04 00 00 C3", "the time of day at sim+0x480"),
    DM_CODE("D21", SV_TIME, 0x1402E5995, "49 89 B7 80 04 00 00", "the simulation's store of the time of day"),
    DM_CODE("D22", SV_WEATHER, 0x1402E2E90, "48 8B 81 88 04 00 00 C3", "the weather at sim+0x488"),
    DM_CODE("D23", SV_WEATHER, 0x1402E5193, "49 89 87 88 04 00 00", "the simulation's store of the weather"),
    DM_CODE("D24", SV_CHAIN, 0x140FBCC50, "C5 FB 10 41 40 C5 F9 5A C0 C3", "the game clock at gm+0x40"),
    DM_REF("F1", SV_CHAIN, 0x1403227C9, 3, 7, 0x1434ABA60, "the CForza global"),
    DM_REF("F2", SV_MASK, 0x14022688C, 3, 7, 0x14365D7C8, "the controller manager's global"),
    DM_REF("F3", SV_MASK, 0x14106A59B, 3, 7, 0x142E7A2E8, "CControllerManager's vtable"),
    DM_REF("F4", SV_WEATHER, 0x14197F098, 3, 7, 0x142F64920, "WeatherManager's vtable"),
    DM_REF("F5", SV_CAMFIX, 0x140FE5977, 3, 7, 0x14354F4F8, "the App global SetActiveCamera reads"),
    DM_REF("F6", SV_CHAIN, 0x140963577, 3, 7, 0x14365AD70, "the track's global"),
    DM_RTTI("V22", SV_MASK, 0x142E7A2E8, ".?AVCControllerManager@@", "CControllerManager"),
    DM_RTTI("V23", SV_WEATHER, 0x142F64920, ".?AVWeatherManager@Weather@@", "Weather::WeatherManager"),
    DM_RTTI("V24", SV_TRAFFIC, 0x142CD2008, ".?AVCarSpawnModule@EntityModel@@", "EntityModel::CarSpawnModule"),
    DM_RTTI("V25", SV_CAR, 0x142EB4BB8, ".?AVCCarDynamics@@", "CCarDynamics"),
    DM_RTTI("V26", SV_CAR, 0x142EB5E18, ".?AV?$TRefCountedObjectThreadSafe@VCCarDynamics@@@@",
            "CCarDynamics (reference-counted)"),
    DM_RTTI("V27", SV_LABELS, 0x142C818C0, ".?AVCarLabelModule@EntityModel@@", "CarLabelModule"),

    // ---- 1.0 TAKES: the recorder (T1) and playing a take (T2, T3). From CamProbe 0.4.0's checks (mod_carrec.inc,
    // mod_cinematic.inc kCinChecks, kCinSlots, kCinRefs; carrec.md section 2), re-read from the exe on 8 November 2026.
    DM_CODE("T1", SV_RECORDER, 0x14026CEF0,
            "48 89 5C 24 08 57 48 81 EC E0 00 00 00 48 8B 01 48 8B D9 48 8B FA 48 8B 88 08 4C 00 00",
            "the game's CMsgCarPosRaw builder"),
    DM_CODE("T1a", SV_RECORDER, 0x140270B37, "48 8B 02 48 89 01", "the car's replay component's back-pointer"),
    DM_CODE("T1b", SV_RECORDER, 0x14029488A, "48 8D 8E 70 53 00 00 48 8D 55 88 E8 86 C2 FD FF",
            "the replay component at car+0x5370"),
    DM_PTR("T1c", SV_RECORDER, 0x142EB47C0, 0x1412C5290, "CPhysicsWorld's vtable slot 0xE0 (GetWorldBounds)"),
    DM_PTR("T1d", SV_RECORDER, 0x142EB5CE0, 0x1412C5290, "its reference-counted vtable's slot 0xE0"),
    DM_CODE("T1e", SV_RECORDER, 0x1412C529B, "80 B9 E8 05 02 00 00", "GetWorldBounds' cache flag +0x205E8"),
    DM_CODE("T1f", SV_RECORDER, 0x1412C52AA, "C5 F8 28 81 C0 05 02 00 C5 F8 29 02 C5 F8 28 89 D0 05 02 00",
            "GetWorldBounds' cached box +0x205C0, +0x205D0"),
    DM_CODE("T1g", SV_RECORDER, 0x1412C52CF, "48 8B 81 80 00 02 00", "GetWorldBounds' collision sections +0x20080"),
    DM_PTR("T1h", SV_RECORDER, 0x142C5FCF0, 0x140F9AE10, "ForzaSimulation's ICinematicSim slot 0x30 (the physics world)"),
    DM_CODE("T1i", SV_RECORDER, 0x140F9AE10, "48 8B 81 18 03 00 00 C3", "the physics world at sim+0x328"),
    DM_CODE("T1j", SV_RECORDER, 0x1412CBEF0, "48 8D 81 F8 0D 00 00 C3", "the car's controls at dyn+0xDF8"),
    DM_CODE("T1k", SV_RECORDER, 0x1412C7CF0, "0F B6 81 A1 0A 00 00 C3", "the car's gear at dyn+0xAA1"),
    DM_CODE("T1l", SV_RECORDER, 0x1412C8050, "C5 FA 10 89 CC 01 00 00 C5 FA 10 91 48 01 00 00 C5 F8 2F D1 76 0C",
            "the car's engine speed dyn+0x148 and redline dyn+0x1CC"),
    DM_CODE("T1m", SV_RECORDER, 0x1409A6F40, "33 C0 39 41 40 0F 95 C0 C3", "CWatchReplayComponent's stream +0x40"),
    DM_CODE("T1n", SV_RECORDER, 0x14099ECD0, "48 8B 05 39 6A B3 02 48 85 C0 74 0C 80 B8 31 01 00 00 00 74 03 B0 01 C3",
            "the rewind playback flag's getter (+0x131)"),
    DM_REF("T1o", SV_RECORDER, 0x14099ECD0, 3, 7, 0x1434D5710, "the rewind manager's global"),
    DM_RTTI("T1p", SV_RECORDER, 0x142C5FCC0, ".?AVForzaSimulation@@", "ForzaSimulation's ICinematicSim vtable"),
    DM_CODE("T2", SV_TAKES, 0x1411F9C80, "4C 8B DC 57 48 81 EC 80 00 00 00 49 C7 43 C8 FE FF FF FF 49 89 5B 10 33",
            "CFileSys::Exists"),
    DM_PTR("T2a", SV_TAKES, 0x142E6EE00, 0x1411F9C80, "CFileSys's Exists slot (+0xE8)"),
    DM_REF("T2b", SV_TAKES, 0x1404D6316, 3, 7, 0x1436614F0, "the CFileSys global"),
    DM_CODE("T3", SV_TAKES, 0x1404DA4D0, "4C 8B DC 41 56 48 81 EC 90 00 00 00 49 C7 43 88 FE FF FF FF 49 89 5B 08",
            "CutsceneComponent::Load"),
    DM_CODE("T3a", SV_TAKES, 0x1404DA4B0, "83 B9 14 03 00 00 00 75 0D 48 83 B9 00 03 00 00 00 75 03 B0 01 C3 32 C0",
            "CutsceneComponent::IsUnloaded"),
    DM_CODE("T3b", SV_TAKES, 0x1404DA3B0, "48 83 EC 28 83 B9 14 03 00 00 04 75 17 48 81 C1 D8 02 00 00 E8 47 C3 26",
            "CutsceneComponent::IsCinematicReady"),
    DM_CODE("T3c", SV_TAKES, 0x1404DA3E0, "48 83 EC 28 48 83 B9 00 03 00 00 00 75 07 B0 01 48 83 C4 28 C3 E8 C6 34",
            "CutsceneComponent::IsFinished"),
    DM_CODE("T3d", SV_TAKES, 0x1404DA440, "48 83 EC 28 48 83 B9 00 03 00 00 00 74 18 E8 6D 34 00 00 48 8B C8 E8 65",
            "CutsceneComponent::IsPlaying"),
    DM_CODE("T3e", SV_TAKES, 0x1404DBFA0, "40 53 48 83 EC 20 48 83 B9 00 03 00 00 00 48 8B D9 74 15 E8 08 19 00 00",
            "CutsceneComponent::Play"),
    DM_CODE("T3f", SV_TAKES, 0x1404DF620, "40 53 48 83 EC 20 83 B9 14 03 00 00 04 48 8B D9 75 4E 48 83 B9 00 03 00",
            "CutsceneComponent::Stop"),
    DM_CODE("T3g", SV_TAKES, 0x1404DF790, "48 8B C4 41 54 41 56 41 57 48 81 EC B0 00 00 00 48 C7 40 A8 FE FF FF FF",
            "CutsceneComponent::Unload"),
    DM_CODE("T3h", SV_TAKES, 0x1404DFBF0, "40 57 48 83 EC 40 48 C7 44 24 20 FE FF FF FF 48 89 5C 24 50 48 8D 3D A5",
            "CutsceneComponent::GetCinematic"),
    DM_CODE("T3i", SV_TAKES, 0x1404D9100, "40 53 48 83 EC 20 48 83 B9 00 03 00 00 00 48 8B D9 74 25 48 81 C1 D8 02",
            "CutsceneComponent::GetTime"),
    DM_CODE("T3j", SV_TAKES, 0x1404D4D30, "44 88 82 68 01 00 00 C3", "the FullyPathed setter (+0x168)"),
    DM_CODE("T3k", SV_TAKES, 0x1404D4CA0, "44 88 82 90 02 00 00 C3", "the InGame setter (+0x290)"),
    DM_CODE("T3l", SV_TAKES, 0x1404D4B40, "40 53 48 83 EC 20 48 8D 8A 30 01 00 00 49 8B D8 49 3B C8 74 0F 49 83 C9",
            "the FileName setter (FileName at +0x130)"),
    DM_CODE("T3m", SV_TAKES, 0x1404D4C90, "44 88 82 68 02 00 00 C3", "the SetGridIndex setter (+0x268)"),
    DM_CODE("T3n", SV_TAKES, 0x14022C300, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 49 8B F8 48 8B F2 48 8B D9",
            "std::string::assign"),
    DM_CODE("T3o", SV_TAKES, 0x14031C7B0, "48 85 C9 74 1D 53 48 83 EC 20 48 8B D9 E8 BE 2B", "the game's free"),
    DM_CODE("T3p", SV_TAKES, 0x14071B890, "40 53 48 83 EC 30 48 8B 49 08 48 8B DA C7 44 24 20 00 00 00 00 E8 06 AA",
            "EntityWorld::FindEntity"),
    DM_CODE("T3q", SV_TAKES, 0x1404EAEA0, "40 53 48 83 EC 30 48 83 C1 68 48 8B DA C7 44 24 20 00 00 00 00 E8 06 01",
            "Entity::GetComponent<CutsceneComponent>"),
    DM_CODE("T3r", SV_TAKES, 0x14174DFE0, "C5 F8 28 D1 45 85 C0 74 1E 41 FF C8 74 10 41 FF C8 75 14",
            "Cinematic::SetTime (mode 0 absolute)"),
    DM_CODE("T3s", SV_TAKES, 0x1404DC03A, "45 33 C0 48 8B CF C5 F0 57 C9 E8 97 1F 27 01",
            "Play's own SetTime(cin, 0.0, 0) call"),
    DM_PTR("T3t", SV_TAKES, 0x142C8F548, 0x1404DB210, "CutsceneComponent's vtable slot 2 (its load steps)"),
    DM_CODE("T3u", SV_TAKES, 0x1402269E9, "49 8B 8E 60 04 00 00", "CForza's entity world (+0x460)"),
    DM_CODE("T3v", SV_TAKES, 0x140FABF30, "89 91 0C 03 00 00 C3", "ForzaSimulation's car-control value (+0x30C)"),

    // ---- SPEC 26: focus and aperture, the renderer's own depth-of-field override (_scratch\director\dof\DOF.txt 3.1,
    // every row read from the exe on 10 November 2026: dof\sites.txt). Four fields of the render thread object
    // (CRenderThread, [[0x14354F4F8]+0x28]): +0x590 forced on (the game's "enabledof" option), +0x5AE the override,
    // +0x5B0 its focus distance, +0x5B4 its f-number. Not fatal: a row that fails greys LENS's two rows.
    DM_CODE("L1", SV_FOCUS, 0x140FA5E3A, "41 80 BE F7 05 00 00 00", "the post effects' photo-mode gate (rt+0x5F7)"),
    DM_CODE("L2", SV_FOCUS, 0x140FA5E52, "41 80 BE AE 05 00 00 00", "the depth of field's override flag (rt+0x5AE)"),
    DM_CODE("L3", SV_FOCUS, 0x140FA5E5C, "41 80 BE 90 05 00 00 00", "the depth of field's forced enable (rt+0x590)"),
    DM_CODE("L4", SV_FOCUS, 0x140FA5EEE, "C4 C1 78 10 86 90 05 00 00",
            "the depth-of-field block copied for the image processor (from rt+0x590)"),
    DM_CODE("L5", SV_FOCUS, 0x140FA5F0A, "C4 C1 7B 10 86 B0 05 00 00",
            "the override's focus and aperture in that copy (rt+0x5B0, +0x5B4)"),
    {"L6", SV_FOCUS, SK_CALL, 0x140FA5F30, nullptr, 0x1410EEAA0, 0, 5, "the copy handed to the image processor"},
    DM_CODE("L7", SV_FOCUS, 0x140FA6D21, "80 BD 20 52 00 00 00 0F 84 93 03 00 00",
            "the depth-of-field pass, skipped only when the decision is 0"),
    DM_CODE("L8", SV_FOCUS, 0x1410EEAA0, "C5 F8 10 02 C5 F8 11 81 14 27 00 00 C5 F8 10 4A",
            "the image processor taking the block (ip+0x2714)"),
    DM_CODE("L9", SV_FOCUS, 0x1410C1904, "80 BF 32 27 00 00 00 C5 FA 10 0D 8D FB DC 00",
            "the image processor's override test and its 24 mm frame"),
    DM_CODE("L10", SV_FOCUS, 0x1410C1931, "C5 FA 10 8F 34 27 00 00 C5 FA 10 BF 38 27 00 00",
            "the image processor's use of the override's focus and aperture"),
    DM_CODE("L11", SV_FOCUS, 0x1412FA273, "88 81 F0 01 00 00 C7 81 F4 01 00 00",
            "the block's constructor: the forced enable built as 0"),
    DM_CODE("L12", SV_FOCUS, 0x1412FA2B5, "66 C7 81 0C 02 00 00 01 01 88 81 0E 02 00 00",
            "the block's constructor: the override built as 0"),
    DM_CODE("L13", SV_FOCUS, 0x1412FA2C4, "C7 81 10 02 00 00 00 00 80 3F C7 81 14 02 00 00 00 00 80 3F",
            "the block's constructor: the override's focus and aperture built as 1.0"),
    DM_CODE("L14", SV_FOCUS, 0x140F8B690, "48 8D 8F A0 03 00 00 E8 74 EB 36 00",
            "the block's place in the render thread object (rt+0x3A0)"),
    DM_CODE("L15", SV_FOCUS, 0x140342956, "0F B6 86 99 31 00 00 88 87 90 05 00 00",
            "the render thread's copy of the game's enabledof option into rt+0x590"),
    DM_CODE("L16", SV_FOCUS, 0x141745C20, "48 8B 0D D1 98 E0 01 48 8B 49 28",
            "the Director's read of the render thread object ([App]+0x28)"),
    DM_CODE("L17", SV_FOCUS, 0x141E914A0, "00 00 C0 41", "the 24.0 the focal length is worked out with"),
    DM_REF("L16", SV_FOCUS, 0x141745C20, 3, 7, 0x14354F4F8, "the App global the Director reads"),
    DM_REF("L9", SV_FOCUS, 0x1410C190B, 4, 8, 0x141E914A0, "the image processor's 24 mm frame constant"),
    DM_PTR("L18", SV_FOCUS, 0x142C65088, 0x140F983C0, "CRenderThread's vtable slot 12 (EnableDepthOfField)"),
    DM_RTTI("L19", SV_FOCUS, 0x142C65028, ".?AVCRenderThread@@", "CRenderThread"),
};
constexpr int kSiteCount = static_cast<int>(sizeof kSites / sizeof kSites[0]);

#undef DM_CODE
#undef DM_REF
#undef DM_RTTI
#undef DM_PTR

// ---- matching -------------------------------------------------------------------------------------------------------
// The mod reads through its guarded reader; the harness, which maps the exe itself, through a plain copy. Both pass a
// function with read_ok's shape: copies n bytes from p (an address as linked, 0x14...), false if they can't be read.
// `delta` is how far this mapping is from 0x140000000: what the loader added to every pointer stored in the image
// (0 on Windows, and for the exe on disk).
using SiteReadFn = bool (*)(const void* p, void* out, std::size_t n);

inline int site_parse_hex(const char* hex, unsigned char* out, int max) {
    int n = 0;
    for (const char* s = hex; *s;) {
        while (*s == ' ') ++s;
        if (!*s) break;
        if (n == max) return -1;
        auto nib = [](char c) -> int {
            return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        };
        const int hi = nib(s[0]), lo = s[1] ? nib(s[1]) : -1;
        if (hi < 0 || lo < 0) return -1;
        out[n++] = static_cast<unsigned char>(hi * 16 + lo);
        s += 2;
    }
    return n;
}

// The RTTI name of the vtable at `vt` (vtable[-1] -> CompleteObjectLocator -> TypeDescriptor + 16), all inside the
// image as linked at `base` (size `size`). vtable[-1] is a stored pointer, so `delta` comes off it. False if it can't
// be read.
inline bool site_rtti_name(SiteReadFn rd, uintptr_t base, uintptr_t size, uintptr_t vt, char* out, std::size_t n,
                           uintptr_t delta = 0) {
    out[0]        = 0;
    uintptr_t col = 0;
    uint32_t td   = 0;
    if (vt < base + 8 || vt >= base + size) return false;
    if (!rd(reinterpret_cast<const void*>(vt - 8), &col, sizeof col)) return false;
    col -= delta;
    if (col < base || col >= base + size) return false;
    if (!rd(reinterpret_cast<const void*>(col + 12), &td, sizeof td) || td >= size) return false;
    char raw[100] = {};
    if (!rd(reinterpret_cast<const void*>(base + td + 16), raw, sizeof raw - 1)) return false;
    raw[sizeof raw - 1] = 0;
    for (std::size_t i = 0; raw[i]; ++i)
        if (raw[i] < 0x20 || raw[i] > 0x7E) return false;
    std::snprintf(out, n, "%s", raw);
    return raw[0] != 0;
}

// Does row r match the image (mapped `delta` from 0x140000000)? `got` (may be null) gets what was found, for the log.
inline bool site_match(const SiteRow& r, SiteReadFn rd, char* got, std::size_t gotn, uintptr_t delta = 0) {
    constexpr uintptr_t kBase = 0x140000000ull, kSize = 0x3A18000ull;
    if (got && gotn) got[0] = 0;
    switch (r.kind) {
    case SK_CODE: {
        unsigned char want[64], have[64];
        const int n = site_parse_hex(r.hex, want, 64);
        if (n <= 0) return false;
        if (!rd(reinterpret_cast<const void*>(r.va), have, static_cast<std::size_t>(n))) {
            if (got) std::snprintf(got, gotn, "unreadable");
            return false;
        }
        if (std::memcmp(have, want, static_cast<std::size_t>(n)) == 0) return true;
        if (got) {
            std::size_t k = 0;
            for (int i = 0; i < n && k + 4 < gotn; ++i) k += std::snprintf(got + k, gotn - k, "%s%02X", i ? " " : "", have[i]);
        }
        return false;
    }
    case SK_CALL: {
        unsigned char b[5];
        if (!rd(reinterpret_cast<const void*>(r.va), b, sizeof b) || b[0] != 0xE8) {
            if (got) std::snprintf(got, gotn, "no call there");
            return false;
        }
        int32_t rel = 0;
        std::memcpy(&rel, b + 1, 4);
        const uintptr_t dest = r.va + 5 + static_cast<intptr_t>(rel);
        if (got) std::snprintf(got, gotn, "calls 0x%llX", static_cast<unsigned long long>(dest));
        return dest == r.target;
    }
    case SK_REF: {
        int32_t disp = 0;
        if (!rd(reinterpret_cast<const void*>(r.va + r.disp_at), &disp, sizeof disp)) {
            if (got) std::snprintf(got, gotn, "unreadable");
            return false;
        }
        const uintptr_t dest = r.va + r.len + static_cast<intptr_t>(disp);
        if (got) std::snprintf(got, gotn, "refers to 0x%llX", static_cast<unsigned long long>(dest));
        return dest == r.target;
    }
    case SK_RTTI: {
        char name[100];
        if (!site_rtti_name(rd, kBase, kSize, r.va, name, sizeof name, delta)) {
            if (got) std::snprintf(got, gotn, "no class name");
            return false;
        }
        if (got) std::snprintf(got, gotn, "%s", name);
        return !r.hex || std::strcmp(name, r.hex) == 0;
    }
    case SK_PTR: {
        uintptr_t v = 0;
        if (!rd(reinterpret_cast<const void*>(r.va), &v, sizeof v)) {
            if (got) std::snprintf(got, gotn, "unreadable");
            return false;
        }
        v -= delta;
        if (got) std::snprintf(got, gotn, "points at 0x%llX", static_cast<unsigned long long>(v));
        return v == r.target;
    }
    default: return false;
    }
}

// 0.1.5: another mod's hook through the platform over a code row (CCBR 1.0.0 hooks R10b's getter): a jmp rel32 out
// of the image at the start, then the expected bytes or the int3s a hook pads with. The check of last resort, for
// when the exe on disk can't be read (gate.cpp reads it first); `have` is what memory has. As WreckingBall 1.3.2.
inline bool site_hooked_jump(const unsigned char* have, const unsigned char* want, int n, uintptr_t va) {
    constexpr uintptr_t kBase = 0x140000000ull, kSize = 0x3A18000ull;
    if (n <= 5 || have[0] != 0xE9) return false;
    int32_t rel = 0;
    std::memcpy(&rel, have + 1, 4);
    const uintptr_t to = va + 5 + static_cast<intptr_t>(rel);
    if (to >= kBase && to < kBase + kSize) return false;
    for (int i = 5; i < n; ++i)
        if (have[i] != want[i] && have[i] != 0xCC) return false;
    return true;
}
inline bool site_match_hooked(const SiteRow& r, SiteReadFn rd) {
    if (r.kind != SK_CODE) return false;
    unsigned char want[64], have[64];
    const int n = site_parse_hex(r.hex, want, 64);
    return n > 0 && rd(reinterpret_cast<const void*>(r.va), have, static_cast<std::size_t>(n)) &&
           site_hooked_jump(have, want, n, r.va);
}

// The private sites logged at start-up, one line each (SPEC 13: "Private site: <name> at 0x... (<kind>): <why>; to be
// replaced by <api>.").
struct ManifestRow {
    const char* id;
    const char* name;
    uintptr_t va;
    const char* kind;
    const char* why;
    const char* replaced_by;
};
const ManifestRow kManifest[] = {
    {"K1", "CControllerManager::Update", 0x141075490, "hook_function, essential",
     "the game-thread tick: every take, put-back and game read, before the game update",
     "a frame callback on the game thread (feature request #3)"},
    {"K2", "the ReadPad call in CControllerManager::Update", 0x141075580, "hook_call, optional",
     "the chord and the director's controls from the game's own pad read (B4); without it the controllers' copy at "
     "+0xBC is read",
     "input capture with guaranteed release (2.9.x)"},
    {"K3", "CMultiCam::PostUpdate", 0x140FE61C0, "hook_function, essential",
     "the camera override, written after the game fills view 0's cache each frame",
     "camera ownership with guaranteed release (new; request #2 is read-only)"},
    {"K4", "the camera directors' near-clip forwarder", 0x140FE2F60, "hook_function, optional",
     "a near clip of 5 cm while Director Mode's camera is within 1.6 m of the car's position (a cabin shot) and of "
     "10 cm within 4 m (a camera riding on the car), so nothing close to it is cut away; the game's own answer "
     "everywhere else",
     "camera ownership with guaranteed release (new)"},
    {"C1", "PushContext", 0x141073090, "game call", "the pad mask C0 (the car off, the menus on), owner C7A24E5B",
     "input capture with guaranteed release (2.9.x)"},
    {"C2", "PopContext", 0x141072F60,
     "game call, and after three failed tries a plain in-place write making Director Mode's entry pass everything",
     "taking the pad mask off again", "input capture with guaranteed release (2.9.x)"},
    {"C3", "CGameManager::SetGameSpeed", 0x1402F6800,
     "game call through vtable slot 17, and after three failed tries the plain store to +0x48 it makes (C3d-C3f)",
     "the frozen world, SCENE's game speed rows and the ease when leaving", "a game speed hold (new)"},
    {"C4", "CarSpawnModule::DespawnFestival", 0x1407257A0, "game call", "SCENE's traffic row", "world levers (new)"},
    {"C5", "CarSpawnModule::DespawnTraffic", 0x1407257E0, "game call", "SCENE's traffic row", "world levers (new)"},
    {"C6", "CarSpawnModule::InstantSpawnBoth", 0x1407258E0, "game call, and the spawn mode +0x1DC",
     "SCENE's traffic row coming back", "world levers (new)"},
    {"C7", "Weather::SetControl", 0x141981860, "game call, and the preset slots",
     "SCENE's weather row (the presets Clear, CloudyA, ThreateningStormACloudyA and StormBCloudyA)",
     "world levers (new)"},
    {"C8", "TOD::SetTime", 0x14197AEC0, "game call, and plain writes of its clock fields",
     "SCENE's time and clock rows", "world levers (new)"},
    {"C9", "CMultiCam::SetActiveCamera", 0x140FE5780, "game call, behind the override",
     "putting back the car camera the chord's RB changed (B4)",
     "input capture (the chord never reaching the game)"},
    {"C10", "CarLabelModule's flag +0x70", 0x14047DD40, "plain write of the flag HackHideCarLabels sets",
     "hiding the drivatars' name tags while Director Mode is open", "world levers (new)"},
    {"C11", "SetRacingLineMode through the views' slot 9", 0x140FDBC20, "game call (SplitView's wrapper in free roam)",
     "hiding the racing line while Director Mode is open", "world levers (new)"},
    {"C12", "the CMsgCarPosRaw builder", 0x14026CEF0, "game call, 5 times a second of game time while you drive",
     "the recorder: your last drive and the one before, as the game's own packets", "a car-state service (new)"},
    {"C13", "CFileSys::Exists", 0x1411F9C80, "game call before each take", "checking the game sees a take's files",
     "a cinematic playback service (new)"},
    {"C14", "the test scene global/cinematic_test_scene", 0x1404DA4D0,
     "game calls: Load, Play, Stop, Unload and their checks; Cinematic::SetTime; its file name and the car-control "
     "value written back",
     "playing a drive back (TAKES): the game drives your car along it", "a cinematic playback service (new)"},
    {"C15", "the renderer's depth-of-field override", 0x140FA5E52,
     "plain writes of four fields of the render thread object (+0x590, +0x5AE, +0x5B0, +0x5B4), only while LENS's "
     "aperture is on",
     "LENS's focus and aperture: the game's own depth of field, with Director Mode's focus distance and f-number",
     "a camera and post-effects service (new)"},
    {"C16", "ForzaSimulation's render mode setter", 0x140FAF8B0,
     "game call, as photo mode's own switch makes it: (sim, 7, 0) on opening and (sim, the mode before, 0) on closing",
     "the full-detail car while Director Mode is open: photo mode's render settings, which let the game use the "
     "car's top model",
     "a camera and post-effects service (new)"},
};
constexpr int kManifestCount = static_cast<int>(sizeof kManifest / sizeof kManifest[0]);
