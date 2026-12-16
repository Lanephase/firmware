"""No vault access. Exercise the exact signing commands with disposable in-memory keys."""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import build_images
import profile_signing as signing
import release_index
sys.path.pop(0)


class Signing(unittest.TestCase):
    def test_profile_binding(self):
        board = "waveshare-c5-touch-lcd-169"
        for profile in signing.PROFILES:
            variant = {"community": "open-ota", "lab": "lab", "production": "production"}[profile]
            settings = set(build_images.expected_settings([
                ROOT / "boards" / (board + ".defaults"), ROOT / "variants" / (variant + ".defaults")]))
            settings.update({"CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y", "CONFIG_SECURE_SIGNED_ON_UPDATE=y"})
            if profile != "production":
                settings.add("# CONFIG_SECURE_FLASH_ENC_ENABLED is not set")
            app = bytearray(4096)
            app[0], app[12] = 233, 23
            label = {"community": "open:", "lab": "lab:", "production": ""}[profile] + board
            app[48:66] = b"1.0.0@" + hashlib.sha256(label.encode()).hexdigest()[:12].encode()
            signing.validate_input(profile, board, "1.0.0", app, settings)
            for other in signing.PROFILES:
                if other != profile:
                    with self.assertRaises(ValueError):
                        signing.validate_input(other, board, "1.0.0", app, settings)
            with self.assertRaises(ValueError):
                signing.validate_input(profile, board, "1.0.0", app, set())
            with self.assertRaises(ValueError):
                signing.validate_input(profile, board, "1.0.1", app, settings)

    def test_reformatted_official_index_key_still_requires_pins(self):
        with tempfile.TemporaryDirectory() as work:
            copy = Path(work) / "copy.pem"
            copy.write_bytes((ROOT / "index-public.pem").read_bytes().replace(b"\n", b"\r\n"))
            self.assertTrue(release_index.official_index_key(copy))
            self.assertFalse(release_index.official_index_key(signing.public("community")))

    def test_scoped_signatures(self):
        run = subprocess.run
        keys = {}
        def synthetic(command, **kwargs):
            if command[0] != "fnox":
                return run(command, **kwargs)
            self.assertEqual(command[1:5], ["--no-daemon", "--non-interactive", "exec", "--only"])
            name = command[5]
            self.assertEqual(command[6], "--")
            self.assertEqual(set(kwargs["env"]), {"PATH", "HOME"})
            kwargs["env"][name] = keys[name].decode()
            return run(command[7:], **kwargs)

        with tempfile.TemporaryDirectory() as work:
            folder = Path(work)
            for profile in ("community", "lab", "production", "index"):
                if profile == "index":
                    name, algorithm = "LANEPHASE_INDEX_ED25519_PEM", ["Ed25519"]
                else:
                    name = "LANEPHASE_" + profile.upper() + "_RSA3072_PEM"
                    algorithm = ["RSA", "-pkeyopt", "rsa_keygen_bits:3072"]
                keys[name] = subprocess.check_output(
                    ["openssl", "genpkey", "-algorithm", *algorithm], stderr=subprocess.DEVNULL)
                (folder / (profile + "-public.pem")).write_bytes(subprocess.check_output(
                    ["openssl", "pkey", "-pubout"], input=keys[name]))
            with patch.object(signing, "ROOT", folder), patch.object(subprocess, "run", synthetic):
                signing.self_test()
                source = folder / "test"
                source.write_bytes(os.urandom(64))
                sig = folder / "sig"
                sig.write_bytes(signing.sign_index(source))
                run(["openssl", "pkeyutl", "-verify", "-rawin", "-pubin", "-inkey",
                     signing.public("index"), "-in", source, "-sigfile", sig], check=True)
                keys["LANEPHASE_PRODUCTION_RSA3072_PEM"] = keys["LANEPHASE_COMMUNITY_RSA3072_PEM"]
                with self.assertRaises(ValueError):
                    signing.self_test()

    def test_index_maps_modes_to_distinct_signers(self):
        index = {"images": [{"mode": mode, "file": mode + ".bin"} for mode in
                            ("open-recovery", "open-ota", "ota")]}
        with patch.object(signing, "verify_app") as verify:
            release_index.verify_signers(index, ROOT)
            self.assertEqual([x.args for x in verify.call_args_list], [
                ("community", ROOT / "open-ota.bin"), ("production", ROOT / "ota.bin")])
