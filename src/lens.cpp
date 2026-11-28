// Director Mode: LENS (1.0), shown only with Tools: Advanced (Mods page, or Tools=Advanced in DirectorMode.ini). Owner:
// camera. The camera's zoom and roll as two rows on the panel, so a pad can roll (the keyboard has [ ] and \ on every
// tab), and its focus and aperture as two more (SPEC 26). A key added or replaced on SHOT keeps all four. Under them,
// three rows of the shot's current key (SPEC 25.1): KEY, TIME and MOTION, which change the key itself, at once
// (shot.cpp's shot_key_row). The camera flies as on SCENE.
//
// The d-pad up and down choose a row; left and right change it (held, they keep changing): ZOOM in the d-pad's focal
// stops, ROLL a degree a step, FOCUS about 5 % nearer or further, APERTURE through Off and f/1 to f/22; KEY the key
// before or after, TIME its gap from the key before, MOTION how the camera gets to it. A on ROLL levels the picture,
// on FOCUS puts it back on the car, on APERTURE turns it off and back on. B leaves. X's tap is the session's undo.
#include "director.hpp"

namespace dm {
namespace {

int g_row = LENS_ZOOM;
constexpr double kZoomStepS = 0.15; // one focal stop, as SHOT's d-pad
constexpr double kRollStep  = 1.0;  // degrees a step (held, the d-pad's repeat runs it on)
bool g_hinted;                      // SPEC 26: TIP_APERTURE_HINT was posted this launch

int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// SPEC 26: FOCUS and APERTURE while the game's depth of field can't be used are grey: a press says so (with its sound).
bool lens_rows_off() {
    if (feature(HOLD_FOCUS)) return false;
    tip_post(TIP_FOCUS_OFF, focus_refused() ? 1 : 0);
    return true;
}
// The first time the aperture goes on in a launch: what shows the blur best.
void aperture_hint(bool was_on) {
    if (was_on || !(cam().aperture > 0) || g_hinted) return;
    g_hinted = true;
    tip_post(TIP_APERTURE_HINT);
}

} // namespace

int lens_selected() { return g_row; }

void lens_enter(const Frame& f) {
    (void)f;
    shot_key_run_end(); // a new visit: the next change of TIME is a new undo entry
}

void lens_frame(const Frame& f, TabOut& out) {
    out              = TabOut{};
    out.hold_mask    = bit(BTN_R3);
    const Buttons& b = f.in.b;
    if (b.pressed & bit(BTN_UP)) g_row = clampi(g_row - 1, 0, LENS_ROW_COUNT - 1);
    if (b.pressed & bit(BTN_DOWN)) g_row = clampi(g_row + 1, 0, LENS_ROW_COUNT - 1);
    const uint32_t lr = b.pressed | b.repeat;
    const int dir     = lr & bit(BTN_LEFT) ? -1 : lr & bit(BTN_RIGHT) ? +1 : 0;
    const bool a      = (b.pressed & bit(BTN_A)) != 0;
    const bool was_on = cam().aperture > 0;
    if (dir && g_row == LENS_ZOOM) cam_zoom(dir, kZoomStepS);
    else if (dir && g_row == LENS_ROLL) cam_roll_by(dir * kRollStep);
    if (a && g_row == LENS_ROLL) cam_set_roll(0.0);
    if (dir && g_row >= LENS_KEY) // SPEC 25.1: the shot's current key, whether or not the camera is still on it
        shot_key_row(f, g_row, dir, (b.pressed & (bit(BTN_LEFT) | bit(BTN_RIGHT))) != 0);
    if ((dir || a) && (g_row == LENS_FOCUS || g_row == LENS_APERTURE) && !lens_rows_off()) {
        if (g_row == LENS_FOCUS && dir) cam_step_focus(dir);
        else if (g_row == LENS_FOCUS) cam_set_focus(0.0); // A: back on the car
        else if (dir) cam_step_aperture(dir);
        else cam_toggle_aperture(); // A: off, and back to the last value
        aperture_hint(was_on);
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
