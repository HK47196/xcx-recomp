"""Posts this project's GitHub news to a Discord channel, through a Discord webhook.

.github/workflows/discord-feed.yml runs this:

- for each issue somebody opens and each published release of this repository, one post (live). GitHub starts no
  workflow for what another workflow's token opens, so those issues get none
- once a day, one list of the releases and the pull requests merged into the main branches of REPOS, with the new
  issues of the repositories that have no live posts (digest). A day without any posts nothing.

GitHub runs a release's workflow from the release's tag, so a tag on a branch without this workflow gets no live post.
The digest runs from the default branch and has every release.

    python tools/discord_feed.py live                      # in the workflow, from GITHUB_EVENT_PATH
    python tools/discord_feed.py digest                    # the 24 hours up to the last 12:00 UTC
    python tools/discord_feed.py digest --day 2026-12-22   # the 24 hours up to 12:00 UTC on that day
    ... --dry-run                                          # print the posts instead of sending them

The digest's window is fixed, so a scheduled run that starts late, up to the next 12:00 UTC, still covers the same day.
GitHub may also drop one, and one that fails can't be run again after that hour (it would post the next day): --day
posts either later. A digest of several posts that fails between them has the first ones in the channel already, and
posting it again posts those again.

Anyone can open an issue, so titles are hostile input: a post has the title, never the body, with its Markdown escaped
and its links taken apart, and it can't mention anyone. The webhook's address (DISCORD_WEBHOOK) lets anyone who has it
post, so it is never printed.
"""
import argparse
import datetime
import http.client
import json
import os
import re
import sys
import time
import unicodedata
import urllib.error
import urllib.parse
import urllib.request

LIVE = 'jmars125/xcx-recomp'
REPOS = {LIVE: 'master', 'jmars125/xcx-recomp-mods': 'main'}    # repository: the branch whose merges count
# By label, the first that fits; xcx-recomp-mods has "enhancement" for a feature
GROUPS = (({'feature', 'enhancement'}, 'New'), ({'bug'}, 'Fixed'), (None, 'Behind the scenes'))
HOUR = 12           # UTC, when the digest's day ends
TITLE = 200         # characters of a title, with its escapes: a post's own title takes 256 with the words before it
ROOM = 4000         # characters of one post's text; Discord takes 4096
WEBHOOK = re.compile(r'https://(?:(?:ptb|canary)\.)?discord\.com/api/(?:v\d+/)?webhooks/\d+/[\w-]+', re.ASCII)
BLUE, GREEN, PURPLE = 0x3498DB, 0x2ECC71, 0x9B59B6
UTC = datetime.timezone.utc


def size(text):
    """Its length in UTF-16 units, the most Discord could count."""
    return len(text.encode('utf-16-le')) // 2


def plain(text):
    """Someone's text as Discord should show it: one line, no links, no formatting."""
    text = re.sub('[\u115f\u1160\u2800\u3164\uffa0]', ' ', text)     # blank, but no spaces to Unicode
    text = ''.join(' ' if c.isspace() else c for c in text if c.isspace() or unicodedata.category(c)[0] != 'C')
    text, before = ' '.join(text.split()), None
    while text != before:       # what is left after one can be a link again
        text, before = re.sub(r'[a-z][a-z0-9+.-]*://', '', text, flags=re.I), text
    chars = ['\\' + c if c in '\\*_~`|<>[]()@' else c for c in text]
    if size(''.join(chars)) > TITLE:
        while size(''.join(chars)) > TITLE - 3:
            chars.pop()
        chars.append('...')
    return ''.join(chars)


def post(embed):
    return {'embeds': [embed], 'allowed_mentions': {'parse': []}}


def release(repo, r):
    """What kind of release it is, its name and its address."""
    return ('Test build' if r['prerelease'] else 'Release', plain(r['name'] or r['tag_name']),
            f'https://github.com/{repo}/releases/tag/{urllib.parse.quote(r["tag_name"], safe="")}')


def live(event):
    """The posts for one GitHub event."""
    repo = event['repository']['full_name']
    if 'release' in event:
        kind, name, url = release(repo, event['release'])
        return [post({'title': f'{kind}: {name}', 'color': GREEN, 'url': url})]
    i = event['issue']
    return [post({'title': f'Issue {int(i["number"])}: {plain(i["title"])}', 'color': BLUE,
                  'url': f'https://github.com/{repo}/issues/{int(i["number"])}',
                  'footer': {'text': f'opened by {i["user"]["login"]}'}})]


def window(now, day=None):
    """The digest's 24 hours, as the first and the last second (GitHub's ranges include both ends)."""
    end = datetime.datetime.combine(day or now.date(), datetime.time(HOUR), UTC)
    if end > now:
        if day:
            raise SystemExit(f'the day up to {end:%Y-%m-%d %H:%M} UTC is not over yet')
        end -= datetime.timedelta(days=1)
    return end - datetime.timedelta(days=1), end - datetime.timedelta(seconds=1)


def github(path):
    headers = {'Accept': 'application/vnd.github+json', 'User-Agent': 'discord-feed'}
    if os.environ.get('GH_TOKEN'):
        headers['Authorization'] = 'Bearer ' + os.environ['GH_TOKEN']
    for left in (2, 1, 0):
        try:
            with urllib.request.urlopen(urllib.request.Request('https://api.github.com' + path, headers=headers),
                                        timeout=30) as r:
                return json.load(r)
        except urllib.error.HTTPError as e:
            if e.code < 500 or not left:
                raise
        except OSError:
            if not left:
                raise
        time.sleep(5)


