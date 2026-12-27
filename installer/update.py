"""Updating from the game (issue #627, docs/installer.md "Updating from the game"): what a newer Setup does when the
game downloaded it and quit. The game unpacks the new release into <game>/update/setup-<version>/ and runs its CLI
against the install folder, so where the player's own Setup lives does not matter.

    --apply-update --dest GAME [--wait-pid PID] [--relaunch] [--progress-lines]
        Update mode in place (runner.py): waits for the game to end, backs up profile/, runs the steps with no game
        files (the extraction's record is enough while the expected hashes stay the same) and, when they are needed,
        stops in the check step before any step changes the folder.
    --stage DIR --dest GAME [--watch-pid PID] [--jobs N] [--progress-lines]
        Builds this release into DIR while the game may still run: at the lowest priority, against the installed
        romfs/, exefs/, aoc/, mods/ and profile/ through links (never a copy; the build bakes their real paths into the
        exe), and with nothing changed in GAME outside GAME/update/. DIR must be on GAME's disk; GAME/update/staged is
        the usual place. A staging run that stopped resumes where it stopped, as any Setup run does. It stops (exit 5,
        canceled) when GAME/update/stage.stop appears or process PID ends (StageWatch); --jobs N caps the lift's and
        the compile's parallel jobs (the game passes it while the player plays).
    --apply-staged DIR --dest GAME [--wait-pid PID] [--relaunch]
        Swaps the staged build in by renames (seconds): each top-level entry the staged build made replaces GAME's,
        whose old one goes to GAME/update/previous/ (one build back; manifest.json lists the names).
    --rollback --dest GAME [--wait-pid PID] [--relaunch]
        Swaps GAME/update/previous/ back in the same way; the build it replaces becomes previous/, so a second
        rollback undoes the first.

Every action refuses under RecompLauncher (RECOMPLAUNCHER set: the launcher updates its games itself; exit 2, nothing
written). Otherwise each writes GAME/update/result.json: {"ok", "action", "from", "to", "error" (a message id of
installer/text/en.json, or ""), "params" (the message's parameters, when it has any), "intact" (the build that was
there is still in place), "exit", "finished"}. Builds also write the launcher's progress lines (events.py) to
GAME/update/progress.txt. --apply-update, --apply-staged and --rollback first wait for the game to close, then back up
profile/ to GAME/update/save-backups/<old version>-<UTC stamp>/ and keep the newest three.

Swaps are journaled (GAME/update/swap.json: each rename written down before it is made): a swap cut short by a crash,
a power loss or a cancel is undone by the next run of an action that waits for the game, or finished when only the
previous/ folder was left to store. One helper runs per install at a time: GAME/update/helper.lock is locked by the
operating system for the helper's life, so a helper that died leaves no lock behind. A rerun of the same release on an
unchanged profile makes no new save backup. --relaunch never starts the game after a refusal (exit 2).

Exit codes: 0 done, 2 refused (RecompLauncher, the game still running, another helper running), 3 needs the game files
(run Setup by hand), 4 failed (the build that was there is intact unless result.json says otherwise), 5 cancelled.
"""
import json
import os
import re
import shutil
import signal
import stat
import subprocess
import sys
import threading
import time
from pathlib import Path

from . import ini
from . import play as plays
from . import state as statefile
from .events import GAME_EXE
from .runner import now_utc
from .shaders import CHOICES
from .whats_new import TARGET as WHATS_NEW

OK, REFUSED, NEEDS_GAME, FAILED, CANCELLED = 0, 2, 3, 4, 5
FOLDER = 'update'              # GAME/update: the game's downloads and state (runtime) and everything below
BACKUPS = 'save-backups'
KEEP_BACKUPS = 3
PREVIOUS = 'previous'
MANIFEST = 'manifest.json'
STAGE_MARK = 'xcx-stage.json'  # in a staging folder: which install it builds for and, once done, the release
WAIT_PID_SECONDS = 600        # --wait-pid: a game may take minutes to close (caches written out on a slow disk)
WAIT_SECONDS = 60              # then for the folder's exe to be released
JOURNAL = 'swap.json'          # GAME/update/swap.json: the renames of a swap in progress (Action.swap, recover)
LOCK = 'helper.lock'           # GAME/update/helper.lock: one helper at a time per install (take_lock)
STOP = 'stage.stop'            # GAME/update/stage.stop: the game asks a --stage run to stop (StageWatch); the game removes it
WATCH_SECONDS = 0.5            # StageWatch: how often it looks
LOCK_WAIT_SECONDS = 60         # the actions that wait for the game also wait this long for another helper's lock
# The install's inputs a staged build reads in place; never copied, never swapped
LINKED = ('romfs', 'exefs', 'aoc', 'mods', 'profile')
# Staging folder entries that are not the build: they stay in GAME as they are (compared without case: Windows)
NOT_SWAPPED = {'xcx.ini', STAGE_MARK, '.setup-temp', 'logs', FOLDER, statefile.NAME, statefile.DONE, *LINKED}
NEEDS_GAME_IDS = {'check.inputs_needed', 'check.input_missing'}


def main(args, layout, dest):
    """The action args name; its exit code."""
    if args.apply_update:
        return Action('apply-update', layout, dest).run(lambda a: a.apply_update(args), args)
    if args.stage:
        return Action('stage', layout, dest).run(lambda a: a.stage(args), args)
    if args.apply_staged:
        return Action('apply-staged', layout, dest).run(lambda a: a.apply_staged(args), args)
    return Action('rollback', layout, dest).run(lambda a: a.rollback(args), args)


class Stop(Exception):
    """Ends an action with an exit code and a message id; intact: the build that was there is still in place."""

    def __init__(self, code, id='', intact=True, params=None, **more):
        super().__init__(id)
        self.code, self.id, self.intact, self.params = code, id, intact, {**(params or {}), **more}


