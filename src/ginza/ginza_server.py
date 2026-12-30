# GiNZA helper process for PSDToolKit.
#
# This process keeps a spaCy/GiNZA pipeline loaded and answers line-break
# boundary requests over stdin/stdout. It is intentionally standalone so that
# AviUtl (32-bit) never has to load Python or spaCy.
#
# License: MIT

from __future__ import annotations

import argparse
import json
import logging
import os
import re
import struct
import sys
from pathlib import Path
from typing import BinaryIO, Iterable, Sequence

MAGIC = 0x475A5231
PROTOCOL_VERSION = 1

_PACKAGE_NAME_RE = re.compile(r"^[A-Za-z0-9_][A-Za-z0-9_.-]*$")

FRAME_CONFIG = 1
FRAME_ANALYZE = 2
FRAME_READY = 3
FRAME_RESULT = 4
FRAME_ERROR = 5

HEADER = struct.Struct("<IIII")
U32 = struct.Struct("<I")
MAX_PAYLOAD = 16 * 1024 * 1024
MAX_LINES = 256
MAX_LINE_CHARS = 20000

LOGGER = logging.getLogger("psdtoolkit.ginza")

# ja_ginza_electraのTransformer設定が参照するHugging Faceのリポジトリ。
# 参照先をHugging Face Hubキャッシュのスナップショットに差し替えるために使用する。
HF_REPO_ID = "megagonlabs/transformers-ud-japanese-electra-base-ginza-v5.3"
HF_DISCRIMINATOR_ID = "megagonlabs/transformers-ud-japanese-electra-base-discriminator"
# ja_ginza_bert_largeのTransformer設定が参照するHugging Faceのリポジトリ。
HF_BERT_LARGE_REPO_ID = "megagonlabs/transformers-ud-japanese-bert-large-ginza"
HF_REPO_IDS = {HF_REPO_ID, HF_DISCRIMINATOR_ID, HF_BERT_LARGE_REPO_ID}
HF_ELECTRA_MANIFEST = "hf-electra.json"
HF_BERT_LARGE_MANIFEST = "hf-bert-large.json"

# 高精度モデルの解析用のデータ (重み)はインストール先の高精度版セットアップ.batが
# %USERPROFILE%\.cache\huggingface\hubへダウンロードする。
# ヘルパーをオフラインで動作させるため、環境変数が未設定の場合のみ設定する
# （既に設定されている場合は継承した値を尊重する）。
os.environ.setdefault("HF_HUB_OFFLINE", "1")
os.environ.setdefault("TRANSFORMERS_OFFLINE", "1")


class ProtocolError(RuntimeError):
    pass


def base_dir() -> Path:
    """ヘルパーとモデルを格納するディレクトリを返す。"""
    return Path(__file__).resolve().parent


def add_site_packages(name: str) -> None:
    """同梱のsite-packagesディレクトリがあればsys.pathに追加する。"""
    local = base_dir() / name
    if local.is_dir() and str(local) not in sys.path:
        sys.path.insert(0, str(local))


def add_local_site_packages() -> None:
    add_site_packages("site-packages")


def is_electra_model(model: str | Path) -> bool:
    return "electra" in str(model).lower()


def is_bert_large_model(model: str | Path) -> bool:
    name = str(model).lower()
    return "bert_large" in name or "bert-large" in name


