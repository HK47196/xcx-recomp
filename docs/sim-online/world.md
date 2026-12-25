# The shared world

The room's creator owns the world ([session.md](session.md), "the owner"). This page is about what its game gives the
other games so that every player sees the same Mira and plays near the owner: its clock and its weather, where it is,
and its lifts, which every game tells every other. Code: `runtime/coop_world.c`, `runtime/coop_lift.c`, and the
messages in `runtime/coop_game.c` (`world_share`, `travel_share`, `lifts_share`).

## What the game does in a mission

In an online mission the host's game sends both itself:

- **The clock.** The set-time routine main+0xed8b0(hour, minute, flag) sends session message 0xd when its flag is set
  and the game is the host of a session (main+0xeda60). The other games' message handler (main+0x44266c, case 0xd at
  main+0x442708) calls main+0xed8b0(hour, minute, 0). The clock is the float at `*(main+0x1d56048) + 0x30`, 1800 a game
  hour, behind its "constructed" byte at `*(main+0x1d56040)`.
- **The weather.** The weather routine main+0xe2964 sends message 0x28 (area, row, type, duration) when it changes the
  weather (main+0xe2a3c). The handler (case 0x28 at main+0x442f30) calls main+0xe4110(manager, area, row, type,
  duration) on a game that is not the host. The weather lottery does not run on a game that is in a session and is not
  its host (main+0xe42a4, main+0xe45cc). The manager is `*(main+0x1df5970)`; the type showing is the word at
  `*(manager + 0x18) + 0xc`.

Both messages are records of an online mission's own state, which a session in the open world does not queue
(main+0x4568d0, [players.md](players.md)), and a mission sends them once at its start, when every player loads the same
place.

## What co-op does

Two different saves stay together for hours, so the creator's game sends the two values itself, as a state message in
the `WORLD` domain (domain 1, type 1: a u16 minute of the day and a u16 weather type, then, while the creator's player
stands in the world, its place for the range below: u32 zone, f32 x, y, z), to each other game in the
session, at once when the weather changes or the clock jumps, and once a second besides. A last byte, after the place
or in its stead (so the message has 5 bytes of fields or 21), counts how many
times the owner's world has gone down in the session (a load or a game over, once its player had stood in the world);
it is sent at once when it changes, and a joined game's player then leaves the owner's battles
([enemies.md](enemies.md), "A world that goes down"). A reader that knows no last byte takes the clock, the weather
and the place. It needs no answer: a newer one
replaces one that waits, and a game that joins late has it within a second. A `WORLD` message is taken only from the
creator's station, which the pair's own key proves on `dtls` ([link.md](link.md)), and never by the creator.

Another game gives the values to its world once its player stands there, with the two routines the game's own handlers
call: main+0xed8b0(hour, minute, 0), whose flag 0 sends nothing on, and main+0xe4110(manager, 0, 0, type, 0), which
reads only the type and the duration (0: at once). It applies only what differs:

- a clock two or more minutes away, the shorter way round midnight. Two clocks that run at the same rate are a minute
  apart around each minute's turn, and a set-time call runs the game's time listeners;
- a weather type other than its own; type 0 (no weather yet) is never applied.

A value the game does not take, as during a load, is tried again a second later, not every frame. The owner's clock
stands still while its menus or map are open and the others' runs on, so they are set back every two game minutes
then (about two seconds).

The answers for the weather and the clock that 4b gave ([provider.md](provider.md)) are gone: the joined game's lottery
is off, as in a mission, and its weather is the creator's. After the session each game's own clock and lottery go on
from where they are.

## Travelling with the owner

Enemies and the story exist around the owner, so a game that joins goes to where the owner is, and stays with it when
the owner travels. Three moves, all of them the game's own, made with the dev warp's requests (`runtime/dev_warp.c`,
`dev_warp_request` and `dev_warp_request_skip`), which make them on the game's frame update:

| When | The owner sends | The others |
|---|---|---|
| a game joins the session | `PLACE` (domain 1, type 2): zone, position, the way the owner faces | travel there: within 250 units in the zone the area warp's own move of the party, otherwise the map jump main+0x130258 with the request laid out as the fast travel fills it (the zone picks the world field) |
| the owner makes a fast travel from its map | `TRAVEL` (type 4): the skip travel id | make the same fast travel, main+0x128bc0(id, 0) |
| the owner's party is back in the world after its game over | `PLACE` again, with a new sequence | travel there |