class Action:
    def __init__(self, name, layout, dest):
        self.name, self.layout, self.dest = name, layout, Path(dest)
        self.folder = self.dest / FOLDER
        self.release_from = self.release_to = ''
        self.lock = None
        self.waited = False   # the game was waited for: a relaunch cannot start a second one

    def run(self, body, args):
        intact, error, params = True, '', {}
        before = build_identity(self.dest)
        try:
            try:
                if launcher():
                    raise Stop(REFUSED, 'update.launcher')
                self.folder.mkdir(parents=True, exist_ok=True)
                self.lock = take_lock(self.folder / LOCK)
                # An action the game starts as it quits may meet its own background build (--stage) still ending:
                # that one stops when the game asks or ends (StageWatch), so the lock is waited for while the game
                # still closes (up to WAIT_PID_SECONDS) and LOCK_WAIT_SECONDS after
                start = time.monotonic()
                end = start + (LOCK_WAIT_SECONDS if self.name != 'stage' else 0)
                game = getattr(args, 'wait_pid', None) if self.name != 'stage' else None
                while self.lock is None and (time.monotonic() < end or game and pid_alive(game)
                                             and time.monotonic() < start + WAIT_PID_SECONDS):
                    if game and pid_alive(game):
                        end = time.monotonic() + LOCK_WAIT_SECONDS
                    time.sleep(0.25)
                    self.lock = take_lock(self.folder / LOCK)
                if self.lock is None:
                    raise Stop(REFUSED, 'update.busy')
                if self.name == 'stage':
                    # Staging runs beside the game: a swap cut short among its renames is undone by the next action
                    # that waits for the game first, never under a running one
                    journal = self.folder / JOURNAL
                    if exists(journal) and (read_json(journal) or {}).get('phase') != 'commit':
                        raise Stop(REFUSED, 'update.swap_pending')
                else:
                    # Before anything else, so no check's quick refusal relaunches the game while the old one still
                    # closes
                    self.wait_for_game(getattr(args, 'wait_pid', None))
                    self.waited = True
                    before = build_identity(self.dest)
                self.recover()
                body(self)
                code = OK
            except Stop as e:
                code, error, intact, params = e.code, e.id, e.intact, e.params
            except KeyboardInterrupt:
                code, error = CANCELLED, 'update.cancelled'
                intact = build_identity(self.dest) == before and not exists(self.folder / JOURNAL)
            except statefile.StateError as e:
                code, error, params = FAILED, e.id, {'path': str(e.path)}
                intact = build_identity(self.dest) == before and not exists(self.folder / JOURNAL)
            except Exception as e:   # a file system refusing something (a link, a copy, a rename): no traceback
                code, error, params = FAILED, 'internal', {'exception': type(e).__name__, 'detail': str(e)}
                intact = build_identity(self.dest) == before and not exists(self.folder / JOURNAL)
            if error:
                say(f'{self.name}: {error} {params}' if params else f'{self.name}: {error}')
            # Nothing written under the launcher (the exit code says it), nor when another helper holds the lock: the
            # result file is that helper's
            if error not in ('update.launcher', 'update.busy'):
                self.result(code, error, intact, params)
        finally:   # also when something no handler above catches ends the process
            if self.lock is not None:
                release_lock(self.lock)
                self.lock = None
        # Relaunch only into a build that is whole, and never while the game (or another helper) still runs: not after
        # a refusal, nor after a cancel that came before the wait was over
        if getattr(args, 'relaunch', False) and self.waited and code != REFUSED and (code == OK or intact):
            relaunch(self.dest)
        return code

    def result(self, code, error, intact, params=None):
        data = {'ok': code == OK, 'action': self.name, 'from': self.release_from, 'to': self.release_to,
                'error': error, 'intact': intact, 'exit': code, 'finished': now_utc()}
        if params:
            data['params'] = {k: str(v) for k, v in params.items()}
        try:
            self.folder.mkdir(parents=True, exist_ok=True)
            write_json(self.folder / 'result.json', data)
        except OSError as e:   # the folder is not writable: the exit code still tells
            say(f'cannot write {self.folder / "result.json"}: {e}')

    # ---- the actions

    def apply_update(self, args):
        state = self.installed()
        self.release_to = self.layout.release
        before = build_identity(self.dest)
        self.backup()
        options(args, state)
        result, rep = self.build(args, self.dest)
        if result == 'ok':
            # A build kept by an earlier swap is no longer one back, and a staging made from the build that was here
            # would swap an older one in; the update itself is done either way
            staged = self.folder / 'staged'
            mark = read_json(staged / STAGE_MARK)
            drop = [self.folder / PREVIOUS] + ([staged] if mark and same_path(mark.get('dest', ''), self.dest) else [])
            for path in drop:
                try:
                    remove_tree(path)
                except OSError as e:
                    say(f'cannot remove {path}: {e}')
            return
        raise Stop(build_exit(result, rep), build_error(result, rep), intact=build_identity(self.dest) == before,
                   params=build_params(rep))

    def stage(self, args):
        watch = StageWatch(self.folder / STOP, getattr(args, 'watch_pid', None))
        taken = False
        try:
            self.stage_body(args)
        except KeyboardInterrupt:
            taken = True
            raise
        except Stop as e:   # the build's runner took the interrupt and reported the run as canceled
            taken = e.code == CANCELLED
            raise
        finally:
            # a stop that came as the run ended by itself: its interrupt is taken here, so it can't land in the
            # result handling of Action.run, and the run ends as canceled (a finished build's mark still counts)
            if watch.close() and not taken:
                from .steps import await_stop
                await_stop()

    def stage_body(self, args):
        state = self.installed()
        self.release_to = self.layout.release
        where = Path(args.stage).absolute()
        if is_inside(self.dest, where) or any(is_inside(where, self.dest / n) for n in LINKED) \
                or (is_inside(where, self.folder) and not same_path(where, self.folder / 'staged')):
            # GAME itself or above it, the inputs, or the helper's own folders (previous/, the save backups, the
            # downloaded releases); GAME/update/staged is the one place inside update/
            raise Stop(FAILED, 'update.stage_not_empty', path=str(where))
        if not same_disk(existing_parent(where), self.dest):   # checked before the folder is made
            raise Stop(FAILED, 'update.stage_other_disk', path=str(where))
        made = not exists(where)
        where.mkdir(parents=True, exist_ok=True)
        mark = read_json(where / STAGE_MARK)
        if mark is not None and not same_path(mark.get('dest', ''), self.dest):
            raise Stop(FAILED, 'update.stage_not_empty', path=str(where))
        if mark is not None and (not mark.get('prepared') or not (where / statefile.NAME).is_file()):
            # this helper's own folder, whose preparation was cut short (or whose record went with a swap that did
            # not finish removing it): made again from the start, its mark removed last, so a stop in the middle of
            # this still leaves a folder the next --stage knows as its own
            for entry in where.iterdir():
                if entry.name != STAGE_MARK:
                    remove_tree(entry)
            remove_tree(where / STAGE_MARK)
            mark = None
        if mark is None:
            if any(where.iterdir()):
                raise Stop(FAILED, 'update.stage_not_empty', path=str(where))
            if not links_work(self.dest / 'exefs', where):
                if made:
                    where.rmdir()
                raise Stop(FAILED, 'update.stage_no_links', path=str(where))
            self.prepare_stage(where, state)
        else:
            mark.pop('staged', None)   # built again (another release, or a resume)
            write_json(where / STAGE_MARK, mark)
        lower_priority(getattr(args, 'watch_pid', None))
        options(args, statefile.load(where))
        mark = read_json(where / STAGE_MARK) or {}
        mark.setdefault('shaders', args.prepare_shaders)   # the player's choice, given back at the swap
        write_json(where / STAGE_MARK, mark)
        if args.prepare_shaders == 'now':
            # the game may be running: its shaders are prepared at its next start instead (Prepare, "background")
            args.prepare_shaders = 'background'
        # A shader_cache path in xcx.ini could point outside the staging folder: the staged build prepares into its own
        env = {'XCX_SHADER_CACHE': ''}
        from . import steps
        steps.MAX_JOBS = getattr(args, 'jobs', None) or 0   # the game's limit while the player plays (steps.job_args)
        steps.FREE_MEMORY = True   # the game runs beside it, at the title screen too (steps.memory_args)
        try:
            result, rep = self.build(args, where, env=env)
        finally:
            steps.MAX_JOBS = 0
            steps.FREE_MEMORY = False
        if result != 'ok':
            raise Stop(build_exit(result, rep), build_error(result, rep), params=build_params(rep))
        mark = read_json(where / STAGE_MARK) or {}
        mark.update(staged=self.layout.release, finished=now_utc())
        write_json(where / STAGE_MARK, mark)

    def prepare_stage(self, where, state):
        """A new staging folder: links to the inputs, the install's record and xcx.ini, and the downloaded libraries
        (so Dlss and Ffx find them in place instead of fetching them again, and Fsr3 sees a library the player put
        there). The mark comes first, so a folder whose preparation was cut short is known as this helper's; 'prepared'
        comes last."""
        from .fsr4up import FSR4UP_SO
        from .layout import FSR3_SO
        from .steps import DLSS_DLL, FFX_PINS
        mark = {'dest': str(self.dest), 'from': state.get('release', '')}
        write_json(where / STAGE_MARK, mark)
        (self.dest / 'profile').mkdir(exist_ok=True)   # the build bakes its real path into the exe
        for name in LINKED:
            if (self.dest / name).is_dir():
                make_link(self.dest / name, where / name)
        staged = dict(state)
        staged.pop('complete', None)
        statefile.save(where, staged)
        for name in (DLSS_DLL, *FFX_PINS, FSR4UP_SO, FSR3_SO, 'xcx.ini'):
            if (self.dest / name).is_file():
                shutil.copy2(self.dest / name, where / name)
        if (self.dest / 'licenses').is_dir():
            shutil.copytree(self.dest / 'licenses', where / 'licenses')
        write_json(where / STAGE_MARK, {**mark, 'prepared': True})

    def apply_staged(self, args):
        from .cli import auto_language
        state = self.installed()
        where = Path(args.apply_staged).absolute()
        mark = read_json(where / STAGE_MARK)
        try:
            staged = statefile.load(where) if mark else None
        except statefile.StateError:
            staged = None
        # A staging the swap can't use: not finished, made from another build than the install holds now (one
        # updated or repaired since) or from other game files, or on another disk. The game asked for this release
        # as it closed, so it is installed the long way instead, in place (apply_update, which also drops the staging)
        why = ''
        if not mark or not same_path(mark.get('dest', ''), self.dest) or not mark.get('staged') \
                or not staged or staged.get('complete') != mark['staged'] or not (where / GAME_EXE).is_file():
            why = 'update.stage_not_staged'
        elif mark.get('from') != state.get('release', '') or not same_inputs(staged, state):
            why = 'update.stage_stale'
        elif not same_disk(where, self.dest):
            why = 'update.stage_other_disk'
        if why:
            say(f'apply-staged: {why}; updating in place instead')
            return self.apply_update(args)
        self.release_to = mark['staged']
        self.backup()
        language = auto_language(self.dest, staged)   # as xcx.ini has it now: the game may have changed it meanwhile
        # the shader choice the player made, not the "background" the staging used (Prepare's record)
        if mark.get('shaders') in CHOICES and isinstance(staged['steps'].get('prepare'), dict):
            staged['steps']['prepare']['shaders'] = mark['shaders']
        if 'lang' in staged:
            staged['lang'] = language
        statefile.save(where, staged)
        # what's-new notes go to previous/ with the build they describe also when the new release has none
        names = sorted({WHATS_NEW} | {p.name for p in where.iterdir() if not is_link(p) and swappable(p.name)})
        names.append(statefile.NAME)   # last: the folder's record names the build it holds
        self.swap(names, where, {'release': state.get('release', ''), 'replaced_by': mark['staged']})
        try:
            ini.write(self.dest, language, self.layout.ini_example)
        except OSError as e:
            say(f'xcx.ini not updated: {e}')
        remove_stage(where)

    def rollback(self, args):
        state = self.installed()
        previous = self.folder / PREVIOUS
        manifest = read_json(previous / MANIFEST)
        names = manifest.get('names') if manifest else None
        # Our own file, but a damaged or edited one must never move the player's folders: plain names of build
        # entries only, the record last, and an exe to come back to
        if not isinstance(names, list) or not names or names[-1] != statefile.NAME \
                or not all(isinstance(n, str) and swappable(n) for n in names[:-1]) \
                or not (previous / statefile.NAME).is_file() or not (previous / GAME_EXE).is_file():
            raise Stop(FAILED, 'update.no_previous')
        self.release_to = manifest.get('release', '')
        try:
            kept = statefile.load(previous)
        except statefile.StateError:
            kept = None
        # made for the game files the install holds now, and kept by the swap that brought the build here now
        if not kept or not same_inputs(kept, state) or manifest.get('replaced_by') != state.get('release', ''):
            raise Stop(FAILED, 'update.previous_stale')
        self.backup()
        self.swap(names, previous,
                  {'release': manifest.get('replaced_by', ''), 'replaced_by': manifest.get('release', '')})

    # ---- helpers

    def installed(self):
        """The install folder's record; Stop when there is none to update."""
        try:
            state = statefile.load(self.dest)
        except statefile.StateError as e:
            raise Stop(NEEDS_GAME, e.id, path=str(e.path)) from None
        if state is None:
            raise Stop(NEEDS_GAME, 'update.not_installed', path=str(self.dest))
        self.release_from = state.get('release', '')
        return state

    def wait_for_game(self, pid):
        """Wait for the game process (--wait-pid, up to WAIT_PID_SECONDS), then for the folder's game to be closed (up
        to WAIT_SECONDS more); Stop when it is not. A game the player starts after this wait is not looked for again:
        accepted, since the game runs the helper as it quits and the swap takes seconds; an in-place build stops at
        Compile, which refuses an exe in use (exit 2)."""
        from .steps import game_running
        if pid and pid_alive(pid):
            say(f'{self.name}: waiting for process {pid} to end')
            if not wait_pid(pid, WAIT_PID_SECONDS):
                raise Stop(REFUSED, 'update.game_running')
        end = time.monotonic() + WAIT_SECONDS
        told = False
        while game_running(self.dest / GAME_EXE):   # Windows releases the exe a moment after the process ends
            if not told:
                say(f'{self.name}: waiting for {self.dest / GAME_EXE} to close')
                told = True
            if time.monotonic() >= end:
                raise Stop(REFUSED, 'update.game_running')
            time.sleep(0.5)

    def backup(self):
        try:
            return backup_profile(self.dest, self.release_from)
        except OSError as e:
            raise Stop(FAILED, 'update.backup_failed', path=str(self.dest / 'profile'), detail=str(e)) from None

    def build(self, args, where, env=None):
        from . import cli
        args.dest = where
        with open(self.folder / 'progress.txt', 'w', encoding='utf-8', newline='\n') as progress:
            return cli.build(args, self.layout, where, also=progress, env=env)

    # ---- the swap and its journal

    def swap(self, names, source, manifest):
        """Each name: GAME's entry goes to a new previous folder, source's comes into GAME; all renames, each written
        to the journal (update/swap.json) before it is made, so a swap cut short (a crash, a power loss, a cancel)
        is undone by the next run (recover). A failure or cancel undoes the renames made so far at once. Then the
        new previous folder replaces the old one; a failure there leaves the new build in place and the journal in
        its commit phase, which the next run finishes."""
        part = self.folder / (PREVIOUS + '.part')
        if exists(part):   # no journal names it (recover ran first): set it aside rather than delete what it holds
            set_aside(part)
        journal = {'phase': 'renames', 'dest': str(self.dest), 'source': str(source),
                   'record': file_hash(self.dest / statefile.NAME), 'moves': [],
                   'manifest': {'names': names, **manifest}}
        try:
            self.write_journal(journal)
            statefile.mark_done(self.dest, None)   # no finished build while its files move
            part.mkdir(parents=True)
            for name in names:
                for src, dst in ((self.dest / name, part / name), (source / name, self.dest / name)):
                    if exists(src):
                        journal['moves'].append([str(src), str(dst)])
                        self.write_journal(journal)
                        rename(src, dst)
            # still part of the renames phase: a failure here undoes them too, rather than leaving a swap the
            # journal calls unfinished for the next run to undo later
            write_json(part / MANIFEST, {**journal['manifest'], 'swapped': now_utc()})
            journal['phase'] = 'commit'
            self.write_journal(journal)
        except (OSError, KeyboardInterrupt) as e:
            failed = self.undo(journal)
            if isinstance(e, KeyboardInterrupt):
                raise Stop(CANCELLED, 'update.cancelled', intact=not failed) from None
            raise Stop(FAILED, 'update.swap_stuck' if failed else 'update.swap_failed', intact=not failed,
                       detail=str(e)) from None
        try:
            self.commit(journal)
        except (OSError, KeyboardInterrupt) as e:   # the new build is in place; previous/ is finished by the next run
            say(f'previous build not stored yet ({type(e).__name__} {e}); the next run finishes it')

    def write_journal(self, journal):
        write_json(self.folder / JOURNAL, journal)

    def undo(self, journal):
        """Move back every rename of the journal that was made, newest first; tries them all. Returns those that
        failed (then the journal stays, so the next run tries again)."""
        failed = []
        for src, dst in reversed(journal['moves']):
            src, dst = Path(src), Path(dst)
            if exists(dst) and not exists(src):   # made (a rename is all or nothing)
                try:
                    rename(dst, src)
                except OSError as e:
                    say(f'cannot move {dst} back to {src}: {e}')
                    failed.append(str(dst))
        if failed:
            return failed
        part = self.folder / (PREVIOUS + '.part')
        try:
            if exists(part / MANIFEST):
                (part / MANIFEST).unlink()
            if exists(part) and not any(part.iterdir()):
                part.rmdir()
        except OSError as e:
            say(f'cannot remove {part}: {e}')
        (self.folder / JOURNAL).unlink(missing_ok=True)
        self.mark_done()
        return failed

    def mark_done(self):
        """After a swap or its undo, which run no step: the DONE file as the folder's record has it."""
        try:
            state = statefile.load(self.dest)
            statefile.mark_done(self.dest, state and state.get('complete'))
        except (OSError, statefile.StateError) as e:   # the build is in place; a launcher builds it again
            say(f'{statefile.DONE} not written: {e}')

    def commit(self, journal):
        """The new previous folder (journal's part) replaces the old one; safe to repeat after a crash. The journal goes
        as soon as previous/ is in place; the old one is then removed as far as it can be (set aside when it cannot)."""
        self.mark_done()   # the renames are done: the build in place is whole, whether or not previous/ can be stored
        part, previous = self.folder / (PREVIOUS + '.part'), self.folder / PREVIOUS
        old = self.folder / (PREVIOUS + '.old')
        if exists(part):
            until = time.monotonic() + COMMIT_RETRY_SECONDS
            if exists(previous):
                if exists(old):
                    set_aside(old)
                commit_rename(previous, old, until)
            commit_rename(part, previous, until)
        (self.folder / JOURNAL).unlink(missing_ok=True)
        for leftover in [old, *self.folder.glob(PREVIOUS + '.orphan-*')]:
            try:
                remove_tree(leftover)
            except OSError as e:
                say(f'cannot remove {leftover}: {e}')

    def recover(self):
        """A swap the last run left unfinished: undone when it stopped among the renames, finished when it stopped
        after them. Stop when something cannot be moved back (the next run tries again)."""
        path = self.folder / JOURNAL
        journal = read_json(path)
        if journal is not None and journal.get('phase') == 'commit':
            say(f'{self.name}: an unfinished swap found; storing its previous build')
            try:
                self.commit(journal)
            except OSError as e:   # the build in place is whole either way
                say(f'previous build not stored yet ({e}); the next run tries again')
            return
        if journal is None:
            if exists(path):
                raise Stop(FAILED, 'update.journal_unreadable', intact=False, path=str(path))
            return
        moves, source = journal.get('moves'), Path(str(journal.get('source', '')))
        part = self.folder / (PREVIOUS + '.part')

        def ours(move):   # one of the swap's two kinds of rename: GAME's entry to the part, the source's into GAME
            if not (isinstance(move, list) and len(move) == 2 and all(isinstance(p, str) for p in move)):
                return False
            (src, dst) = move
            return (is_inside(src, self.dest) and is_inside(dst, part)) or \
                (is_inside(src, source) and is_inside(dst, self.dest))

        # Paths from the file are followed only when they are this install's: a folder moved since, or a damaged
        # file, would rename things elsewhere
        if not same_path(journal.get('dest', ''), self.dest) or not isinstance(moves, list) \
                or not all(ours(m) for m in moves):
            raise Stop(FAILED, 'update.journal_unreadable', intact=False, path=str(path))
        record = file_hash(self.dest / statefile.NAME)
        if record is not None and record != journal.get('record'):
            # The install's record is not the one the swap started from: the folder holds a whole build, and undoing
            # would take it apart. When the swap's last rename brought that record in, only storing the previous
            # build was left: finished here. Otherwise Setup rebuilt the folder by hand since: the journal is dropped
            # (what the swap set aside stays in previous.part until the next swap sets it aside).
            last = moves[-1] if moves else None
            came_in = last == [str(source / statefile.NAME), str(self.dest / statefile.NAME)] \
                and not exists(source / statefile.NAME) and isinstance(journal.get('manifest'), dict)
            if came_in and exists(part):
                say(f'{self.name}: a swap cut short after its last rename found; storing its previous build')
                write_json(part / MANIFEST, {**journal['manifest'], 'swapped': now_utc()})
                try:
                    self.commit(journal)
                except OSError as e:
                    say(f'previous build not stored yet ({e}); the next run tries again')
                    self.write_journal({**journal, 'phase': 'commit'})
                return
            say(f'{self.name}: the folder was rebuilt since a swap was cut short; its journal is dropped')
            path.unlink(missing_ok=True)
            return
        say(f'{self.name}: an unfinished swap found; undoing it')
        failed = self.undo(journal)
        if failed:
            raise Stop(FAILED, 'update.swap_stuck', intact=False, detail='cannot move back: ' + ', '.join(failed))


