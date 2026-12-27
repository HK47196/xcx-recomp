"""Verified XCX DE 2.0.0 sites for the render job's command lists (runtime/render_lists.c).

The game records render-state commands made off its render thread into command lists, double-buffered in two slots,
and replays the previous slot's lists on the render thread. A list is opened by main+0x2a2a50 (list id in w0) and
closed by main+0x2a2b60; both read the current slot from a global each time. main+0x2a3050 flips the slot once a frame
(the replay slot takes the current one, the other slot is emptied). The render job (main+0x272004, on its own worker
thread) opens and closes five lists per frame. The game's wait for the job before a flip (main+0x2728b0) is skipped
until the worker has started its first job, so a flip that passed it can land inside the job. Between a list's open
and close, the close then writes into the freshly emptied slot: a size with no start pointer, which the next replay
(main+0x2a2c60) reads from address 0, the start-up crash below the caller of nvnCommandBufferSetRenderTargets.
Between two lists, the later ones land in the new slot while the per-slot list indexes (not cleared by the flip)
still point at old entries, so a list can replay under another list's id for a frame.

The render thread also makes the map object manager (main+0x20d3d70), in the graphics setup the render system queues
for it at start (main+0x271ce8 queues main+0x272900, which calls main+0x287eb0). The map objects' frame step
(main+0x28ac40; a frame listener's per-frame method, main+0x29493c, ends by tail-calling main+0x272864, which
tail-calls it) reads that manager without a null check, while the functions that read its pointer directly
(main+0x281450, main+0x285520, main+0x28d2f0) return early on null. When the render thread is slow to start, the
first frames reach the step before the manager exists and it reads near address 0: a start-up crash with a FIFO
swapchain on a display that takes a present only every 250 ms (a virtual display with no monitor behind it). Its
entry hook skips the step while the manager is null, as those readers do.

Entry hooks make the render job one step against the flip, the rule the game's own wait keeps once the worker has
started: the flip waits while a job runs, a job waits while a flip runs. The job and the flip run their own bodies
through rt_call so their hooks know when they are done. Two more hooks, on the open and the close, serve the
frees below and the test keys (a delay inside a list, and a log line when a list closes in another slot than it
opened in). Another build gets no hooks.

The recorders (main+0x2a0830 to main+0x2a27e0, one per state command) write into the open list when the caller is not
the graphics thread and the byte main+0x26d4988 says that a list is open. Nothing checks that the caller is the job.
main+0x2a1520 frees a graphics resource, and the game's main thread calls it when it drops a character's model
(main+0x284e40, for each of its buffers): while the job has a list open, both threads then write at the same place of
that list. Its entry hook keeps such a free while a list is open, and the job's close hook records it in that list.
"""

BUILD = 'ec4ed46bbc4a9ebbe7ce0af7a4a8ebbc09e5724a'
SHA256 = '0a9dbf1f3816dd0fab0a08883d538c74d9b9fd7d939cb29aaf0947d71a201026'

JOB = 0x272004     # the render job: opens and closes the frame's five lists
OPEN = 0x2a2a50    # opens list w0 in the current slot
CLOSE = 0x2a2b60   # closes it: its size is the slot's write pointer minus the start the open stored
FLIP = 0x2a3050    # replay slot = current slot, current slot = the other one, emptied
FREE = 0x2a1520    # frees the graphics resource in the field at x0: recorded, or at once on the graphics thread
MAP_OBJECTS = 0x28ac40   # the map objects' frame step: uses the manager the render thread makes, without a null check
HOOKS = {JOB: 'if (rt_render_job(c)) return;', OPEN: 'rt_render_list_open(c);', CLOSE: 'rt_render_list_close(c);',
         FLIP: 'if (rt_render_list_flip(c)) return;', FREE: 'if (rt_render_list_free(c)) return;',
         MAP_OBJECTS: 'if (rt_map_objects_frame(c)) return;'}
WORDS = {JOB: 0xa9be7bfd, OPEN: 0xa9bc7bfd, CLOSE: 0xa9bd7bfd, FLIP: 0xb000d5a8, FREE: 0xa9be7bfd,
         MAP_OBJECTS: 0xd101c3ff}


def verified(mod):
    """True for the pinned 2.0.0 main, False for any other module or build; a pinned build whose words differ is an error."""
    if mod.name != 'main' or mod.nso.build_id != BUILD:
        return False
    if mod.nso.source_sha256 != SHA256 or mod.base != 0x7000000000:
        raise ValueError('Render lists: build identity mismatch')
    for offset, word in WORDS.items():
        if mod.word(mod.base + offset) != word:
            raise ValueError(f'Render lists: instruction mismatch at main+{offset:#x}')
    return True


def entry(mod, address):
    return HOOKS.get(address - mod.base, '')


def validate_patches(table):
    """An instruction patch on a hooked function's first instruction would replace what the hook sits in front of."""
    for off in table.sites.get('main', {}):
        if off in HOOKS:
            raise ValueError(f'Render lists: patch at the hooked entry main+{off:#x}')