def install_local_transformer(hf_dir: Path) -> None:
    """Transformerリポジトリへの参照をローカルディレクトリに差し替える。

    ja_ginza_electra / ja_ginza_bert_largeのspaCyモデルは
    Transformer解析用のデータ (重み)を含まず、リポジトリ名だけを保持している。
    オフラインで動作させるため、
    from_pretrainedに渡されるリポジトリ名をキャッシュのスナップショットフォルダに置き換える。
    """
    import transformers
    from transformers import AutoConfig, AutoModel, AutoTokenizer

    import spacy_transformers.layers.transformer_model as transformer_model

    if getattr(transformers, "_psdtoolkit_local_patch", False):
        return

    target = str(hf_dir)

    def redirect(value):
        if isinstance(value, Path):
            value = str(value)
        if isinstance(value, str) and value in HF_REPO_IDS:
            return target
        return value

    original = transformer_model.huggingface_from_pretrained

    def patched(source, *args, **kwargs):
        return original(redirect(source), *args, **kwargs)

    transformer_model.huggingface_from_pretrained = patched

    def patch_classmethod(cls, name):
        base = getattr(cls, name).__func__

        def wrapped(cls_, path, *args, **kwargs):
            return base(cls_, redirect(path), *args, **kwargs)

        setattr(cls, name, classmethod(wrapped))

    patch_classmethod(AutoTokenizer, "from_pretrained")
    patch_classmethod(AutoModel, "from_pretrained")
    patch_classmethod(AutoConfig, "from_pretrained")

    transformers._psdtoolkit_local_patch = True
    LOGGER.info("using local transformer directory: %s", target)


def read_exact(stream: BinaryIO, size: int) -> bytes:
    chunks: list[bytes] = []
    remaining = size
    while remaining > 0:
        chunk = stream.read(remaining)
        if not chunk:
            raise EOFError
        chunks.append(chunk)
        remaining -= len(chunk)
    return b"".join(chunks)


def read_frame(stream: BinaryIO) -> tuple[int, int, bytes] | None:
    try:
        header = read_exact(stream, HEADER.size)
    except EOFError:
        return None
    magic, frame_type, request_id, payload_len = HEADER.unpack(header)
    if magic != MAGIC:
        raise ProtocolError(f"invalid magic: 0x{magic:08x}")
    if payload_len > MAX_PAYLOAD:
        raise ProtocolError(f"payload too large: {payload_len}")
    payload = read_exact(stream, payload_len) if payload_len else b""
    return frame_type, request_id, payload


def write_frame(stream: BinaryIO, frame_type: int, request_id: int, payload: bytes = b"") -> None:
    stream.write(HEADER.pack(MAGIC, frame_type, request_id, len(payload)))
    if payload:
        stream.write(payload)
    stream.flush()


class PayloadReader:
    def __init__(self, data: bytes):
        self.data = data
        self.pos = 0

    def u32(self) -> int:
        if self.pos + 4 > len(self.data):
            raise ProtocolError("truncated payload")
        value = U32.unpack_from(self.data, self.pos)[0]
        self.pos += 4
        return value

    def text(self) -> str:
        size = self.u32()
        if self.pos + size > len(self.data):
            raise ProtocolError("truncated string")
        value = self.data[self.pos : self.pos + size]
        self.pos += size
        return value.decode("utf-8")


class PayloadWriter:
    def __init__(self) -> None:
        self.parts: list[bytes] = []

    def u32(self, value: int) -> None:
        self.parts.append(U32.pack(value))

    def text(self, value: str) -> None:
        encoded = value.encode("utf-8")
        self.u32(len(encoded))
        self.parts.append(encoded)

    def build(self) -> bytes:
        return b"".join(self.parts)


def parse_config(payload: bytes) -> tuple[int, int, str]:
    reader = PayloadReader(payload)
    protocol_version = reader.u32()
    threads = reader.u32()
    model = reader.text()
    return protocol_version, threads, model


def make_ready_payload(model: str, ginza_version: str, spacy_version: str) -> bytes:
    writer = PayloadWriter()
    writer.u32(PROTOCOL_VERSION)
    writer.text(model)
    writer.text(ginza_version)
    writer.text(spacy_version)
    return writer.build()


def make_error_payload(message: str) -> bytes:
    writer = PayloadWriter()
    writer.text(message)
    return writer.build()


def make_result_payload(boundaries: Sequence[Sequence[int]]) -> bytes:
    writer = PayloadWriter()
    writer.u32(len(boundaries))
    for line in boundaries:
        writer.u32(len(line))
        for value in line:
            writer.u32(value)
    return writer.build()


def parse_analyze_payload(payload: bytes) -> list[str]:
    reader = PayloadReader(payload)
    line_count = reader.u32()
    if line_count > MAX_LINES:
        raise ProtocolError(f"too many lines: {line_count}")
    lines: list[str] = []
    for _ in range(line_count):
        line = reader.text()
        if len(line) > MAX_LINE_CHARS:
            raise ProtocolError(f"line too long: {len(line)}")
        lines.append(line)
    return lines