def search(query, get):
    found, page = [], 1
    while True:
        got = get('/search/issues?' + urllib.parse.urlencode({'q': query, 'per_page': 100, 'page': page}))
        if got['incomplete_results']:
            raise SystemExit('GitHub gave only a part of the results; post this day again with --day')
        found += got['items']
        if len(got['items']) < 100:
            return sorted(found, key=lambda i: i['number'])
        page += 1


def line(repo, item, kind):
    # Both kinds of address are made here, not taken from the answer
    return (f'[#{int(item["number"])}](https://github.com/{repo}/{kind}/{int(item["number"])}) '
            f'{plain(item["title"])} ({plain((item["user"] or {"login": "ghost"})["login"])})')


def group(item):
    names = {label['name'] for label in item['labels']}
    return next(title for labels, title in GROUPS if labels is None or labels & names)


def digest(start, end, get=github):
    """The posts for one day. Longer lists go on in a second post, never in the middle of a line."""
    when = f'{start:%Y-%m-%dT%H:%M:%SZ}..{end:%Y-%m-%dT%H:%M:%SZ}'
    parts, merged = [], 0       # (heading, lines)
    for repo, branch in REPOS.items():
        prefix = '' if repo == LIVE else repo.split('/')[1] + ': '
        pulls = search(f'repo:{repo} is:pr is:merged base:{branch} merged:{when}', get)
        merged += len(pulls)
        # The name stays out of the link's text, where Discord shows the backslashes of plain()
        out = [release(repo, r) for r in get(f'/repos/{repo}/releases?per_page=30')
               if not r['draft'] and f'{start:%Y-%m-%dT%H:%M:%SZ}' <= r['published_at'] <= f'{end:%Y-%m-%dT%H:%M:%SZ}']
        parts.append((prefix + 'Released', [f'[{kind}]({url}) {name}' for kind, name, url in out]))
        for _, title in GROUPS:
            parts.append((prefix + title, [line(repo, p, 'pull') for p in pulls if group(p) == title]))
        if repo != LIVE:
            issues = search(f'repo:{repo} is:issue created:{when}', get)
            parts.append((prefix + 'New issues', [line(repo, i, 'issues') for i in issues]))
    texts = ['']
    for heading, lines in parts:
        for n, text in enumerate(lines):
            head = f'\n**{heading}**\n' if not n else ''
            if size(texts[-1] + head + text) + 1 > ROOM:
                texts.append('')
                head = f'**{heading}**\n' if not n else f'**{heading}** (continued)\n'
            texts[-1] += head + text + '\n'
    title = f'{merged} pull request{"" if merged == 1 else "s"} merged' if merged else 'GitHub news'
    title += f', {end:%B} {end.day}'
    return [post({'title': title + (f' ({n} of {len(texts)})' if len(texts) > 1 else ''), 'color': PURPLE,
                  'description': text.strip()}) for n, text in enumerate(texts, 1) if text]


def send(payload, address, urlopen=urllib.request.urlopen, sleep=time.sleep):
    """One post. Only a refusal for too many posts is tried again: after any other error it may be there already."""
    # The whole address, as Discord gives it: urllib's error for a stray space or line break inside would show it, and
    # a host that redirects would get a GET without the post, which Discord answers as if all were well
    if not WEBHOOK.fullmatch(address):
        raise SystemExit('DISCORD_WEBHOOK is not the address of a Discord webhook')
    # Discord refuses Python's own User-Agent
    req = urllib.request.Request(address + '?wait=true', data=json.dumps(payload).encode(), method='POST', headers={
        'Content-Type': 'application/json', 'User-Agent': 'DiscordBot (https://github.com/jmars125/xcx-recomp, 1)'})
    for left in (3, 2, 1, 0):
        try:
            with urlopen(req, timeout=30):
                return
        except urllib.error.HTTPError as e:
            if e.code != 429 or not left:
                raise SystemExit(f'Discord refused the post: {e.code}') from None
            try:
                wait = float(json.load(e)['retry_after'])
            except (ValueError, KeyError, TypeError):
                wait = 5
            sleep(min(wait, 60) + 1)
        except (OSError, http.client.HTTPException) as e:
            raise SystemExit(f'Discord could not be reached: {type(e).__name__}') from None


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('what', choices=('live', 'digest'))
    ap.add_argument('--day', type=lambda s: datetime.date.fromisoformat(s) if s else None,
                    help='digest: the day it ends on, YYYY-MM-DD')
    ap.add_argument('--dry-run', action='store_true', help='print the posts instead of sending them')
    a = ap.parse_args()
    address = os.environ.get('DISCORD_WEBHOOK', '').strip()
    if not address and not a.dry_run:
        print('no DISCORD_WEBHOOK secret: nothing posted')
        return
    if a.what == 'live':
        with open(os.environ['GITHUB_EVENT_PATH'], encoding='utf-8') as f:
            posts = live(json.load(f))
    else:
        start, end = window(datetime.datetime.now(UTC), a.day)
        print(f'{start:%Y-%m-%d %H:%M:%S} to {end:%Y-%m-%d %H:%M:%S} UTC')
        posts = digest(start, end)
    print(f'{len(posts)} post(s)' + (' (dry run)' if a.dry_run else ''))
    for n, p in enumerate(posts, 1):
        if a.dry_run:
            print(json.dumps(p, indent=2))
        else:
            send(p, address)
            print(f'sent {n} of {len(posts)}', flush=True)


if __name__ == '__main__':
    sys.exit(main())
