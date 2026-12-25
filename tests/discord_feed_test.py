"""tools/discord_feed.py: what it posts to Discord for made-up issues, releases and merges, and what
.github/workflows/discord-feed.yml may do. No network.

    python tests/discord_feed_test.py -v
"""
import datetime
import http.client
import io
import json
import re
import sys
import unittest
import urllib.error
import urllib.parse
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import discord_feed as feed  # noqa: E402

HOOK = 'https://discord.com/api/webhooks/1/made-up'
DAY = feed.window(datetime.datetime(2026, 12, 22, 13, tzinfo=feed.UTC))


def item(number, title='A title', labels=(), login='someone'):
    return {'number': number, 'title': title, 'labels': [{'name': n} for n in labels], 'user': {'login': login}}


def github(pulls=(), mod_pulls=(), mod_issues=(), releases=()):
    """A stand-in for GitHub's search, with its pages of 100, and its releases. Keeps the queries in .asked."""
    def get(path):
        if path.startswith('/repos/'):
            return list(releases) if path.startswith(f'/repos/{feed.LIVE}/releases?') else []
        q = urllib.parse.parse_qs(urllib.parse.urlparse(path).query)
        query, page = q['q'][0], int(q['page'][0])
        get.asked.append(query)
        found = pulls if 'xcx-recomp ' in query else mod_pulls if 'is:pr' in query else mod_issues
        return {'incomplete_results': False, 'items': list(found[(page - 1) * 100:page * 100])}
    get.asked = []
    return get


def texts(posts):
    return [p['embeds'][0]['description'] for p in posts]


class Titles(unittest.TestCase):
    def test_formatting_and_mentions_are_escaped(self):
        self.assertEqual(feed.plain('**x** <@1> [a](b) `c`'), r'\*\*x\*\* \<\@1\> \[a\]\(b\) \`c\`')

    def test_links_are_taken_apart(self):
        self.assertNotIn('://', feed.plain('get it at HTTPS://files.example.invalid/fix'))
        for title in ('hthttp://tp://a.invalid', 'http:a:////a.invalid', 'http:/x:///a.invalid',
                      'http\u200b://a.invalid', 'http:a:b://////a.invalid'):
            self.assertNotIn('://', feed.plain(title), title)

    def test_one_line_without_hidden_characters(self):
        self.assertEqual(feed.plain('a\n\n# b\u202e\u200b\x00c\u2800\u3164d'), 'a # bc d')

    def test_long_titles_are_cut(self):
        self.assertEqual(feed.plain('x' * feed.TITLE), 'x' * feed.TITLE)
        self.assertEqual(feed.plain('x' * (feed.TITLE + 1)), 'x' * (feed.TITLE - 3) + '...')
        # never between a backslash and its character
        self.assertRegex(feed.plain('*' * 500), r'^(\\\*)+\.\.\.$')


class Live(unittest.TestCase):
    def event(self, **more):
        return {'repository': {'full_name': feed.LIVE}, **more}

    def test_issue(self):
        issue = dict(item(7, 'Crash @everyone', login='ann'), body='SECRET BODY')
        [p] = feed.live(self.event(issue=issue))
        e = p['embeds'][0]
        self.assertEqual(e['title'], r'Issue 7: Crash \@everyone')
        self.assertEqual(e['url'], 'https://github.com/jmars125/xcx-recomp/issues/7')
        self.assertEqual(e['footer']['text'], 'opened by ann')
        self.assertNotIn('SECRET', json.dumps(p))
        self.assertEqual(p['allowed_mentions'], {'parse': []})

    def test_release_and_test_build(self):
        for pre, words in ((False, 'Release: XCX 1'), (True, 'Test build: XCX 1')):
            [p] = feed.live(self.event(release={'name': 'XCX 1', 'tag_name': 'v1', 'prerelease': pre}))
            self.assertEqual(p['embeds'][0]['title'], words)
            self.assertTrue(p['embeds'][0]['url'].endswith('/releases/tag/v1'))

    def test_release_without_a_name(self):
        [p] = feed.live(self.event(release={'name': None, 'tag_name': 'v1', 'prerelease': False}))
        self.assertEqual(p['embeds'][0]['title'], 'Release: v1')


    def test_the_longest_titles_fit_discord(self):
        for c in 'x*\U0001f600':
            [i] = feed.live(self.event(issue=item(9999999, c * 256)))
            [r] = feed.live(self.event(release={'name': c * 256, 'tag_name': 'v1', 'prerelease': True}))
            for p in (i, r):
                self.assertLessEqual(feed.size(p['embeds'][0]['title']), 256)


