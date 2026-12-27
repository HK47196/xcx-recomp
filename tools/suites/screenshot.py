"""The screenshot binding saves the window's picture in the screenshots folder beside the game: in the field, twice in a row,
with the F1 menu open, and from a controller button bound to it."""
from run_suite import log_lines

PRESS = 'key F12\nuntil log:screenshot:\\s 900\n'   # until the file is written: a press before that is ignored

UNITS = [
    dict(name='saves', tier='core', start='fresh-prologue',
         about='F12 in the field, again with its note up, over the open menu, and from a controller button: four files',
         plan='title Screenshot test\nnomenu\ncount 1 2\nworld 16\nstep field without the menu\n' + PRESS + 'wait 30\n'
              'shot note\n' + PRESS + 'step menu with the menu open\ntab display\nwait 30\n' + PRESS +
              'tab off\nwait 10\nset XCX_BIND_SCREENSHOT=key:default, pad:share\nwait 20\n'
              'button SCREENSHOT\nuntil log:screenshot:\\s 900\nwait 10\n',
         expect=[r'screenshot: screenshots/xcx-.*\.png \(\d+x\d+'],
         reject=[r'screenshot: not saved', r'plan line not understood', r'no fake pad button gives it'],
         tags=r'(?i)screenshot|menu_hotkey|gfx_present'),
]


def judge(runs):
    run = runs.get('saves')
    if run is None:
        return []
    names = [ln.split('screenshot: screenshots/')[1].split(' (')[0] for ln in log_lines(run)
             if 'screenshot: screenshots/' in ln]
    return [] if len(set(names)) == 4 else [f'saves: {names}: not four files']
