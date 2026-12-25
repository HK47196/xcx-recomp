"""The "What's new" data of an install: the release package carries release-notes.json (tools/gather_changelog.py
writes it at release time, from the changelog fragments); Setup checks it and writes <game folder>/whats-new.json.

The game shows the file once after an update, from the install, so it works offline and under RecompLauncher.
A package without notes for its own version (a test build, a dev checkout, a release with no fragments) leaves no
whats-new.json behind: an older one would describe the wrong version.
"""
import json
import os
from pathlib import Path

SOURCE = 'release-notes.json'    # in the release folder
TARGET = 'whats-new.json'        # in the game folder
def semver(version):
    """The version without its build part: '0.2.1+973c626' -> '0.2.1'; '0.3.0-rc1' stays '0.3.0-rc1', so a release
    candidate's notes never match the final package or the other way round."""
    return version.strip().split('+', 1)[0]


def text_list(value):
    return [v for v in value if isinstance(v, str) and v.strip()] if isinstance(value, list) else []


def clean(notes):
    """The notes with only the known keys and types (changelog/README.md, "Highlights"), or None when unusable."""
    if not isinstance(notes, dict) or not isinstance(notes.get('version'), str):
        return None
    highlights = []
    for h in notes.get('highlights') if isinstance(notes.get('highlights'), list) else []:
        if isinstance(h, dict) and isinstance(h.get('title'), str) and h['title'].strip():
            highlights.append({k: h[k] if isinstance(h.get(k), str) else '' for k in ('title', 'text', 'setting', 'picture')})
    sections = []
    for s in notes.get('sections') if isinstance(notes.get('sections'), list) else []:
        if isinstance(s, dict) and isinstance(s.get('name'), str) and text_list(s.get('lines')):
            sections.append({'name': s['name'], 'lines': text_list(s['lines'])})
    return {'version': notes['version'], 'highlights': highlights, 'sections': sections,
            'contributors': text_list(notes.get('contributors'))}


def write(layout, dest):
    """Write dest/whats-new.json for layout.release, or remove a stale one. Returns 'written', 'none' or 'removed'.
    Never raises for a missing or broken notes file: the notes are a courtesy, not part of the build."""
    target = Path(dest) / TARGET
    notes = None
    source = Path(layout.root) / SOURCE
    if not layout.dev and source.is_file():
        try:
            notes = clean(json.loads(source.read_text(encoding='utf-8-sig')))
        except Exception:   # unreadable, not JSON, nested too deep: no notes, never a failed install
            notes = None
    if notes and semver(notes['version']) and semver(notes['version']) == semver(layout.release):
        tmp = target.with_name(TARGET + '.tmp')
        try:
            tmp.write_text(json.dumps(notes, ensure_ascii=False, indent=1) + '\n', encoding='utf-8')
            os.replace(tmp, target)
            return 'written'
        except (OSError, ValueError):   # ValueError: text that cannot be UTF-8, like a lone surrogate
            tmp.unlink(missing_ok=True)
            # an older version's file must not be left to describe the wrong build
            target.unlink(missing_ok=True)
            raise
    if target.is_file():
        target.unlink()
        return 'removed'
    return 'none'
