"""Per-user Linux launchers for an installed game. Setup itself may be a temporary AppImage mount."""
import os
import subprocess
from pathlib import Path

from .events import GAME_EXE


class NoDesktopError(OSError):
    """The user has no usable Desktop folder."""


def desktop_dir():
    try:
        path = subprocess.check_output(['xdg-user-dir', 'DESKTOP'], text=True, timeout=3).rstrip('\n')
    except FileNotFoundError:
        path = str(Path.home() / 'Desktop')
    except subprocess.SubprocessError as e:
        raise NoDesktopError() from e
    folder = Path(path)
    # XDG points a disabled Desktop at the home directory.
    if not folder.is_absolute() or not folder.is_dir() or folder.samefile(Path.home()):
        raise NoDesktopError()
    return folder


def menu_dir():
    data = Path(os.environ.get('XDG_DATA_HOME', ''))
    if not data.is_absolute():
        data = Path.home() / '.local/share'
    folder = data / 'applications'
    folder.mkdir(parents=True, exist_ok=True)
    return folder


def create(dest, desktop, icon):
    game = Path(dest).resolve() / GAME_EXE
    if not game.is_file():
        raise FileNotFoundError(str(game))
    if not os.access(game, os.X_OK):
        raise PermissionError(str(game))
    if any(c in str(game) for c in '\r\n\t'):
        raise ValueError(str(game))

    # Desktop entries forbid '=' in the executable token. Pass the path as a positional parameter
    # to a fixed command, never as shell code. The desktop reader removes string escapes before
    # parsing Exec quotes and percent field codes.
    def quoted(value):
        arg = ''.join('\\' + c if c in '\\"$`' else c for c in value)
        return '"' + arg.replace('\\', '\\\\').replace('%', '%%') + '"'

    command = quoted('exec "$0"')
    cwd = str(game.parent).replace('\\', '\\\\')
    path = (desktop_dir() if desktop else menu_dir()) / 'xcx-recomp.desktop'
    # The AppImage mount goes away when Setup closes. Both launchers can
    # share the installed copy, but never overwrite a file or follow a link.
    image = game.parent / 'xcx.png'
    icon_line = ''
    if icon.is_file():
        data = icon.read_bytes()
        try:
            with image.open('xb') as f:
                f.write(data)
        except FileExistsError:
            if (image.is_symlink() or not image.is_file() or image.stat().st_size != len(data)
                    or image.read_bytes() != data):
                raise
        icon_line = f'Icon={cwd}/xcx.png\n'
    entry = ('[Desktop Entry]\nType=Application\nName=XCX Recomp\n'
             f'{icon_line}Exec=/bin/sh -c {command} {quoted(str(game))}\nPath={cwd}\nTerminal=false\nCategories=Game;\n')
    # Never follow a shortcut symlink or replace an existing entry, even one from another install.
    with path.open('x', encoding='utf-8') as f:
        f.write(entry)
        f.flush()
        if desktop:
            os.fchmod(f.fileno(), 0o755)
    return path
