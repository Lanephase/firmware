"""Checks for the release image matrix in scripts/build_images.py and images.json.

Run with: python3 -m unittest discover -s tests -p 'test_build_images.py'
"""
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('build_images', ROOT / 'scripts/build_images.py')
build_images = importlib.util.module_from_spec(spec)
spec.loader.exec_module(build_images)
CATALOG = json.loads((ROOT / 'images.json').read_text())


class ImageMatrix(unittest.TestCase):
    def test_xiao_standard_keeps_the_legacy_file_name(self):
        self.assertEqual(build_images.image_file_name('cits-to-go', 'xiao-esp32c5', '2.72.0'),
                         'CITS-to-go-firmware-v2.72.0.bin')

    def test_other_names_carry_variant_and_board(self):
        self.assertEqual(build_images.image_file_name('cits-to-go', 'otm-i5r-r1', '1.0.0'),
                         'CITS-to-go-firmware-otm-i5r-r1-v1.0.0.bin')
        self.assertEqual(build_images.image_file_name('special', 'xiao-esp32c5', '1.0.0'),
                         'CITS-to-go-firmware-special-xiao-esp32c5-v1.0.0.bin')

    def test_catalog_expands_and_every_board_has_a_profile(self):
        jobs = build_images.plan(CATALOG, '1.0.0')
        self.assertEqual(len(jobs), len(CATALOG['boards']))
        for board in CATALOG['boards']:
            self.assertTrue((ROOT / 'boards' / f"{board['id']}.defaults").is_file(), board['id'])

    def test_unknown_board_in_catalog_is_rejected(self):
        bad = {'boards': [], 'firmwares': [{'id': 'x', 'boards': ['ghost']}]}
        with self.assertRaises(SystemExit):
            build_images.plan(bad, '1.0.0')

    def test_duplicate_board_in_catalog_is_rejected(self):
        bad = {'boards': [{'id': 'board'}, {'id': 'board'}], 'firmwares': []}
        with self.assertRaisesRegex(SystemExit, 'Duplicate board IDs'):
            build_images.plan(bad, '1.0.0')

    def test_waveshare_touch_has_a_separate_experimental_image(self):
        job = next(job for job in build_images.plan(CATALOG, '1.0.0')
                   if job['board']['id'] == 'waveshare-c5-touch-lcd-169')
        self.assertTrue(job['board']['experimental'])
        self.assertEqual(job['file'], 'CITS-to-go-firmware-waveshare-c5-touch-lcd-169-v1.0.0.bin')
        settings = build_images.expected_settings(build_images.fragments(job))
        self.assertIn('CONFIG_ESPTOOLPY_FLASHSIZE="16MB"', settings)
        self.assertIn('# CONFIG_CITS_LED_ENABLED is not set', settings)

    def test_manifest_includes_offsets_and_lengths_from_flash_arguments(self):
        job = build_images.plan(CATALOG, '1.0.0')[0]
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            build = root / 'build-release-cits-to-go-xiao-esp32c5'
            build.mkdir()
            (build / 'app.bin').write_bytes(b'app')
            (build / 'boot.bin').write_bytes(b'boot')
            (build / 'flasher_args.json').write_text(json.dumps({
                'flash_files': {'0x20000': 'app.bin', '0x2000': 'boot.bin'}
            }))
            image = bytearray(0x20003)
            image[0x2000:0x2004] = b'boot'
            image[0x20000:] = b'app'
            (root / job['file']).write_bytes(image)
            with patch.object(build_images, 'ROOT', root):
                manifest = build_images.manifest(CATALOG, [job], root, '1.0.0')
            self.assertEqual(manifest['version'], '1.0.0')
            self.assertEqual(manifest['images'][0]['segments'], [
                {'offset': 0x2000, 'size': 4},
                {'offset': 0x20000, 'size': 3},
            ])

    def test_ignored_board_settings_are_detected(self):
        with tempfile.TemporaryDirectory() as temp:
            sdkconfig = Path(temp) / 'sdkconfig'
            sdkconfig.write_text('CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y\n')
            fragment = ROOT / 'boards/waveshare-c5-zero.defaults'
            with self.assertRaises(SystemExit):
                build_images.check_sdkconfig(sdkconfig, [fragment])
            sdkconfig.write_text('\n'.join(build_images.expected_settings([fragment])) + '\n')
            build_images.check_sdkconfig(sdkconfig, [fragment])


if __name__ == '__main__':
    unittest.main()
