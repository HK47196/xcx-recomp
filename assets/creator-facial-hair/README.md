# Pictures of the facial hair styles

The pictures for the character creator's Mustache and Beard grids when the facial hair head mod of
[tools/beard_mod.py](../../tools/beard_mod.py) is installed: one for each of its 4 mustaches and 8 beards, and one for
each grid's "none", on each of the seven male base faces, 98 files. `face<0-6>-mustache<0-4>.png` and
`face<0-6>-beard<0-8>.png` count the faces from 0 in the creator's order and the styles as the mod numbers them; 0 is
"none", with no mustache and no beard, from the same angle and crop as that grid's styles. Each is a 104x104 PNG with a
256-colour palette and a transparent background.

They are pictures of the running game, taken with this project. Nothing in them comes from the game's files: no icon,
texture or mask of the game is copied or mixed in.

## How they were shot

- A male avatar with a short hairstyle and the near black blue hair colour of the creator's male preset (facial hair
  takes the hair colour). Nothing is tinted: a style looks as the game draws it on the player.
- Standing in New Los Angeles, facing 310 degrees, clear weather, the clock at 12:00, brightness 85, with the character's
  own shadow draws hidden (they stripe the face).
- A close camera that shows the face as the game's own grid cells do. The 3D scene and the window at 3840x2160.
- The character is cut out with the depth picture of the same frame, and olive or dark green pixels left by the grass
  behind soft hair are removed.
- The cell is the area average of a crop of the shot, so nothing is enlarged.

Each face has its own camera angle and crop for mustaches and for beards, chosen so that the nose, mouth and chin
fall where the game's cells have them and every whole style stays inside the cell. A beard's strip along the jaw may
leave the cell at the left, as it does in the game's own beard cell.

## The packed files

`mustache.bc7` and `beard.bc7` hold the same pictures as BC7 blocks, the format of the game's icon sheets, so the program
can copy them into those sheets without encoding anything. The PNGs are the source. The program builds the two files in
and shows them in the creator ([docs/character-creator-beards.md](../../docs/character-creator-beards.md), "The
pictures"); after a change of them, build the program again.

- Order: face by face (0 to 6), and in each face by style: 0 ("none") first, then 1 up, as the grid lists them. Picture
  `n` of face `f` is number `f * 5 + n` in `mustache.bc7` (35 pictures) and `f * 9 + n` in `beard.bc7` (63).
- One picture is 13520 bytes: its 104x104 BC7 blocks (26 x 26, row by row, 10816 bytes), then its 52x52 blocks (13 x 13,
  2704 bytes). No header.
- The 52x52 size is a box filter in premultiplied alpha. Transparent pixels take the colour of the visible pixels around
  them before encoding, so filtering does not give the outline a dark rim.

`python tools/creator_facial_hair_icons.py --pack` writes them from the PNGs (the tool also does it after making a whole
set), and `tests/creator_facial_hair_icons_test.py` checks that both match.

## Making them again

After a change of a style, of the angle or of the light, run
[tools/creator_facial_hair_icons.py](../../tools/creator_facial_hair_icons.py); the file says what it needs. The poses,
crops and settings are in the `.json` file beside it. `--cells` shoots single pictures again after a change of one
style.
