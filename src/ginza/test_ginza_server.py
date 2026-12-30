"""Unit tests for the GiNZA helper protocol and boundary extraction."""

from __future__ import annotations

import io
import json
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

import ginza_server


class FakeSpan:
    def __init__(self, start_char: int):
        self.start_char = start_char


class FakeDoc:
    def __init__(self, text: str, starts: list[int]):
        self.text = text
        self.sents = [FakeSent(text, starts)]


class FakeSent:
    def __init__(self, text: str, starts: list[int]):
        self.text = text
        self._starts = starts


def fake_bunsetu_spans(sent: FakeSent):
    return [FakeSpan(s) for s in sent._starts]


class FakeNlp:
    def __init__(self, mapping: dict[str, list[int]]):
        self.mapping = mapping

    def pipe(self, lines, batch_size=8):
        for line in lines:
            starts = self.mapping.get(line, [])
            yield FakeDoc(line, starts)


class ModelKindTests(unittest.TestCase):
    def test_model_kind_detection(self):
        self.assertTrue(ginza_server.is_bert_large_model("ja_ginza_bert_large"))
        self.assertTrue(ginza_server.is_bert_large_model("models/ja_ginza_bert_large"))
        self.assertFalse(ginza_server.is_bert_large_model("ja_ginza_electra"))
        self.assertTrue(ginza_server.is_electra_model("ja_ginza_electra"))
        self.assertFalse(ginza_server.is_electra_model("ja_ginza_bert_large"))

    def test_bert_large_repo_id(self):
        self.assertIn(
            "megagonlabs/transformers-ud-japanese-bert-large-ginza",
            ginza_server.HF_REPO_IDS,
        )

    def test_safe_package_name(self):
        self.assertTrue(ginza_server.is_safe_package_name("ja_ginza"))
        self.assertFalse(ginza_server.is_safe_package_name("../ja_ginza"))
        self.assertFalse(ginza_server.is_safe_package_name("C:\\models\\ja_ginza"))
        self.assertFalse(ginza_server.is_safe_package_name("ja ginza"))


class ProtocolTests(unittest.TestCase):
    def test_frame_roundtrip(self):
        stream = io.BytesIO()
        ginza_server.write_frame(stream, ginza_server.FRAME_ANALYZE, 7, b"abc")
        stream.seek(0)
        frame_type, request_id, payload = ginza_server.read_frame(stream)
        self.assertEqual(frame_type, ginza_server.FRAME_ANALYZE)
        self.assertEqual(request_id, 7)
        self.assertEqual(payload, b"abc")

    def test_config_roundtrip(self):
        writer = ginza_server.PayloadWriter()
        writer.u32(ginza_server.PROTOCOL_VERSION)
        writer.u32(2)
        writer.text("ja_ginza")
        protocol, threads, model = ginza_server.parse_config(writer.build())
        self.assertEqual(protocol, ginza_server.PROTOCOL_VERSION)
        self.assertEqual(threads, 2)
        self.assertEqual(model, "ja_ginza")

    def test_analyze_payload_roundtrip(self):
        writer = ginza_server.PayloadWriter()
        writer.u32(2)
        writer.text("hello")
        writer.text("world")
        self.assertEqual(ginza_server.parse_analyze_payload(writer.build()), ["hello", "world"])

    def test_result_payload_roundtrip(self):
        payload = ginza_server.make_result_payload([[1, 3], []])
        reader = ginza_server.PayloadReader(payload)
        self.assertEqual(reader.u32(), 2)
        self.assertEqual(reader.u32(), 2)
        self.assertEqual(reader.u32(), 1)
        self.assertEqual(reader.u32(), 3)
        self.assertEqual(reader.u32(), 0)

    def test_analyze_lines(self):
        fake_ginza = types.ModuleType("ginza")
        fake_ginza.bunsetu_spans = fake_bunsetu_spans
        previous = sys.modules.get("ginza")
        sys.modules["ginza"] = fake_ginza
        try:
            nlp = FakeNlp({"この週末は雪が降るようです。": [0, 4, 6]})
            result = ginza_server.analyze_lines(nlp, ["この週末は雪が降るようです。", ""])
            self.assertEqual(result, [[4, 6], []])
        finally:
            if previous is None:
                del sys.modules["ginza"]
            else:
                sys.modules["ginza"] = previous

    def test_too_many_lines(self):
        writer = ginza_server.PayloadWriter()
        writer.u32(ginza_server.MAX_LINES + 1)
        with self.assertRaises(ginza_server.ProtocolError):
            ginza_server.parse_analyze_payload(writer.build())

    def test_analyze_lines_isolates_failing_line(self):
        class PartiallyFailingNlp(FakeNlp):
            def __init__(self, mapping, failing_line):
                super().__init__(mapping)
                self.failing_line = failing_line

            def pipe(self, lines, batch_size=8):
                lines = list(lines)
                if self.failing_line in lines:
                    raise RuntimeError("failed line")
                for line in lines:
                    yield FakeDoc(line, self.mapping.get(line, []))

        fake_ginza = types.ModuleType("ginza")
        fake_ginza.bunsetu_spans = fake_bunsetu_spans
        previous = sys.modules.get("ginza")
        sys.modules["ginza"] = fake_ginza
        try:
            nlp = PartiallyFailingNlp({"bad": [1], "good": [2]}, "bad")
            result = ginza_server.analyze_lines(nlp, ["bad", "good"])
            self.assertEqual(result, [[], [2]])
        finally:
            if previous is None:
                del sys.modules["ginza"]
            else:
                sys.modules["ginza"] = previous


