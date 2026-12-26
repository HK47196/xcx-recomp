// Dev warp: moves the player once a save has loaded, to a location or a world position (runtime/dev_warp.c).
#pragma once

#include <stdint.h>

void dev_warp_start(void);   // nothing without XCX_DEV_WARP

// Requests (0 = refused: not the 2.0.0 game, XCX_DEV_WARP set, a warp already waiting, or a position out of range).
// The move is made at the game's next frame update; read the position back to see it arrive.
enum { DEV_WARP_NEAR = 1, DEV_WARP_MAP_JUMP = 2, DEV_WARP_FAST_TRAVEL = 3 };
int dev_warp_request(uint32_t zone, const float p[3], float rot);   // a world position (|x|, |y|, |z| <= 1e5), facing
                                                                     // rot degrees (NAN: as now); zone 0: not given
int dev_warp_request_jump(uint32_t zone, const float p[3], float rot);   // the same, by a map jump however near: its
                                                                          // load sets the zone up anew
int dev_warp_request_skip(uint32_t skip_travel_id);      // the game's fast travel to a skip travel (jump) id, 1-65535
int dev_warp_pending(void);                              // 1 while a request waits for the frame hook, or a hold
// Another part of the runtime changes the party's state itself (the dev grant's list and its ride, a map jump of the
// game's): requests are refused and dev_warp_pending says 1 until dev_warp_release, so a plan's warp waits for it. 1
// held; 0 a request is already waiting or being made; -1 XCX_DEV_WARP is set (its warp after the first load would meet
// the move).
int dev_warp_hold(void);
void dev_warp_release(void);
int dev_warp_held(void);   // 1 while held
int dev_warp_cancel(void);                               // drops a request still waiting; 1 if one was dropped
int dev_warp_last_move(void);                            // DEV_WARP_* the last request made; 0 until it is made
int dev_warp_available(void);                            // 1 on the 2.0.0 game, the one build with the frame hook
int dev_warp_player_pos(float p[3]);                     // the party leader's position; 0 with no player (title, load)
int dev_warp_player_facing(float *deg);                  // ... the way they face, degrees (0 +z, 90 +x)
uint32_t dev_warp_zone(void);                            // the zone the party is in; 0 none (or the open sea)
