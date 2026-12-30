"""Unit tests for the high-accuracy transformer data setup script."""

from __future__ import annotations

import hashlib
import json
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

import setup_hq


class SetupHqTests(unittest.TestCase):
    def _write_manifest(self, directory: Path, filename: str, data: bytes) -> dict:
        manifest = {
            "repo_id": "org/repo",
            "revision": "a" * 40,
            "files": {
                "model.safetensors": {
                    "size": len(data),
                    "sha256": hashlib.sha256(data).hexdigest(),
                }
            },
        }
        (directory / filename).write_text(json.dumps(manifest), encoding="utf-8")
        return manifest

    def test_verify_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "a.bin"
            data = b"hello"
            path.write_bytes(data)
            sha256 = hashlib.sha256(data).hexdigest()
            self.assertTrue(setup_hq.verify_file(path, 5, sha256))
            self.assertTrue(setup_hq.verify_file(path, 5, sha256.upper()))
            self.assertFalse(setup_hq.verify_file(path, 4, sha256))
            self.assertFalse(setup_hq.verify_file(path, 5, "0" * 64))
            self.assertFalse(setup_hq.verify_file(Path(tmp) / "missing", 5, sha256))

    def test_ensure_target_skips_when_downloaded(self):
        data = b"cached data"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "src"
            source.mkdir()
            cache = root / "hub"
            manifest = self._write_manifest(source, "hf-electra.json", data)
            snapshot = setup_hq.hf_snapshot_dir(
                cache, manifest["repo_id"], manifest["revision"]
            )
            snapshot.mkdir(parents=True)
            (snapshot / "model.safetensors").write_bytes(data)
            with mock.patch.object(setup_hq, "base_dir", return_value=source):
                self.assertEqual(setup_hq.ensure_target(cache, "electra"), "skipped")

    def test_ensure_target_downloads_missing_file(self):
        data = b"downloaded data"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "src"
            source.mkdir()
            cache = root / "hub"
            self._write_manifest(source, "hf-electra.json", data)
            fake_hub = types.ModuleType("huggingface_hub")

            def fake_download(repo_id, filename, revision, cache_dir, force_download=False):
                target = setup_hq.hf_snapshot_dir(Path(cache_dir), repo_id, revision) / filename
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)
                return str(target)

            fake_hub.hf_hub_download = fake_download
            with mock.patch.dict(sys.modules, {"huggingface_hub": fake_hub}):
                with mock.patch.object(setup_hq, "base_dir", return_value=source):
                    self.assertEqual(setup_hq.ensure_target(cache, "electra"), "downloaded")


if __name__ == "__main__":
    unittest.main()