def configure_threads(threads: int) -> None:
    if threads <= 0:
        return
    value = str(threads)
    for key in (
        "OMP_NUM_THREADS",
        "MKL_NUM_THREADS",
        "OPENBLAS_NUM_THREADS",
        "NUMEXPR_NUM_THREADS",
    ):
        os.environ[key] = value


def resolve_model_path(name: str) -> Path | None:
    """モデル名またはモデルディレクトリのパスに対応するローカルモデルディレクトリを
    返す（存在する場合）。"""
    candidate = Path(name)
    if not candidate.is_absolute():
        candidate = base_dir() / candidate
    if candidate.is_dir():
        return candidate.resolve()
    models = base_dir() / "models"
    if models.is_dir():
        candidate = models / name
        if candidate.is_dir():
            return candidate.resolve()
    return None


def is_safe_package_name(name: str) -> bool:
    """spacy.load() にパッケージ名として渡してよい文字列かどうかを確認する。"""
    return bool(_PACKAGE_NAME_RE.fullmatch(name))


def register_legacy_components() -> None:
    """ja_ginzaモデルが使うspaCy legacyコンポーネントを登録する。

    spaCyは通常spacy-legacyをentry point経由で検出するが、
    ポータブル環境ではentry pointが利用できない場合があるため、
    Tagger.v1アーキテクチャを明示的に登録する。
    """
    try:
        from spacy.util import registry
        from spacy_legacy.architectures.tagger import Tagger_v1
    except Exception:
        LOGGER.exception("failed to import spacy-legacy components")
        return
    if "spacy-legacy.Tagger.v1" not in registry.architectures:
        registry.architectures.register("spacy-legacy.Tagger.v1")(Tagger_v1)


def _add_model_site_packages(model: str) -> None:
    if is_electra_model(model):
        add_site_packages("site-packages-electra")
    elif is_bert_large_model(model):
        # hqでは共通のTransformer実行環境をsite-packages-electraに集約し、
        # site-packages-bert-largeにはBERT Large固有のパッケージだけを配置している。
        add_site_packages("site-packages-electra")
        add_site_packages("site-packages-bert-large")


def _configure_torch_threads(threads: int) -> None:
    if threads <= 0:
        return
    try:
        import torch
    except ImportError:
        return
    try:
        torch.set_num_threads(threads)
        LOGGER.info("torch threads: %d (version %s)", threads, torch.__version__)
    except Exception:
        LOGGER.exception("failed to configure torch threads")


def hf_hub_cache_dir() -> Path:
    """Hugging Face Hubの標準キャッシュディレクトリを返す。"""
    return Path.home() / ".cache" / "huggingface" / "hub"


def hf_snapshot_dir(repo_id: str, revision: str, cache_dir: Path | None = None) -> Path:
    """Hugging Face Hubキャッシュ内のスナップショットディレクトリを返す。"""
    root = cache_dir if cache_dir is not None else hf_hub_cache_dir()
    return root / ("models--" + repo_id.replace("/", "--")) / "snapshots" / revision


def _resolve_transformer_snapshot(manifest_name: str, label: str) -> str:
    """マニフェストに対応するTransformerのスナップショットを返す。"""
    manifest_path = base_dir() / manifest_name
    if not manifest_path.is_file():
        raise RuntimeError(
            f"{label} transformer data is not installed. "
            "Run the high-accuracy setup batch file in the GiNZA folder."
        )
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    snapshot = hf_snapshot_dir(str(manifest["repo_id"]), str(manifest["revision"]))
    files = manifest.get("files", {})
    if not files or not all((snapshot / name).is_file() for name in files):
        raise RuntimeError(
            f"{label} transformer data is not installed. "
            "Run the high-accuracy setup batch file in the GiNZA folder."
        )
    return str(snapshot)


