import os
import subprocess
import unittest

from firmware_paths import native_required, profiles, validate_versions


class Policy(unittest.TestCase):
    def test_release_regressions(self):
        validate_versions("0.10.0", "0.10.0", "0.10.0", "0.9.0")
        for version in ("0.5.0", "0.09.0", "0.9.0-rc", "0.65536.0"):
            with self.assertRaises(ValueError):
                validate_versions(version, version, version, "0.9.0")
        for lock, manifest in [("0.8.0", "0.9.0"), ("0.9.0", "0.4.0")]:
            with self.assertRaises(ValueError):
                validate_versions("0.9.0", lock, manifest, "0.9.0")

    def test_matrix_selection(self):
        for event in ("pull_request", "merge_group"):
            self.assertTrue(native_required(event, []))
            self.assertTrue(native_required(event, ["README.md", "firmware/src/lib.rs"]))
            self.assertFalse(native_required(event, ["docs/guide.md", "docs/media/preview.png"]))
        self.assertTrue(native_required("workflow_dispatch", []))
        self.assertTrue(native_required("schedule", []))
        self.assertFalse(native_required("push", ["firmware/src/lib.rs"]))
        with self.assertRaises(ValueError):
            profiles({"boards": [{"id": "missing"}]}, ["other"])

    def test_title_policy(self):
        title = "build: bump embassy-futures from 0.1.1 to 0.1.2 in /firmware in the cargo-minor-patch group across 1 directory"
        for author, subject, expected in [
            ("49699333", title, True), ("1", title, False),
            ("49699333", "feat: " + "x"*105, False),
            ("49699333", title*2, False), ("1", "ci: update workflow", True),
        ]:
            result = subprocess.run(["sh", "scripts/hooks/check-commit-message.sh", "/dev/stdin"],
                                    env=dict(os.environ, PR_AUTHOR_ID=author, CONVENTIONAL_ONLY="1"),
                                    text=True, input=subject, capture_output=True)
            self.assertEqual(result.returncode == 0, expected, subject)
