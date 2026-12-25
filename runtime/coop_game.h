// The co-op game adapter: runs the game's own play session for the room this game is in (docs/sim-online/provider.md).
//
// The add-on (coop_addon.h) has the room: who is in it, and messages between the members. This file has the game's
// side: once this game's world is up it starts the game's session on the co-op provider, shows the game the other
// members as stations, moves the game's packets, and ends the session when the room ends.
//
// The add-on tells it about the room from the thread that polls the room, and the game's side runs on the thread that
// updates the online controller; a lock of its own is between them. It calls back into the add-on (coop_addon_send and
// the others) only without that lock.
#ifndef COOP_GAME_H
#define COOP_GAME_H

#include "coop_session.h"
#include "cpu.h"

// Once, before hostfn_seal. `owner` names the add-on in the answer table (host.h session_answer_owner) and stays valid
// for the whole run. 0 without memory: every room is then its roster only.
int coop_game_register(const char *owner);

// From the add-on, inside its session's callbacks.
void coop_game_room(int on, unsigned station);                      // this game got its seat, or the room ended
void coop_game_member(const CoopPeer *peer, int joined);
void coop_game_message(const CoopPeer *from, unsigned kind, const uint8_t *bytes, size_t size);
// The range (9c): COOP_RANGE_NONE outside a joined game standing in the world, else whether it is within the owner's
// range. Any thread.
enum { COOP_RANGE_NONE = 0, COOP_RANGE_NEAR = 1, COOP_RANGE_FAR = 2 };
int coop_game_range(void);
// Asks for the travel back to the owner (the next update makes it): 1 when this game is out of range. Any thread.
int coop_game_return(void);

// After the game's own step of the online controller's update (recomp/coop_hooks.py). Returns at once unless there is
// a room, or a session of it left to end.
void rt_coop_controller_update(Cpu *c, uint64_t controller);

#endif