def _resolve_hf_dir(model: str, hf_dir: str) -> str:
    if hf_dir:
        return hf_dir
    if is_electra_model(model):
        return _resolve_transformer_snapshot(HF_ELECTRA_MANIFEST, "Electra")
    if is_bert_large_model(model):
        return _resolve_transformer_snapshot(HF_BERT_LARGE_MANIFEST, "BERT Large")
    return hf_dir


def _load_spacy_model(spacy, model: str):
    path = resolve_model_path(model)
    if path is not None:
        LOGGER.info("loading model directory: %s", path)
        return spacy.load(str(path))
    if not is_safe_package_name(model):
        raise RuntimeError(f"invalid GiNZA model name: {model}")
    LOGGER.info("loading model package: %s", model)
    return spacy.load(model)


def _ensure_bunsetu_recognizer(nlp) -> None:
    if "bunsetu_recognizer" in nlp.pipe_names:
        return
    try:
        nlp.add_pipe("bunsetu_recognizer", after="parser")
        LOGGER.info("added bunsetu_recognizer")
    except Exception:
        LOGGER.exception("bunsetu_recognizer is not available")
        raise RuntimeError(
            "The model does not contain GiNZA's bunsetu_recognizer component."
        )


def load_nlp(model: str, hf_dir: str = "", threads: int = 0):
    _add_model_site_packages(model)

    import spacy

    _configure_torch_threads(threads)
    hf_dir = _resolve_hf_dir(model, hf_dir)
    if hf_dir:
        path = Path(hf_dir)
        if not path.is_absolute():
            path = base_dir() / path
        install_local_transformer(path.resolve())

    register_legacy_components()
    nlp = _load_spacy_model(spacy, model)
    _ensure_bunsetu_recognizer(nlp)

    # リクエスト受付前にパイプラインの初期化を完了させる。
    nlp("これはテストです。")
    return nlp


def collect_boundaries(doc, line: str) -> list[int]:
    from ginza import bunsetu_spans

    boundaries: set[int] = set()
    for sent in doc.sents:
        for span in bunsetu_spans(sent):
            pos = span.start_char
            if 0 < pos < len(line):
                boundaries.add(pos)
    return sorted(boundaries)


def analyze_line(nlp, line: str) -> list[int]:
    if not line:
        return []
    return collect_boundaries(nlp(line), line)


def analyze_lines(nlp, lines: Iterable[str]) -> list[list[int]]:
    materialized = list(lines)
    results: list[list[int]] = [[] for _ in materialized]
    non_empty = [(i, line) for i, line in enumerate(materialized) if line]
    if not non_empty:
        return results
    try:
        for (index, line), doc in zip(non_empty, nlp.pipe([line for _, line in non_empty], batch_size=8)):
            results[index] = collect_boundaries(doc, line)
        return results
    except Exception:
        LOGGER.exception("batch analysis failed; retrying each line separately")
    # 1行で例外が発生してもリクエスト全体が失敗しないよう、行単位で再試行する。
    for index, line in non_empty:
        try:
            docs = list(nlp.pipe([line], batch_size=1))
            if docs:
                results[index] = collect_boundaries(docs[0], line)
        except Exception:
            LOGGER.exception("line analysis failed")
            results[index] = []
    return results


def version_of(distribution: str) -> str:
    try:
        from importlib.metadata import version

        return version(distribution)
    except Exception:
        return "unknown"


def setup_logging() -> None:
    """stderrへのログ出力のみを設定する。

    ファイルログは出力しない。C側はstderrをOutputDebugStringへ転送する。
    """
    logging.basicConfig(
        level=logging.INFO,
        format="%(asctime)s %(levelname)s %(message)s",
        handlers=[logging.StreamHandler(sys.stderr)],
        force=True,
    )


def setup_protocol_stdout() -> BinaryIO:
    """Pythonのstdoutをstderrに差し替え、専用のバイナリストリームを返す。

    spaCyとその依存パッケージはstdoutに出力する場合がある。プロトコルストリームへの混入を防ぐため、
    差し替え前に元のstdoutのファイルディスクリプタを複製する。
    """
    raw = sys.stdout
    if raw is None:
        raise RuntimeError("stdout is not available")
    buffer = raw.buffer if hasattr(raw, "buffer") else raw
    fd = os.dup(buffer.fileno())
    protocol = os.fdopen(fd, "wb", buffering=0)
    sys.stdout = sys.stderr
    return protocol


