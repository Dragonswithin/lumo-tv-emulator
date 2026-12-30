"""Offline controls for the optional desktop staging boundary."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import extra


class Extra(unittest.TestCase):
    def setUp(self):
        # Do not touch an existing installation even in this project_step.
        self.tmp = Path(self.enterContext(tempfile.TemporaryDirectory(dir=extra.scratch())))
        self.cache = self.tmp/'alpine'
        self.target = self.tmp/'desktop-extra'
        self.enterContext(patch.object(extra, 'scratch', return_value=self.tmp))
        lines = [extra.HEADER]
        for row in [('release', arch, extra.RELEASE) for arch in extra.ARCHES] + [
                ('main', 'demo', '1.0-r1'), ('community', 'demo-libs', '2.1-r0')]:
            path = self.cache/extra.filename(*row)
            path.parent.mkdir(exist_ok=True, parents=True)
            path.write_text('fixture')
            lines.append('\t'.join((*row, '7', extra.digest(path))))
        self.text = '\n'.join(lines)+'\n'

    def test_lock(self):
        roots, pkgs = extra.check(self.cache, self.text)
        self.assertEqual(set(roots), set(extra.ARCHES))
        self.assertEqual(pkgs['demo'][0], '1.0-r1')
        for text in (self.text.replace('demo-libs', '../demo'),
                     self.text.replace('main', 'unofficial'),
                     self.text.replace('\t7\t', '\t8\t'),
                     self.text + self.text.splitlines()[-1],
                     '\n'.join(self.text.splitlines()[:3])):
            with self.subTest(text=text), self.assertRaises(ValueError):
                extra.check(self.cache, text)

    def test_changed_bytes_stop_before_extraction(self):
        _, pkgs = extra.check(self.cache, self.text)
        pkgs['demo'][1].write_text('changed')
        with patch.object(extra, 'releases') as unpack, self.assertRaisesRegex(ValueError, 'mismatch'):
            extra.install(self.text)
        unpack.assert_not_called()
        self.assertEqual(list(self.tmp.iterdir()), [self.cache])

    def test_explicit_install_and_delete(self):
        def stage(work, cache, text):
            extra.check(cache, text)
            root = work/'armv7'
            root.mkdir()
            (root/'sample').write_text('sample')
            return root

        self.assertFalse(self.target.exists())
        extra.delete()
        with patch.object(extra, 'provision', side_effect=stage):
            extra.install(self.text)
            self.assertEqual((self.target/'root/sample').read_text(), 'sample')
            self.assertEqual(self.target.stat().st_mode & 0o777, 0o700)
            with self.assertRaises(FileExistsError):
                extra.install(self.text)
        (self.target/'root/link').symlink_to(self.cache)
        extra.delete()
        extra.delete()
        self.assertFalse(self.target.exists())
        extra.check(self.cache, self.text)

    def test_unrecognized_directory(self):
        self.target.mkdir()
        with self.assertRaises(ValueError):
            extra.delete()
        self.target.rmdir()
        self.target.symlink_to(self.cache)
        with self.assertRaises(ValueError):
            extra.delete()
        self.assertTrue(self.cache.is_dir())


class Guard(unittest.TestCase):
    def test_outside_project_step(self):
        with patch.dict(os.environ, TMPDIR='/var/tmp'), self.assertRaises(ValueError):
            extra.scratch()


if __name__ == '__main__':
    unittest.main()