def rename(src, dst):
    """The renames of a swap (one place, so the tests can fail one)."""
    os.replace(src, dst)


# How long the commit's renames of the previous folder are tried again, both together. Right after the game closed,
# Windows can still hold a file just moved into previous.part for a moment (an antivirus scanning it, the closing
# game's last handles), and a folder holding an open file cannot be renamed; seconds later it can. A rename still
# refused then is left to the next Setup run, and until it ran the game does not offer going back.
COMMIT_RETRY_SECONDS = 10


def commit_rename(src, dst, until):
    """rename, tried again until time.monotonic() reaches until while the system refuses it (PermissionError: Windows'
    sharing violation and access denied). Other errors do not pass by waiting and are raised at once."""
    while True:
        try:
            return rename(src, dst)
        except PermissionError:
            if time.monotonic() >= until:
                raise
            time.sleep(0.25)


def say(text):
    print(text, file=sys.stderr, flush=True)


def launcher():
    """RecompLauncher's rule: nothing it installs updates itself."""
    return bool(os.environ.get('RECOMPLAUNCHER'))


def options(args, state):
    """The build options of the folder's last run (an update keeps what the player chose in the window), plus any
    the command line adds. Never game files."""
    steps = (state or {}).get('steps', {})
    ran = ('installed', 'skipped', 'failed', 'kept')   # fields a run with the option on records (Dlss, Ffx)
    args.dlss = bool(getattr(args, 'dlss', False) or any(k in (steps.get('dlss') or {}) for k in ran))
    args.fsr4 = bool(getattr(args, 'fsr4', False) or any(k in (steps.get('ffx') or {}) for k in ran))
    shaders = (steps.get('prepare') or {}).get('shaders')
    args.prepare_shaders = shaders if shaders in CHOICES else 'now'
    args.lang = 'auto'
    args.game = args.base = args.update = args.keys = args.dlss_file = None
    args.dlc = None