The owner's place is its party leader's, on foot or in the Skell it pilots (`battle_actor_leader`). Each message
names the place or travel of that moment and is repeated every 250 ms until the station answers it (`PLACE_HAVE`,
`TRAVEL_HAVE`, type 3 and 5, with its sequence); a station that leaves is not waited for. A game takes each only from
the owner, only while its player stands in the world, and makes it once: a repeat is answered again, an older one is
ignored, and a fast travel of the owner's takes it past a place it has not travelled to yet. A move the dev warp
cannot take now (another one waits) is asked for again at the next update.

- **The owner's fast travel.** The map calls main+0x128bc0(skip travel id, 0) at main+0x562bcc after its checks
  (main+0x562ba8). A hook at the function's entry notes the id when the return address is main+0x562bd0, so a travel
  the game makes for itself (a scene, a quest) or the runtime makes (the others following) is not sent on. A travel the
  owner made before the session is not sent.
- **The owner's game over.** The game's downed and game-over steps (main+0x94980, from the field update) keep their
  state in the object at `*(main+0x1f91e30)`: the u32 at +0x8 is 3 while the party is down and 4 for the game over,
  whose sequence (main+0x94e64) takes the party back to a landmark and resets the world. When the owner has seen 4, its
  world has gone and its player stands in the world again, it sends its place to every station. A party that was only
  down and got up again sends nothing.

The others still make fast travels of their own, as in 4b: they leave the owner until its next fast travel or game
over. A player's own game over is its own.

**A place the joiner's own story has not reached.** The travels go wherever the owner is, past the map's check that the
landmark is found (main+0x562ba8), as a mission takes every player to its place. What changes on the joiner is only
where its party stands. In the game, a chapter 1 save (story step 1005, level 10) joined an owner of chapter 13 on
Oblivia's South Coast and saved there by hand; loaded again offline, without a room, it is the same chapter 1 game
standing on the South Coast, among level 50 enemies, with its own story marker 6.9 km away, the same story step,
accepted quests, funds and level. The same save followed the owner's fast travel to Armory Alley in another run, and the
game autosaved there. A player who stays in such a place after the session can leave it as offline, by a fast travel of
its own to a landmark its save has found. Not seen: what such a travel does on a landmark that the joiner has not found
yet (whether it counts as found, with its reward, as when the player walks up to it).

## The range

The owner's placements make its enemies near the owner and take them back farther out. In a measured run (the owner
warping out in steps of 50 m and back, field zone 1501), 27 of 41 enemies with a distance appeared within 150 m of the
owner and 26 of 53 went between 150 and 250 m. A joiner far from the owner stands where the shared world has gone, so:

- the creator's `WORLD` message carries its place (its party leader's, as for the travels), once a second;
- a joined game more than 200 m from that place on the ground (x and z), or in another zone, is out of range. It gets
  a field toast "You are far from the squad leader." once, in the co-op add-on's name (`mod_action_toast`, the card
  mod logic's `toast` shows at the top left of the field; the add-on's own toast, `online_addon_toast`, draws only on
  Squad Select), and is in range again below 150 m, so the edge does not flicker;
