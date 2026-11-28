/*
 * vista_shots.h -- how a camera mod tells Vista which of its shots is playing (MIT licensed, see LICENSE).
 *
 * Vista can bring a car's cards in at set moments of a camera move: "this card comes in 0.8 s into shot 3 and
 * stays for 5.5 s". It doesn't move the camera itself, so the mod that does tells it where the move has got to,
 * through this interface, which Vista publishes with the FH2 Mod Platform's publish_interface.
 *
 *     #include "vista_shots.h"
 *     const VistaShots* shots = NULL;             // on your own thread, after api->wait_for_mods(...)
 *     if (api->api_version >= 2) shots = (const VistaShots*)api->get_interface(VISTA_SHOTS_INTERFACE, 1);
 *     if (shots && shots->size < sizeof(VistaShots)) shots = NULL;
 *     ...
 *     // every frame or so while a shot plays or is paused:
 *     if (shots) shots->shot(3, "Along the body", seconds_in, length, VISTA_SHOT_PLAYING);
 *     // once when it stops (it ended, or the player stopped it):
 *     if (shots) shots->shot(3, NULL, seconds_in, length, 0);
 *
 * Any thread. The call copies what it's given and returns at once. If no call comes for half a second, Vista
 * takes the shot as stopped.
 */
#ifndef VISTA_SHOTS_H
#define VISTA_SHOTS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VISTA_SHOTS_INTERFACE         "Vista.Shots"
#define VISTA_SHOTS_INTERFACE_VERSION 1

/* shot()'s flags. 0 means the shot has stopped. */
#define VISTA_SHOT_PLAYING 0x1u   /* it's running */
#define VISTA_SHOT_PAUSED  0x2u   /* it's held at `at` (the player paused it, or is stepping through it) */
#define VISTA_SHOT_CLEAN   0x4u   /* nothing of the camera mod's own is on screen: this is a take, not a rehearsal */

typedef struct VistaShots {
    uint32_t size;      /* sizeof(VistaShots) as Vista knows it */
    uint32_t version;   /* VISTA_SHOTS_INTERFACE_VERSION it offers */

    /* `id`: your own number for the shot, 1 or more, the same every time that shot plays (a saved slot's number,
       say); 0 for a shot with no number. `name`: UTF-8, for Vista's editor to show beside the number; NULL or ""
       for none. `at` and `length`: seconds into the shot, and its whole length. */
    void (*shot)(uint32_t id, const char* name, float at, float length, uint32_t flags);
} VistaShots;

#ifdef __cplusplus
}
#endif

#endif /* VISTA_SHOTS_H */