def build_exit(result, rep):
    if result == 'cancelled':
        return CANCELLED
    if any(i in NEEDS_GAME_IDS for i in rep.error_ids):
        return NEEDS_GAME
    if 'compile.exe_in_use' in rep.error_ids:
        return REFUSED
    return FAILED


def build_error(result, rep):
    if result == 'cancelled':
        return 'update.cancelled'
    return rep.error_ids[0] if rep.error_ids else 'internal'


def build_params(rep):
    """The parameters of the build's first error, for result.json."""
    return dict(rep.errors[0][1] or {}) if rep.errors else {}


def build_identity(dest):
    """What a failed run must not have changed for the build in dest to count as intact: the exe, and the cheat
    status Lift writes for it (build-cache/cheats.status, read by that exe; Lift runs before Compile)."""
    out = []
    for path in (Path(dest) / GAME_EXE, Path(dest) / 'build-cache' / 'cheats.status'):
        try:
            st = path.stat()
            out.append((st.st_size, st.st_mtime_ns))
        except OSError:
            out.append(None)
    return tuple(out)


def swappable(name):
    """A top-level entry of a build that a swap moves: one plain name, not the player's (NOT_SWAPPED, compared
    without case), not a merge folder of the mods step, not a temporary file of an atomic write."""
    return Path(name).name == name and name not in ('', '.', '..') \
        and name.lower() not in {n.lower() for n in NOT_SWAPPED} \
        and not name.lower().startswith('update-merge-') and not name.lower().endswith('.tmp')


