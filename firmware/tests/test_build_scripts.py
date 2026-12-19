"""Regression checks for first-build and first-flash script orchestration.

Run with: python3 -m unittest discover -s tests -p 'test_build_scripts.py'
These use recording tools; they do not replace a real IDF/Nix build.
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
MOCK = r'''#!/usr/bin/env python3
import json, os, sys
from pathlib import Path
name = Path(sys.argv[0]).name
args = sys.argv[1:]
with open(os.environ['TEST_CALLS'], 'a') as log:
    log.write(json.dumps([name, args]) + '\n')
if name == 'cargo':
    target = Path(os.environ['CARGO_TARGET_DIR'])
    target.mkdir(parents=True, exist_ok=True)
    (target / 'keep').write_text('host cache')
elif name == 'idf.py':
    build = Path(args[args.index('-B') + 1])
    if 'set-target' in args and build.exists() and any(build.iterdir()):
        sys.exit('fullclean refuses a non-CMake directory')
    assert 'IDF_TARGET=esp32c5' in args
    build.mkdir(parents=True, exist_ok=True)
    (build / 'CMakeCache.txt').touch()
    Path('sdkconfig').touch()
elif name == 'esptool':
    Path(args[args.index('-o') + 1]).write_bytes(b'merged image')
'''


class BuildScripts(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        for name in ('scripts', 'boards', 'variants'):
            shutil.copytree(ROOT / name, self.root / name)
        self.bin = self.root / 'bin'
        self.bin.mkdir()
        for name in ('cargo', 'idf.py', 'esptool'):
            path = self.bin / name
            path.write_text(MOCK)
            path.chmod(0o755)
        self.build = self.root / 'build with spaces'
        self.log = self.root / 'calls.jsonl'
        self.env = dict(os.environ, PATH=f'{self.bin}:{os.environ["PATH"]}',
                        LP_BUILD_DIR=str(self.build), TEST_CALLS=str(self.log),
                        CARGO_TARGET_DIR=str(self.build / 'host-target'))

    def run_script(self, name, *args):
        return subprocess.run(['bash', str(self.root / 'scripts' / name), *args],
                              env=self.env, capture_output=True, text=True)

    def calls(self):
        return [json.loads(line) for line in self.log.read_text().splitlines()]

    def test_first_build_with_legacy_cargo_cache_then_rebuild(self):
        # No sdkconfig or CMake cache, but host tests populate build/host-target.
        for _ in range(2):
            result = self.run_script('build.sh')
            self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.build / 'host-target/keep').read_text(), 'host cache')
        self.assertTrue((self.root / 'dist/SHA256SUMS').exists())
        idf_calls = [args for name, args in self.calls() if name == 'idf.py']
        self.assertEqual(len(idf_calls), 2)
        self.assertTrue(all(args[-1] == 'build' for args in idf_calls))
        self.assertFalse(any('set-target' in args for args in idf_calls))

    def test_first_flash_preserves_existing_files_and_quotes_port(self):
        self.build.mkdir()
        (self.build / 'unrelated').write_text('keep')
        result = self.run_script('flash.sh', '/dev/port with spaces', '460800')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.calls(), [['idf.py', [
            '-B', str(self.build), '-D', 'IDF_TARGET=esp32c5',
            '-D', f'SDKCONFIG={self.build}/sdkconfig',
            '-D', 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;boards/xiao-esp32c5.defaults',
            '-p', '/dev/port with spaces', '-b', '460800', 'flash']]])
        self.assertEqual((self.build / 'unrelated').read_text(), 'keep')

    def test_board_selects_defaults_build_dir_and_image_name(self):
        del self.env['LP_BUILD_DIR']
        self.env['LP_BOARD'] = 'waveshare-c5-zero'
        result = self.run_script('build.sh')
        self.assertEqual(result.returncode, 0, result.stderr)
        args = [a for n, a in self.calls() if n == 'idf.py'][0]
        build = self.root / 'build-waveshare-c5-zero'
        self.assertEqual(args[args.index('-B') + 1], str(build))
        self.assertIn('SDKCONFIG_DEFAULTS=sdkconfig.defaults;boards/waveshare-c5-zero.defaults', args)
        self.assertTrue((self.root / 'dist/lanephase-firmware-waveshare-c5-zero.bin').exists())

    def test_shared_build_root_isolates_board_and_variant_configurations(self):
        del self.env['LP_BUILD_DIR']
        self.env['LP_BUILD_ROOT'] = str(self.root / 'build-nix')
        (self.root / 'variants' / 'fixture.defaults').touch()
        table = json.loads((self.root / 'variants' / 'variants.json').read_text())
        table['fixture'] = {'profile': 0, 'fragment': 'fixture.defaults'}
        (self.root / 'variants' / 'variants.json').write_text(json.dumps(table))
        profiles = [
            ('xiao-esp32c5', '', 'xiao-esp32c5'),
            ('waveshare-c5-touch-lcd-169', '', 'waveshare-c5-touch-lcd-169'),
            ('waveshare-c5-touch-lcd-169', 'fixture', 'waveshare-c5-touch-lcd-169+fixture'),
        ]
        for board, variant, _ in profiles:
            self.env.update(LP_BOARD=board, LP_VARIANT=variant)
            result = self.run_script('flash.sh', '/dev/ttyACM0')
            self.assertEqual(result.returncode, 0, result.stderr)
        calls = [args for name, args in self.calls() if name == 'idf.py']
        for args, (board, variant, directory) in zip(calls, profiles, strict=True):
            build = self.root / 'build-nix' / directory
            self.assertEqual(args[args.index('-B') + 1], str(build))
            self.assertIn(f'SDKCONFIG={build}/sdkconfig', args)
            defaults = f'SDKCONFIG_DEFAULTS=sdkconfig.defaults;boards/{board}.defaults'
            if variant:
                defaults += f';variants/{variant}.defaults'
            self.assertIn(defaults, args)

    def test_unknown_board_fails_without_invoking_tools(self):
        for board in ('nope', '../x', 'UPPER'):
            self.env['LP_BOARD'] = board
            result = self.run_script('flash.sh', '/dev/ttyACM0')
            self.assertEqual(result.returncode, 2)
            self.assertIn('xiao-esp32c5', result.stderr)
        self.assertFalse(self.log.exists())

    def test_unsigned_ota_inputs_cannot_be_flashed(self):
        for profile in ("open-ota", "lab", "production"):
            self.env["LP_VARIANT"] = profile
            result = self.run_script("flash.sh", "/dev/ttyACM0")
            self.assertEqual(result.returncode, 2)
            self.assertIn("Sign the application offline", result.stderr)
            self.assertFalse(self.log.exists())

    def test_open_profile_sets_board_identity(self):
        self.env.update(LP_VARIANT="open-ota", LP_BOARD="waveshare-c5-touch-lcd-169")
        result = self.run_script("build.sh")
        self.assertEqual(result.returncode, 0, result.stderr)
        args = next(args for name, args in self.calls() if name == "idf.py")
        self.assertIn("LP_OPEN_BOARD=waveshare-c5-touch-lcd-169", args)
        self.assertFalse(any(name == "esptool" for name, _ in self.calls()))

    def test_bad_flash_arguments_do_not_invoke_idf(self):
        for args in ((), ('port', 'bad'), ('port', '0'), ('port', '1', 'extra')):
            self.assertEqual(self.run_script('flash.sh', *args).returncode, 2)
        self.assertFalse(self.log.exists())


if __name__ == '__main__':
    unittest.main()
