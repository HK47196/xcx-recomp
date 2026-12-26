# Changelog entries

Every pull request adds one file here, `changelog/<pull request number>.md`, with the lines it adds to the release
notes. At release time `tools/gather_changelog.py` collects them into the release page and `CHANGELOG.md`.

```
area: Graphics
- A Bloom setting on the Graphics tab (#261, by TechnoOerba)
```

- **File name:** the pull request's number, like `261.md`. Open the pull request first, then add the file in a
  commit to it.
- **First line:** `area:` and one of the areas below.
- **Then one or two lines** (two at most), each starting with `- `: what a player notices, in the words of the release notes. Say
  what is fixed or new, not how ("Crash after landing in the Lin Express mission", not "Re-check a texture's storage
  after an unmap"). Name the setting and its tab for a new setting.
- **Number:** each line ends with a bracket that starts with the pull request's own number, the one in the file name:
  `(#722, by ulvvi)`. The number of a report, request or discussion the change answers may follow it:
  `(#702, #690, by ulvvi and TechnoOerba)`. Leave out the design issue of a bigger feature (label `design`) and pull
  requests it only builds on: the check needs no network, so it can't see what those other numbers are.
- **Credit:** `by <GitHub name>` for a contributor other than the maintainer, inside the same bracket, after the
  numbers. Name who built the change, not who opened the pull request: work carried in from someone else's project
  or branch credits them (`by m90403, WarpedEdge`). Each name credited here is on the F1 menu's Credits tab
  (`runtime/credits.inc`; `tests/credits_test.py` checks it), so a first contribution adds a
  `CREDIT_CONTRIBUTOR` line in the same pull request.
- A pull request that changes nothing a player or mod author notices in the game or Setup uses one of the last two
  areas. A feature that comes with its docs keeps the feature's area.
  - `area: Documentation`: it only changes what `README.md` and the pages under `docs/` say about the game, its features,
    Setup or modding. Code comments may change with them.
  - `area: Internal`: everything else, such as code changes nobody notices yet, builds, tests, developer tools and how
    the project is run (`CONTRIBUTING.md`, `AGENTS.md`, issue and pull request forms, the release process), with the
    pages under `docs/` about those, like `building.md`, `testing.md` and `releasing.md`.

## Highlights

A change players should notice when they update can propose itself as a highlight. Highlights are meant for the game's
"What's new" window after an update (in-game updates, #627): highlights first, with a button to the setting, then the
other lines by area. Which proposals become the release's highlights is decided by whoever makes the release (below).
To propose one, add up to three lines between `area:` and the first change line:

```
area: Graphics
highlight: Bloom
setting: XCX_BLOOM
picture: bloom.png
- A Bloom setting on the Graphics tab (#261, by TechnoOerba)
```

- `highlight: <title>` proposes the fragment as a highlight (a short title, a few words). Its first change line is
  the highlight's text. The change lines also stay in the notes under the area, picked or not.
- `setting: <key>` (optional) is the settings key the window offers to open, like `XCX_BLOOM`.
- `picture: <file>` (optional) is a plain file name: `.png`, `.jpg` or `.jpeg`, since the game has no WebP decoder.
  It is recorded in the notes; the packages do not carry pictures yet.
- `Documentation` and `Internal` changes cannot be highlights.
- `python tools/gather_changelog.py --check` checks these lines too.

At release time `--release` also writes `release-notes.json` (the version, the highlights, the lines by area without
numbers and credits, and everyone credited with `by <name>` once). Before the release, a plain run
(`python tools/gather_changelog.py`) lists the proposals. Name the ones to show, one to three, in their order:
`--release 0.3.0 --highlights 261,302`. Without `--highlights` the release has none, and the window shows only the
lines by area. Commit it with the release: the packages
built from the release tag carry it, and Setup turns it into `whats-new.json` in the game folder
([docs/installer.md](../docs/installer.md), "Making a release").

## Areas

In the order of the release notes:

| Area | For |
|---|---|
| `Crashes` | crashes, hangs, black screens |
| `Graphics` | rendering bugs, graphics settings, ultrawide, HDR, upscalers |
| `Frame rate and pacing` | speed above 30 fps, pacing, VSync, CPU and GPU cost, the fps overlay |
| `Game and menus` | gameplay, the F1 menu and the game's own menus, controls, cheats, audio, languages |
| `Mods` | the mods folder, the Mods tab, mod formats and tools |
| `Setup and install` | Setup, updates, saves and install folders, Linux packages, RecompLauncher |
| `Documentation` | `README.md` and the pages under `docs/` about the game, its features, Setup and modding |
| `Internal` | code changes nobody notices yet, builds, tests, developer tools, how the project is run, and the docs on those |

`Documentation` and `Internal` are not for players: on the release page they are in a collapsed list at the end, in
`CHANGELOG.md` under their own headings, and the game's "What's new" and update windows leave the lists out. Write
an `Internal` line for the people who build the project: what they can do now, or what got faster or safer, not only
what was changed ("Test plans can wait on a line of the game's log", not "Add a regex branch to the plan parser").

## For contributors

The release page has a short section, "For contributors", between the players' part and the collapsed list. It says how
the project's health improved and what that means for people who contribute, or are thinking about it. The game's
update window shows it too, below the players' notes: a player who sees that the project is active may want to join in.
Whoever makes the release writes it from the `Documentation` and `Internal` lines:

- Three to six points, each saying what a contributor gains, with its numbers and credit like any other line.
- Shorter waits, easier testing, clearer guides and safer changes belong there. Housekeeping (merge-backs, version
  bumps) and groundwork nobody can use yet do not.
- Measure a number on release day and compare it with the last release, not with a low point in between.
- End with a link to the contributing guide for people who are new, as a full address
  (`https://github.com/jmars125/xcx-recomp/blob/master/CONTRIBUTING.md`): a relative link does not work on a release page.
  The update window shows only a link's text, so the sentence has to read well without the link.
- A release with nothing to say there leaves the section out; many patches will.

The game's update window shows nothing below the line `<!-- xcx: window end -->`, which the script prints. Keep it below
this section and above the collapsed list and the list of pull requests: the window can't collapse anything. The thanks
to testers and new contributors go above it too. A release with no text above the line needs a sentence there, or the
window shows no notes. The script's reminder to write this section is a comment, so it does not count.

## Release notes

```sh
python tools/gather_changelog.py                   # the notes for everything not released yet
python tools/gather_changelog.py --since <tag>     # only what was added since a tag, for a test build (needs git)
python tools/gather_changelog.py --release 0.1.23  # also add them to CHANGELOG.md and delete the files
python tools/gather_changelog.py --check           # check the files' format and closing brackets
```

CI checks every file in this folder through `tests/changelog_test.py`, so a malformed entry fails its pull request;
for a wrong closing bracket the error shows the one to type.
`--release` refuses a version `CHANGELOG.md` already has, and changes nothing when any file is malformed.

The output is a starting point: edit it on the release page as needed. Before publishing, read the release's credited
names against the Credits tab (`runtime/credits.inc`): a line that no longer covers what its person built is worth a
word with them.
