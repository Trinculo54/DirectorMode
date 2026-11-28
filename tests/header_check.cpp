// Director Mode: the shared header compiled on its own, with nothing before it (SPEC.txt section 15). The spec's.
#include "director.hpp"

static_assert(sizeof(dm::PadState) == 16, "XINPUT_STATE as ReadPad fills it");
static_assert(dm::kMaxKeys == FH2_HUD_MAX_MARKS, "a shot's keys are the strip's marks (S-3)");
static_assert(dm::ROW_COUNT <= FH2_HUD_MAX_ROWS, "SCENE's rows fit the panel");
static_assert(dm::TAB_COUNT <= FH2_HUD_MAX_TABS, "the tabs fit the bar");
static_assert(dm::kRecipesPerGroup <= FH2_HUD_MAX_DOTS, "a group's recipes fit line 2's dots");
static_assert(sizeof(dm::Record::blob) >= 0x3C + 32, "the weather snapshot fits a record");
// 0.2.4: a key's motion took the first of its three reserved bytes, so a key is the size and shape it was.
// SPEC 26: its focus and aperture are two floats after the roll; everything before them is where it was.
static_assert(sizeof(dm::Key) == 64 && offsetof(dm::Key, motion) == 5 && offsetof(dm::Key, mm) == 8 &&
                  offsetof(dm::Key, focus) == 56 && offsetof(dm::Key, aperture) == 60,
              "a key's motion is 0.2.3's reserved[0], and its focus and aperture follow the roll");
static_assert(dm::MOTION_SMOOTH == 0, "a key written before 0.2.4 is Smooth");
// 0.3.0 TAKES: a contextual tip's id is its bit in Progress.tips_seen or tips_seen_hi; the list is the two drives and
// the kept takes, whose number is one digit on the prompt and in the file's name; requests and holds are bits of 32.
static_assert(dm::TIP_COUNT <= 64, "a tip's id is a bit of tips_seen or tips_seen_hi");
static_assert(dm::kMaxTakeRows == 2 + dm::kMaxKeptTakes && dm::kMaxKeptTakes <= 9, "TAKE 1 .. TAKE 9 at most");
static_assert(sizeof(dm::kTakeStyleNames) / sizeof(dm::kTakeStyleNames[0]) == dm::TSTYLE_COUNT, "a name per camera");
static_assert(dm::REQ_COUNT <= 32 && dm::HOLD_COUNT <= 32, "requests and holds are bits");

int dm_header_check() { return dm::kMaxKeys; }
