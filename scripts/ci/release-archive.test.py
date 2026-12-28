"""Offline tests for the release checker. Archive entries contain inert test data only."""

import hashlib
import io
import json
import stat
import unittest
from unittest.mock import patch
import zipfile

import release_archive as release


VERSION = '1.2.3'
COMMIT = 'a' * 40
DIGEST = 'sha256:' + 'e' * 64
# Only header markers. No executable code.
MARKERS = b'MZ' + bytes(58) + (64).to_bytes(4, 'little') + b'PE\0\0' + bytes(20)


def stamp(files, info):
    files['release-info.json'] = json.dumps(dict(
        info, version=VERSION, host='windows', nativeHost=True, nodeHost=False,
        verifier='verify-release.mjs', payloadFiles=len(files))).encode()
    files['SHA256SUMS.txt'] = ''.join(
        f'{hashlib.sha256(body).hexdigest()} *{name}\n' for name, body in files.items()).encode()


def sample(change_multi=None):
    single = 'single-file/chaoxing_plus.exe'
    entries = {'native': 'chaoxing_plus.exe', 'consoleHelper': 'chaoxing_plus.com',
               'packageToSingle': 'package-to-single/chaoxing_plus.exe'}
    multi = {name: MARKERS for name in entries.values()}
    multi['verify-release.mjs'] = b'// inert'
    stamp(multi, {'entrypoints': entries})
    if change_multi:
        change_multi(multi)
    files = {'multi-file/' + key: value for key, value in multi.items()}
    files.update({single: MARKERS, 'verify-release.mjs': b'// inert'})
    paths = {k: 'multi-file/' + v for k, v in entries.items()}
    stamp(files, {
        'entrypoints': {'native': single, 'nativeMulti': paths['native'],
                        'nativeConsole': paths['consoleHelper'], 'nativePackage': paths['packageToSingle']},
        'variants': {'single-file': {'executable': single},
                     'multi-file': {'executable': paths['native'], 'consoleHelper': paths['consoleHelper'],
                                    'packageToSingle': paths['packageToSingle']}}
    })
    return files


def inspect(files, version=VERSION, expected=None):
    output = io.BytesIO()
    with zipfile.ZipFile(output, 'w') as archive:
        for name, content in files.items():
            archive.writestr(name, content)
    blob = output.getvalue()
    return release.inspect_package(blob, version, expected or 'sha256:' + hashlib.sha256(blob).hexdigest(), b'// inert')


class ArchiveTest(unittest.TestCase):
    def test_positive_and_version_binding(self):
        files = sample()
        self.assertEqual(inspect(files), len(files))
        with self.assertRaisesRegex(ValueError, '版本'):
            inspect(files, version='1.2.4')
        with self.assertRaisesRegex(ValueError, '摘要'):
            inspect(files, expected=DIGEST)

    def test_independent_inner_manifest(self):
        # A valid outer hash must not conceal a stale inner manifest.
        for action in (lambda m: m.update({'chaoxing_plus.com': MARKERS + b'edited'}),
                       lambda m: m.update({'other': b'not listed'})):
            with self.assertRaisesRegex(ValueError, '遗漏'):
                inspect(sample(action))

    def test_missing_program_and_untrusted_verifier_are_rejected(self):
        with self.assertRaisesRegex(ValueError, '清单引用'):
            inspect(sample(lambda m: m.pop('chaoxing_plus.exe')))
        with self.assertRaisesRegex(ValueError, '校验脚本与来源'):
            inspect(sample(lambda m: m.update({'verify-release.mjs': b'// changed'})))
        with self.assertRaisesRegex(ValueError, '程序文件'):
            inspect(sample(lambda m: m.update({'chaoxing_plus.exe': b'MZ placeholder'})))

    def test_incomplete_or_duplicate_manifest(self):
        for key in ('single-file/chaoxing_plus.exe', 'SHA256SUMS.txt', 'multi-file/release-info.json'):
            files = sample()
            del files[key]
            with self.assertRaises(ValueError):
                inspect(files)
        files = sample()
        files['SHA256SUMS.txt'] *= 2
        with self.assertRaisesRegex(ValueError, '重复'):
            inspect(files)

    def test_unsafe_paths_and_links(self):
        for name in ('../elsewhere', '/outside', 'folder\\file', 'CON', 'file:hidden', 'x.'):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, '路径'):
                inspect({**sample(), name: b'x'})
        with self.assertRaisesRegex(ValueError, '重复'):
            inspect({**sample(), 'Release-Info.JSON': b'x'})
        link = zipfile.ZipInfo('alias')
        link.external_attr = (stat.S_IFLNK | 0o777) << 16
        with self.assertRaisesRegex(ValueError, '链接'):
            inspect({**sample(), link: b'outside'})

    def test_published_release_requires_one_windows_archive(self):
        asset = dict(name='product-windows.zip', id=27, size=500, state='uploaded', digest=DIGEST)
        payload = dict(action='published', release=dict(assets=[asset]))
        self.assertEqual(release.select_source('release', payload, COMMIT, ''),
                         (COMMIT, 'releases/assets/27', DIGEST))
        for assets in ([], [asset, asset], [{**asset, 'digest': None}], [{**asset, 'size': release.MAX_ZIP + 1}]):
            payload['release']['assets'] = assets
            with self.assertRaises(ValueError):
                release.select_source('release', payload, COMMIT, '')

    @patch.object(release, 'api')
    def test_only_known_main_artifacts_from_this_repository(self, api):
        origin = dict(head_sha=COMMIT, head_branch='main', head_repository_id=42, repository_id=42)
        item = dict(id=1, name='Windows 发布包与校验和', expired=False,
                    workflow_run=origin, size_in_bytes=123, digest=DIGEST)
        api.return_value = item
        args = ('workflow_dispatch', {'repository': {'id': 42}}, 'c' * 40)
        with self.assertRaises(ValueError):
            release.select_source(*args, '../1')
        api.assert_not_called()
        self.assertEqual(release.select_source(*args, '1'), (COMMIT, 'actions/artifacts/1/zip', DIGEST))
        for override in ({'name': 'test-report'}, {'expired': True}, {'id': 2},
                         {'workflow_run': {**origin, 'head_branch': 'feature'}},
                         {'workflow_run': {**origin, 'head_repository_id': 123}}):
            api.return_value = {**item, **override}
            with self.assertRaises(ValueError):
                release.select_source(*args, '1')


if __name__ == '__main__':
    unittest.main()
