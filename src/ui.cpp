// Director Mode: every string on screen, the FH2HudState builders, the tip queue, the tour and the cards.
// Owner: screens (SPEC.txt section 17). What it does: SPEC.txt section 11. Every text on the layer is
// SCREENS-RC1.txt's decided wording (its sections 2 and 3) or SPEC.txt's (11.3-11.5, checked by lengths-spec.py);
// tests\ui_test.cpp checks both, and every field's limit.
//
// Threads: the game thread for everything, apart from ui_refuse_off (the hotkey's thread, only while Director
// Mode is OFF and nothing ticks) and ui_controls_page (fh2mod_init's thread; static tables only).
//
// How a frame reaches the layer (SPEC 11.1): ui_build turns UiInput into a HudFrame (pure: it reads only the tip
// queue's state below, the tour's step in Progress and the Tips switch); ui_frame compares it with the frame it
// last pushed, by content, and calls set_hud_state only when something changed, keeping fh2mod_hud.h's order:
// parts going out are hidden before the new state is set, parts coming in are shown after it. The playhead and
// the hold ring are values (set_hud_value), never text.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "director.hpp"

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

// U+00B7, the middle dot. Always its own literal, so that no hex escape runs on into the next letter.
#define MID "\xC2\xB7"

namespace dm {
namespace {

// =====================================================================================================================
// Timings (SPEC 11.3, 11.6, 11.7; SCREENS-RC1 section 3)
// =====================================================================================================================

constexpr int32_t kRefusalMs    = 3000;  // a refusal on the tip card
constexpr int32_t kConfirmMs    = 2000;  // a confirmation
constexpr int32_t kTipMs        = 6000;  // a contextual tip (or until it's done)
constexpr int32_t kShowBarMs    = 1500;  // the clean frame's "Show the bar"
constexpr int32_t kStepMaxMs    = 250;   // one frame counts at most this long against a message's time
constexpr uint64_t kOutShowMs   = 3000;  // out of the mode: the tip card alone for 3 s (S-2)
constexpr uint64_t kOutWaitMs   = 3000;  // ... posted while the layer is off screen: shown if it's back within 3 s
constexpr uint64_t kNoBarWaitMs = 60000; // TIP_NO_BAR and TIP_WORLD_CHANGED explain why the bar went, so they wait
                                         // for the layer longer (after fast travel it took 13 s, the 0.1.2 dry run)
constexpr uint64_t kMenuWaitMs = 600000; // the Mods page's confirmations are posted in the pause menu, so they wait
                                         // as long as the player stays in the menus (10 minutes at most)
constexpr uint64_t kFadeMs      = 1000;  // the playing bar fades after this long without input
constexpr int kCleanHints       = 3;     // "Show the bar": the first three clean frames
constexpr double kFarStepM      = 100.0; // the far warning's distance changes in 0.1 km steps (D-2)

// =====================================================================================================================
// The texts
// =====================================================================================================================

const char* const kTabNames[TAB_COUNT] = {"RECIPES", "SHOT", "SCENE", "TAKES", "SAVED", "LENS"};

// The bar's prompts, one table per tab and state, each left to right as SCREENS-RC1 section 2 lists them; they go
// into FH2HudState reversed, because prompts[0] is the rightmost (B Leave, wherever B shows).
struct PromptDef {
    uint32_t glyph;    // FH2_GLYPH_: the controller picture
    const char* key;   // the key caps, shown after keyboard or mouse input
    const char* label;
    int32_t hold;      // a hold prompt: "HOLD" before it, and the ring (FH2_HUD_HOLD)
    int btn;           // the Btn whose hold fills the ring, -1 for none
    bool numbered;     // the current key's number follows the label ("Replace key 2")
};

const PromptDef kStill[] = {
    {FH2_GLYPH_A, "Space", "Keep it", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Recipe", 0, -1, false},
    {FH2_GLYPH_DPAD_DOWN, "Down", "Moves", 0, -1, false},
    {FH2_GLYPH_VIEW, "I", "Hide", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
const PromptDef kMove[] = {
    {FH2_GLYPH_A, "Space", "Use it", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Recipe", 0, -1, false},
    {FH2_GLYPH_DPAD_UP, "Up", "Stills", 0, -1, false},
    {FH2_GLYPH_Y, "Enter", "Pause", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
const PromptDef kMovePaused[] = {
    {FH2_GLYPH_A, "Space", "Use it", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Recipe", 0, -1, false},
    {FH2_GLYPH_DPAD_UP, "Up", "Stills", 0, -1, false},
    {FH2_GLYPH_Y, "Enter", "Play", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
const PromptDef kShotKey[] = {
    {FH2_GLYPH_A, "Space", "Replace key", 1, BTN_A, true},
    {FH2_GLYPH_A, "Space", "Add key", 0, -1, false},
    {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0, -1, false},
    {FH2_GLYPH_Y, "Enter", "Play " MID " hold: Action", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
const PromptDef kShotEmpty[] = {
    {FH2_GLYPH_A, "Space", "Add key", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
const PromptDef kPlaying[] = {
    {FH2_GLYPH_A, "Space", "Pause", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Shorter / longer", 0, -1, false},
    {FH2_GLYPH_Y, "Enter", "Stop", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Stop", 0, -1, false},
};
// 0.2.4: paused, A held adds a key at that moment (the player's own shot only: a saved slot keeps the four below).
// Paused, left and right step the playhead 0.1 s (SPEC 25.3); only while it plays are they shorter and longer.
const PromptDef kPlayPaused[] = {
    {FH2_GLYPH_A, "Space", "Key here", 1, BTN_A, false},
    {FH2_GLYPH_A, "Space", "Play on", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Step", 0, -1, false},
    {FH2_GLYPH_Y, "Enter", "Stop", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Stop", 0, -1, false},
};
const PromptDef kSlotPaused[] = {
    {FH2_GLYPH_A, "Space", "Play on", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Step", 0, -1, false},
    {FH2_GLYPH_Y, "Enter", "Stop", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Stop", 0, -1, false},
};
const PromptDef kShotFar[] = {
    {FH2_GLYPH_R3, "Home", "Back to car", 1, BTN_R3, false},
    {FH2_GLYPH_A, "Space", "Add key", 0, -1, false},
    {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
// [S8] SAVED (1.0): an empty slot, a used one.
const PromptDef kSavedEmpty[] = {
    {FH2_GLYPH_A, "Space", "Save here", 0, -1, false},
    {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Slot", 0, -1, false},
    {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
// A used slot has A twice, as a key on SHOT has (the bar holds five, so the d-pad's "Slot" is the empty slot's alone).
const PromptDef kSavedUsed[] = {
    {FH2_GLYPH_A, "Space", "Replace slot", 1, BTN_A, true},
    {FH2_GLYPH_A, "Space", "Use it", 0, -1, false},
    {FH2_GLYPH_Y, "Enter", "Play " MID " hold: Action", 0, -1, false},
    {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
// LENS (1.0): on ZOOM, on ROLL.
const PromptDef kLensZoom[] = {
    {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Zoom", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
const PromptDef kLensRoll[] = {
    {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Roll", 0, -1, false},
    {FH2_GLYPH_A, "Space", "Level", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
// SPEC 26: on FOCUS, on APERTURE.
const PromptDef kLensFocus[] = {
    {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Nearer / further", 0, -1, false},
    {FH2_GLYPH_A, "Space", "On the car", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
const PromptDef kLensAperture[] = {
    {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Aperture", 0, -1, false},
    {FH2_GLYPH_A, "Space", "On / off", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
// SPEC 25.1: on KEY, on TIME, on MOTION. These change the shot, so X's undo is on the bar with them.
const PromptDef kLensKey[] = {
    {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Key", 0, -1, false},
    {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
const PromptDef kLensTime[] = {
    {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Earlier / later", 0, -1, false},
    {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
const PromptDef kLensMotion[] = {
    {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Motion", 0, -1, false},
    {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
// TAKES (0.3.0): on a drive, on a kept take (X held deletes it, with the ring; its tap is undo), with no drive yet.
// While a take plays the prompts are made in build_takes: Pause and Skip come and go with TakePause and TakeSkip.
const PromptDef kTakesDrive[] = {
    {FH2_GLYPH_A, "Space", "Keep it", 0, -1, false},
    {FH2_GLYPH_Y, "Enter", "Play", 0, -1, false},
    {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Choose", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Camera", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
const PromptDef kTakesKept[] = {
    {FH2_GLYPH_X, "Delete", "Delete take", 1, BTN_X, true},
    {FH2_GLYPH_Y, "Enter", "Play", 0, -1, false},
    {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Choose", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Camera", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
const PromptDef kTakesEmpty[] = {
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};
const PromptDef kScene[] = {
    {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Row", 0, -1, false},
    {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Change", 0, -1, false},
    {FH2_GLYPH_X, "Ctrl+Z", "Undo", 0, -1, false},
    {FH2_GLYPH_Y, "Enter", "Play " MID " hold: Action", 0, -1, false},
    {FH2_GLYPH_B, "Backspace", "Leave", 0, -1, false},
};

template <size_t N> constexpr int count_of(const PromptDef (&)[N]) { return static_cast<int>(N); }

// The controls cards (SPEC 11.5, SCREENS-RC1 S9): a heading, then 7 rows, with pad words or key caps. The same rows
// make MODS > Controls (ui_controls_page), with `desc` saying the keys in a sentence.
struct CardRow {
    const char* pad;  // the label with a controller
    const char* keys; // the label with key caps (FH2_HUD_KEYBOARD)
    const char* value;
    const char* desc; // MODS > Controls: the keys, for that page's description panel
};
struct Card {
    const char* heading;
    CardRow rows[7];
};
const Card kCards[TAB_COUNT] = {
    {"RECIPES " MID " CONTROLS",
     {{"LEFT STICK", "W A S D", "Circle " MID " closer and further", "On the keyboard: W, A, S and D."},
      {"RIGHT STICK", "MOUSE (RIGHT BUTTON)", "Where the car sits",
       "With the mouse: move it with its right button held."},
      {"LT / RT", "Q / E", "Lower / higher", "On the keyboard: Q and E."},
      {"LB / RB", "SHIFT+TAB / TAB", "Tab", "On the keyboard: Shift+Tab and Tab, or the number keys."},
      {"L3", "- / =", "Camera speed", "On the keyboard: - and =."},
      {"X", "CTRL+Z", "Undo", "On the keyboard: Ctrl+Z, and Ctrl+Shift+Z to redo."},
      {"D-PAD", "ARROWS", "Recipe " MID " down: moves", "On the keyboard: the arrow keys."}}},
    {"SHOT " MID " CONTROLS",
     {{"LEFT STICK", "W A S D", "Move", "On the keyboard: W, A, S and D."},
      {"RIGHT STICK", "MOUSE (RIGHT BUTTON)", "Look", "With the mouse: move it with its right button held."},
      {"LT / RT", "Q / E", "Down / up", "On the keyboard: Q and E."},
      {"LB / RB", "SHIFT+TAB / TAB", "Tab", "On the keyboard: Shift+Tab and Tab, or the number keys."},
      {"L3", "- / =", "Camera speed", "On the keyboard: - and =."},
      {"R3", "F / HOME", "Follow " MID " hold: back to car", "On the keyboard: F, and Home to go back to the car."},
      {"D-PAD", "ARROWS", "Keys " MID " up and down: zoom", "On the keyboard: the arrow keys."}}},
    {"SCENE " MID " CONTROLS",
     {{"D-PAD UP / DOWN", "UP / DOWN", "Row", "On the keyboard: the Up and Down arrow keys."},
      {"D-PAD LEFT / RIGHT", "LEFT / RIGHT", "Change " MID " hold: repeat",
       "On the keyboard: the Left and Right arrow keys."},
      {"X", "CTRL+Z", "Undo", "On the keyboard: Ctrl+Z, and Ctrl+Shift+Z to redo."},
      {"Y", "ENTER", "Play " MID " hold: Action", "On the keyboard: Enter, and Ctrl+Enter for Action."},
      {"LEFT STICK", "W A S D", "Move", "On the keyboard: W, A, S and D."},
      {"RIGHT STICK", "MOUSE (RIGHT BUTTON)", "Look", "With the mouse: move it with its right button held."},
      {"LB / RB", "SHIFT+TAB / TAB", "Tab", "On the keyboard: Shift+Tab and Tab, or the number keys."}}},
    {"TAKES " MID " CONTROLS", // 0.3.0
     {{"D-PAD UP / DOWN", "UP / DOWN", "Choose " MID " playing: camera",
       "On the keyboard: the Up and Down arrow keys. While a take plays they change the camera."},
      {"D-PAD LEFT / RIGHT", "LEFT / RIGHT", "Camera " MID " playing: skip 5 s",
       "On the keyboard: the Left and Right arrow keys. While a take plays they skip 5 seconds."},
      {"A", "SPACE", "Keep " MID " playing: pause", "On the keyboard: Space. It keeps a drive as a take; 8 can be kept."},
      {"X", "CTRL+Z", "Undo " MID " hold: delete take",
       "On the keyboard: Ctrl+Z (Ctrl+Shift+Z redoes), and Delete to delete a kept take."},
      {"Y", "ENTER", "Play " MID " playing: stop", "On the keyboard: Enter."},
      {"STICKS " MID " LT / RT", "W A S D " MID " MOUSE " MID " Q / E", "Fly the camera",
       "On the keyboard: W, A, S, D, Q and E, and the mouse with its right button held."},
      {"LB / RB", "SHIFT+TAB / TAB", "Tab", "On the keyboard: Shift+Tab and Tab, or the number keys. Not while a take plays."}}},
    {"SAVED " MID " CONTROLS",
     {{"D-PAD UP / DOWN", "UP / DOWN", "Slot", "On the keyboard: the Up and Down arrow keys."},
      {"A", "SPACE", "Save or use " MID " hold: replace",
       "On the keyboard: Space. On a used slot it makes that slot your shot; hold to replace the slot."},
      {"X", "CTRL+Z", "Undo " MID " hold: empty slot",
       "On the keyboard: Ctrl+Z (Ctrl+Shift+Z redoes), and Delete to empty the slot."},
      {"Y", "ENTER", "Play " MID " hold: Action", "On the keyboard: Enter, and Ctrl+Enter for Action."},
      {"LEFT STICK", "W A S D", "Move", "On the keyboard: W, A, S and D."},
      {"RIGHT STICK", "MOUSE (RIGHT BUTTON)", "Look", "With the mouse: move it with its right button held."},
      {"LB / RB", "SHIFT+TAB / TAB", "Tab", "On the keyboard: Shift+Tab and Tab, or the number keys."}}},
    // SPEC 26: A's rows for FOCUS and APERTURE took the right stick's and the bumpers' places, and LB / RB went to
    // MODS > Controls (kPageLens). SPEC 25.1: the key's three rows took three more: the d-pad's two rows share one, and
    // the sticks and R3 are on MODS > Controls too.
    {"LENS " MID " CONTROLS",
     {{"D-PAD", "ARROWS", "Row " MID " left / right: change",
       "On the keyboard: the arrow keys. Hold left or right to keep changing; [ and ] roll on any tab."},
      {"A " MID " ROLL", "SPACE " MID " ROLL", "Level", "On the keyboard: Space on ROLL, or \\ on any tab."},
      {"A " MID " FOCUS", "SPACE " MID " FOCUS", "Back on the car",
       "On the keyboard: Space on FOCUS. Left and right set a distance instead."},
      {"A " MID " APERTURE", "SPACE " MID " APERTURE", "Off / on",
       "On the keyboard: Space on APERTURE. Off, and back to the f-number it had."},
      {"D-PAD " MID " KEY", "ARROWS " MID " KEY", "The key before or after",
       "On the keyboard: Left and Right on KEY. The camera glides to that key of your shot."},
      {"D-PAD " MID " TIME", "ARROWS " MID " TIME", "Earlier / later " MID " hold: faster",
       "On the keyboard: Left and Right on TIME. 0.1 s a step; the later keys move with it."},
      {"D-PAD " MID " MOTION", "ARROWS " MID " MOTION", "How the camera arrives",
       "On the keyboard: Left and Right on MOTION. Smooth, Linear, three eases or Cut."}}},
};
const char* const kCardFooterPad  = "LB + RB + X puts everything back " MID " L3 or B closes this";
const char* const kCardFooterKeys = "F3 or Ctrl+Backspace puts everything back " MID " I closes this";

// MODS > Controls' rows besides the cards' (SPEC 11.5).
struct PageRow {
    const char* label;
    const char* value;
    const char* desc;
};
const PageRow kPageRecipes[] = {
    {"A", "Keep it " MID " on a move: use it", "On the keyboard: Space."},
    {"Y", "On a move: pause or play", "On the keyboard: Enter."},
    {"VIEW", "Hide the bar", "On the keyboard: I."},
    {"HOLD L3", "These controls", "On the keyboard: hold I."},
    {"B", "Leave", "On the keyboard: Backspace."},
};
const PageRow kPageShot[] = {
    {"A", "Add key " MID " hold: replace it", "On the keyboard: Space."},
    {"D-PAD LEFT / RIGHT", "Playing: length " MID " paused: step",
     "On the keyboard: Left and Right. Playing: 1 s shorter or longer. Paused: 0.1 s back or on."},
    {"HOLD A", "While paused: a key here", "On the keyboard: hold Space. Pause the playing shot with A (Space) first."},
    {"X", "Undo " MID " hold: delete the key", "On the keyboard: Ctrl+Z, and Delete to delete the key."},
    {"Y", "Play " MID " while playing: stop", "On the keyboard: Enter."},
    {"HOLD Y", "Action: 3-2-1, then clean", "On the keyboard: Ctrl+Enter. Nothing on screen while it plays, for capture."},
    {"VIEW", "Hide the bar", "On the keyboard: I."},
    {"HOLD L3", "These controls", "On the keyboard: hold I."},
    {"B", "Leave " MID " while playing: stop", "On the keyboard: Backspace."},
};
const PageRow kPageScene[] = {
    {"VIEW", "Hide the bar", "On the keyboard: I."},
    {"HOLD L3", "These controls", "On the keyboard: hold I."},
    {"B", "Leave", "On the keyboard: Backspace."},
};
const PageRow kPageLens[] = {
    {"TOOLS", "LENS shows with Tools: Advanced", "Set Tools on the Mods page, or Tools=Advanced in DirectorMode.ini."},
    {"[ / ]", "Roll left / right", "On the keyboard, on any tab, with Tools: Advanced."},
    {"\\", "Level the picture", "On the keyboard, on any tab, with Tools: Advanced."},
    {"STICKS", "Move " MID " look", "On the keyboard: W, A, S and D; the mouse with its right button held looks."},
    {"R3", "Follow " MID " hold: back to car", "On the keyboard: F, and Home to go back to the car."},
    {"LB / RB", "Tab", "On the keyboard: Shift+Tab and Tab, or the number keys."},
    {"VIEW", "Hide the bar", "On the keyboard: I."},
    {"HOLD L3", "These controls", "On the keyboard: hold I."},
    {"B", "Leave", "On the keyboard: Backspace."},
};
const PageRow kPageTakes[] = {
    {"R3", "Follow " MID " hold: back to car", "On the keyboard: F, and Home to go back to the car."},
    {"VIEW", "Hide the bar", "On the keyboard: I."},
    {"HOLD L3", "These controls", "On the keyboard: hold I."},
    {"B", "Leave " MID " while playing: stop", "On the keyboard: Backspace."},
};
const PageRow kPageSaved[] = {
    {"VIEW", "Hide the bar", "On the keyboard: I."},
    {"HOLD L3", "These controls", "On the keyboard: hold I."},
    {"B", "Leave", "On the keyboard: Backspace."},
};
const PageRow kPageEverywhere[] = {
    {"LB + RB + X", "Leave and put everything back", "On the keyboard: F3."},
    {"F3", "The same, on the keyboard", "The key and the controller chord can be changed on the Mods page."},
    {"CTRL+BACKSPACE", "Put everything back at once", "Use it if anything ever feels stuck. Your work is kept."},
    {"CTRL+SHIFT+Z", "Redo", "On the keyboard: brings back what X (Ctrl+Z) undid, up to 20 changes."},
};

// SCENE (SPEC 10.1, 11.5; SCREENS-RC1 S6). The values are indexes into these, as SceneValues holds them.
const char* const kRowLabels[ROW_COUNT] = {"LOOK", "TRAFFIC", "TIME", "WEATHER", "CLOCK", "GAME SPEED",
                                           "WHEN YOU LEAVE"};
const char* const kLookNames[8] = {"As it was",
                                   "Golden hour " MID " 18:30, clear",
                                   "Midday " MID " 12:00, clear",
                                   "Overcast " MID " 14:00, cloudy",
                                   "Dusk " MID " 20:30, clear",
                                   "Night " MID " 23:00, clear",
                                   "Storm " MID " 16:00, storm",
                                   "Dawn " MID " 06:30, clear"};
const char* const kTrafficNames[2]    = {"On", "Off"};
const char* const kWeatherNames[WX_COUNT] = {"As it was", "Clear", "Cloudy", "Threatening", "Storm"};
const char* const kSeverityNames[4]  = {"Clear", "Cloudy", "Threatening", "Storm"};
const char* const kSeverityCaps[4]   = {"CLEAR", "CLOUDY", "THREATENING", "STORM"};
const char* const kClockNames[2]     = {"Running", "Stopped"};
const char* const kSpeedNames[5]     = {"Frozen", "One tenth", "Quarter speed", "Half speed", "Normal speed"};
const char* const kLeaveNames[2]     = {"Put the world back", "Keep this scene"};
const char* const kRowFooters[ROW_COUNT] = {
    "Sets the time and weather together.",
    "Off clears the cars and drivatars until you leave.",
    "Hold left or right to run the time of day in 15-minute steps.",
    "Weather cuts straight over; it doesn't blend.",
    "Stopped holds the time; Running lets it move with the world.",
    "Frozen holds the world. Faster needs the car standing still.",
    "Keep this scene keeps the time and weather; traffic comes back.",
};
const char* const kFooterAtRest = "Game speed works with the car standing still. Stop the car to change it.";
const char* const kFooterRowOff = "Off this time: the game's code didn't match. See the log.";
// TIP_ROW_OFF's <Row> (SPEC 11.3). WHEN YOU LEAVE has no lever, so it is never off.
const char* const kRowTipNames[ROW_COUNT] = {"Look", "Traffic", "Time", "Weather", "Clock", "Game speed", nullptr};
constexpr double kAtRestMps = 1.0; // D3: GAME SPEED's grey footer is for a car faster than this (Config::at_rest_mps)

// LENS's MOTION row (SPEC 25.1): its values by KeyMotion, and what each does in a sentence.
const char* const kMotionNames[MOTION_COUNT] = {"Smooth", "Linear", "Ease in", "Ease out", "Ease in and out", "Cut"};
const char* const kMotionFooters[MOTION_COUNT] = {
    "Smooth glides here and on through the keys without a stop.",
    "Linear moves here at a steady speed.",
    "Ease in starts slowly, then speeds up all the way here.",
    "Ease out slows down and settles onto this key.",
    "Ease in and out starts slowly and settles onto this key.",
    "Cut stays on the key before, then jumps here at this key's time.",
};
int motion_of(uint8_t m) { return m < MOTION_COUNT ? m : MOTION_SMOOTH; }

// The refusals' tip card (SPEC 11.4: GATE.txt part 3's wording split round no button; SCREENS-RC1's two as
// decided). NULL before = logged only, nothing shown (PAUSED and PHOTO: the card isn't seen over a menu; NO_HUD:
// there is no layer to show it on).
struct RefusalText {
    const char* before;
    const char* after;
};
const RefusalText kRefusals[REFUSE_COUNT] = {
    {nullptr, nullptr}, // NONE
    {"Director Mode is off for this copy", "of the game. The log says why."}, // OFF
    {"Director Mode is offline only.", "Start without FH2MP's launcher."},                         // ONLINE (0.1.6)
    {nullptr, nullptr},                                                                            // PAUSED
    {nullptr, nullptr},                                                                            // PHOTO
    {"No Director Mode during a replay.", "Close the replay first."},                      // REPLAY
    {"No Director Mode while rewinding.", "Finish the rewind first."},              // REWIND
    {"No Director Mode while loading.", "Wait until you're driving again."},   // LOADING
    {"Director Mode works in free roam.", "Leave the car meet and drive off first."},              // CAR_MEET
    {"Director Mode works in free roam.", "Finish or leave the event first."},                     // EVENT
    {"No Director Mode during a cutscene.", "Wait until you're back in control."},         // CUTSCENE
    {"The game has your car just now.", "Try again in a moment."}, // BUSY
    {"Director Mode isn't ready yet.", "Drive for a moment, then try again."},              // NOT_READY
    {"Director Mode works on the main map", "and Storm Island only."},                             // OTHER_WORLD
    {"Director Mode can't read the game.", "Try again in a few seconds."}, // UNKNOWN
    {nullptr, nullptr},                                                                            // NO_HUD
    {"Director Mode is still busy.", "Try again in a moment."},                     // OWED
    {"Director Mode stopped after a fault.", "Your work is kept. See the log."},             // FAULT
};
static_assert(sizeof(kRefusals) / sizeof(kRefusals[0]) == REFUSE_COUNT, "one text per Refusal");

const RefusalText* refusal_text(int r) {
    if (r <= REFUSE_NONE || r >= REFUSE_COUNT || !kRefusals[r].before) return nullptr;
    return &kRefusals[r];
}

// The tour (SPEC 11.3, SCREENS-RC1 section 3): Progress.tour 0-3 on RECIPES, 4 on SHOT, 5 done.
struct TourStep {
    const char* before;
    uint32_t glyph;
    const char* key;
    const char* after;
    int tab;
};
const TourStep kTour[5] = {
    {"1 of 4 " MID " Press", FH2_GLYPH_DPAD_RIGHT, "Right", "to try another recipe", TAB_RECIPES},
    {"2 of 4 " MID " Push", FH2_GLYPH_LS, "W", "to move round your car", TAB_RECIPES},
    {"3 of 4 " MID " Press", FH2_GLYPH_DPAD_DOWN, "Down", "for moving shots", TAB_RECIPES},
    {"4 of 4 " MID " Press", FH2_GLYPH_A, "Space", "to keep this one as your shot", TAB_RECIPES},
    {"That's your shot. Press", FH2_GLYPH_Y, "Enter", "to play it", TAB_SHOT},
};
constexpr int kTourDone = 5;

// =====================================================================================================================
// The tip queue's state (game thread)
// =====================================================================================================================

// In the mode: one slot per class, the higher replacing the lower until it ends; a slot's time runs only while
// it's on the card, so the lower comes back with what it had left (SPEC 11.3).
enum Slot : int { SLOT_REFUSAL, SLOT_CONFIRM, SLOT_TIP, SLOT_COUNT, SLOT_TOUR = SLOT_COUNT };
struct Msg {
    bool on;
    int id;          // a TipId
    int a, b;
    int32_t left_ms; // time still to show
    bool seen;       // contextual: recorded in Progress already
};
Msg g_msg[SLOT_COUNT];

// Out of the mode: one message, a newer replacing it, on the tip card alone (S-2, SPEC 11.6-11.7).
struct OutMsg {
    bool on;
    int id, a, b;
    uint64_t posted; // the first closed frame after it was posted (0 until then)
    uint64_t shown;  // when it went on screen (0 until then)
};
OutMsg g_out;

bool g_in_mode       = false; // ui_frame has run since the last ui_mode_closed: tips go to the mode's slots
int g_visible        = -1;    // the slot on the card in the last frame pushed (SLOT_TOUR for the tour), -1 none
uint64_t g_last_now  = 0;     // the last ui_frame's clock
uint64_t g_activity  = 0;     // when the last input was seen (0: not tracked yet; no fade then)
uint64_t g_sig       = 0;     // what the buttons change in UiInput, last frame (the fade's fallback)
int g_last_countdown = 0;     // the countdown's number in the last frame (its sounds)
uint32_t g_sounds    = 0;     // bit FH2_SOUND_ id: to play after this frame's push
int g_tour_changes   = 0;     // TOUR_RECIPE_CHANGED seen for step 1 (two finish it)

// What the layer was last given (game thread). Two frames, so a frame's texts stay where they are while it is the
// one last pushed; the next is built into the other.
HudFrame g_hf[2];
int g_cur             = -1;    // the frame last given to set_hud_state, -1 for none
uint32_t g_shown      = 0;     // the parts last shown
float g_sent_playhead = -1.0f;
float g_sent_hold     = -1.0f;
bool g_set_refused    = false; // set_hud_state said 0 once (logged once)

// ui_refuse_off (the hotkey's thread, while OFF) changes the layer behind the game thread's back.
std::atomic<bool> g_unknown{false};    // the layer's state isn't what g_cur and g_shown say
std::atomic<bool> g_off_active{false}; // its tip is up (ui_closed_frame leaves the layer alone meanwhile)
std::atomic<uint32_t> g_off_gen{0};    // which press the timer belongs to
std::atomic<HANDLE> g_off_timer{nullptr};

// =====================================================================================================================
// Small helpers
// =====================================================================================================================

bool tips_on() { return live_tips().load(std::memory_order_relaxed) != 0; }

// The contextual tips seen already, kept as two masks (1.0: TipsSeenHi for ids 32-63).
bool tip_seen(int id) {
    const Progress& p = progress();
    return id >= 0 && (id < 32 ? (p.tips_seen >> id) & 1u : id < 64 ? (p.tips_seen_hi >> (id - 32)) & 1u : 0u);
}
void mark_tip_seen(int id) {
    Progress& p = progress();
    if (id >= 0 && id < 32) p.tips_seen |= 1u << id;
    else if (id >= 32 && id < 64) p.tips_seen_hi |= 1u << (id - 32);
}

int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
float clamp01(double v) { return static_cast<float>(v < 0.0 ? 0.0 : v > 1.0 ? 1.0 : v); }
double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

// The Mods page's confirmations: posted while the pause menu is up, shown once the game's HUD is back.
bool menu_card(int id) {
    return id == TIP_PUT_BACK_DONE || id == TIP_TOUR_RESET || id == TIP_WATCH_STOP || id == TIP_SLOT_FINISHED;
}

// Ids appended after TIP_TOUR_RESET (1.0 on) are listed here by their class; the ranges below hold the first 25.
int slot_of(int id) {
    if (menu_card(id) || id == TIP_REDONE || id == TIP_SAVED || id == TIP_SLOT_REPLACED || id == TIP_SLOT_DELETED)
        return SLOT_CONFIRM;
    if (id == TIP_NOTHING_TO_REDO || id == TIP_SAVE_REFUSED || id == TIP_SLOT_USED || id == TIP_SLOT_EMPTY ||
        id == TIP_KEY_HERE || id == TIP_FOCUS_OFF)
        return SLOT_REFUSAL;
    if (id == TIP_TAKE_KEPT || id == TIP_TAKE_DELETED) return SLOT_CONFIRM; // 0.3.0 (the other two new ones are tips)
    if (id == TIP_SLOT_OPENED) return SLOT_CONFIRM;                         // 0.3.4
    if (id == TIP_TAKE_REFUSED) return SLOT_REFUSAL;
    if (id <= TIP_NO_BAR) return SLOT_REFUSAL;
    if (id <= TIP_BACK_TO_DRIVING) return SLOT_CONFIRM;
    return SLOT_TIP;
}
int32_t duration_of(int id) {
    switch (slot_of(id)) {
    case SLOT_REFUSAL: return kRefusalMs;
    case SLOT_CONFIRM: return kConfirmMs;
    default: return id == TIP_SHOW_BAR ? kShowBarMs : kTipMs;
    }
}

// Appends a formatted text to the frame's arena; "" if it's full (4 KB is many times what a frame needs).
const char* put(HudFrame& f, const char* fmt, ...) DM_PRINTF(2, 3);
const char* put(HudFrame& f, const char* fmt, ...) {
    if (f.used >= sizeof f.arena - 1) return "";
    const uint32_t room = static_cast<uint32_t>(sizeof f.arena) - f.used;
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(f.arena + f.used, room, fmt, ap);
    va_end(ap);
    if (n < 0) return "";
    const char* s    = f.arena + f.used;
    const uint32_t w = static_cast<uint32_t>(n) < room ? static_cast<uint32_t>(n) : room - 1;
    f.used += w + 1;
    return s;
}

// A running time as m:ss, in whole seconds (D-2: a running time's text changes at most once a second).
const char* mss(HudFrame& f, double seconds) {
    int s = static_cast<int>(std::floor(seconds + 0.001));
    if (s < 0) s = 0;
    return put(f, "%d:%02d", s / 60, s % 60);
}

const char* hhmm(HudFrame& f, int minutes) {
    minutes = ((minutes % 1440) + 1440) % 1440;
    return put(f, "%02d:%02d", minutes / 60, minutes % 60);
}
int game_minutes(const SceneNow& n) {
    double m = std::floor(n.tod_s / 60.0);
    if (!std::isfinite(m)) m = 0;
    return static_cast<int>(std::fmod(std::fmod(m, 1440.0) + 1440.0, 1440.0));
}
int severity_of(const SceneNow& n) { return clampi(n.weather_sev, 0, 3); }

bool same_text(const char* a, const char* b) {
    if (!a) a = "";
    if (!b) b = "";
    return a == b || std::strcmp(a, b) == 0;
}
bool same_prompt(const FH2HudPrompt& a, const FH2HudPrompt& b) {
    return a.glyph == b.glyph && a.chord == b.chord && same_text(a.key, b.key) && same_text(a.label, b.label) &&
           a.hold == b.hold;
}
// Two states by content: strings by value, NULL and "" alike (both mean "none" to the layer).
bool same_state(const FH2HudState& a, const FH2HudState& b) {
    if (a.size != b.size || a.tab != b.tab || a.line1_after_style != b.line1_after_style || a.centre != b.centre ||
        a.strip != b.strip || a.strip_row != b.strip_row || a.mark_count != b.mark_count ||
        a.playhead != b.playhead || a.prompt_count != b.prompt_count || a.row_count != b.row_count ||
        a.row_selected != b.row_selected || a.countdown != b.countdown)
        return false;
    for (int i = 0; i < FH2_HUD_MAX_TABS; ++i)
        if (!same_text(a.tabs[i], b.tabs[i])) return false;
    if (!same_text(a.tab_keys[0], b.tab_keys[0]) || !same_text(a.tab_keys[1], b.tab_keys[1]) ||
        !same_text(a.line1, b.line1) || !same_text(a.line1_after, b.line1_after) || !same_text(a.line2, b.line2) ||
        !same_text(a.strip_left, b.strip_left) || !same_text(a.strip_right, b.strip_right) ||
        !same_text(a.strip_after, b.strip_after) || !same_text(a.tip_before, b.tip_before) ||
        !same_text(a.tip_after, b.tip_after) || !same_text(a.panel_footer, b.panel_footer) ||
        !same_text(a.countdown_label, b.countdown_label) || !same_prompt(a.tip_button, b.tip_button))
        return false;
    for (int i = 0; i < FH2_HUD_MAX_MARKS; ++i) {
        const FH2HudMark &x = a.marks[i], &y = b.marks[i];
        if (x.at != y.at || x.shape != y.shape || x.style != y.style || x.number != y.number) return false;
    }
    for (int i = 0; i < FH2_HUD_MAX_PROMPTS; ++i)
        if (!same_prompt(a.prompts[i], b.prompts[i])) return false;
    for (int i = 0; i <= FH2_HUD_MAX_CHIPS; ++i) {
        const FH2HudChip& x = i < FH2_HUD_MAX_CHIPS ? a.chips[i] : a.corner;
        const FH2HudChip& y = i < FH2_HUD_MAX_CHIPS ? b.chips[i] : b.corner;
        if (!same_text(x.text, y.text) || x.dots != y.dots || x.dots_filled != y.dots_filled) return false;
    }
    for (int i = 0; i < FH2_HUD_MAX_ROWS; ++i) {
        const FH2HudRow &x = a.rows[i], &y = b.rows[i];
        if (!same_text(x.label, y.label) || !same_text(x.value, y.value) || x.style != y.style) return false;
    }
    return true;
}

// Input, for the playing bar's fade: UiInput.input_ms (the session's last tick with any input) and, besides it, a
// change of anything a button changes in UiInput (activity_sig), whichever came last.
uint64_t mix(uint64_t h, int64_t v) {
    h ^= static_cast<uint64_t>(v);
    return h * 0x100000001B3ull;
}
uint64_t activity_sig(const UiInput& in) {
    uint64_t h = 0xCBF29CE484222325ull;
    const int64_t fields[] = {in.keyboard,         in.tab,          in.bar_hidden,      in.card,
                              in.hold_btn,         in.follow,       in.speed,           in.mm,
                              in.rec_group,        in.rec_index,    in.rec_playing,     in.shot_count,
                              in.shot_current,     in.shot_moved,   std::lround(in.shot_length * 1000.0),
                              in.play_state,       in.play_from_scene, in.scene.look,   in.scene.traffic,
                              in.scene.time_min,   in.scene.weather, in.scene.clock,    in.scene.speed,
                              in.scene.leave,      in.scene_row,    in.world_speed};
    for (int64_t v : fields) h = mix(h, v);
    return h ? h : 1;
}

// SPEC 26: an f-number as it is written: "2.8", "4", "11" (a decimal only under f/10, and only where it has one).
const char* f_number(HudFrame& f, double a) {
    const double r = std::round(a * 10.0) / 10.0;
    return a >= 9.95 || r == std::floor(r) ? put(f, "%.0f", a >= 9.95 ? a : r) : put(f, "%.1f", r);
}
// A distance read off the lens: a decimal under 10 m, whole metres from there.
const char* metres(HudFrame& f, double m) { return m < 9.95 ? put(f, "%.1f m", m) : put(f, "%.0f m", m); }

int tab_of(const UiInput& in) { return in.tab >= 0 && in.tab < TAB_COUNT ? in.tab : TAB_RECIPES; }
bool playing_screen(const UiInput& in) {
    return in.play_state != PLAY_NONE && (tab_of(in) == TAB_SHOT || in.play_from_scene);
}
// 0.3.0: TAKES with a take of the tab's playing or paused.
bool take_screen(const UiInput& in) { return tab_of(in) == TAB_TAKES && in.take_play != TAKE_IDLE; }
bool faded(const UiInput& in) {
    if (in.leaving || in.card || in.bar_hidden) return false;
    if (take_screen(in)) {
        if (in.take_play != TAKE_PLAYING) return false;
    } else {
        if (!playing_screen(in)) return false;
        if (in.play_state != PLAY_PLAYING && in.play_state != PLAY_END_HOLD) return false;
    }
    uint64_t last      = g_activity;
    if (in.input_ms > last) last = in.input_ms;
    return last != 0 && in.now_ms >= last + kFadeMs;
}

// A contextual tip that the player has done, or that no longer applies, goes at once (SPEC 11.3 "or until done").
bool tip_done(int id, const UiInput& in) {
    switch (id) {
    case TIP_ONE_MORE_KEY: return in.shot_count >= 2;
    case TIP_STICKS: return !in.shot_moved || tab_of(in) != TAB_SHOT;
    case TIP_STILLS: return in.bar_hidden || tab_of(in) != TAB_RECIPES || in.rec_group != GROUP_STILLS;
    case TIP_FAR: return !in.far_warn;
    case TIP_HOLD_VIEW: return in.card;
    case TIP_SHOW_BAR: return !in.bar_hidden;
    case TIP_APERTURE_HINT: return !(in.aperture > 0); // off again, or refused by the game (SPEC 26)
    default: return false;
    }
}

bool tour_shows(const UiInput& in) {
    const int t = progress().tour;
    if (t < 0 || t >= kTourDone || !tips_on()) return false;
    if (kTour[t].tab != tab_of(in)) return false;
    // "That's your shot. Press (Y) to play it" only once there's a shot to play: a kept still is one key, and until
    // a second is added line 2 and "Add one more key to play" say what to do, so Y isn't offered only to be refused.
    if (t == 4 && in.shot_count < 2) return false;
    return !playing_screen(in);
}

// Which message is on the card this frame: a slot, SLOT_TOUR, or -1. In the clean frame only refusals,
// confirmations and "Show the bar" show (on the card alone); while the playing bar has faded, none.
int pick_tip(const UiInput& in) {
    if (in.leaving || faded(in)) return -1;
    const bool clean = in.bar_hidden && !in.card;
    for (int s = 0; s < SLOT_COUNT; ++s) {
        const Msg& m = g_msg[s];
        if (!m.on || m.left_ms <= 0) continue;
        if (s == SLOT_TIP) {
            if (!tips_on() || tip_done(m.id, in)) continue;
            if (clean != (m.id == TIP_SHOW_BAR)) continue;
        }
        return s;
    }
    if (clean) return -1;
    return tour_shows(in) ? SLOT_TOUR : -1;
}

void tip_button(FH2HudState& s, uint32_t glyph, const char* key) {
    s.tip_button.glyph = glyph;
    s.tip_button.key   = key;
}

// One message's texts and button on the tip card (SPEC 11.3, 11.4).
void put_tip(HudFrame& f, int id, int a, int b) {
    FH2HudState& s = f.state;
    switch (id) {
    case TIP_REFUSE:
        if (const RefusalText* r = refusal_text(a)) {
            s.tip_before = r->before;
            s.tip_after  = r->after;
        }
        break;
    case TIP_WORLD_CHANGED:
        s.tip_before = "Director Mode closed: the world";
        s.tip_after  = "changed. Your work is kept.";
        break;
    case TIP_KEY_LIMIT: s.tip_before = "A shot holds up to 16 keys"; break;
    case TIP_LENGTH_LIMIT: s.tip_before = "A shot is 2:00 at most"; break;
    case TIP_PLAY_REFUSED: s.tip_before = a == 1 ? "Add one more key to play" : "Add 2 keys on SHOT to play"; break;
    case TIP_NOTHING_TO_UNDO: s.tip_before = "Nothing to undo"; break;
    case TIP_NOTHING_TO_REDO: s.tip_before = "Nothing to redo"; break;
    case TIP_SAVE_REFUSED: s.tip_before = a == 1 ? "Add one more key to save" : "Add 2 keys on SHOT to save"; break;
    case TIP_SLOT_USED:
        s.tip_before = put(f, "Slot %d is used. Hold", a);
        tip_button(s, FH2_GLYPH_A, "Space");
        s.tip_after = "to replace it";
        break;
    case TIP_SLOT_EMPTY: s.tip_before = put(f, "Slot %d is empty: nothing to play", a); break;
    case TIP_KEY_HERE: // 0.2.4: A held on a paused playback, refused
        if (a > 0) {
            s.tip_before = put(f, "Slot %d isn't your shot.", a);
            s.tip_after  = "Play your own shot to add keys.";
        } else {
            s.tip_before = "A key is already here.";
            s.tip_after  = "Play on a little, then try again.";
        }
        break;
    case TIP_APERTURE_HINT: // SPEC 26: the first time the aperture goes on in a launch
        s.tip_before = "A long zoom or a low f-number";
        s.tip_after  = "blurs the background most";
        break;
    case TIP_FOCUS_OFF: // SPEC 26: a press on a grey FOCUS or APERTURE row; a = 1 when the game refused the hold
        if (a) {
            s.tip_before = "The game didn't take the focus,";
            s.tip_after  = "so it's off. The log says why.";
        } else {
            s.tip_before = "Focus and aperture are off;";
            s.tip_after  = "the log says why";
        }
        break;
    case TIP_WATCH_STOP:
        s.tip_before = put(f, "Stop the car to watch slot %d", a);
        s.tip_after  = "It plays round your car";
        break;
    case TIP_SLOT_FINISHED: s.tip_before = put(f, "Slot %d finished " MID " back to driving", a); break;
    case TIP_ACTION_HINT:
        s.tip_before = "Hold";
        tip_button(s, FH2_GLYPH_Y, "Ctrl+Enter");
        s.tip_after = "for Action: a clean take";
        break;
    case TIP_SAVED: s.tip_before = put(f, "Saved to slot %d", a); break;
    case TIP_SLOT_OPENED:
        s.tip_before = put(f, "Slot %d is your shot now. Press", a);
        tip_button(s, FH2_GLYPH_X, "Ctrl+Z");
        s.tip_after = "to undo";
        break;
    case TIP_SLOT_REPLACED:
        s.tip_before = put(f, "Slot %d replaced. Press", a);
        tip_button(s, FH2_GLYPH_X, "Ctrl+Z");
        s.tip_after = "to undo";
        break;
    case TIP_SLOT_DELETED:
        s.tip_before = put(f, "Slot %d emptied. Press", a);
        tip_button(s, FH2_GLYPH_X, "Ctrl+Z");
        s.tip_after = "to undo";
        break;
    case TIP_NEEDS_REST: s.tip_before = "Stop the car to change game speed"; break;
    case TIP_ROW_OFF:
        if (a >= 0 && a < ROW_COUNT && kRowTipNames[a])
            s.tip_before = put(f, "%s is off; the log says why", kRowTipNames[a]);
        break;
    case TIP_NO_BAR:
        s.tip_before = "Director Mode closed: no room";
        s.tip_after  = "for its bar. Your work is kept.";
        break;
    case TIP_KEPT:
        s.tip_before = a == 1 ? "Kept: Shot 1 " MID " 1 key" : put(f, "Kept: Shot 1 " MID " %d keys", a);
        break;
    case TIP_UNDONE:
    case TIP_REDONE: {
        const char* v = id == TIP_UNDONE ? "Undone" : "Redone";
        switch (a) {
        case UNDO_KEY_ADDED: s.tip_before = put(f, "%s: key %d added", v, b); break;
        case UNDO_KEY_REPLACED: s.tip_before = put(f, "%s: key %d replaced", v, b); break;
        case UNDO_KEY_DELETED: s.tip_before = put(f, "%s: key %d deleted", v, b); break;
        case UNDO_RECIPE_KEPT: s.tip_before = put(f, "%s: recipe kept", v); break;
        case UNDO_LENGTH: s.tip_before = put(f, "%s: shot length", v); break;
        case UNDO_LOOK: s.tip_before = put(f, "%s: look", v); break;
        case UNDO_TRAFFIC: s.tip_before = put(f, "%s: traffic", v); break;
        case UNDO_TIME: s.tip_before = put(f, "%s: time", v); break;
        case UNDO_WEATHER: s.tip_before = put(f, "%s: weather", v); break;
        case UNDO_CLOCK: s.tip_before = put(f, "%s: clock", v); break;
        case UNDO_SPEED: s.tip_before = put(f, "%s: game speed", v); break;
        case UNDO_LEAVE: s.tip_before = put(f, "%s: when you leave", v); break;
        case UNDO_SLOT_SAVED: s.tip_before = put(f, "%s: slot %d saved", v, b); break;
        case UNDO_SLOT_REPLACED: s.tip_before = put(f, "%s: slot %d replaced", v, b); break;
        case UNDO_SLOT_DELETED: s.tip_before = put(f, "%s: slot %d emptied", v, b); break;
        case UNDO_KEY_TIME: s.tip_before = put(f, "%s: key %d time", v, b); break;
        case UNDO_KEY_MOTION: s.tip_before = put(f, "%s: key %d motion", v, b); break;
        case UNDO_TAKE_KEPT: s.tip_before = put(f, "%s: take %d kept", v, b); break;
        case UNDO_TAKE_DELETED: s.tip_before = put(f, "%s: take %d deleted", v, b); break;
        case UNDO_SLOT_OPENED: s.tip_before = put(f, "%s: slot %d as your shot", v, b); break;
        default: break;
        }
        break;
    }
    case TIP_REPLACED:
        s.tip_before = put(f, "Key %d replaced. Press", a);
        tip_button(s, FH2_GLYPH_X, "Ctrl+Z");
        s.tip_after = "to undo";
        break;
    case TIP_DELETED:
        s.tip_before = put(f, "Key %d deleted. Press", a);
        tip_button(s, FH2_GLYPH_X, "Ctrl+Z");
        s.tip_after = "to undo";
        break;
    case TIP_BACK_AT_CAR: s.tip_before = "Back at your car"; break;
    case TIP_BACK_TO_DRIVING: s.tip_before = "Back to driving " MID " Your work is kept"; break;
    case TIP_ONE_MORE_KEY: s.tip_before = "Add one more key to play"; break;
    case TIP_STICKS:
        s.tip_before = "The sticks never change a key. Hold";
        tip_button(s, FH2_GLYPH_A, "Space");
        s.tip_after = put(f, "to replace key %d", a);
        break;
    case TIP_STILLS:
        s.tip_before = "Stills don't move: press";
        tip_button(s, FH2_GLYPH_VIEW, "I");
        s.tip_after = "then take your screenshot";
        break;
    case TIP_WEATHER: // the halves read across the card; each fits its 280 (the 0.1.1 dry run cut this off)
        s.tip_before = "Weather changes cut over;";
        s.tip_after  = "they don't blend";
        break;
    case TIP_SLOWMO:
        s.tip_before = "Slow motion doesn't slow";
        s.tip_after  = "the engine sound";
        break;
    case TIP_FAR:
        s.tip_before = "Detail drops out this far. Hold";
        tip_button(s, FH2_GLYPH_R3, "Home");
        s.tip_after = "to go back";
        break;
    case TIP_HOLD_VIEW: // L3 since 0.1.2 (holding View is Azimuth's menu); the name stays for the saved tips
        s.tip_before = "Hold";
        tip_button(s, FH2_GLYPH_L3, "I");
        s.tip_after = "to see every control";
        break;
    case TIP_SHOW_BAR:
        tip_button(s, FH2_GLYPH_VIEW, "I");
        s.tip_after = "Show the bar";
        break;
    // 0.3.0 TAKES. A refusal says what's wrong, then what to do; each half within the card's 280.
    case TIP_TAKE_REFUSED:
        switch (a) {
        case TR_NO_DRIVE:
            s.tip_before = "No drive of 2 s or more yet.";
            s.tip_after  = "Leave, drive, then come back.";
            break;
        case TR_CINEMATIC:
            s.tip_before = "Another cinematic is playing.";
            s.tip_after  = "Try again when it has ended.";
            break;
        case TR_OTHER_MAP:
            s.tip_before = "This take is from the other map.";
            s.tip_after  = "Go there to play it.";
            break;
        case TR_TOO_FAR:
            s.tip_before = put(f, "This take starts %.1f km away.", clampi(b, 0, 999) / 10.0);
            s.tip_after  = "Drive nearer its start to play it.";
            break;
        case TR_FILES:
            s.tip_before = "The game can't see the take's files.";
            s.tip_after  = "The log says why.";
            break;
        case TR_SHOT_PLAYING:
            s.tip_before = "A shot is playing.";
            s.tip_after  = "Stop it, then play the take.";
            break;
        case TR_FULL:
            s.tip_before = put(f, "All %d takes are used. Hold", kMaxKeptTakes);
            tip_button(s, FH2_GLYPH_X, "Delete");
            s.tip_after = "on one to delete it";
            break;
        case TR_FAILED:
            s.tip_before = "The take couldn't play.";
            s.tip_after  = "The log says why.";
            break;
        default: break;
        }
        break;
    case TIP_TAKE_KEPT: s.tip_before = put(f, "Kept as take %d", a); break;
    case TIP_TAKE_DELETED:
        s.tip_before = put(f, "Take %d deleted. Press", a);
        tip_button(s, FH2_GLYPH_X, "Ctrl+Z");
        s.tip_after = "to undo";
        break;
    case TIP_TAKE_ENDED: s.tip_before = "Your car is where the take ended."; break;
    case TIP_JUST_DROVE: s.tip_before = "You just drove: watch it on TAKES"; break;
    case TIP_LENS_KEYS: // SPEC 25.1: Tools: Basic has no LENS
        s.tip_before = "A key's time and motion are on LENS.";
        s.tip_after  = "Set Tools to Advanced to see it.";
        break;
    case TIP_PUT_BACK_DONE: s.tip_before = "Everything is back " MID " Your work is kept"; break;
    case TIP_TOUR_RESET:
        if (a) { // the tour is on the tip card, which Tips turns off
            s.tip_before = "The tour is ready, but Tips";
            s.tip_after  = "is Off. Turn Tips on to see it.";
        } else {
            s.tip_before = "The tour starts the next time";
            s.tip_after  = "you open Director Mode.";
        }
        break;
    default: break;
    }
}

void put_tour(FH2HudState& s, int step) {
    const TourStep& t = kTour[step];
    s.tip_before      = t.before;
    tip_button(s, t.glyph, t.key);
    s.tip_after = t.after;
}

// A message the card can't say (a Refusal that is logged only, a row with no lever) is no message at all.
bool says_something(int id, int a) {
    if (id == TIP_REFUSE) return refusal_text(a) != nullptr;
    if (id == TIP_ROW_OFF) return a >= 0 && a < ROW_COUNT && kRowTipNames[a] != nullptr;
    if (id == TIP_TAKE_REFUSED) return a >= 0 && a < TR_COUNT;
    return id >= 0 && id < TIP_COUNT;
}

// =====================================================================================================================
// The builders, one per screen (SPEC 11.2, SCREENS-RC1 section 2)
// =====================================================================================================================

void reset_frame(HudFrame& f) {
    std::memset(&f.state, 0, sizeof f.state);
    f.state.size  = sizeof(FH2HudState);
    f.parts       = 0;
    f.playhead    = false;
    f.playhead_at = 0.0f;
    f.hold        = 0.0f;
    f.used        = 0;
    f.arena[0]    = '\0';
}

void fill_prompts(const UiInput& in, HudFrame& f, const PromptDef* d, int n, int key_no) {
    FH2HudState& s = f.state;
    std::memset(s.prompts, 0, sizeof s.prompts);
    f.hold = 0.0f;
    if (n > FH2_HUD_MAX_PROMPTS) n = FH2_HUD_MAX_PROMPTS;
    for (int i = 0; i < n; ++i) {
        const PromptDef& p = d[n - 1 - i]; // prompts[0] is the rightmost
        FH2HudPrompt& o    = s.prompts[i];
        o.glyph            = p.glyph;
        o.key              = p.key;
        o.label            = p.numbered ? put(f, "%s %d", p.label, key_no) : p.label;
        o.hold             = p.hold;
        // The ring fills only for the button that has the hold prompt (A on a key, R3 when far): X's hold
        // (delete) and View's (the card) have no prompt, so no ring.
        if (p.hold && p.btn >= 0 && in.hold_btn == p.btn) f.hold = clamp01(in.hold);
    }
    s.prompt_count = static_cast<uint32_t>(n);
}

void build_shared(const UiInput& in, HudFrame& f) {
    FH2HudState& s = f.state;
    // The bar's tabs in its order (1.0: tabs_shown); a UiInput without the list has the first three.
    static const int kFirst[3] = {TAB_RECIPES, TAB_SHOT, TAB_SCENE};
    const int* list            = in.tab_count > 0 ? in.tabs : kFirst;
    const int n                = in.tab_count > 0 ? clampi(in.tab_count, 1, TAB_COUNT) : 3;
    uint32_t sel               = 0;
    for (int i = 0; i < n; ++i) {
        const int t = clampi(list[i], 0, TAB_COUNT - 1);
        s.tabs[i]   = kTabNames[t];
        if (t == tab_of(in)) sel = static_cast<uint32_t>(i);
    }
    s.tab         = sel;
    s.tab_keys[0] = "Shift+Tab";
    s.tab_keys[1] = "Tab";
    s.chips[0].text        = in.follow ? "FOLLOW CAR" : "FREE";
    s.chips[1].text        = "";
    s.chips[1].dots        = 3;
    s.chips[1].dots_filled = static_cast<uint8_t>(clampi(in.speed, SPEED_SLOW, SPEED_FAST) + 1);
    const int roll         = static_cast<int>(std::lround(clampd(in.roll, -90.0, 90.0)));
    s.chips[2].text = roll ? put(f, "%d MM %+d\xC2\xB0", clampi(in.mm, static_cast<int>(kMinMm), static_cast<int>(kMaxMm)), roll)
                           : put(f, "%d MM", clampi(in.mm, static_cast<int>(kMinMm), static_cast<int>(kMaxMm)));
    // SPEC 26: the aperture too while it's on. With a roll as well the "MM" goes, to stay within the chip's 15.
    if (in.aperture > 0 && !in.lens_off) {
        const int mm    = clampi(in.mm, static_cast<int>(kMinMm), static_cast<int>(kMaxMm));
        const char* fn  = f_number(f, in.aperture);
        s.chips[2].text = roll ? put(f, "%d %+d\xC2\xB0 F/%s", mm, roll, fn) : put(f, "%d MM F/%s", mm, fn);
    }
    s.chips[3].text = in.world_speed <= 0 ? "WORLD FROZEN" : in.world_speed >= 4 ? "WORLD RUNNING" : "SLOW MOTION";
}

// The rail's last word (0.2.4): the motion every key after the first arrives by, or "Mixed" when they differ.
const char* shot_motion(const UiInput& in, int count) {
    int m = -1;
    for (int k = 1; k < count; ++k) {
        const int km = motion_of(in.key_motion[k]);
        if (m >= 0 && km != m) return "Mixed";
        m = km;
    }
    return kMotionNames[m < 0 ? MOTION_SMOOTH : m];
}

// The rail on the strip's row with the shot's keys as numbered diamonds (S4); dim while playing.
void build_rail(const UiInput& in, HudFrame& f, int count, int current, bool playing) {
    FH2HudState& s     = f.state;
    const double len   = in.shot_length > 0.0 ? in.shot_length : 0.0;
    s.strip            = FH2_HUD_STRIP_RAIL;
    s.strip_left       = "0:00";
    s.strip_right      = mss(f, len);
    s.strip_after      = in.play_slot > 0 ? put(f, "Slot %d " MID " %s", in.play_slot, mss(f, len))
                                          : put(f, "Shot 1 " MID " %s " MID " %s", mss(f, len), shot_motion(in, count));
    s.mark_count       = static_cast<uint32_t>(count);
    for (int k = 0; k < count; ++k) {
        FH2HudMark& m = s.marks[k];
        m.at          = len > 0.0 ? clamp01(in.key_t[k] / len) : 0.0f;
        m.shape       = FH2_HUD_MARK_DIAMOND;
        m.style       = playing ? FH2_HUD_MARK_DIM : k == current ? FH2_HUD_MARK_CURRENT : FH2_HUD_MARK_NORMAL;
        m.number      = static_cast<uint16_t>(k + 1);
    }
}

// [S10] Far from the car: the middle in amber; SHOT's prompts put "Back to car" first, SCENE keeps its own.
void build_far(const UiInput& in, HudFrame& f, bool shot_prompts) {
    FH2HudState& s      = f.state;
    s.centre            = FH2_HUD_CENTRE_ALERT;
    s.line1             = "FAR FROM YOUR CAR";
    const double km     = std::floor(clampd(in.far_m, 0.0, 1e7) / kFarStepM) * (kFarStepM / 1000.0);
    s.line1_after       = put(f, "%.1f km", km);
    s.line1_after_style = FH2_HUD_TEXT_DIM;
    s.line2             = "Detail drops out here";
    if (shot_prompts) fill_prompts(in, f, kShotFar, count_of(kShotFar), 0);
}

// [S2] a still, [S3] a move.
void build_recipes(const UiInput& in, HudFrame& f) {
    FH2HudState& s      = f.state;
    const int g         = in.rec_group == GROUP_MOVES ? GROUP_MOVES : GROUP_STILLS;
    const int i         = clampi(in.rec_index, 0, kRecipesPerGroup - 1);
    const Recipe& r     = recipe(g, i);
    s.line1             = r.name ? r.name : "";
    s.line1_after       = put(f, "%s %d of %d", g == GROUP_STILLS ? "Stills" : "Moves", i + 1, kRecipesPerGroup);
    s.line1_after_style = FH2_HUD_TEXT_DIM;
    s.line2             = r.line2 ? r.line2 : "";
    if (g == GROUP_STILLS) {
        s.strip      = FH2_HUD_STRIP_DOTS;
        s.strip_row  = 0;
        s.mark_count = kRecipesPerGroup;
        for (int k = 0; k < kRecipesPerGroup; ++k) {
            s.marks[k].shape = FH2_HUD_MARK_DOT;
            s.marks[k].style = k == i ? FH2_HUD_MARK_CURRENT : FH2_HUD_MARK_NORMAL;
        }
        fill_prompts(in, f, kStill, count_of(kStill), 0);
        return;
    }
    const double len = in.rec_length > 0.0 ? in.rec_length : 0.0;
    const double t   = clampd(in.rec_t, 0.0, len);
    s.strip          = FH2_HUD_STRIP_RAIL;
    s.strip_left     = "0:00";
    s.strip_right    = mss(f, len);
    s.strip_after    = put(f, "%s / %s", mss(f, t), mss(f, len));
    s.playhead       = 1;
    f.playhead       = true;
    f.playhead_at    = len > 0.0 ? clamp01(t / len) : 0.0f;
    if (in.rec_playing) fill_prompts(in, f, kMove, count_of(kMove), 0);
    else fill_prompts(in, f, kMovePaused, count_of(kMovePaused), 0);
}

// [S4] SHOT: empty, one key, on a key (moved or not); [S10] when far.
void build_shot(const UiInput& in, HudFrame& f) {
    FH2HudState& s = f.state;
    const int n    = clampi(in.shot_count, 0, kMaxKeys);
    if (n == 0) {
        s.line1             = "SHOT";
        s.line1_after       = "No keys yet";
        s.line1_after_style = FH2_HUD_TEXT_DIM;
        s.line2             = "Fly the camera, then press A to add key 1";
        fill_prompts(in, f, kShotEmpty, count_of(kShotEmpty), 0);
    } else {
        const int cur = in.shot_current >= 0 && in.shot_current < n ? in.shot_current : n - 1;
        s.line1       = put(f, "KEY %d OF %d", cur + 1, n);
        if (in.shot_moved) {
            s.line1_after       = "MOVED";
            s.line1_after_style = FH2_HUD_TEXT_WARN;
            s.line2             = "The sticks never change a key";
        } else if (n == 1) {
            s.line2 = "Add one more key to play";
        }
        build_rail(in, f, n, cur, false);
        fill_prompts(in, f, kShotKey, count_of(kShotKey), cur + 1);
    }
    if (in.far_warn) build_far(in, f, true);
}

// SHOT playing or paused (also SCENE's Y, which shows SHOT's playing screen).
void build_playing(const UiInput& in, HudFrame& f, bool is_faded) {
    FH2HudState& s      = f.state;
    const int n         = clampi(in.shot_count, 0, kMaxKeys);
    const double len    = in.shot_length > 0.0 ? in.shot_length : 0.0;
    const double t      = clampd(in.play_t, 0.0, len);
    const bool paused   = in.play_state == PLAY_PAUSED;
    s.line1             = paused ? "PAUSED" : "PLAYING";
    s.line1_after       = put(f, "%s / %s", mss(f, t), mss(f, len));
    if (paused) { // the playhead steps in tenths of a second, so the time shows them (it isn't running: D-2)
        const int ds  = static_cast<int>(std::floor(t * 10.0 + 0.01));
        s.line1_after = put(f, "%d:%02d.%d / %s", ds / 600, ds / 10 % 60, ds % 10, mss(f, len));
    }
    s.line1_after_style = FH2_HUD_TEXT_DIM;
    build_rail(in, f, n, -1, true);
    s.playhead    = 1;
    f.playhead    = true;
    f.playhead_at = len > 0.0 ? clamp01(t / len) : 0.0f;
    if (!paused) fill_prompts(in, f, kPlaying, count_of(kPlaying), 0);
    else if (in.play_slot > 0) fill_prompts(in, f, kSlotPaused, count_of(kSlotPaused), 0);
    else fill_prompts(in, f, kPlayPaused, count_of(kPlayPaused), 0);
    // The corner chip is empty while the bar shows; when the bar has faded it carries the time instead.
    if (is_faded) s.corner.text = put(f, "PLAYING %s / %s", mss(f, t), mss(f, len));
}

const char* scene_value(const UiInput& in, HudFrame& f, int row) {
    const SceneValues& v = in.scene;
    const SceneNow& now  = in.scene_now;
    switch (row) {
    case ROW_LOOK: return v.look < 0 ? "Custom" : kLookNames[clampi(v.look, 0, 7)];
    case ROW_TRAFFIC: return kTrafficNames[clampi(v.traffic, 0, 1)];
    case ROW_TIME:
        if (v.time_min >= 0) return hhmm(f, v.time_min);
        return now.valid ? put(f, "As it was " MID " %s", hhmm(f, game_minutes(now))) : "As it was";
    case ROW_WEATHER:
        if (v.weather > WX_AS_IT_WAS) return kWeatherNames[clampi(v.weather, 0, WX_COUNT - 1)];
        return now.valid ? put(f, "As it was " MID " %s", kSeverityNames[severity_of(now)]) : "As it was";
    case ROW_CLOCK: return kClockNames[clampi(v.clock, 0, 1)];
    case ROW_SPEED: return kSpeedNames[clampi(v.speed, 0, 4)];
    case ROW_LEAVE: return kLeaveNames[clampi(v.leave, 0, 1)];
    default: return "";
    }
}

// SPEC 10.8: "SCENE · <time> · <WEATHER> [· NO TRAFFIC]", the row's value or the game's own now.
const char* scene_line1(const UiInput& in, HudFrame& f) {
    const SceneValues& v = in.scene;
    const SceneNow& now  = in.scene_now;
    const char* time     = v.time_min >= 0 ? hhmm(f, v.time_min) : now.valid ? hhmm(f, game_minutes(now)) : nullptr;
    const char* wx       = v.weather > WX_AS_IT_WAS ? kSeverityCaps[clampi(v.weather, 1, 4) - 1]
                           : now.valid             ? kSeverityCaps[severity_of(now)]
                                                   : nullptr;
    return put(f, "SCENE%s%s%s%s%s", time ? " " MID " " : "", time ? time : "", wx ? " " MID " " : "", wx ? wx : "",
               v.traffic == 1 ? " " MID " NO TRAFFIC" : "");
}

const char* scene_footer(const UiInput& in, int row) {
    if (row == ROW_SPEED && in.row_dim[row] && in.scene_now.valid && in.scene_now.car_mps > kAtRestMps)
        return kFooterAtRest;
    if (in.row_dim[row]) return kFooterRowOff;
    return kRowFooters[row];
}

// [S6] SCENE.
void build_scene(const UiInput& in, HudFrame& f) {
    FH2HudState& s = f.state;
    s.line1        = scene_line1(in, f);
    s.line2        = "Applies to the whole shot";
    for (int r = 0; r < ROW_COUNT; ++r) {
        s.rows[r].label = kRowLabels[r];
        s.rows[r].value = scene_value(in, f, r);
        s.rows[r].style = in.row_dim[r] ? FH2_ROW_DIM : FH2_ROW_NORMAL;
    }
    s.row_count    = ROW_COUNT;
    const int sel  = clampi(in.scene_row, 0, ROW_COUNT - 1);
    s.row_selected = static_cast<uint32_t>(sel);
    s.panel_footer = scene_footer(in, sel);
    fill_prompts(in, f, kScene, count_of(kScene), 0);
    if (in.far_warn) build_far(in, f, false);
}

// [S8] SAVED (1.0): the slots on the panel, 8 at a time round the selected one; its number and length on line 1.
void build_saved(const UiInput& in, HudFrame& f) {
    FH2HudState& s      = f.state;
    const int n         = clampi(in.slot_count, 1, kMaxSlots);
    const int sel       = clampi(in.slot_sel, 0, n - 1);
    const SlotInfo* sl  = in.slots;
    const bool used     = sl && sl[sel].used;
    s.line1             = put(f, "SAVED " MID " SLOT %d", sel + 1);
    s.line1_after       = used ? mss(f, shot_length(sl[sel].shot)) : "Empty";
    s.line1_after_style = FH2_HUD_TEXT_DIM;
    s.line2 = used ? put(f, "%.24s " MID " made %s", sl[sel].name, sl[sel].made)
                   : "Saves your shot and scene " MID " plays round your car";
    const int rows  = n < FH2_HUD_MAX_ROWS ? n : FH2_HUD_MAX_ROWS;
    const int first = clampi(sel - rows / 2, 0, n - rows);
    for (int r = 0; r < rows; ++r) {
        const int i     = first + r;
        const bool u    = sl && sl[i].used;
        s.rows[r].label = u ? put(f, "%d  %.24s", i + 1, sl[i].name) : put(f, "%d  (empty)", i + 1);
        s.rows[r].value = u ? mss(f, shot_length(sl[i].shot)) : "";
        s.rows[r].style = u ? FH2_ROW_NORMAL : FH2_ROW_DIM;
    }
    s.row_count    = static_cast<uint32_t>(rows);
    s.row_selected = static_cast<uint32_t>(sel - first);
    s.panel_footer = put(f, "%d slots " MID " more after a restart (DirectorMode.ini)", n);
    if (used) fill_prompts(in, f, kSavedUsed, count_of(kSavedUsed), sel + 1);
    else fill_prompts(in, f, kSavedEmpty, count_of(kSavedEmpty), 0);
    if (in.far_warn) build_far(in, f, false);
}

// [S7] TAKES (0.3.0; SPEC 27): the drives and the kept takes on the panel, 8 at a time round the selected one, and the
// camera on line 2; while a take plays, a playing screen as SHOT's with the take's own prompts.
const char* take_label(HudFrame& f, const TakeRow& r, bool caps) {
    if (r.kind == TAKE_ROW_KEPT) return put(f, caps ? "TAKE %d" : "Take %d", clampi(r.number, 1, kMaxKeptTakes));
    if (r.kind == TAKE_ROW_BEFORE) return caps ? "DRIVE BEFORE" : "Drive before";
    return caps ? "LAST DRIVE" : "Last drive";
}
void build_takes(const UiInput& in, HudFrame& f, bool is_faded) {
    FH2HudState& s = f.state;
    s.line2        = put(f, "Camera  < %s >", kTakeStyleNames[clampi(in.take_style, 0, TSTYLE_COUNT - 1)]);
    if (in.take_play != TAKE_IDLE) {
        const double len  = in.take_now.length > 0.0f ? in.take_now.length : 0.0;
        const double t    = clampd(in.take_t, 0.0, len);
        const bool paused = in.take_play == TAKE_PAUSED;
        const bool loading = in.take_play == TAKE_LOADING; // 0.3.9: a take's car is being brought: only Stop works
        s.line1             = paused ? "PAUSED" : loading ? "LOADING" : "PLAYING";
        s.line1_after       = put(f, "%s / %s", mss(f, t), mss(f, len));
        s.line1_after_style = FH2_HUD_TEXT_DIM;
        s.strip             = FH2_HUD_STRIP_RAIL;
        s.strip_left        = "0:00";
        s.strip_right       = mss(f, len);
        s.strip_after       = put(f, "%s " MID " %s", take_label(f, in.take_now, false), mss(f, len));
        s.playhead          = 1;
        f.playhead          = true;
        f.playhead_at       = len > 0.0 ? clamp01(t / len) : 0.0f;
        PromptDef p[5];
        int k = 0;
        if (in.take_can_pause && !loading) p[k++] = {FH2_GLYPH_A, "Space", paused ? "Carry on" : "Pause", 0, -1, false};
        if (in.take_can_skip && !loading) p[k++] = {FH2_GLYPH_DPAD_LEFTRIGHT, "Left/Right", "Skip 5 s", 0, -1, false};
        p[k++] = {FH2_GLYPH_DPAD_UPDOWN, "Up/Down", "Camera", 0, -1, false};
        p[k++] = {FH2_GLYPH_Y, "Enter", "Stop", 0, -1, false};
        p[k++] = {FH2_GLYPH_B, "Backspace", "Stop", 0, -1, false};
        fill_prompts(in, f, p, k, 0);
        // As SHOT's playback: once the bar has faded the corner chip carries the time.
        if (is_faded) s.corner.text = put(f, "PLAYING %s / %s", mss(f, t), mss(f, len));
        return;
    }
    const int n = clampi(in.take_count, 0, kMaxTakeRows);
    if (n == 0) {
        s.line1         = "TAKES " MID " NO DRIVE YET";
        s.line2         = "Drive, stop, then open Director Mode: your drive is here";
        s.rows[0].label = "NO DRIVE YET";
        s.rows[0].value = "";
        s.rows[0].style = FH2_ROW_DIM;
        s.row_count     = 1;
        s.row_selected  = 1; // none
        s.panel_footer  = "The last minute you drive is recorded by itself.";
        fill_prompts(in, f, kTakesEmpty, count_of(kTakesEmpty), 0);
    } else {
        const int sel      = clampi(in.take_sel, 0, n - 1);
        const TakeRow& cur = in.take_rows[sel];
        s.line1            = put(f, "TAKES " MID " %s " MID " %s", take_label(f, cur, true), mss(f, cur.length));
        const int rows     = n < FH2_HUD_MAX_ROWS ? n : FH2_HUD_MAX_ROWS;
        const int first    = clampi(sel - rows / 2, 0, n - rows);
        for (int r = 0; r < rows; ++r) {
            const TakeRow& t = in.take_rows[first + r];
            s.rows[r].label  = take_label(f, t, true);
            s.rows[r].value  = t.kind == TAKE_ROW_KEPT && t.when[0] ? put(f, "%s " MID " %.11s", mss(f, t.length), t.when)
                                                                  : mss(f, t.length);
            s.rows[r].style  = FH2_ROW_NORMAL;
        }
        s.row_count    = static_cast<uint32_t>(rows);
        s.row_selected = static_cast<uint32_t>(sel - first);
        if (cur.kind == TAKE_ROW_KEPT) {
            s.panel_footer = cur.when[0] ? put(f, "Kept %.11s. It stays here until you delete it.", cur.when)
                                         : "It stays here until you delete it.";
            fill_prompts(in, f, kTakesKept, count_of(kTakesKept), clampi(cur.number, 1, kMaxKeptTakes));
        } else {
            s.panel_footer = cur.kind == TAKE_ROW_LAST ? "What you drove before opening Director Mode, a minute at most."
                                                       : "The drive before that one. A keeps either as a take.";
            fill_prompts(in, f, kTakesDrive, count_of(kTakesDrive), 0);
        }
    }
    if (in.far_warn) build_far(in, f, false);
}

// LENS's three rows of the shot's current key (SPEC 25.1), under the camera's four: which key, when the camera gets to
// it (the gap from the key before; the keys after move with it) and how it gets there. Key 1 has neither, and with no
// key yet there is nothing to change: grey. Each changes the key itself, at once, which line 2 says while one of the
// three is selected, with its footer and its prompts (true then: the frame's texts are these).
bool build_lens_keys(const UiInput& in, HudFrame& f, int sel) {
    FH2HudState& s   = f.state;
    const int n      = clampi(in.shot_count, 0, kMaxKeys);
    const int cur    = in.shot_current >= 0 && in.shot_current < n ? in.shot_current : n - 1;
    const bool first = cur <= 0; // key 1, or no key yet
    const int motion = n ? motion_of(in.key_motion[cur]) : MOTION_SMOOTH;
    s.rows[LENS_KEY].label    = "KEY";
    s.rows[LENS_KEY].value    = n ? put(f, "%d of %d", cur + 1, n) : "None yet";
    s.rows[LENS_KEY].style    = n ? FH2_ROW_NORMAL : FH2_ROW_DIM;
    s.rows[LENS_TIME].label   = "TIME";
    s.rows[LENS_TIME].value   = !n      ? ""
                                : first ? "0:00 " MID " the start"
                                        : put(f, "%.1f s after key %d", static_cast<double>(in.key_t[cur]) - in.key_t[cur - 1], cur);
    s.rows[LENS_TIME].style   = first ? FH2_ROW_DIM : FH2_ROW_NORMAL;
    s.rows[LENS_MOTION].label = "MOTION";
    s.rows[LENS_MOTION].value = !n ? "" : first ? "None" : kMotionNames[motion];
    s.rows[LENS_MOTION].style = first ? FH2_ROW_DIM : FH2_ROW_NORMAL;
    if (sel < LENS_KEY) return false;
    if (!n) {
        s.line2        = "No keys yet. Add one on SHOT, then set it here";
        s.panel_footer = "Add a key on SHOT first: these three rows are for the shot's keys.";
    } else {
        s.line2 = first ? "Key 1 starts the shot at 0:00"
                        : put(f, "TIME and MOTION change key %d itself, at once", cur + 1);
        if (sel == LENS_KEY) s.panel_footer = "Left and right go to the key before or after.";
        else if (sel == LENS_TIME)
            s.panel_footer = first ? "Key 1 is always at 0:00, the start of the shot."
                                   : put(f, "Key %d arrives %.1f s into the shot; the later keys move with it.", cur + 1,
                                         static_cast<double>(in.key_t[cur]));
        else s.panel_footer = first ? "Key 1 starts the shot, so nothing moves into it." : kMotionFooters[motion];
    }
    if (sel == LENS_KEY) fill_prompts(in, f, kLensKey, count_of(kLensKey), 0);
    else if (sel == LENS_TIME) fill_prompts(in, f, kLensTime, count_of(kLensTime), 0);
    else fill_prompts(in, f, kLensMotion, count_of(kLensMotion), 0);
    return true;
}

// LENS (1.0): the zoom and the roll on the panel; SPEC 26: the focus and the aperture under them; SPEC 25.1: then the
// current key's three rows.
void build_lens(const UiInput& in, HudFrame& f) {
    FH2HudState& s = f.state;
    const int mm   = clampi(in.mm, static_cast<int>(kMinMm), static_cast<int>(kMaxMm));
    const int roll = static_cast<int>(std::lround(clampd(in.roll, -90.0, 90.0)));
    const char* rv = roll ? put(f, "%+d\xC2\xB0", roll) : "Level";
    // The focus: a distance the player set, or the car's now. The aperture is 0 when off, and when its rows are grey.
    const bool on       = in.aperture > 0 && !in.lens_off;
    const bool on_car   = !(in.focus_m > 0);
    const double focus  = clampd(on_car ? in.far_m : in.focus_m, kFocusMinM, kFocusMaxM);
    const char* fn      = on ? f_number(f, in.aperture) : "";
    s.line1 = put(f, "LENS " MID " %d MM " MID " %s%s%s", mm, roll ? put(f, "ROLL %+d\xC2\xB0", roll) : "LEVEL",
                  on ? " " MID " F/" : "", fn);
    s.line2        = "A key you add or replace on SHOT keeps this"; // the selected row, one of the camera's four
    s.rows[0].label = "ZOOM";
    s.rows[0].value = put(f, "%d mm", mm);
    s.rows[1].label = "ROLL";
    s.rows[1].value = rv;
    s.rows[0].style = s.rows[1].style = FH2_ROW_NORMAL;
    s.rows[LENS_FOCUS].label    = "FOCUS";
    s.rows[LENS_FOCUS].value    = on_car        ? put(f, "On the car (%s)", metres(f, focus))
                                  : focus < 9.995 ? put(f, "%.2f m", focus)
                                  : focus < 99.95 ? put(f, "%.1f m", focus)
                                                  : put(f, "%.0f m", focus);
    s.rows[LENS_APERTURE].label = "APERTURE";
    s.rows[LENS_APERTURE].value = on ? put(f, "f/%s", fn) : "Off";
    s.rows[LENS_FOCUS].style = s.rows[LENS_APERTURE].style = in.lens_off ? FH2_ROW_DIM : FH2_ROW_NORMAL;
    s.row_count     = LENS_ROW_COUNT;
    const int sel   = clampi(in.lens_row, 0, LENS_ROW_COUNT - 1);
    s.row_selected  = static_cast<uint32_t>(sel);
    if (build_lens_keys(in, f, sel)) { // one of the key's rows is selected: line 2, the footer and the prompts are its
        if (in.far_warn) build_far(in, f, false);
        return;
    }
    if (sel == LENS_ZOOM) s.panel_footer = "Left and right zoom in steps; hold to keep zooming.";
    else if (sel == LENS_ROLL) s.panel_footer = "Tilts the picture a degree a step; A levels it.";
    else if (in.lens_off)
        s.panel_footer = in.lens_off == 2 ? "Off this time: the game didn't take it. See the log." : kFooterRowOff;
    else if (sel == LENS_FOCUS)
        s.panel_footer = !on      ? (on_car ? "Follows your car. Nothing blurs until APERTURE is on."
                                            : "Sharpest at this distance. Nothing blurs until APERTURE is on.")
                         : on_car ? "Follows your car. Left and right set a distance instead."
                                  : "Sharpest at this distance. A puts it back on your car.";
    else if (!on) s.panel_footer = "Off: everything is sharp. A lower f-number blurs more.";
    else {
        // What a real lens of this zoom, focus and f-number keeps sharp, so a wide lens at f/8 isn't a puzzle.
        const SharpRange r = sharp_range(mm, focus, in.aperture);
        const char* near_m = metres(f, r.near_m);
        s.panel_footer     = r.far_m < 1000.0
                                 ? put(f, "A lower f-number blurs more. Sharp from %s to %s.", near_m, metres(f, r.far_m))
                                 : put(f, "A lower f-number blurs more. Sharp from %s to the horizon.", near_m);
    }
    if (sel == LENS_ROLL) fill_prompts(in, f, kLensRoll, count_of(kLensRoll), 0);
    else if (sel == LENS_FOCUS) fill_prompts(in, f, kLensFocus, count_of(kLensFocus), 0);
    else if (sel == LENS_APERTURE) fill_prompts(in, f, kLensAperture, count_of(kLensAperture), 0);
    else fill_prompts(in, f, kLensZoom, count_of(kLensZoom), 0);
    if (in.far_warn) build_far(in, f, false);
}

// [S9] The controls card, on the panel; the bar's prompts stay.
void build_card(const UiInput& in, HudFrame& f) {
    FH2HudState& s = f.state;
    const Card& c  = kCards[tab_of(in)];
    std::memset(s.rows, 0, sizeof s.rows);
    s.rows[0].label = c.heading;
    s.rows[0].style = FH2_ROW_HEADING;
    for (int i = 0; i < 7; ++i) {
        s.rows[i + 1].label = in.keyboard ? c.rows[i].keys : c.rows[i].pad;
        s.rows[i + 1].value = c.rows[i].value;
        s.rows[i + 1].style = FH2_ROW_NORMAL;
    }
    s.row_count    = 8;
    s.row_selected = 8; // none
    s.panel_footer = in.keyboard ? kCardFooterKeys : kCardFooterPad;
}

} // namespace

// =====================================================================================================================
// ui_build: one frame from UiInput (pure)
// =====================================================================================================================

void ui_build(const UiInput& in, HudFrame& out) {
    reset_frame(out);
    FH2HudState& s = out.state;
    s.row_selected = 0;
    if (in.leaving) {
        // SPEC 11.6, 11.8: the bar is gone; during the countdown only the number shows.
        if (in.leave_countdown > 0) {
            s.countdown       = static_cast<uint32_t>(in.leave_countdown);
            s.countdown_label = "BACK TO DRIVING";
            out.parts         = FH2_HUD_PART_COUNTDOWN;
        }
        return;
    }
    if (in.action_countdown > 0) { // 1.0 [S5] Action: the countdown alone, the bar out at once
        s.countdown       = static_cast<uint32_t>(in.action_countdown);
        s.countdown_label = in.play_slot > 0 ? put(out, "ACTION " MID " Slot %d " MID " %s", in.play_slot, mss(out, in.action_len))
                                             : put(out, "ACTION " MID " Shot 1 " MID " %s", mss(out, in.action_len));
        out.parts = FH2_HUD_PART_COUNTDOWN | FH2_HUD_PART_INSTANT;
        return;
    }
    if (in.action) { // ... then nothing of Director Mode's while it plays
        out.parts = FH2_HUD_PART_INSTANT;
        return;
    }
    build_shared(in, out);
    const bool is_faded = faded(in);
    const int tab       = tab_of(in);
    if (playing_screen(in)) build_playing(in, out, is_faded);
    else if (tab == TAB_RECIPES) build_recipes(in, out);
    else if (tab == TAB_SHOT) build_shot(in, out);
    else if (tab == TAB_SAVED) build_saved(in, out);
    else if (tab == TAB_LENS) build_lens(in, out);
    else if (tab == TAB_TAKES) build_takes(in, out, is_faded);
    else build_scene(in, out);
    if (in.card) build_card(in, out);

    const int tip = pick_tip(in);
    if (tip == SLOT_TOUR) put_tour(s, progress().tour);
    else if (tip >= 0) put_tip(out, g_msg[tip].id, g_msg[tip].a, g_msg[tip].b);
    const uint32_t tip_part = tip >= 0 ? FH2_HUD_PART_TIP : 0u;

    if (is_faded) {
        out.parts = FH2_HUD_PART_CHIPS;
    } else if (in.bar_hidden && !in.card) {
        // The clean frame: every part out at once; the state keeps the bar's contents for when it comes back.
        out.parts = tip_part | FH2_HUD_PART_INSTANT;
    } else {
        const bool takes_list = tab == TAB_TAKES && in.take_play == TAKE_IDLE; // 0.3.0: the list, not while one plays
        const bool panel = in.card || ((tab == TAB_SCENE || tab == TAB_SAVED || tab == TAB_LENS || takes_list) &&
                                       !playing_screen(in));
        out.parts        = FH2_HUD_PART_BAR | FH2_HUD_PART_CHIPS | tip_part | (panel ? FH2_HUD_PART_PANEL : 0u);
    }
}

namespace {

// =====================================================================================================================
// Pushing (SPEC 11.1's order rules)
// =====================================================================================================================

void hide_all() {
    if (g_shown) hud_show(0);
    g_shown = 0;
}

void push(int next) {
    HudFrame& n = g_hf[next];
    if (g_unknown.exchange(false)) {
        g_cur   = -1;
        g_shown = 0;
    }
    const uint32_t want    = n.parts & FH2_HUD_PART_ALL;
    const uint32_t instant = n.parts & FH2_HUD_PART_INSTANT;
    const bool changed     = g_cur < 0 || !same_state(n.state, g_hf[g_cur].state);
    const uint32_t going   = g_shown & ~want;
    const uint32_t coming  = want & ~g_shown;
    // Parts going out first, so the new state can't empty them before they've faded ...
    if (going) hud_show((g_shown & want) | instant);
    if (changed) {
        if (!hud_set(n.state) && !g_set_refused) {
            g_set_refused = true;
            log_line("Director Mode's bar: the HUD layer refused a new state, so the bar keeps what it had.");
        }
        g_cur = next;
    }
    // ... and parts coming in after the state they show.
    if (coming) hud_show(want);
    g_shown = want;
}

void push_values(const HudFrame& f) {
    if (f.playhead && f.playhead_at != g_sent_playhead) {
        hud_value(FH2_HUD_PLAYHEAD, f.playhead_at);
        g_sent_playhead = f.playhead_at;
    }
    if (f.hold != g_sent_hold) {
        hud_value(FH2_HUD_HOLD, f.hold);
        g_sent_hold = f.hold;
    }
}

void play_sounds() {
    const uint32_t s = g_sounds;
    g_sounds         = 0;
    for (uint32_t i = 0; i < 32; ++i)
        if (s & (1u << i)) hud_sound(i);
}

void clear_msgs() {
    std::memset(g_msg, 0, sizeof g_msg);
    g_visible = -1;
}

// The mode's screens start (the first ui_frame of an opening): messages for driving don't carry in.
void begin_mode() {
    g_in_mode = true;
    clear_msgs();
    g_out            = OutMsg{};
    g_last_now       = 0;
    g_activity       = 0;
    g_sig            = 0;
    g_last_countdown = 0;
    g_sent_playhead  = -1.0f;
    g_sent_hold      = -1.0f;
}

VOID CALLBACK off_timer(PVOID param, BOOLEAN) {
    const uint32_t gen = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(param));
    if (gen != g_off_gen.load()) return; // a newer press owns the card now
    hud_show(0);
    g_off_active.store(false);
    if (HANDLE h = g_off_timer.exchange(nullptr)) DeleteTimerQueueTimer(nullptr, h, nullptr);
}

} // namespace

// =====================================================================================================================
// The game thread's entry points
// =====================================================================================================================

// 1.0: what the session notes say of a card: a refusal in its own words, and "Back at your car".
void note_tip(int id, int a, int b) {
    if (!notes_on()) return;
    if (id == TIP_BACK_AT_CAR) {
        notes_count(NC_BACK);
        notes_event("Went back to the car.");
        return;
    }
    if (slot_of(id) != SLOT_REFUSAL) return;
    static HudFrame scratch;
    reset_frame(scratch);
    put_tip(scratch, id, a, b);
    const FH2HudState& s = scratch.state;
    const char* key      = s.tip_button.key && *s.tip_button.key ? s.tip_button.key : nullptr;
    const char* before   = s.tip_before ? s.tip_before : "";
    const char* after    = s.tip_after ? s.tip_after : "";
    notes_count(NC_REFUSAL);
    notes_event("Refused: \"%s%s%s%s%s\".", before, key ? " [" : *before && *after ? " " : "", key ? key : "",
                key ? "] " : "", after);
}

void tip_post(TipId id, int a, int b) {
    if (id < 0 || id >= TIP_COUNT || !says_something(id, a)) return;
    note_tip(id, a, b);
    const int slot = slot_of(id);
    if (!g_in_mode) {
        // Out of the mode only refusals, "Back to driving" and the Mods page's confirmations have anywhere to go: the
        // tip card alone (S-2).
        if (slot == SLOT_REFUSAL || id == TIP_BACK_TO_DRIVING || menu_card(id)) g_out = OutMsg{true, id, a, b, 0, 0};
        return;
    }
    // "Add one more key to play" is never a silent no-op: the ERROR sound always, even when the tip itself has
    // been seen or Tips is off (line 2 says it too).
    if (id == TIP_ONE_MORE_KEY) g_sounds |= 1u << FH2_SOUND_ERROR;
    if (slot == SLOT_TIP) {
        if (!tips_on()) return;
        // "Show the bar" counts in Progress.clean_hints, which the session keeps (SPEC 6.4: it posts this on View's
        // tap and adds one); the other tips are once each, in Progress.tips_seen.
        if (id == TIP_SHOW_BAR) {
            if (progress().clean_hints >= kCleanHints) return;
        } else if (id != TIP_JUST_DROVE && tip_seen(id)) { // the milestone is once a launch: takes.cpp counts that
            return;
        }
        if (g_msg[SLOT_TIP].on && g_msg[SLOT_TIP].id == id) return; // already up: its time runs on
    }
    g_msg[slot] = Msg{true, id, a, b, duration_of(id), false};
    if (slot == SLOT_REFUSAL) g_sounds |= 1u << FH2_SOUND_ERROR;
}

void tour_event(TourEvent e) {
    int32_t& t = progress().tour;
    if (t < 0) t = 0;
    const int before = t;
    switch (e) {
    case TOUR_RECIPE_CHANGED:
        if (t == 0 && ++g_tour_changes >= 2) t = 1;
        break;
    case TOUR_STICKS:
        if (t < 2) t = 2;
        break;
    case TOUR_MOVES:
        if (t < 3) t = 3;
        break;
    case TOUR_KEPT:
        if (t < 4) t = 4;
        break;
    case TOUR_PLAYED: t = kTourDone; break;
    }
    if (t > kTourDone) t = kTourDone;
    if (t != before) {
        if (t >= kTourDone) log_own("The tour is done.");
        else log_own("The tour moved on to step %d of 5.", t + 1);
    }
}

void tour_reset() {
    progress().tour = 0;
    g_tour_changes  = 0;
    log_own("The tour starts again from step 1.");
}

void ui_frame(const UiInput& in) {
    if (!g_in_mode) begin_mode();
    const uint64_t now = in.now_ms;
    int32_t dt         = 0;
    if (g_last_now && now > g_last_now) dt = static_cast<int32_t>(now - g_last_now < kStepMaxMs ? now - g_last_now : kStepMaxMs);
    g_last_now = now;

    // The time the last frame's message was on the card counts against it; a contextual tip that's done goes.
    if (g_visible >= 0 && g_visible < SLOT_COUNT && g_msg[g_visible].on) {
        g_msg[g_visible].left_ms -= dt;
        if (g_msg[g_visible].left_ms <= 0) g_msg[g_visible].on = false;
    }
    if (g_msg[SLOT_TIP].on && tip_done(g_msg[SLOT_TIP].id, in)) g_msg[SLOT_TIP].on = false;

    // Input, for the playing bar's fade.
    const uint64_t sig = activity_sig(in);
    if (sig != g_sig) {
        g_sig      = sig;
        g_activity = now ? now : 1;
    }

    // The leave countdown's beeps (SPEC 11.8): TICK on 3 and 2, TICK_END on 1.
    const int cd = in.leaving ? in.leave_countdown : in.action_countdown; // and Action's (1.0)
    if (cd > 0 && cd != g_last_countdown) g_sounds |= 1u << (cd == 1 ? FH2_SOUND_TICK_END : FH2_SOUND_TICK);
    g_last_countdown = cd;

    if (!hud_present()) {
        g_sounds = 0;
        return;
    }
    const int next = g_cur == 0 ? 1 : 0;
    HudFrame& f    = g_hf[next];
    ui_build(in, f);

    // What is on the card now: a contextual tip is recorded as seen the first time it shows ("Show the bar" is
    // counted by the session when it posts it).
    const int vis = pick_tip(in);
    if (vis == SLOT_TIP && !g_msg[SLOT_TIP].seen) {
        Msg& m = g_msg[SLOT_TIP];
        m.seen = true;
        // TIP_APERTURE_HINT is once a launch, not once ever (lens.cpp posts it once): never marked (SPEC 26). So is
        // TIP_LENS_KEYS (the session posts it once).
        if (m.id != TIP_SHOW_BAR && m.id != TIP_APERTURE_HINT && m.id != TIP_LENS_KEYS) mark_tip_seen(m.id);
    }
    g_visible = vis;

    push(next);
    push_values(f);
    play_sounds();
}

void ui_closed_frame(uint64_t now_ms) {
    // While the mode is AWAY (a pause), or until the session's ui_mode_closed, the mode's screens stay as they are.
    if (g_in_mode) return;
    if (g_off_active.load()) return; // ui_refuse_off's card is up, on its own timer
    if (g_unknown.exchange(false)) {
        g_cur   = -1;
        g_shown = 0;
    }
    if (!g_out.on) {
        hide_all();
        return;
    }
    if (!g_out.posted) g_out.posted = now_ms ? now_ms : 1;
    if (!hud_present()) {
        g_out = OutMsg{};
        return;
    }
    if (!g_out.shown && (hud_bits() & FH2_HUD_TAKEN)) {
        // Another mod's layer took the screen, and it stays set until Director Mode shows its own again: showing
        // the card would hide that layer for good (one layer at a time). The log has it instead, and a refusal
        // still sounds.
        HudFrame& f = g_hf[g_cur == 0 ? 1 : 0];
        reset_frame(f);
        put_tip(f, g_out.id, g_out.a, g_out.b);
        log_own("A message for the tip card wasn't shown, because another mod's HUD layer has the screen: "
                "\"%s%s%s\".",
                f.state.tip_before ? f.state.tip_before : "", f.state.tip_after ? " " : "",
                f.state.tip_after ? f.state.tip_after : "");
        if (slot_of(g_out.id) == SLOT_REFUSAL) hud_sound(FH2_SOUND_ERROR);
        g_out = OutMsg{};
        return;
    }
    if (!g_out.shown) {
        if (hud_bits() & FH2_HUD_ON_SCREEN) {
            const int next = g_cur == 0 ? 1 : 0;
            HudFrame& f    = g_hf[next];
            reset_frame(f);
            put_tip(f, g_out.id, g_out.a, g_out.b);
            f.parts = FH2_HUD_PART_TIP;
            push(next);
            g_out.shown = now_ms ? now_ms : 1;
            if (slot_of(g_out.id) == SLOT_REFUSAL) hud_sound(FH2_SOUND_ERROR);
            if (menu_card(g_out.id))
                log_own("The tip card says \"%s%s%s\".", f.state.tip_before ? f.state.tip_before : "",
                        f.state.tip_after ? " " : "", f.state.tip_after ? f.state.tip_after : "");
            return;
        }
        const uint64_t wait = menu_card(g_out.id)                                           ? kMenuWaitMs
                              : g_out.id == TIP_NO_BAR || g_out.id == TIP_WORLD_CHANGED ? kNoBarWaitMs
                                                                                        : kOutWaitMs;
        if (now_ms - g_out.posted > wait) {
            HudFrame& f = g_hf[g_cur == 0 ? 1 : 0];
            reset_frame(f);
            put_tip(f, g_out.id, g_out.a, g_out.b);
            log_own("A message for the tip card wasn't shown, because the game's HUD page wasn't on screen in time: "
                    "\"%s%s%s\".",
                    f.state.tip_before ? f.state.tip_before : "", f.state.tip_after ? " " : "",
                    f.state.tip_after ? f.state.tip_after : "");
            g_out = OutMsg{};
        }
        return;
    }
    if (now_ms - g_out.shown >= kOutShowMs) {
        hide_all();
        g_out = OutMsg{};
    }
}

void ui_mode_opened() {
    if (!g_in_mode) begin_mode();
    // "Hold (View) to see every control", the third time in Director Mode. Progress.opens counts the openings
    // before this one (the session adds this one after ui_mode_opened: SPEC 4.2).
    if (progress().opens >= 2) tip_post(TIP_HOLD_VIEW);
}

void ui_mode_closed() {
    hide_all();
    g_in_mode = false;
    clear_msgs();
    g_sounds         = 0;
    g_activity       = 0;
    g_last_countdown = 0;
    g_sent_playhead  = -1.0f;
    g_sent_hold      = -1.0f;
}

void ui_refuse_off(Refusal v) {
    // The hotkey's thread, with Director Mode OFF: nothing ticks, so this card has its own timer. The layer's calls
    // are any-thread and copy what they're given (fh2mod_hud.h). REFUSE_OFF, or REFUSE_ONLINE in online play (0.1.6).
    if (!hud_present()) return;
    if (!refusal_text(v)) v = REFUSE_OFF;
    if (hud_bits() & FH2_HUD_TAKEN) { // another mod's layer has the screen: don't take it (one layer at a time)
        hud_sound(FH2_SOUND_ERROR);
        return;
    }
    FH2HudState s{};
    s.size                 = sizeof s;
    const RefusalText& txt = kRefusals[v];
    s.tip_before           = txt.before;
    s.tip_after            = txt.after;
    const uint32_t gen     = g_off_gen.fetch_add(1) + 1;
    g_unknown.store(true);
    g_off_active.store(true);
    hud_set(s);
    hud_show(FH2_HUD_PART_TIP);
    hud_sound(FH2_SOUND_ERROR);
    if (HANDLE old = g_off_timer.exchange(nullptr)) DeleteTimerQueueTimer(nullptr, old, nullptr);
    HANDLE h = nullptr;
    if (CreateTimerQueueTimer(&h, nullptr, off_timer, reinterpret_cast<PVOID>(static_cast<uintptr_t>(gen)),
                              static_cast<DWORD>(kOutShowMs), 0, WT_EXECUTEONLYONCE)) {
        if (HANDLE stale = g_off_timer.exchange(h)) DeleteTimerQueueTimer(nullptr, stale, nullptr);
    } else {
        // No timer: leave the card up rather than hide it at once; the next press or the mode's own frame clears it.
        g_off_active.store(false);
        log_line("Director Mode couldn't start the timer that hides its tip card (error %lu).", GetLastError());
    }
}

bool ui_refusal_text(Refusal v, char* out, std::size_t n) {
    if (!out || !n) return false;
    out[0]                = 0;
    const RefusalText* rt = refusal_text(v);
    if (!rt) return false;
    if (rt->after) std::snprintf(out, n, "%s %s", rt->before, rt->after);
    else std::snprintf(out, n, "%s", rt->before);
    return true;
}

// The Mods page's text is ASCII: the platform writes a row's text into the page's XAML as it is, and the game reads
// that file as Windows-1252, so the middle dot (UTF-8 C2 B7) showed as two characters on MODS > Controls in the
// 0.1.2 dry run. The HUD layer's text goes to the game as UTF-16 and keeps the dot. Each row's text lives in its own
// slot until the next call; the platform copies the rows in set_page_rows.
const char* page_ascii(const char* s, int slot) {
    static char g_page_text[3 * 96][128]; // the page's texts are at most 96 (ui_test's limits); 96 rows
    if (!s || slot < 0 || slot >= static_cast<int>(sizeof g_page_text / sizeof g_page_text[0])) return s;
    char* o       = g_page_text[slot];
    size_t n      = 0;
    const size_t m = sizeof g_page_text[0] - 1;
    for (const char* p = s; *p && n < m; ++p) {
        if (p[0] == '\xC2' && p[1] == '\xB7') { // the middle dot
            o[n++] = '-';
            ++p;
        } else if (static_cast<unsigned char>(*p) >= 0x80) {
            if ((static_cast<unsigned char>(*p) & 0xC0) != 0x80) o[n++] = '?'; // any other non-ASCII character, once
        } else o[n++] = *p;
    }
    o[n] = '\0';
    return o;
}

int ui_controls_page(FH2PageRow* rows, int max) {
    int n    = 0;
    auto add = [&](const char* label, const char* value, const char* desc, int style) {
        if (!rows || n >= max) return;
        FH2PageRow& r = rows[n];
        std::memset(&r, 0, sizeof r);
        r.size        = sizeof r;
        r.key         = nullptr; // A does nothing on this page
        r.label       = page_ascii(label, n * 3);
        r.value       = page_ascii(value, n * 3 + 1);
        r.description = page_ascii(desc, n * 3 + 2);
        r.style       = style;
        ++n;
    };
    const PageRow* extras[TAB_COUNT] = {kPageRecipes, kPageShot, kPageScene, kPageTakes, kPageSaved, kPageLens};
    const int extra_n[TAB_COUNT]     = {static_cast<int>(sizeof kPageRecipes / sizeof kPageRecipes[0]),
                                        static_cast<int>(sizeof kPageShot / sizeof kPageShot[0]),
                                        static_cast<int>(sizeof kPageScene / sizeof kPageScene[0]),
                                        static_cast<int>(sizeof kPageTakes / sizeof kPageTakes[0]),
                                        static_cast<int>(sizeof kPageSaved / sizeof kPageSaved[0]),
                                        static_cast<int>(sizeof kPageLens / sizeof kPageLens[0])};
    // Every tab of this build in the bar's order, LENS included whatever Tools is (its first row says when it shows).
    const int shown[] = {TAB_RECIPES, TAB_SHOT, TAB_LENS, TAB_SCENE, TAB_TAKES, TAB_SAVED};
    const int ns      = static_cast<int>(sizeof shown / sizeof shown[0]);
    for (int k = 0; k < ns; ++k) {
        const int t = shown[k];
        if (!kCards[t].heading) continue;
        add(kTabNames[t], nullptr, nullptr, FH2_ROW_HEADING);
        for (const CardRow& c : kCards[t].rows) add(c.pad, c.value, c.desc, FH2_ROW_NORMAL);
        for (int i = 0; i < extra_n[t]; ++i) add(extras[t][i].label, extras[t][i].value, extras[t][i].desc, FH2_ROW_NORMAL);
    }
    add("EVERYWHERE", nullptr, nullptr, FH2_ROW_HEADING);
    for (const PageRow& p : kPageEverywhere) add(p.label, p.value, p.desc, FH2_ROW_NORMAL);
    return n;
}

} // namespace dm