- there is no range, and so no notice and no return, while a travel with the owner waits (the join's, a fast travel's,
  the one after the owner's game over: this game still stands where it was before it), with a place of the owner's
  from before such a travel, until such a travel of this game's, or its return, is over (the move is made on a later
  frame, and during a map jump's or a fast travel's load the game still reads its place from before; a game that
  joined from another zone got the notice there, #687): for a load, once its world went down and stands again; for a
  move within the zone, once it is made. Nor is there while the owner's message carries no place: it is out of the
  world, or it made a fast travel whose load has not ended (it still reads the place it left, so its place is left out
  until its world went down and stands again). The range starts over with the owner's next place, and a return asked
  for before the travel is dropped;
- a hold always ends: a request whose frame made no move (the dev warp had nothing to move) is over with that frame,
  and a load that has not taken the world down 15 s after the move was made (a fast travel the game was asked for and
  did not carry out) is not waited for, on the joined game and for the owner's own fast travel alike. Both states are
  cleared at a session's start, so a travel the last session ended in holds nothing in the next;
- the main menu's Online list has a row "Return to Squad Leader" on a joined game while its session runs
  ([menu-rows.md](../menu-rows.md)); alone and on the owner it is not in the list. On a joined game it is always in
  the list, so the list keeps its length as the player walks, and greyed unless the game is out of range; the game
  greys it, and refuses a press with its own sound, from the row's answer. A press while it is enabled is the join's
  travel (`coop_world_go`) to the owner's last place. The co-op update runs while the main menu is open, so the range
  can change under an open list; the press guard and the press take the answer the list was drawn with
  (`row_drawn` in `runtime/mod_menu_adapter.c`, kept from the list builder's question until its next build), so a row
  drawn greyed is refused and a row drawn white is chosen; the return itself is made only while the game is still out
  of range (`coop_game_return`).
- the joined game's update logs the game's screen mode when it changes (`coop: the co-op update runs, screen mode N`:
  4 while the map or the main menu is open, 0 on the field), and the press and the return name the mode they ran in.
  A run shows from these whether the update runs under the open main menu and whether the menu has closed when the
  return is made.

The row is the mod menu's runtime row (`mod_menu_runtime_row` in `runtime/mod_menu.h`, registered by
`coop_game_register`): `runtime/mod_menu_adapter.c` builds it beside the mod page's row, runs the game's plain parent
handler main+0x838fcc for it with a `this` one byte off, and answers the handler's ops 0 (shown) and 1 (can be chosen)
for that `this` in a hook at the handler's entry.

## Lifts

A lift is three kinds of object: its consoles, its gates and its platform. The platform (vtable main+0x1c4e660) runs a
state machine, its state function at +0x138, from its update main+0x38fdc8:

- It rests in one of two states, main+0x38fecc and main+0x38ff54 (their addresses stand at main+0x1d59cd8 and
  main+0x1d59ce0). A ride is asked for by a request byte, +0x151 in the first and +0x150 in the second, which the
  console's event script command main+0x3edcb0 sets on the game whose player pressed.
- The moving state main+0x39081c waits for the platform's model (the actor main+0x38b980 gives) to leave its end, and
  the platform travels in main+0x390da0 or main+0x390a4c. Each ends with the model's resting animation
  (main+0x18cb94(model, 0x1ca, 1 or 0), main+0x18cb88(model, 0)).
- Where it rests is written to a game flag (type 1, key + 0x9c19, by main+0x38fbd0): that is how a save keeps it. At
  load the set-up state main+0x390664 (address at main+0x1d59cc0) reads the flag and sets the platform, its gates and
  its consoles.

Nothing tells another game's platform: no online mission has a second player at a lift of the open world. The game
sometimes carries a model's ride to another game's model of that lift, but not to that game's platform. The platform
stays in its resting state, with its gates, consoles and flag as they were, and the players there ride a model whose
object does not know it moved.

So each game tells every other, once a second and at once on a change (`TYPE_LIFTS`, 4 bytes a platform), each platform
it runs: its key (the first word of its data, the same on every game), where it rests (1 or 2, or 3 between), and how
many rides of its own have begun and ended. The rides it makes for another game's ride are not counted, so they are not
answered in turn. A platform this game has not updated for 4 s is gone (its area unloaded) and is no longer told.

At each update, a resting platform acts on the others' platforms of its key, with the game's own functions:

| The other game | This game's model | This platform |
|---|---|---|
| ended a ride in another place | is there too: the game carried the ride | takes that place: the flag its resting state there writes (main+0xc94a0, no notify) and the set-up state; the model gets the arrival's resting animation, which only a game whose platform rode gives it (without it the next ride starts nothing) |
| ended a ride in another place | still stands at this end: not carried | rides too, by the request byte its resting state acts on |
| began a ride 600 ms ago and still rides | still stands at this end | rides too (in the sessions this was measured in, a carried ride showed on the other model 110 to 180 ms after the start) |
| ended a ride in another place | is between the ends | waits for the next update |

A request byte that is set while this game's model is already riding (two players pressed at once) asks for the ride
that is already happening: it is cleared, or the platform would wait at the wrong end.

A game that joins takes the owner's resting place by the set-up once, when it first sees the owner's platform: the
owner's lift does not change because a game joins, and a joiner takes nothing at first sight from another joiner.

This is the design of the two-player co-op mod this work comes from, as played there: rides from either game, both
players pressing at once, five rides in a row. Ports of its earlier designs failed in play: giving one game's console
request to the other's platform made the lift loop, because the game's own carried ride fought it, and following the
other's resting place without its ride count rode the lift back down.

## What is tested

`tests/coop_game_test.py`, `range`: the owner's place in its `WORLD` message; a joiner in range at 150 and 199 m, out of
range at 201 m with one toast, still out at 160 m and without a second toast at 300 m, in range at 149 m, out of range
in another zone, no range before the owner's place, out of the world or after the room; the menu row's callbacks
follow the range; the return goes to the owner's last place once, and is asked again when the dev warp refused it; no
range while the owner's message carries no place, and no second notice when it is back; a return asked for as the
owner fast travels is dropped and the travel followed, and the owner's place from before the travel is not compared
after it; a join from another zone gets no notice and no enabled row before its travel, and is in range after it; a
return whose frame made no move holds nothing, a load that never comes holds the range for 15 s and no longer, one
that comes within that time ends the hold as before; the owner's place is sent again 15 s into a fast travel without
a load, and from the start of a session that follows one ended during its fast travel.
`tests/menu/contract.py` (the adapter): the runtime row alone and beside the mod page's row, the handler's answers for
it and for the game's own rows, its label, message and press. `world_state`: the creator sends to every other game, again after a second and at once when
the weather changes or the clock jumps, not for a clock that runs on, nothing after the room ended; a joiner beside
another joiner takes the values only from the creator, not while its player is out of the world, sets only what
differs (a minute apart, round midnight, weather 0, an older message), tries a value the game did not take again once
a second, and takes nothing after the end. `travel_with_owner`: the owner's place to each game that joins, repeated
with its place of the moment until each answers; a fast travel from before the session and one the map did not ask for
not sent; the map's fast travel to every station until each answers; a station that left not waited for; after a game
over the place again once the party is back, not while it is away and not after the party was only down. A joiner beside
another joiner: nothing from the other joiner, no travel while out of the world or while the dev warp refuses, one
travel and an answer for each place, the same for the owner's fast travels, an older one ignored, a skip travel id no
game has answered without a travel, a newer place travelled to again, a waiting place passed by a fast travel, nothing
after the end. `lifts`: a game tells its platform to every station, again after a second and not before; first sight of
a joiner's lift changes nothing on the owner; another game's ride carried to this model to this place does nothing, to
the other place makes the platform take it with the flag, the set-up state and the arrival's animation, and is not
counted as a ride of this game's; a ride not carried makes this platform ride too after 600 ms and not before, and that
ride is not counted; this game's own ride is counted when it travels and when it ends; a request while the model rides
another game's ride is cleared, one with the model at this end is not; a station that left and the end of the room
change nothing. A joiner takes the owner's place at first sight, without the arrival's animation, and not another
joiner's; an older message is ignored; a lift that is gone is told once as none.

In the game (two copies on one PC, loopback, small windows):
- the joiner started at 18:30 with another weather and showed the host's time and weather within a second of joining,
  and both clocks stayed within a minute of each other;
- the joiner, from another save 750 units away in another zone, travelled to the host's place when it joined (map jump),
  and when the host made a fast travel to NLA Armory Alley from its map, the joiner made the same one and stood at the
  host's place, with the host and its companions built again.

- the joiner, from a later save whose West Gate lift rested at the top, took the owner's resting place below at first
  sight, while the owner's lift stayed as it was; the owner then pressed the lift's console and rode to the top, the
  game carried that ride to the joiner's lift model, and when it ended the joiner's platform took the top with the
  arrival's animation.

Not shown in the game: the owner's game over (the unit check only); in this repository's runs, a ride of a joiner's and
two players pressing at once (the unit check only here; played in the mod). A joiner's own press right after a
first-sight take, with no load in between, is not shown anywhere: in the mod's played session (V475) the join's travel
loaded the area again between the first sight and the joiner's first ride, which then started and ended right. The
first-sight take gives no arrival animation; after a carried ride a model without it started nothing on the next ride
(the mod's V474), so if a run shows the model stuck here, the first-sight take gets the same arrival calls.