def file_hash(path):
    """SHA-256 of a file's contents, None when it cannot be read."""
    import hashlib
    try:
        with open(path, 'rb') as f:
            return hashlib.file_digest(f, 'sha256').hexdigest()
    except OSError:
        return None


STAMP = re.compile(r'(\d{8}T\d{6}Z)(?:-(\d+))?$')


def profile_fingerprint(src):
    """Names and contents of every file under src: unchanged means a new backup would copy the same files. Contents,
    not sizes and times: a save rewritten within one clock tick at the same size keeps its time, and the game rewrites
    some files with the same bytes at every start. A profile is tens of MB, read once more than the copy reads it."""
    import hashlib
    h = hashlib.sha256()
    for dirpath, dirnames, filenames in os.walk(src, followlinks=True):   # as the copy follows them
        dirnames.sort()
        for name in sorted(filenames):
            p = Path(dirpath) / name
            digest = file_hash(p)
            if digest is not None:
                h.update(f'{p.relative_to(src).as_posix()}\0{digest}\n'.encode('utf-8'))
    return h.hexdigest()


def backup_profile(dest, version):
    """Copy dest/profile to dest/update/save-backups/<version>-<UTC stamp>/ (through a .part name) and keep the newest
    KEEP_BACKUPS. A run of the same release whose profile has not changed since the newest backup makes none (so
    failing retries never push the backup from before the update out). Returns the backup's path (the newest one when
    none was made), or None without a profile."""
    src = Path(dest) / 'profile'
    if not src.is_dir():
        return None
    root = Path(dest) / FOLDER / BACKUPS
    root.mkdir(parents=True, exist_ok=True)
    for stale in root.glob('*.part'):
        remove_tree(stale)
    tag = re.sub(r"[^0-9A-Za-z._+-]", "_", version or "") or "unknown"

    def order(p):
        m = STAMP.search(p.name)
        return (m.group(1), int(m.group(2) or 1)) if m else ('', 0)

    def kept():
        return sorted((p for p in root.iterdir() if p.is_dir() and STAMP.search(p.name)), key=order)

    fingerprint = profile_fingerprint(src)
    have = kept()
    newest = (read_json(have[-1].with_name(have[-1].name + '.json')) or {}) if have else {}
    if newest.get('release') == (version or '') and newest.get('fingerprint') == fingerprint:
        return have[-1]
    stamp = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
    base = f'{tag}-{stamp}'
    # Number past the highest backup kept from this second (pruning takes the lowest first): reusing the name of one
    # already pruned would sort the new backup as the oldest, and the pruning below would delete it at once.
    n = max((order(p)[1] for p in have if order(p)[0] == stamp), default=0) + 1
    name = base if n == 1 else f'{base}-{n}'
    while exists(root / name):
        n += 1
        name = f'{base}-{n}'
    part = root / (name + '.part')
    shutil.copytree(src, part)
    os.replace(part, root / name)
    # The backup is made; what follows only tidies, so a failure there is a warning, never a failed backup
    try:
        write_json(root / (name + '.json'), {'release': version or '', 'fingerprint': fingerprint, 'made': now_utc()})
        for old in kept()[:-KEEP_BACKUPS]:
            remove_tree(old)
            (old.with_name(old.name + '.json')).unlink(missing_ok=True)
    except OSError as e:
        say(f'save backups not tidied: {e}')
    return root / name


