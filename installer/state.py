"""xcx-install.json in the install folder: what built it and which steps finished.

    {"format": 1, "release": "...", "complete": "<release>", "lang": "en-US",
     "inputs": {"base": {"name", "size", "sha256"}, "update": {...}},
     "paths": {"base": "<absolute path>", "update": ..., "dlc": [...], "keys": ...},
     "steps": {"<step>": {"key": "<input fingerprint>", "release": "...", "finished": "<UTC time>", "seconds": 12.3,
                          ...the step's own fields}}}

"complete" names the release whose run last finished without error; a run drops it before its first step that changes
the folder (installer/play.py: only such a folder offers Play). A step's key fingerprints everything its output depends on (runner.py), so a step whose recorded key equals the
current one and whose output still checks out is not run again. The file is replaced atomically after each step.
Beside it, xcx-install.done is there only while the folder holds a finished build, so a launcher can tell by the
file alone (recomplauncher.json, prepare.done).
"paths" are the player's files as the last run named them (installer/recent.py, merge_paths), so the next setup
window fills them in. No key value or keys file content is ever stored, only the keys file's path.
"""
import json
import os
from pathlib import Path

NAME = 'xcx-install.json'
DONE = 'xcx-install.done'   # recomplauncher.json's prepare.done names it
FORMAT = 1


class StateError(Exception):
    def __init__(self, id, path):
        super().__init__(id)
        self.id, self.path = id, path


def empty(release):
    return {'format': FORMAT, 'release': release, 'inputs': {}, 'steps': {}}


def load(dest):
    """The state of dest, or None when the folder has none. StateError for an unreadable or newer file."""
    path = Path(dest) / NAME
    if not path.is_file():
        return None
    try:
        data = json.loads(path.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        raise StateError('state.unreadable', path) from None
    if not isinstance(data, dict) or not isinstance(data.get('steps'), dict):
        raise StateError('state.unreadable', path)
    if data.get('format', 0) > FORMAT:
        raise StateError('state.newer_format', path)
    return data


def save(dest, data):
    path = Path(dest) / NAME
    tmp = path.with_name(NAME + '.tmp')
    with open(tmp, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(data, f, indent=1, ensure_ascii=False)
        f.write('\n')
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, path)


def mark_done(dest, release):
    """Write dest's DONE file naming the finished release, or remove it when release is None."""
    path = Path(dest) / DONE
    if release:
        path.write_text(release + '\n', encoding='utf-8', newline='\n')
    else:
        path.unlink(missing_ok=True)
