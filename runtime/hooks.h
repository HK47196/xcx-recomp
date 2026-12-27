// Feature and mod hooks called from lifted code (recomp/gen.py emits #include "hooks.h" only in chunks that call one).
// Kept out of runtime/cpu.h so adding or editing a hook prototype does not invalidate Ninja builds or ccache across
// hook-free lifted chunks.
#pragma once

#include "cpu.h"

int rt_mod_menu_select(uint64_t controller);
void rt_mod_menu_install(uint64_t controller);
void rt_mod_menu_invalidate(void);
int rt_mod_menu_row(Cpu *c);
uint64_t rt_mod_menu_label(uint64_t view,uint64_t level,uint64_t visible,uint64_t message);
uint64_t rt_mod_menu_message(uint64_t view,uint64_t level,uint64_t span,uint64_t offset,uint64_t original);
int rt_battle_results_ask(Cpu *c);             // battle_results.c: 1 = answered "is a notice still up" for the game
int rt_battle_results_hold(Cpu *c);            // 1 = this notice piece stands still this frame
int rt_battle_spoils_step(Cpu *c);             // battle_spoils.c: the spoils window without showing it
int rt_battle_spoils_open(Cpu *c);
int rt_battle_spoils_busy(Cpu *c);
int rt_battle_spoils_hud(Cpu *c);
void rt_watch_family(Cpu *c);                // game_watch.c: the game counts a defeat for the enemy's family (x0)
void rt_field_defeat(Cpu *c);                 // game_field.c: the game reported a defeated enemy (w1 = its row)
void rt_watch_jump(Cpu *c);                  // game_watch.c: the game asks for a map jump (x0 = the request)
void rt_chest_roll(Cpu *c);                  // chest_roll.c: before the rank roll of a defeated enemy's chest (w2 = bonus)
void rt_field_notice(Cpu *c);                 // game_field.c: the game's own notice window updates (x0)
void rt_battle_music_pick(Cpu *c);             // battle_music.c: before the game picks the music layer to play
void rt_battle_music_lock(Cpu *c, int start);  // battle_music.c: before a battle lock starts or ends
int rt_battle_music_overdrive(Cpu *c);         // battle_music.c: before Overdrive's theme plays; 1 = skip it
void rt_file_cancel_check(uint64_t holder);   // file_cancel.c: a file holder may only cancel its own read
void rt_load_menu_update(uint64_t menu);   // load_menu.c: the main menu's Data row (Save and Load)
int rt_load_menu_handler(Cpu *c);
int rt_load_menu_label(Cpu *c);
void rt_coop_controller_update(Cpu *c, uint64_t controller);   // coop_game.c: the co-op session's step
int rt_coop_start_host(Cpu *c);         // coop_start.c, the co-op session's start: 1 = answered, as in the next five
int rt_coop_start_join(Cpu *c);
int rt_coop_start_config(Cpu *c);
int rt_coop_start_connection(Cpu *c);
void rt_coop_start_left(Cpu *c);       // and a station that left it
int rt_coop_start_over(Cpu *c);         // and its end at the title
int rt_coop_topic_allocator(Cpu *c);    // coop_topic.c, its messages
int rt_coop_topic_subscribe(Cpu *c);
int rt_coop_topic_publish(Cpu *c);
int rt_coop_player_read(Cpu *c);        // coop_players.c, the players in the world
int rt_coop_skell_read(Cpu *c);         // coop_players.c, the players' Skells
int rt_coop_skell_set(Cpu *c, unsigned at, unsigned n);
void rt_coop_skell_event(Cpu *c);       // coop_players.c, a Skell's events before it stands
void rt_coop_skell_ai_event(Cpu *c);    // coop_players.c, an AI-driven Skell's local events (11f)
int rt_coop_skell_copy_target(Cpu *c);  // coop_players.c, a companion Skell copy's set-target call (11f)
int rt_coop_record_queue(Cpu *c);
int rt_coop_behaviour_move(Cpu *c);   // coop_players.c: a behaviour's movement input, left out for a companion's copy
int rt_coop_record_publish(Cpu *c);   // main+0x4579b0: the action pool's batches go to its publisher (coop_players.c)
void rt_coop_player_dressed(Cpu *c);
void rt_coop_save(Cpu *c);
int rt_coop_member_free(Cpu *c);
void rt_coop_map_travel(Cpu *c);       // main+0x128bc0: a fast travel, noted when the map asks for it (coop_world.c)
void rt_coop_lift(Cpu *c);             // main+0x38fdc8: a lift platform's update (coop_lift.c)
int rt_coop_boss_condition(Cpu *c);    // main+0x383cd0: a spawner's condition method (coop_bosses.c)
void rt_coop_enemy_spawners(Cpu *c);  // main+0x382a10: a placement's update of one spawner (coop_enemies.c)
int rt_coop_enemy_placement(Cpu *c);   // main+0x383e40: a placement's spawning update (coop_enemies.c)
int rt_coop_enemy_spawn(Cpu *c);       // main+0x384c60: an enemy's spawn (coop_enemies.c)
void rt_coop_enemy_body(Cpu *c);       // main+0xfcc90: an enemy body's factory
void rt_coop_enemy_placed(Cpu *c);     // main+0x384f70: a placement's set-up of the body it spawned
void rt_coop_enemy_counted(Cpu *c);   // main+0x1f0a30: an actor's battle counter changes
void rt_coop_enemy_defeated(Cpu *c);  // after main+0x1a426c's call: a copy this game fought, defeated
int rt_coop_enemy_engage(Cpu *c);     // main+0x52050 from main+0x4cd10: the owner's player beside who it fights
void rt_coop_enemy_read(Cpu *c);       // main+0x43b77c: an enemy object's step after a read
int rt_coop_member_pick(Cpu *c);       // main+0x89d2bc: a press on the Active Members screen (coop_players.c)
void rt_tutorials_tables(void);                // tutorials.c: our tips in the game's tip tables
int rt_tutorial_mark(Cpu *c, uint32_t bits, int set);
int rt_session_test(Cpu *c);            // session_answers.c: 1 = answered the game's session test (x0) for its caller
int rt_sim_connected(Cpu *c);          // sim_online.c: 1 = answered the game's "connected?" (x0) for its receiver and caller
void rt_dev_warp_frame(Cpu *c);         // dev_warp.c: makes XCX_DEV_WARP's and requested warps, on the game thread
void rt_dev_console_command(Cpu *c);    // dev_warp.c: logs the barracks console's opening behind TEST_HOOKS_ON() (main+0x3f2cb0)
void rt_dev_state_load(Cpu *c);         // dev_state.c: applies XCX_DEV_STATE before a load's accepted list is copied
int rt_render_job(Cpu *c);                 // render_lists.c: the render job and its command lists against the slot flip
void rt_render_list_open(Cpu *c);
void rt_render_list_close(Cpu *c);
int rt_render_list_flip(Cpu *c);
int rt_render_list_free(Cpu *c);       // render_lists.c: a free from another thread waits while a list is open
int rt_map_objects_frame(Cpu *c);       // render_lists.c: the map objects' frame step waits for their manager
void rt_layout_files_setup(Cpu *c);     // layout_files.c: a layout node keeps its layout file until it is destroyed
void rt_layout_files_destroy(Cpu *c);
int rt_layout_files_release(Cpu *c);
void rt_layout_files_update(Cpu *c);
// Entry hook of the native Online screens (recomp/native_ui.py). Nonzero: the call is answered (result in x0) and the
// generated function returns at once.
int rt_native_ui_hook(unsigned id, Cpu *c);
