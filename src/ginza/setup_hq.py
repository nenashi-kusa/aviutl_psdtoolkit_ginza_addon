r"""高精度モデル（Electra / BERT Large）の解析用のデータをダウンロードする。

PSDToolKit-GiNZA-hqに同梱され、高精度版セットアップ.batから同梱の埋め込みPythonで実行する。
Hugging Face Hubの標準キャッシュ（既定: %USERPROFILE%\.cache\huggingface\hub）へ
固定リビジョンのファイルを取得し、hf-electra.json / hf-bert-large.jsonに記録した
サイズとSHA-256で検証する。
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
from pathlib import Path

# ダウンロード対象。値は (マニフェストファイル名, 表示名)。
TARGETS = {
    "electra": ("hf-electra.json", "Electra"),
    "bert-large": ("hf-bert-large.json", "BERT Large"),
}
TARGET_ORDER = ("electra", "bert-large")


def base_dir() -> Path:
    """セットアップスクリプトが置かれているディレクトリを返す。"""
    return Path(__file__).resolve().parent


def add_site_packages(name: str) -> None:
    """同梱のsite-packagesディレクトリがあればsys.pathに追加する。"""
    local = base_dir() / name
    if local.is_dir() and str(local) not in sys.path:
        sys.path.insert(0, str(local))


def prepare_site_packages() -> None:
    """同梱のPythonパッケージを読み込めるようにする。"""
    add_site_packages("site-packages")
    add_site_packages("site-packages-electra")
    add_site_packages("site-packages-bert-large")


def default_cache_dir() -> Path:
    """Hugging Face Hubの標準キャッシュディレクトリを返す。"""
    return Path.home() / ".cache" / "huggingface" / "hub"


def hf_snapshot_dir(cache_dir: Path, repo_id: str, revision: str) -> Path:
    """Hugging Face Hubキャッシュ内のスナップショットディレクトリを返す。"""
    return cache_dir / ("models--" + repo_id.replace("/", "--")) / "snapshots" / revision


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def verify_file(path: Path, size: int, sha256: str) -> bool:
    """ファイルが存在し、サイズとSHA-256がマニフェストと一致するか確認する。"""
    try:
        if not path.is_file() or path.stat().st_size != size:
            return False
        return sha256_file(path) == sha256.lower()
    except OSError:
        return False


def load_manifest(path: Path) -> dict:
    """マニフェストを読み込み、必要な項目があるか確認する。"""
    if not path.is_file():
        raise RuntimeError(f"マニフェストが見つかりません: {path.name}")
    manifest = json.loads(path.read_text(encoding="utf-8"))
    if not manifest.get("repo_id") or not manifest.get("revision") or not manifest.get("files"):
        raise RuntimeError(f"マニフェストの内容が不正です: {path.name}")
    return manifest


def configure_console() -> None:
    """日本語を表示できないコードページでも、文字化けで異常終了しないようにする。"""
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="replace")
        except Exception:
            pass


def ensure_target(cache_dir: Path, key: str) -> str:
    """対象モデルの解析用のデータを確認し、不足分だけをダウンロードする。

    戻り値は "skipped"（ダウンロード済みのためスキップ）または "downloaded"。
    """
    manifest_name, label = TARGETS[key]
    manifest = load_manifest(base_dir() / manifest_name)
    repo_id = str(manifest["repo_id"])
    revision = str(manifest["revision"])
    files = manifest["files"]
    snapshot = hf_snapshot_dir(cache_dir, repo_id, revision)

    print(f"{label} の解析用のデータを確認しています...")
    if all(
        verify_file(snapshot / name, int(info["size"]), str(info["sha256"]))
        for name, info in files.items()
    ):
        print(f"[スキップ] {label} の解析用のデータはダウンロード済みです。")
        return "skipped"

    # ダウンロードに不要なテレメトリ送信と英語の警告表示を抑制する。
    os.environ.setdefault("HF_HUB_DISABLE_TELEMETRY", "1")
    os.environ.setdefault("HF_HUB_DISABLE_SYMLINKS_WARNING", "1")
    os.environ.setdefault("HF_HUB_VERBOSITY", "error")
    print(f"[ダウンロード] {label} の解析用のデータを取得します。")
    try:
        from huggingface_hub import hf_hub_download
    except Exception as exc:
        raise RuntimeError(f"huggingface_hub を読み込めませんでした: {exc}") from exc

    for name, info in files.items():
        size = int(info["size"])
        sha256 = str(info["sha256"])
        target = snapshot / name
        if verify_file(target, size, sha256):
            continue
        force = target.is_symlink() or target.exists()
        if force:
            # 展開先に壊れたファイルが残っている場合は取り除き、blobごと取得し直す。
            print(f"  [再取得] {name} は検証できなかったため取得し直します。")
            try:
                target.unlink()
            except OSError:
                pass
        else:
            print(f"  [取得] {name}")
        try:
            downloaded = hf_hub_download(
                repo_id=repo_id,
                filename=name,
                revision=revision,
                cache_dir=str(cache_dir),
                force_download=force,
            )
        except Exception as exc:
            raise RuntimeError(f"{label} の {name} のダウンロードに失敗しました: {exc}") from exc
        if not verify_file(Path(downloaded), size, sha256):
            raise RuntimeError(f"{label} の {name} を検証できませんでした。")
        print(f"  [完了] {name}")

    print(f"[完了] {label} の解析用のデータを取得しました。")
    return "downloaded"


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Download high-accuracy GiNZA transformer data")
    parser.add_argument(
        "--target",
        choices=("both",) + TARGET_ORDER,
        default="both",
        help="Download target: both, electra, or bert-large",
    )
    parser.add_argument("--cache-dir", default="", help="Hugging Face Hub cache directory")
    return parser


def main(argv: list[str] | None = None) -> int:
    configure_console()
    args = build_parser().parse_args(argv)
    cache_dir = Path(args.cache_dir) if args.cache_dir else default_cache_dir()
    prepare_site_packages()
    keys = TARGET_ORDER if args.target == "both" else (args.target,)
    results: list[tuple[str, str]] = []
    try:
        for key in keys:
            label = TARGETS[key][1]
            results.append((label, ensure_target(cache_dir, key)))
    except Exception as exc:
        print(f"[エラー] {exc}", file=sys.stderr)
        return 1

    print()
    print("=== セットアップ結果 ===")
    for label, status in results:
        text = "ダウンロード済みのためスキップ" if status == "skipped" else "ダウンロード完了"
        print(f"{label}: {text}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