class TransformerCacheTests(unittest.TestCase):
    def _prepare_snapshot(self, cache_dir: Path, manifest_name: str) -> Path:
        manifest_path = Path(ginza_server.__file__).resolve().parent / manifest_name
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        snapshot = ginza_server.hf_snapshot_dir(
            str(manifest["repo_id"]), str(manifest["revision"]), cache_dir
        )
        snapshot.mkdir(parents=True)
        for name in manifest["files"]:
            (snapshot / name).write_bytes(b"")
        return snapshot

    def test_snapshot_dir_layout(self):
        cache = Path("C:/cache/hub")
        self.assertEqual(
            ginza_server.hf_snapshot_dir("org/repo", "abc", cache),
            cache / "models--org--repo" / "snapshots" / "abc",
        )

    def test_resolve_electra_snapshot_from_cache(self):
        with tempfile.TemporaryDirectory() as tmp:
            cache = Path(tmp)
            snapshot = self._prepare_snapshot(cache, ginza_server.HF_ELECTRA_MANIFEST)
            with mock.patch.object(ginza_server, "hf_hub_cache_dir", return_value=cache):
                resolved = ginza_server._resolve_hf_dir("ja_ginza_electra", "")
            self.assertEqual(Path(resolved), snapshot)

    def test_resolve_bert_large_snapshot_requires_data(self):
        with tempfile.TemporaryDirectory() as tmp:
            cache = Path(tmp)
            with mock.patch.object(ginza_server, "hf_hub_cache_dir", return_value=cache):
                with self.assertRaises(RuntimeError):
                    ginza_server._resolve_hf_dir("ja_ginza_bert_large", "")
            snapshot = self._prepare_snapshot(cache, ginza_server.HF_BERT_LARGE_MANIFEST)
            with mock.patch.object(ginza_server, "hf_hub_cache_dir", return_value=cache):
                resolved = ginza_server._resolve_hf_dir("ja_ginza_bert_large", "")
            self.assertEqual(Path(resolved), snapshot)

    def test_explicit_hf_dir_overrides_cache(self):
        self.assertEqual(
            ginza_server._resolve_hf_dir("ja_ginza_bert_large", "custom-dir"), "custom-dir"
        )


if __name__ == "__main__":
    unittest.main()