def wait_pid(pid, seconds):
    """True once process pid has ended (or never was), False after seconds."""
    if os.name == 'nt':
        import ctypes
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        kernel.OpenProcess.restype = ctypes.c_void_p
        handle = kernel.OpenProcess(0x00100000, False, int(pid))   # SYNCHRONIZE
        if not handle:   # gone (or not ours to wait for)
            return True
        try:
            # in slices, so a cancel (Ctrl+Break) is seen while it waits
            end = time.monotonic() + seconds
            while True:
                left = end - time.monotonic()
                if kernel.WaitForSingleObject(ctypes.c_void_p(handle), int(max(0, min(left, 0.25)) * 1000)) == 0:
                    return True
                if left <= 0.25:
                    return False
        finally:
            kernel.CloseHandle(ctypes.c_void_p(handle))
    end = time.monotonic() + seconds
    while pid_alive(pid):
        if time.monotonic() >= end:
            return False
        time.sleep(0.25)
    return True


def pid_alive(pid):
    if os.name == 'nt':   # os.kill(pid, 0) would send Ctrl+C there
        return not wait_pid(pid, 0)
    try:
        os.kill(int(pid), 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    try:   # a zombie has ended
        line = Path(f'/proc/{int(pid)}/stat').read_text()
        return line[line.rindex(')') + 2] != 'Z'
    except (OSError, ValueError, IndexError):
        return True


LOCK_BYTE = 4096   # the byte locked on Windows, past the pid, so the pid stays readable


def take_lock(path):
    """Lock the lock file for this process's life: its descriptor, or None while another process holds it. The
    operating system drops the lock when its holder ends (a crash, a power loss, a kill), so no stale lock is ever
    left to judge by a process id that may belong to another program by then. The file stays; the pid written in it
    is for people only. A file system without such locks (some network shares) runs the helper unlocked, with a
    warning, rather than refusing every update as busy."""
    import errno
    fd = os.open(path, os.O_RDWR | os.O_CREAT | getattr(os, 'O_BINARY', 0), 0o644)
    try:
        if os.name == 'nt':
            import msvcrt
            os.lseek(fd, LOCK_BYTE, os.SEEK_SET)
            msvcrt.locking(fd, msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError as e:
        if e.errno in (errno.EACCES, errno.EAGAIN, errno.EWOULDBLOCK, getattr(errno, 'EDEADLOCK', errno.EDEADLK)):
            os.close(fd)
            return None
        say(f'cannot lock {path} ({e}); running without the lock')
    os.lseek(fd, 0, os.SEEK_SET)
    os.write(fd, f'{os.getpid():<12}\n'.encode('ascii'))
    return fd


def release_lock(fd):
    try:
        if os.name == 'nt':
            import msvcrt
            os.lseek(fd, LOCK_BYTE, os.SEEK_SET)
            msvcrt.locking(fd, msvcrt.LK_UNLCK, 1)
    except OSError:
        pass
    finally:
        os.close(fd)


class StageWatch:
    """A --stage run beside the game stops when the game asks (it writes GAME/update/stage.stop once the player loads a
    save) or ends (--watch-pid): the running tools end at once (steps.kill_running, which frees their memory) and the
    main thread gets a KeyboardInterrupt, so the run ends as canceled (exit 5) and a later --stage resumes where it
    stopped. The game removes the stop file before it starts the next run. close() ends the watch; after it returns
    no interrupt comes (one sent just before it still arrives, and only makes the run end as canceled)."""

    def __init__(self, stop_file, pid):
        self.stop_file, self.pid = Path(stop_file), pid
        self.lock = threading.Lock()
        self.done = self.sent = False
        from . import steps
        steps.STOPPING.clear()
        # interrupt_main does nothing while SIGINT is ignored, as a process started with it ignored (a launcher, a
        # shell's background job) passes on to the game and from there to this helper
        try:
            signal.signal(signal.SIGINT, signal.default_int_handler)
        except (ValueError, OSError):   # not the main thread (a test's)
            pass
        self.handle = self.kernel = None
        if pid and os.name == 'nt':   # held for the watch: the id can't go to another process meanwhile
            import ctypes
            self.kernel = ctypes.WinDLL('kernel32', use_last_error=True)
            self.kernel.OpenProcess.restype = ctypes.c_void_p
            self.kernel.WaitForSingleObject.argtypes = (ctypes.c_void_p, ctypes.c_uint32)
            self.kernel.CloseHandle.argtypes = (ctypes.c_void_p,)
            self.handle = self.kernel.OpenProcess(0x00100000, False, int(pid)) or None   # SYNCHRONIZE
        self.thread = threading.Thread(target=self.loop, name='stage-watch', daemon=True)
        self.thread.start()

    def ended(self):
        if not self.pid:
            return False
        if os.name == 'nt':
            if self.handle is None:   # gone before the watch began (or not ours to open)
                return True
            return self.kernel.WaitForSingleObject(self.handle, 0) == 0
        return not pid_alive(self.pid)

    def loop(self):
        try:
            while True:
                time.sleep(WATCH_SECONDS)
                why = 'the game asked' if exists(self.stop_file) else 'the game ended' if self.ended() else ''
                with self.lock:
                    if self.done:
                        return
                    if why:
                        say(f'stage: stopping ({why}); the next --stage resumes')
                        # the flag and the interrupt first: a tool's exit code from the kill must not end the
                        # step as failed (steps.run_tool waits for the interrupt once STOPPING is set)
                        from . import steps
                        steps.STOPPING.set()
                        import _thread
                        _thread.interrupt_main()
                        self.sent = True
                        steps.kill_running()
                        self.done = True
                        return
        finally:   # the handle is this thread's: closed when it ends
            if self.handle is not None:
                self.kernel.CloseHandle(self.handle)

    def close(self):
        """Ends the watch; True when it already asked the run to stop (its interrupt may still be on its way)."""
        with self.lock:
            self.done = True
            sent = self.sent
        if not sent:
            from .steps import STOPPING
            STOPPING.clear()
        return sent


def lower_priority(watch_pid=None):
    """The lowest scheduling priority for this process and the tools it starts: a staged build runs beside the game."""
    try:
        if os.name == 'nt':
            import ctypes
            kernel = ctypes.WinDLL('kernel32')
            kernel.GetCurrentProcess.restype = ctypes.c_void_p
            kernel.SetPriorityClass(ctypes.c_void_p(kernel.GetCurrentProcess()), 0x40)   # IDLE_PRIORITY_CLASS
        else:
            os.nice(19)
            from . import steps
            steps.LOW = True   # and each tool's own session (steps.lower_session)
            # With autogroup scheduling (on in SteamOS's and most desktop kernels) nice counts only inside a session.
            # The session the game started this helper in (its own, also when an AppImage runtime leads it) gets the
            # lowest weight too; the game's own session must not, as that would slow the game
            if os.getsid(0) == os.getpid() if watch_pid is None else os.getsid(0) != os.getsid(watch_pid):
                Path('/proc/self/autogroup').write_text('19')
    except (OSError, AttributeError):
        pass


def relaunch(dest):
    """Start the game in dest without waiting for it, detached from this process (its console and Ctrl+Break)."""
    exe = Path(dest) / GAME_EXE
    if not exe.is_file():
        return None
    extra = {'creationflags': subprocess.CREATE_NEW_PROCESS_GROUP} if os.name == 'nt' else {'start_new_session': True}
    try:
        return subprocess.Popen(plays.game_command(dest), cwd=str(dest), env=plays.game_env(),
                                stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                close_fds=True, **extra)
    except OSError as e:
        say(f'cannot start {exe}: {e}')
        return None


# ---- files

def read_json(path):
    try:
        data = json.loads(Path(path).read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return None
    return data if isinstance(data, dict) else None


def write_json(path, data):
    """Write path whole or not at all: a flushed temporary file, then a rename over it. On Windows the rename is
    retried for a moment while another process (the game reading result.json) has the file open."""
    path = Path(path)
    tmp = path.with_name(path.name + '.tmp')
    with open(tmp, 'w', encoding='utf-8', newline='\n') as f:
        f.write(json.dumps(data, indent=1, ensure_ascii=False) + '\n')
        f.flush()
        os.fsync(f.fileno())
    for tries in range(20):
        try:
            os.replace(tmp, path)
            return
        except PermissionError:
            if os.name != 'nt' or tries == 19:
                raise
            time.sleep(0.05)


def exists(path):
    return os.path.lexists(path)


def is_link(path):
    """A symbolic link or (Windows) a directory junction."""
    from .mods import is_link as link
    return link(Path(path))


def make_link(target, link):
    """A link at link to the folder target: a directory junction on Windows (no rights needed), else a symlink."""
    if os.name == 'nt':
        import _winapi
        _winapi.CreateJunction(str(target), str(link))
    else:
        os.symlink(target, link, target_is_directory=True)


def unlink(path):
    """Remove a link itself, never what it points at."""
    try:
        os.unlink(path)
    except (IsADirectoryError, PermissionError):   # a junction on some Pythons
        os.rmdir(path)


def remove_tree(path):
    """Delete path. Links inside it (at any depth) are removed as links first, so nothing they point at is touched."""
    path = Path(path)
    if not exists(path):
        return
    if is_link(path) or not path.is_dir():
        unlink(path) if is_link(path) else path.unlink()
        return
    for dirpath, dirnames, filenames in os.walk(path):
        for d in list(dirnames):
            if is_link(Path(dirpath) / d):
                unlink(Path(dirpath) / d)
                dirnames.remove(d)

    def writable(func, p, exc):   # a read-only file (a save marked so, kept that way by the copy): cleared, then again
        if not isinstance(exc, PermissionError) or func not in (os.unlink, os.remove, os.rmdir):
            raise exc
        os.chmod(p, stat.S_IWRITE | stat.S_IREAD)
        func(p)

    shutil.rmtree(path, onexc=writable)


def set_aside(path):
    """Remove path, or rename it out of the way (previous.orphan-<time>) when it cannot be removed: what it holds is
    never in the way of a swap, and a later commit tries again to remove it."""
    try:
        remove_tree(path)
    except OSError as e:
        base, n = f'{PREVIOUS}.orphan-{time.strftime("%Y%m%dT%H%M%S")}', 1
        aside = path.with_name(base)
        while exists(aside):
            n += 1
            aside = path.with_name(f'{base}-{n}')
        say(f'cannot remove {path} ({e}); set aside as {aside.name}')
        rename(path, aside)


def remove_stage(where):
    """Remove a staging folder after its build was swapped in: its links first, its mark last, so one only partly
    removed is still known as this helper's and the next --stage prepares it again (Action.stage)."""
    where = Path(where)
    try:
        for entry in where.iterdir():
            if entry.name != STAGE_MARK:
                remove_tree(entry)
        remove_tree(where)
    except OSError as e:
        say(f'cannot remove {where}: {e}')


def same_disk(a, b):
    return os.stat(a).st_dev == os.stat(b).st_dev


def existing_parent(path):
    """path, or its nearest parent that exists."""
    path = Path(path)
    while not exists(path) and path.parent != path:
        path = path.parent
    return path


def links_work(target, folder):
    """True when a folder link (junction, symlink) can be made in folder; a FAT32 or exFAT disk has none."""
    probe = Path(folder) / '.link-probe'
    try:
        make_link(target, probe)
    except OSError:
        return False
    try:
        unlink(probe)
    except OSError:
        pass
    return True


def same_inputs(a, b):
    """Two install records were made from the same game files: the extraction's and add-on content's keys."""
    return all(((a.get('steps') or {}).get(s) or {}).get('key') == ((b.get('steps') or {}).get(s) or {}).get('key')
               for s in ('extract', 'dlc'))


def same_path(a, b):
    return os.path.normcase(os.path.abspath(str(a))) == os.path.normcase(os.path.abspath(str(b)))


def is_inside(child, parent):
    """child is parent or below it, by the path as written or by the real one (links resolved): a folder link of the
    install (romfs, often a junction to another folder) counts as the folder it points at."""
    for norm in (os.path.abspath, os.path.realpath):
        try:
            Path(os.path.normcase(norm(child))).relative_to(os.path.normcase(norm(parent)))
            return True
        except ValueError:
            pass
    return False