class Window(unittest.TestCase):
    def test_late_run_covers_the_same_day(self):
        for now in (datetime.datetime(2026, 12, 22, 12, 17, tzinfo=feed.UTC),
                    datetime.datetime(2026, 12, 23, 11, 59, tzinfo=feed.UTC)):
            self.assertEqual([f'{t:%d %H:%M:%S}' for t in feed.window(now)], ['21 12:00:00', '22 11:59:59'])

    def test_given_day(self):
        now = datetime.datetime(2026, 12, 22, 13, tzinfo=feed.UTC)
        self.assertEqual(feed.window(now, datetime.date(2026, 12, 20))[1].day, 20)
        with self.assertRaises(SystemExit):
            feed.window(now, datetime.date(2026, 12, 23))


class Digest(unittest.TestCase):
    def test_nothing_happened(self):
        self.assertEqual(feed.digest(*DAY, get=github()), [])

    def test_groups(self):
        pulls = [item(1, 'Both', ('bug', 'feature')), item(2, 'Fix', ('bug',)), item(3, 'Tests', ('dev',)),
                 item(4, 'Bare')]
        [text] = texts(feed.digest(*DAY, get=github(pulls)))
        self.assertEqual(re.sub(r'\(http\S+\)', '', text),
                         '**New**\n[#1] Both (someone)\n\n**Fixed**\n[#2] Fix (someone)\n\n'
                         '**Behind the scenes**\n[#3] Tests (someone)\n[#4] Bare (someone)')

    def test_releases_of_the_day_only(self):
        def made(tag, when, draft=False):
            return {'name': f'{tag} (rc1)', 'tag_name': tag, 'prerelease': True, 'draft': draft, 'published_at': when}
        [p] = feed.digest(*DAY, get=github(releases=[
            made('late', '2026-12-22T12:00:00Z'), made('draft', None, True), made('in', '2026-12-21T12:00:00Z'),
            made('early', '2026-12-21T11:59:59Z')]))
        self.assertEqual(p['embeds'][0]['description'],
                         '**Released**\n'
                         '[Test build](https://github.com/jmars125/xcx-recomp/releases/tag/in) in \\(rc1\\)')

    def test_what_is_asked(self):
        get = github()
        feed.digest(*DAY, get=get)
        when = '2026-12-21T12:00:00Z..2026-12-22T11:59:59Z'
        self.assertEqual(get.asked, [
            f'repo:jmars125/xcx-recomp is:pr is:merged base:master merged:{when}',
            f'repo:jmars125/xcx-recomp-mods is:pr is:merged base:main merged:{when}',
            f'repo:jmars125/xcx-recomp-mods is:issue created:{when}'])

    def test_mods_repository(self):
        issues = [item(n, 'A question') for n in (6, 7, 8)]
        [p] = feed.digest(*DAY, get=github((), [item(5, 'A mod', ('enhancement',))], issues))
        self.assertIn('**xcx-recomp-mods: New**\n[#5]', p['embeds'][0]['description'])
        self.assertIn('**xcx-recomp-mods: New issues**\n[#6](https://github.com/jmars125/xcx-recomp-mods/issues/6)',
                      p['embeds'][0]['description'])
        self.assertEqual(len(re.findall(r'\[#[678]\]', p['embeds'][0]['description'])), 3)
        self.assertEqual(p['embeds'][0]['title'], '1 pull request merged, December 22')

    def test_a_day_without_merges(self):
        [p] = feed.digest(*DAY, get=github(mod_issues=[item(6)]))
        self.assertEqual(p['embeds'][0]['title'], 'GitHub news, December 22')

    def test_busy_day_fits_discord(self):
        posts = feed.digest(*DAY, get=github([item(n, '*\U0001f600' * 100, ('bug',)) for n in range(1, 231)]))
        self.assertGreater(len(posts), 1)
        for p in posts:
            self.assertLessEqual(feed.size(p['embeds'][0]['description']), 4096)
            self.assertTrue(p['embeds'][0]['description'].startswith('**Fixed**'))
        self.assertEqual(re.findall(r'\[#(\d+)\]', ''.join(texts(posts))), [str(n) for n in range(1, 231)])

    def test_partial_results_fail(self):
        with self.assertRaises(SystemExit):
            feed.digest(*DAY, get=lambda path: {'incomplete_results': True, 'items': []})