def run_protocol(args: argparse.Namespace) -> int:
    setup_logging()
    protocol = setup_protocol_stdout()
    input_stream = sys.stdin.buffer

    try:
        frame = read_frame(input_stream)
    except Exception:
        LOGGER.exception("failed to read CONFIG")
        return 1
    if frame is None:
        LOGGER.error("stdin closed before CONFIG")
        return 1
    frame_type, request_id, payload = frame
    if frame_type != FRAME_CONFIG:
        LOGGER.error("expected CONFIG, got frame type %d", frame_type)
        write_frame(protocol, FRAME_ERROR, request_id, make_error_payload("expected CONFIG"))
        return 1

    try:
        protocol_version, threads, model = parse_config(payload)
        if protocol_version != PROTOCOL_VERSION:
            raise ProtocolError(
                f"protocol mismatch: helper={PROTOCOL_VERSION} client={protocol_version}"
            )
        configure_threads(threads)
        nlp = load_nlp(model, args.hf_dir, args.threads)
    except Exception as e:
        LOGGER.exception("initialization failed")
        write_frame(protocol, FRAME_ERROR, request_id, make_error_payload(str(e)))
        return 1

    write_frame(
        protocol,
        FRAME_READY,
        0,
        make_ready_payload(model, version_of("ginza"), version_of("spacy")),
    )
    LOGGER.info("ready: model=%s", model)

    while True:
        try:
            frame = read_frame(input_stream)
        except Exception:
            LOGGER.exception("failed to read frame")
            return 1
        if frame is None:
            LOGGER.info("stdin closed")
            return 0
        frame_type, request_id, payload = frame
        if frame_type != FRAME_ANALYZE:
            LOGGER.warning("unknown frame type: %d", frame_type)
            write_frame(protocol, FRAME_ERROR, request_id, make_error_payload("unknown frame"))
            continue
        try:
            lines = parse_analyze_payload(payload)
            boundaries = analyze_lines(nlp, lines)
            write_frame(protocol, FRAME_RESULT, request_id, make_result_payload(boundaries))
        except Exception as e:
            LOGGER.exception("analyze failed")
            write_frame(protocol, FRAME_ERROR, request_id, make_error_payload(str(e)))


def run_selftest(args: argparse.Namespace) -> int:
    setup_logging()
    try:
        configure_threads(args.threads)
        nlp = load_nlp(args.model, args.hf_dir, args.threads)
        text = args.text or "この週末は雪が降るようです。"
        boundaries = analyze_line(nlp, text)
        print(json.dumps({"model": args.model, "text": text, "boundaries": boundaries}, ensure_ascii=False))
        return 0
    except Exception as e:
        LOGGER.exception("selftest failed")
        print(f"selftest failed: {e}", file=sys.stderr)
        return 1


def run_list_models() -> int:
    models = base_dir() / "models"
    names: list[str] = []
    if models.is_dir():
        names = sorted(p.name for p in models.iterdir() if p.is_dir())
    print(json.dumps({"models": names}, ensure_ascii=False))
    return 0


def run_version() -> int:
    print(
        json.dumps(
            {
                "protocol_version": PROTOCOL_VERSION,
                "python": sys.version.split()[0],
                "ginza": version_of("ginza"),
                "spacy": version_of("spacy"),
            },
            ensure_ascii=False,
        )
    )
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="PSDToolKit GiNZA helper")
    parser.add_argument("--model", default="ja_ginza")
    parser.add_argument("--hf-dir", default="", help="Local Hugging Face transformer snapshot directory")
    parser.add_argument("--threads", type=int, default=1)
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("--list-models", action="store_true")
    parser.add_argument("--version", action="store_true")
    parser.add_argument("--text", default="")
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    add_local_site_packages()
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.list_models:
        return run_list_models()
    if args.version:
        return run_version()
    if args.selftest:
        return run_selftest(args)
    return run_protocol(args)


if __name__ == "__main__":
    raise SystemExit(main())
