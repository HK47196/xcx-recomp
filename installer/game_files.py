"""--game: one path (a game file or a folder) instead of --base, --update and --dlc.

A folder holding exefs/ and the RomFS of the updated game is an extracted game (installer/extracted.py) instead, and a
.nup (installer/nup.py) is read as one: it holds the update and any add-on content itself and needs no keys.

A launcher or a script that holds the player's game folder passes it as is. Each .nsp, .xci, .nsz and .xcz in the folder is opened
with the keys and sorted by what is in it, never by its name: a Program NCA that is a BKTR patch is the update, any
other Program NCA is the base game, and a package with only Meta NCAs is add-on content. A file given with --base,
--update or --dlc wins over what --game finds. Several files of one kind: the first by name.
"""
import shutil
from pathlib import Path

from .layout import APP_ID
from .runner import InstallError
from . import extracted, nsz, nup
from .steps import container_entries, load_keys, nca_inventory
from package_select import is_bktr   # on sys.path since steps.py imported the tools

CONTAINERS = ('.nsp', '.xci', '.nsz', '.xcz')
PROGRAM, META = 0, 1   # NCA content types


def kind_of(path, keys):
    """'base', 'update' or 'dlc' for the game file at path, None for a file that is none of them or cannot be read."""
    try:
        with path.open('rb') as f:
            _, entries = container_entries(f, path.stat().st_size)
            records = nca_inventory(f, nsz.nca_entries(f, entries), keys)
    except (ValueError, OSError):
        return None
    programs = [header for record, header in records if record['content_type'] == PROGRAM]
    if any(not is_bktr(header) for header in programs):
        return 'base'
    if programs:
        return 'update'
    if any(record['content_type'] == META for record, _ in records):
        return 'dlc'
    return None


def candidates(game):
    if game.is_file():
        return [game]
    return sorted(p for p in game.iterdir() if p.is_file() and p.suffix.lower() in CONTAINERS)


def from_nup(path, temp):
    """options.extracted for a .nup: its ExeFS written to <temp>/nup/exefs (the version check and the extraction read
    a folder), its RomFS and add-on content read in place."""
    try:
        found = nup.game(path, APP_ID)
        exefs = Path(temp) / 'nup' / 'exefs'
        if exefs.exists():
            shutil.rmtree(exefs)
        nup.write_tree(found['exefs'], exefs)
    except nup.NupError as e:
        raise InstallError('check.input_damaged', input='game', path=str(path), detail=str(e)) from None
    files = sorted(found['romfs'].items(), key=lambda e: e[0].encode())
    return {'exefs': exefs, 'loose': Path(path), 'files': files, 'nup': Path(path), 'aoc': found['aoc']}


def resolve(options, temp=None):
    """Fill options.base, .update and .dlc from options.game where they are not given. InstallError when a file or
    the keys are missing or unreadable, or the folder holds no base game or no update. A .nup needs temp, where its
    ExeFS is written."""
    game = Path(options.game)
    if not game.exists():
        raise InstallError('check.input_missing', input='game', path=str(game))
    if nup.is_nup(game) and not options.base:
        # A .nup: the base game, its update and add-on content in one unencrypted file, no keys needed. An --update
        # file is not used (its update is merged into an NSP base game, and the .nup holds its own); add-on content
        # given with --dlc still is, with the keys
        options.extracted = from_nup(game, temp)
        options.update = None
        return
    found_extracted = extracted.find(game)
    if found_extracted and not (options.base or options.update):
        # An extracted game (installer/extracted.py): no base or update file and no keys needed; add-on content
        # still comes from --dlc
        options.extracted = found_extracted
        return
    if not options.keys or not Path(options.keys).is_file():
        raise InstallError('check.inputs_needed')
    try:
        keys = load_keys(Path(options.keys))
    except (ValueError, OSError, UnicodeDecodeError):
        raise InstallError('check.keys_unreadable') from None
    found = {'base': [], 'update': [], 'dlc': []}
    for path in candidates(game):
        kind = kind_of(path, keys)
        if kind:
            found[kind].append(path)
    if not options.base:
        if not found['base']:
            raise InstallError('check.game_no_base', path=str(game))
        options.base = found['base'][0]
    if not options.update:
        if not found['update']:
            raise InstallError('check.game_no_update', path=str(game))
        options.update = found['update'][0]
    if not options.dlc:
        options.dlc = found['dlc']
