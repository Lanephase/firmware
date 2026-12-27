"""Access control with deterministic NVS, timer, and crypto test doubles."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest


class AccessTests(unittest.TestCase):
    def test_policy(self):
        fw = Path(__file__).resolve().parents[1]
        vectors = json.loads((fw.parent / 'protocol/receiver-access.json').read_text())['vectors']
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name in ('nvs.h', 'esp_timer.h', 'esp_random.h', 'esp_mac.h',
                         'freertos/FreeRTOS.h', 'freertos/semphr.h', 'psa/crypto.h'):
                path = root / name
                path.parent.mkdir(exist_ok=True)
                path.touch()
            (root / 'vectors.h').write_text(''.join(
                'static const unsigned char ' + key + '[]={' + ','.join(map(str, vectors[key])) + '};\n'
                for key in ('defaults', 'setPIN', 'locked')))
            exe = root / 'access'
            subprocess.run(['cc', '-std=c11', '-I', tmp, str(fw / 'tests/c/access.c'),
                            '-o', str(exe)], check=True)
            subprocess.run([exe], check=True)
