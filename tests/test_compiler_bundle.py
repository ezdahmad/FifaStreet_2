"""Regression tests for the Windows compiler bundle integrity check."""
import hashlib
import io
import tempfile
import unittest
import warnings
import zipfile
from pathlib import Path
from unittest.mock import patch

from scripts import remade


class CompilerBundleTests(unittest.TestCase):
    def test_archive_members(self):
        good = ('compiler/tool.exe', b'approved')
        pins = {'tool.exe': hashlib.sha256(good[1]).hexdigest()}
        with patch.object(remade, 'COMPILER_SHA256', pins):
            for case, entries in {
                'valid': [good, ('compiler/config/game.toml', b'config')],
                'modified': [(good[0], b'changed')],
                'missing': [],
                'duplicate': [good, good],
                'extra': [good, ('compiler/include/extra.DLL', b'unknown')],
            }.items():
                with self.subTest(case=case), zipfile.ZipFile(io.BytesIO(), 'w') as bundle:
                    with warnings.catch_warnings():
                        warnings.filterwarnings('ignore', message='Duplicate name:')
                        for name, data in entries:
                            bundle.writestr(name, data)
                    if case == 'valid':
                        remade.verify_compiler(bundle)
                    else:
                        with self.assertRaises(ValueError):
                            remade.verify_compiler(bundle)

    def test_release_pins(self):
        inputs, archives, code = remade.release_pins()
        self.assertEqual({k: v for k, v in inputs.items() if k in remade.COMPILER_SHA256}, remade.COMPILER_SHA256)
        self.assertEqual(len(archives), 1)
        self.assertEqual(len(code), 64)

    def test_approved_archive(self):
        files = {'tool.exe': b'approved', 'config/game.toml': b'config'}
        pins = {name: hashlib.sha256(data).hexdigest() for name, data in files.items()}
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'compiler.zip'

            def check(entries, approve=True):
                with zipfile.ZipFile(path, 'w') as bundle:
                    for name, data in entries.items():
                        bundle.writestr('compiler/' + name, data)
                digest = hashlib.sha256(path.read_bytes()).hexdigest()
                with patch.object(remade, 'COMPILER_SHA256', {'tool.exe': pins['tool.exe']}), \
                        patch.object(remade, 'release_pins', lambda: (pins, {digest} if approve else set(), '')):
                    return remade.check_compiler(path) == digest

            self.assertTrue(check(files))
            for case, entries, approve in (('unapproved', files, False),
                                           ('modified', {**files, 'config/game.toml': b'other'}, True),
                                           ('missing', {'tool.exe': b'approved'}, True),
                                           ('extra', {**files, 'include/extra.h': b''}, True)):
                with self.subTest(case=case), self.assertRaises(ValueError):
                    check(entries, approve)

    def test_archive_fits_source(self):
        with tempfile.TemporaryDirectory() as folder, zipfile.ZipFile(io.BytesIO(), 'w') as bundle:
            built = Path(folder)
            for name, data in (('tool.exe', b'approved'), ('game.h', b'a\r\nb\r\n'), ('game.lib', b'exports\r\n')):
                bundle.writestr('compiler/' + name, data)
                (built / name).write_bytes(data)
            (built / 'tool.exe').write_bytes(b'built here')
            (built / 'game.h').write_bytes(b'a\nb\n')  # a checkout with LF line endings
            remade.verify_current(bundle, built)
            for name, data in (('game.h', b'changed'), ('game.lib', b'exports\n')):
                with self.subTest(name=name):
                    good = (built / name).read_bytes()
                    (built / name).write_bytes(data)
                    with self.assertRaises(ValueError):
                        remade.verify_current(bundle, built)
                    (built / name).write_bytes(good)
            (built / 'new.h').write_bytes(b'added')
            with self.assertRaises(ValueError):
                remade.verify_current(bundle, built)


if __name__ == '__main__':
    unittest.main()