class Send(unittest.TestCase):
    def run_send(self, *answers, address=HOOK):
        answers, self.sent, self.slept = list(answers), [], []

        def urlopen(req, timeout):
            self.sent.append(req)
            answer = answers.pop(0)
            if isinstance(answer, Exception):
                raise answer
            return io.BytesIO(answer)
        feed.send({'x': 1}, address, urlopen, self.slept.append)

    def refusal(self, code, body=b''):
        return urllib.error.HTTPError(HOOK, code, 'no', {}, io.BytesIO(body))

    def test_sent_once(self):
        self.run_send(b'{}')
        self.assertEqual(len(self.sent), 1)
        self.assertNotIn('Python', self.sent[0].get_header('User-agent'))

    def test_too_many_posts_waits(self):
        self.run_send(self.refusal(429, b'{"retry_after": 2.5}'), self.refusal(429, b'busy'), b'{}')
        self.assertEqual(self.slept, [3.5, 6])

    def test_errors_are_not_repeated_and_never_show_the_address(self):
        for error in (self.refusal(500), self.refusal(404), urllib.error.URLError(HOOK),
                      http.client.InvalidURL(HOOK)):
            with self.assertRaises(SystemExit) as caught:
                self.run_send(error)
            self.assertEqual(len(self.sent), 1)
            self.assertNotIn('made-up', str(caught.exception))

    def test_addresses_of_discords_test_versions(self):
        for host in ('ptb.discord.com', 'canary.discord.com'):
            self.run_send(b'{}', address=HOOK.replace('discord.com', host))

    def test_other_addresses(self):
        for address in ('https://example.invalid/api/webhooks/1/made-up',
                        'https://discord.com.example.invalid/api/webhooks/1/made-up',
                        'https://www.discord.com/api/webhooks/1/made-up', HOOK + ' x', HOOK + '\nx',
                         HOOK + '?thread_id=1', HOOK + '/github'):
            with self.assertRaises(SystemExit) as caught:
                self.run_send(address=address)
            self.assertNotIn('made-up', str(caught.exception))


class Workflow(unittest.TestCase):
    text = (ROOT / '.github/workflows/discord-feed.yml').read_text(encoding='utf-8')

    def test_nothing_of_the_event_in_an_expression(self):
        used = set(re.findall(r'\$\{\{\s*(.*?)\s*\}\}', self.text))
        self.assertEqual(used, {'secrets.DISCORD_WEBHOOK', 'github.token', 'inputs.day',
                                "inputs.dry_run && '--dry-run' || ''"})

    def test_reads_only(self):
        self.assertIn('\npermissions:\n  contents: read\n\n', self.text)
        self.assertNotIn('write', self.text)
        self.assertNotIn('pull_request', self.text)

    def test_runs_in_the_repository_with_live_posts(self):
        self.assertIn(f"if: github.repository == '{feed.LIVE}'", self.text)

    def test_schedule_is_after_the_day_ends(self):
        self.assertRegex(self.text, rf'cron: "\d+ {feed.HOUR} \* \* \*"')


if __name__ == '__main__':
    unittest.main()
