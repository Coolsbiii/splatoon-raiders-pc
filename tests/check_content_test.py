"""Content guard against synthetic files in isolated Git indexes; no game data.

Run: python tests/check_content_test.py
"""
import base64
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import check_content as content  # noqa: E402

SAFE = b'Harmless synthetic fixture.\n'
GENERATED = b'\xff\x00' + content.GENERATED_MARKER.encode() + b'\x00\xfe'
KEY = b'synthetic_' + b'key = ' + b'12' * 16 + b'\n'


class ContentTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.repo = Path(self.tmp.name)
        self.env = dict(os.environ, GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull,
                        GIT_ATTR_NOSYSTEM='1', GIT_TERMINAL_PROMPT='0')
        for name in ('GIT_DIR', 'GIT_WORK_TREE', 'GIT_INDEX_FILE', 'GIT_COMMON_DIR'):
            self.env.pop(name, None)
        self.git('init')
        self.git('config', 'core.autocrlf', 'false')

    def git(self, *args):
        return subprocess.run(['git', *args], cwd=self.repo, env=self.env, check=True,
                              capture_output=True).stdout

    def stage(self, name, data):
        path = self.repo / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        self.git('add', '--', name)
        return path

    def check(self, *, staged=True):
        return subprocess.run([sys.executable, str(ROOT / 'tools' / 'check_content.py')]
                              + (['--staged'] if staged else []),
                              cwd=self.repo, env=self.env, capture_output=True, text=True)

    def assert_rejected(self, result, message):
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn(message, result.stdout)

    def test_forbidden_index_blob_is_rejected_with_safe_worktree(self):
        path = self.stage('fixture.txt', GENERATED)
        path.write_bytes(SAFE)
        self.assert_rejected(self.check(), 'generated from game code')

    def test_safe_index_blob_is_accepted_with_forbidden_worktree(self):
        path = self.stage('fixture.txt', SAFE)
        path.write_bytes(GENERATED)
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout, '')

    def test_missing_worktree_still_checks_index(self):
        path = self.stage('fixture.txt', GENERATED)
        path.unlink()
        self.assert_rejected(self.check(), 'generated from game code')

    def test_safe_index_blob_needs_no_worktree_file(self):
        path = self.stage('fixture.txt', SAFE)
        path.unlink()
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_binary_index_payload_keeps_key_line_check(self):
        path = self.stage('fixture.txt', b'\xff\x00\n' + KEY)
        path.write_bytes(SAFE)
        self.assert_rejected(self.check(), 'contains a key in prod.keys format')

    def test_size_limit_uses_index_size(self):
        path = self.stage('fixture.txt', b'x' * (content.MAX_BYTES + 1))
        path.write_bytes(SAFE)
        self.assert_rejected(self.check(), 'over the 1024 KiB limit')

    def test_large_worktree_does_not_reject_safe_index_blob(self):
        path = self.stage('fixture.txt', SAFE)
        path.write_bytes(b'x' * (content.MAX_BYTES + 1))
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_filename_checks_do_not_need_worktree_files(self):
        for name, message in [('nested/main', 'blocked executable or proprietary SDK file name'),
                              ('nested/module.NSO', 'blocked file type .NSO'),
                              ('sdk/eos_sdk.h', 'blocked executable or proprietary SDK file name'),
                              ('net/steam/spr-steam-bridge.exe', 'blocked executable or proprietary SDK file name'),
                              ('net/steam/steam_api64.dll', 'blocked executable or proprietary SDK file name'),
                              ('net/steam/libsteam_api.so', 'blocked executable or proprietary SDK file name'),
                              ('net/eos/EOSSDK-Win64-Shipping.dll', 'blocked executable or proprietary SDK file name'),
                              ('net/eos/libEOSSDK-Linux-Shipping.so', 'blocked executable or proprietary SDK file name'),
                              ('net/eos/spr-eos-bridge.exe', 'blocked executable or proprietary SDK file name'),
                              ('net/eos/eos_config.ini', 'blocked executable or proprietary SDK file name'),
                              ('net/eos/eos_config.ini.bak', 'blocked executable or proprietary SDK file name')]:
            with self.subTest(name=name):
                # A synthetic NSO header, not an extracted executable.
                path = self.stage(name, b'NSO0' + bytes(60))
                path.unlink()
                self.assert_rejected(self.check(), message)
                self.git('rm', '--cached', '--', name)

    def test_project_eos_bridge_header_is_allowed(self):
        path = self.stage('runtime/platform/eos_bridge.h', SAFE)
        path.unlink()
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(result.stdout, '')

    def test_eos_config_example_rejects_populated_credentials(self):
        path = self.stage('tools/eos_bridge/eos_config.example.ini', b'client_secret = topsecret\n')
        path.unlink()
        self.assert_rejected(self.check(), 'must not contain populated credentials')

    def test_epic_credentials_are_refused_in_any_text_file(self):
        value = b'xyza7891' + b'Ab3' * 8
        for name, text in [('notes/room.md', b'- **client_secret** = `' + value + b'`\n'), ('my_eos.ini', b'client_id=' + value),
                           ('a.json', b'{"DeploymentId": "' + value + b'"}'), ('LOG', b'Client_Secret: ' + value)]:
            with self.subTest(name=name):
                self.stage(name, text)
                self.assert_rejected(self.check(), 'credentials of an Epic product')
                self.git('rm', '-f', '--cached', '--', name)
        self.stage('guide.md', b'client_secret = <your value>\nclient_id =\nproduct_id = xxxxxxxxxxxxxxxxxxxxxxxxxxxx\n')
        self.assertEqual(self.check().returncode, 0)

    def test_direct_connection_invitations_are_refused_everywhere(self):
        # made here: a whole one in this file would be refused too
        invitation = 'SPRD1-' + base64.urlsafe_b64encode(bytes([1, 4, 2, 0]) + bytes(range(7, 81))).decode()
        self.assertEqual(len(invitation), 110)
        a, b, c = invitation[:4], invitation[4:60], invitation[60:]
        for name, data in [('notes.md', f'join me: {invitation}!'.encode()), ('test.c', f'"{invitation}"'.encode()), ('LOG', invitation.encode()),
                           ('win.txt', f'x {invitation}'.encode('utf-16')), ('wrap.md', f'> {a}{b}\r\n> {c}\n'.encode()),
                           ('split.c', f'"{a}" "{b}"\n    "{c}"'.encode()), ('lines.c', f'"{a}{b}\\\n{c}"'.encode()),
                           ('joined.py', f"('{a}' +\n '{b}' + '{c}')".encode()), ('list.json', f'["{a}{b}", "{c}"]'.encode()),
                           ('note.c', f'// {a}{b}\n// {c}\n'.encode()), ('damaged.md', f'{a}{b}\n{c[:-1]}x'.encode()),
                           ('late.md', f'SPRD1- is how it starts, {a}{b}\n{c}'.encode())]:
            with self.subTest(name=name):
                self.stage(name, data)
                self.assert_rejected(self.check(), 'contains an invitation to a direct connection')
                self.git('rm', '-f', '--cached', '--', name)
        words = 'and then come many ordinary words without any mark between them ' * 4
        for text in (f'It starts with SPRD1- and has 104 more characters: {invitation[:-1]}', f'SPRD1- {words}', f'"SPRD1-{"A" * 104}"',
                     f'SPRD1-{"x" * 60}\n{"x" * 60}'):
            self.stage('about.md', text.encode())
            self.assertEqual(self.check().returncode, 0, text)

    def test_looking_for_invitations_stays_fast(self):
        for data in (b'SPRD1-' * 170000, b'SPRD1- ' * 140000, b'" \n\\' * 250000, b'S' * 1000000):
            began = time.perf_counter()
            content.has_invitation(data)
            self.assertLess(time.perf_counter() - began, 5)

    def test_a_players_address_file_is_refused(self):
        for name in ('net/direct/local.txt', 'build/x/Net/Direct/Local.txt', 'net/direct/local.txt.4711.12.tmp'):
            with self.subTest(name=name):
                self.stage(name, SAFE).unlink()
                self.assert_rejected(self.check(), "a player's own internet address")
                self.git('rm', '--cached', '--', name)
        self.stage('docs/local.txt', SAFE)
        self.stage('net/direct/local.txt.md', SAFE)
        self.assertEqual(self.check().returncode, 0)

    def test_git_special_and_unicode_paths(self):
        name = 'nested [directory]/-caf\u00e9 notes.txt'
        path = self.stage(name, GENERATED)
        path.write_bytes(SAFE)
        self.assert_rejected(self.check(), 'generated from game code')

    def test_removed_index_entry_is_not_checked(self):
        self.stage('fixture.txt', GENERATED)
        self.git('rm', '--cached', '--', 'fixture.txt')
        result = self.check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_default_mode_still_checks_worktree_bytes(self):
        path = self.stage('fixture.txt', SAFE)
        path.write_bytes(GENERATED)
        self.assert_rejected(self.check(staged=False), 'generated from game code')

    def test_default_mode_accepts_safe_worktree_with_forbidden_index(self):
        path = self.stage('fixture.txt', GENERATED)
        path.write_bytes(SAFE)
        result = self.check(staged=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_default_mode_keeps_untracked_and_ignored_file_policy(self):
        (self.repo / '.gitignore').write_text('ignored.txt\n')
        (self.repo / 'ignored.txt').write_bytes(GENERATED)
        self.assertEqual(self.check(staged=False).returncode, 0)
        (self.repo / 'untracked.txt').write_bytes(GENERATED)
        self.assert_rejected(self.check(staged=False), 'generated from game code')

    def test_release_size_exception_preserves_content_checks(self):
        path = self.repo / 'tool.bin'
        path.write_bytes(GENERATED + b'x' * content.MAX_BYTES)
        self.assertEqual(content.problems_for(path, allow_large=True), ['generated from game code'])
        path.write_bytes(KEY + b'x' * content.MAX_BYTES)
        self.assertEqual(content.problems_for(path, allow_large=True), [])


if __name__ == '__main__':
    unittest.main()
