# Tested systems

Frame rates players and testers have measured, and what the game needs to run. **[Add yours](https://github.com/jmars125/xcx-recomp/issues/new?template=tested-system.yml)**: it takes two minutes, and every GPU or CPU not in the table yet helps.

## What you need

| | |
|---|---|
| Operating system | Windows 10 or later, or x86-64 Linux with kernel 6.7 or later ([Steam Deck](steam-deck.md)) |
| CPU | x86-64 with AVX2. Without it but with SSE4.2 and POPCNT, Setup builds a slower version by itself |
| GPU | Vulkan 1.3 with `VK_EXT_external_memory_host`, on a current driver |
| Disk | about 21 GiB free during setup, 18 GiB after |

There is no measured minimum yet. The slowest system below that holds a steady frame rate is the Steam Deck, at 40 fps
with its own settings.

## Results

New Los Angeles is the heaviest place to measure in, so it has its own column. "60 (limit)" means the frame rate limit
was reached, so the system may be able to do more. Results from an older version may not match the current one.

| GPU | CPU | System | Resolution and settings | New Los Angeles | Elsewhere | Version | Source |
|---|---|---|---|---|---|---|---|
| RX 9070 XT | Ryzen 7 5800X3D | Windows 11 | 3440x1440, HDR, FSR 4 at 100 %, grass distance 2x, crowd distance 2x | 90 to 95 in the Administrative District, 80 to 85 in the Commercial District | | 0.2.0-RC1 with #535 | [#521](https://github.com/jmars125/xcx-recomp/issues/521) |
| RX 9070 XT | Ryzen 7 5700X | Linux, Mesa 26.2.6 | `replay_async` on, limit 120 | about 104 (about 78 with it off) | | 0.1.14 with a fix | [#71](https://github.com/jmars125/xcx-recomp/issues/71) |
| RTX 5060 Ti 16 GB | not given | Windows 11 | not given | low 50s in the worst areas | about 60 | 0.1.16 | [#136](https://github.com/jmars125/xcx-recomp/issues/136) |
| Steam Deck OLED | (built in) | SteamOS | 1280x720, the Deck's own profile | 39.9 (limit 40) | 40.0 in the field (limit 40) | see the page | [Steam Deck](steam-deck.md) |

## Measuring

Results compare best when they are measured the same way:

1. In F1 > Display, set *Frame rate limit* above what your system reaches, and *Presentation* to *Mailbox*.
   With VSync or a limit in the way you measure the limit.
2. Press F2 or F10 twice for the full performance overlay.
3. Load a save, wait a minute for shaders and the world to settle, then stand in the Administrative District in New
   Los Angeles with the camera level and read the frame rate. Do the same in an open field in Primordia.
4. In F1 > Advanced, *Copy system info* puts your CPU, GPU, driver and changed settings on the clipboard for the form.

If the frame rate is much lower than a similar system's here, or the game stutters, that's a
[bug report](https://github.com/jmars125/xcx-recomp/issues/new?template=bug.yml), not a result.

## Adding a result to this page

For maintainers: results come in as issues with the `tested system` form. Copy one into the table with a link to its
issue, leave a column the player didn't fill in as "not given", and never fill it in from a guess.
