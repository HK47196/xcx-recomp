"""Friendly errors for what the user types, names and numbers: one line to stderr, exit code 2."""
import difflib
import re
import sys


class UsageError(SystemExit):
    """A SystemExit with code 2 whose str() is the message (so a caller or test can read what went wrong)."""

    def __init__(self, message):
        super().__init__(2)
        self.message = message

    def __str__(self):
        return self.message


def fail(message):
    """Print `savegen: <message>` to stderr and exit with code 2 (a usage error, not a crash)."""
    print('savegen: %s' % message, file=sys.stderr)
    raise UsageError(message)


def number(what, text, lo, hi):
    """A whole number of lo..hi from an option or a recipe value; anything else is an error that names `what`."""
    s = str(text).strip()
    if not is_number(s) or not lo <= int(s) <= hi:
        fail('%s %s: a whole number from %d to %d' % (what, s[:40] or '(empty)', lo, hi))
    return int(s)


def is_number(s):
    """Plain digits, few enough for any id or amount (str.isdigit also takes digits int() refuses)."""
    return bool(re.fullmatch('[0-9]{1,10}', s))


def close(name, choices, n=3):
    """Up to n of the choices closest to name (case-insensitive), the choices' own spelling, best first."""
    names = [str(c) for c in choices]
    by_low = {}
    for c in names:
        by_low.setdefault(c.lower(), c)
    return [by_low[m] for m in difflib.get_close_matches(str(name).lower(), list(by_low), n=n, cutoff=0.5)]


def unknown(kind, name, choices, extra=''):
    """Exit 2 with `no <kind> named '<name>' (did you mean: a, b?)`; when nothing is close, the choices instead
    (the first dozen). `extra` is added in the same parentheses, e.g. where to list the choices."""
    choices = list(choices)
    near = close(name, choices)
    if near:
        hint = 'did you mean: %s?' % ', '.join(near)
    else:
        shown = ', '.join(str(c) for c in sorted(choices, key=str)[:12])
        hint = 'known: %s%s' % (shown, ', ...' if len(choices) > 12 else '') if choices else ''
    if extra:
        hint = (hint + '; ' if hint else '') + extra
    fail("no %s named '%s'%s" % (kind, name, ' (%s)' % hint if hint else ''))
