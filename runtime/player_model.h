// Which models in the field are the player's own avatar (docs/character-creator-beards.md, "The field"). The one place
// the facial hair hooks (runtime/avatar_beard.c) ask; built in every build, called only by builds lifted with gen.py
// --avatar-hair-hook.
#pragma once
#include <stdint.h>

enum { PLAYER_MODEL_UNKNOWN = -1, PLAYER_MODEL_NO = 0, PLAYER_MODEL_YES = 1, PLAYER_MODEL_PREVIEW = 2 };

// Whether the model whose controller is ctl was built for the player's own avatar: on foot or in a Skell's cockpit
// (PLAYER_MODEL_YES), for the equipment screen (PLAYER_MODEL_PREVIEW: whose gear it shows, the player's or a party
// member's, is not told), for someone else (PLAYER_MODEL_NO: a party member, a hired avatar), or not known
// (PLAYER_MODEL_UNKNOWN: no holder record for it was found near it, as for a model the game copies for a cutscene, or
// two were that give different answers).
// Safe on any thread. A controller whose holder a look found less than a second ago costs one read of that holder
// record; any other a read of the mapped pages near it, which is not made again for 100 ms when it finds no holder
// (player_model.c).
int player_model_is_players(uint64_t ctl);

// XCX_BEARD_TRACE: what the questions cost since the last call (they are counted always), and the list kept now.
typedef struct {
    uint32_t questions, looks, look_us, pages, reads;   // since the last call
    uint32_t clashes;                                   // since the last call: controllers with two holders that differ
    uint32_t unknowns;                                  // since the last call: not known answered without a look
    uint32_t far_kib;                                   // the farthest holder a look found from its controller, so far
    uint32_t holders, players;                          // the holder records kept, the player's among them
} PlayerModelCounts;
PlayerModelCounts player_model_counts(void);
