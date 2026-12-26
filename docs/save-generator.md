# Save generator

`tools/savegen/savegen.py` makes a test save for the end of any chapter: who has joined, their level and gear, money,
Skells, flight. You need no save from that point. It works for the 2.0.0 game and refuses any other version.

It reads the game's data tables from your own install at run time and writes text files of ids and values. The game then
puts them into a save it has loaded, and its own Save writes the result. No save file is edited.

It needs Python 3.14 (the game's files are zstd-packed), or Python 3.11 to 3.13 with the `zstandard` package. `--game`
is the game folder that holds `romfs/romfs.bin`.

## Quick start

    python tools/savegen/savegen.py --game <game folder> chapters
    python tools/savegen/savegen.py --game <game folder> state --after 8 --out ch08.txt --report ch08.json
    python tools/savegen/savegen.py --game <game folder> state --recipe tools/savegen/recipes/after-ch05.json \
        --out ch05.txt

`chapters` lists the chapters with the story value each ends at. `state` writes the state for one. A recipe holds the
options of one state in a file.

## From a state to a save

`state` writes up to two files:

| file | what it holds | read by |
|---|---|---|
| `<out>` | story, flags, mission states, accepted missions, data fields | `XCX_DEV_STATE` |
| `<out>.grant.txt` | items, gear, Skells, fuel | `XCX_DEV_GRANT` |

The grant file is written only when there is something to grant, and `savegen.py` names the files it wrote. A rerun
without grants removes the grant file of the run before; any other file there stops it, unless it is empty.
`--grant-out` puts it elsewhere. Without `--out`, the state is printed, with any grants as comments. The two variables
and their line formats are described in [testing.md](testing.md#game-state).

To make a save:

1. Start the game with `XCX_DEV_STATE` set to the state file, and `XCX_DEV_GRANT` to the grant file if there is one, for
   that run only. `XCX_DEV_GRANT` turns the test hooks on; `XCX_DEV_STATE` doesn't need them.
2. Load a base save, such as a new game at its first field.
3. Wait for `dev_state: applied` in the log, and with a grant file for `dev_grant: <n> grants of <file> done`.
4. Save in the game's main menu (Data, then Save).

The state is put in at each load, so start the game without the variables before you play the made save.

## Options

`savegen.py` takes `--game <game folder>`, or `--bdat <common.bdat>` for the 2.0.0 table file on its own, before the
command. The commands are `state`, `chapters` and `skells`. What can't be used, such as an unknown id or a number out of
range, is an error on stderr and exit code 2, and no file is written.

These are the options of `state`. An option given on the command line wins over the recipe; `--no-flight` and
`--no-all-tips` turn off what the recipe turns on (once mission 1564 is done, Skells fly either way).

| option | recipe key | what |
|---|---|---|
| `--after` | `after` | chapter finished: 1-12, 13.1-13.3 (0: none) |
| `--members` | `members` | `natural` (default: who the story has recruited by then), `all`, ids or names |
| `--missions` | `missions` | further missions done, by id; `1415:b` sets the choices at its branches. Not a later chapter's |
| `--flight` | `flight` | Skells can fly, with the missions that lead to it done |
| `--level` | `level` | `rec` (default: the next chapter's recommended level), 1 to 99, `keep` (the base save's) |
| `--next` | `next` | `ready` (default: the missions the next chapter asks for are done too) or `off` |
| `--all-tips` | `all_tips` | every tutorial tip seen, so none opens over a test |
| `--funds`, `--miranium`, `--tickets` | `funds`, `miranium`, `tickets` | amounts |
| `--division` | `division` | 1-8, in the game's menu order |
| `--affinity` | `affinity` | hearts per member, 0 to 5 in tenths, `Elma=3,Lin=2.5` |
| `--party` | `party` | up to three after Cross, or `solo` |
| `--class` | `class` | `cross=<1-16>`, `cross_rank=<n>`, `Lin=20`; what the class teaches by that rank is learned |
| `--links` | `links` | Affinity Chart link rows, or `all` |
| `--skell`, `--skells` | `skell`, `skells` | `license`, `formula` or preset ids; the last is Cross's |
| `--items` | `items` | `<kind or type>:<id>[x<count>]` |
| `--key-items` | `key_items` | Important Items ids |
| `--probes` | `probes` | data probe ids |
| `--gear` | `gear` | `<who>:<kind>:<id>` |
| `--fuel` | `fuel` | `full` or a number; no more than the smallest maximum of the Skells granted |
| `--recipe` | | a recipe file |
| `--out`, `--grant-out`, `--report` | | the state file, the grant file, a JSON report |

Item kinds are `material`, `collectible`, `probe`, `key` (or `important`), `precious` and `battle`, or a type number
from 26 to 31. Gear kinds are `armor`, `weapon`, `skell-armor` and `skell-weapon`; `who` is `cross`, a member's name or
pc id (granted and equipped) or `bag` (granted only). Skell gear is equipped through a Skell preset; `savegen.py skells`
lists the presets with frame, level and fuel maximum. A Skell also brings the Skell License item.

    python tools/savegen/savegen.py --game <game folder> state --after 10 --flight --skells license --fuel full \
        --items material:516x10 --probes 2x5 --gear cross:armor:40,Elma:armor:45 --funds 500000 --miranium 30000 \
        --tickets 1000 --division 4 --affinity Elma=3,Lin=2.5 --party Elma,Lin,Irina --class cross=7,cross_rank=5 \
        --out ch10.txt

## Recipe files

A recipe is a JSON object in `tools/savegen/recipes` or anywhere else. Its keys are those of the options table, plus
`name` and `about` for people. An unknown key is an error that names the closest known ones.
`flight` and `all_tips` are `true` or `false`. A list can also be one string with commas.

```json
{"name": "flight-ch10", "after": "10", "skells": ["license"], "flight": true, "party": ["Elma", "Lin", "Irina"]}
```

## What a state holds

- **Story**: the story value at the chapter's end, and every chapter up to it done with the steps on each main chain.
- **Prerequisites**: the missions each chapter's map hex requires, and the ones needed to offer those.
- **Mission log**: every done mission is in the accepted list, in the order a player takes them.
- **Members**: recruit flags and recruit missions.
- **Finished missions**: their steps, objectives, kill counters and check flags, by the route the choices give.
- **Skells**: the License Skell once its mission is done; flight once mission 1564 is done.
- **Outside the flag store**: the game clock running, and past chapter 3 the online tip seen and Offline chosen.

## Limits

- A state is for testing at that point of the story, not for playing on: the next chapter can ask for more than its
  missions (next item).
- What a condition asks for besides missions and the story is not written: the surveyed share, the party's level and
  members, probes, affinity. The report lists those under `bypassed`, and the choices the generator made under `notes`.
- After chapter 2 the story value is 3002, because a save made at that chapter's own end never finishes loading. Chapter
  3 is not taken in it, and nothing in the world starts it from there.
- The map, side missions, people met and the values the chapter scripts leave are the base save's.
- Characters wear the base save's gear unless `--gear` says otherwise. Gear comes as new pieces, without augments or
  upgrades, and Skells with their preset's parts and name.

## Modules

All are in `tools/savegen/`.

- `savegen.py`: the command line, recipes, and putting a state together.
- `gamefiles.py`: reads the game's archive and data tables.
- `gameconst.py`: chapters, offsets, columns and flag indexes.
- `conditions.py`: the game's condition rows and mission chains.
- `rules.py`: what finished missions store.
- `fields.py`: money, division, affinity, party, class and links.
- `classes.py`: what a class teaches by rank.
- `grants.py`: the grant lines for items, gear, Skells and fuel.
- `didyoumean.py`: errors that suggest the closest name.
