"""GiNZAアドオンのポータブルPython版をビルドする。

クリーンなチェックアウトから、次の公式配布物を取得して組み立てる。

- python.org: Windows埋め込みPython 3.13.2
- PyPI: ja_ginza / ja_ginza_electra / ja_ginza_bert_largeと依存パッケージ

Electra / BERT LargeのTransformer解析用のデータ (重み)はビルド時には取得せず、
インストール先で高精度版セットアップ.batを実行したときにHugging Face Hubから取得する。

生成物はbuild/ginza/ に配置し、最終zipだけをdist/packages/ に出力する。
src/ginza/ にはソースと固定情報だけを残す。
"""

from __future__ import annotations

import argparse
import email.message
import email.parser
import hashlib
import os
import re
import shutil
import subprocess
import sys
import urllib.request
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GINZA = ROOT / "src" / "ginza"
BUILD_ROOT = ROOT / "build" / "ginza"
VENVS = BUILD_ROOT / "venvs"
VENV_BASE = VENVS / "base"
VENV_ELECTRA = VENVS / "electra"
VENV_BERT_LARGE = VENVS / "bert-large"
CACHE = BUILD_ROOT / "cache"
BUILD = BUILD_ROOT / "packages"
DIST = ROOT / "dist" / "packages"
SEVEN_ZIP = ROOT / "build" / "tools" / "7z2603-windows" / "7za.exe"
NATIVE_DLL = ROOT / "build" / "i686" / "out" / "script" / "PSDToolKit" / "PSDToolKitGinzaNative.dll"
NATIVE_WARMUP_AUF = ROOT / "build" / "i686" / "out" / "GinzaWarmup.auf"

LOCK_BASE = GINZA / "requirements-lock.txt"
LOCK_ELECTRA = GINZA / "requirements-electra-lock.txt"
LOCK_BERT_LARGE = GINZA / "requirements-bert-large-lock.txt"
HF_MANIFEST = GINZA / "hf-electra.json"
HF_BERT_LARGE_MANIFEST = GINZA / "hf-bert-large.json"
SETUP_HQ_BAT_TEMPLATE = GINZA / "setup_hq.bat.in"
SETUP_HQ_SCRIPT = GINZA / "setup_hq.py"
README_HQ = GINZA / "README-HQ.txt"
LICENSE_SOURCE = GINZA / "LICENSES"
DOC = ROOT / "README.md"

PYTHON_EXECUTABLE = "python.exe"
DIST_INFO_SUFFIX = ".dist-info"
LICENSE_TXT_FILENAME = "LICENSE.txt"
JA_GINZA_MODEL_NOTICE = "JA-GINZA-MODEL.txt"
BERT_LARGE_MODEL_NOTICE = "BERT-LARGE-MODEL.txt"
SUDACHI_DICT_LEGAL_NOTICE = "SUDACHI-DICT-LEGAL.txt"
GINZA_SERVER_SCRIPT = "ginza_server.py"
GINZA_SERVER_ELECTRA_SCRIPT = "ginza_server_electra.py"

# ネイティブDLLと埋め込みPythonに同梱するサードパーティ製ライブラリのライセンスファイル。
NATIVE_LICENSE_FILES = (
    "AviUtl-Plugin-SDK-license.txt",
    "LLVM-runtime.txt",
    "Lua-5.1-COPYRIGHT.txt",
    "MinGW-w64-runtime.txt",
    "OpenSSL-LICENSE.txt",
    "TinyCThread-LICENSE.txt",
    "hashmap.c-LICENSE.txt",
    "nanoprintf-LICENSE.txt",
    "ovbase-LICENSE.txt",
    "ovutil-LICENSE.txt",
    "xxHash-LICENSE.txt",
)

# wheelの .dist-infoにライセンスファイルが含まれないパッケージに追加するライセンス。
STATIC_PYTHON_LICENSES = {
    "sudachipy": (
        ("LICENSE", LICENSE_SOURCE / "python" / "SudachiPy-LICENSE.txt"),
    ),
    "tokenizers": (
        ("LICENSE", LICENSE_SOURCE / "python" / "tokenizers-LICENSE.txt"),
        ("LICENSE.oniguruma", LICENSE_SOURCE / "python" / "Oniguruma-COPYING.txt"),
    ),
    "torch": (
        ("LICENSE.asmjit", LICENSE_SOURCE / "python" / "torch-AsmJit-LICENSE.md"),
        ("LICENSE.intel-openmp", LICENSE_SOURCE / "python" / "torch-Intel-OpenMP-LICENSE.txt"),
        (
            "THIRD_PARTY_PROGRAMS.intel-openmp.txt",
            LICENSE_SOURCE / "python" / "torch-Intel-OpenMP-third-party-programs.txt",
        ),
    ),
}

LICENSE_FILE_NAMES = (
    "LICENSE",
    LICENSE_TXT_FILENAME,
    "LICENSE.md",
    "LICENCE",
    "LICENCE.txt",
    "COPYING",
    "COPYING.txt",
    "NOTICE",
    "NOTICE.txt",
    "AUTHORS",
    "AUTHORS.txt",
    "COPYRIGHT",
    "COPYRIGHT.txt",
)

PYTHON_EMBED_URL = "https://www.python.org/ftp/python/3.13.2/python-3.13.2-embed-amd64.zip"
PYTHON_EMBED_ZIP = CACHE / "python-3.13.2-embed-amd64.zip"
PYTHON_EMBED_SIZE = 10854852
PYTHON_EMBED_SHA256 = "1e803610b140cbf69dfa2ceaaeb39651bef75a239c381289e827c30862a27b93"
USER_AGENT = {"User-Agent": "PSDToolKit-GiNZA-Build/1.0"}
PIP_VERSION = "26.3.1"
MAX_DOWNLOAD_BYTES = 4 * 1024 * 1024 * 1024

# ビルド専用ツールや重複するモデルパッケージは同梱しない。
BLOCK_PREFIXES = (
    "pip-",
    "setuptools-",
    "piplicenses",
    "pip_licenses",
    "pyinstaller",
    "pyinstaller_hooks_contrib",
    "altgraph",
    "pefile",
    "peutils",
    "pywin32_ctypes",
    "prettytable",
    "wcwidth",
    "ja_ginza",
)
BLOCK_NAMES = {
    "__pycache__",
    "pip",
    "setuptools",
    "pkg_resources",
    "pyinstaller",
    "pyinstaller-hooks-contrib",
    "ja_ginza",
    "_distutils_hack",
    "distutils-precedence.pth",
}
IGNORE = shutil.ignore_patterns(
    "__pycache__",
    "*.pyc",
    "*.pyi",
    "*.cpp",
    "*.c",
    "*.h",
    "*.hpp",
    "*.lib",
    "*.a",
    "*.f90",
    "*.pyx",
    "*.pxd",
    "conftest.py",
    "tests",
    "test",
)


def run(command: list[object], **kwargs) -> None:
    print("+", " ".join(str(item) for item in command))
    subprocess.run([str(item) for item in command], check=True, **kwargs)


def check_python(exe: object) -> bool:
    code = (
        "import sys;"
        "raise SystemExit(0 if sys.version_info[:2] == (3, 13) "
        "and sys.maxsize > 2**32 else 1)"
    )
    try:
        return subprocess.run([str(exe), "-c", code], capture_output=True).returncode == 0
    except OSError:
        return False


def find_python(explicit: str) -> str:
    if explicit:
        if not check_python(explicit):
            raise RuntimeError(
                f"{explicit} is not a 64-bit Python 3.13.x. "
                "Install Python 3.13.x or pass --python."
            )
        return explicit
    if check_python(sys.executable):
        return sys.executable
    try:
        result = subprocess.run(
            ["py", "-3.13", "-c", "import sys; print(sys.executable)"],
            capture_output=True,
            text=True,
        )
    except OSError:
        result = None
    if result is not None and result.returncode == 0:
        candidate = result.stdout.strip()
        if check_python(candidate):
            return candidate
    raise RuntimeError(
        "A 64-bit Python 3.13.x is required. "
        "Install Python 3.13.x or pass --python <path>."
    )


def ensure_venv(venv: Path, lock: Path, python_exe: str, refresh: bool) -> Path:
    venv_python = venv / "Scripts" / PYTHON_EXECUTABLE
    if refresh and venv.exists():
        print("removing", venv)
        shutil.rmtree(venv)
    if not venv_python.exists():
        venv.parent.mkdir(parents=True, exist_ok=True)
        run([python_exe, "-m", "venv", venv])
    if not check_python(venv_python):
        raise RuntimeError(
            f"{venv_python} is not a 64-bit Python 3.13.x. "
            "Run with --refresh after installing Python 3.13.x."
        )
    marker = venv / ".psdtoolkit-lock.sha256"
    lock_hash = sha256_file(lock)
    if marker.exists() and marker.read_text(encoding="ascii").strip() == lock_hash:
        print("venv up to date:", venv)
        return venv_python
    run([venv_python, "-m", "pip", "install", "--disable-pip-version-check", f"pip=={PIP_VERSION}"])
    run([venv_python, "-m", "pip", "install", "--disable-pip-version-check", "-r", lock])
    marker.write_text(lock_hash + "\n", encoding="ascii")
    return venv_python


def venv_site_packages(venv_python: Path) -> Path:
    return venv_python.parent.parent / "Lib" / "site-packages"


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def is_valid_cached_download(destination: Path, size: int | None, sha256: str | None) -> bool:
    if size is not None and destination.stat().st_size != size:
        return False
    if sha256 is not None:
        return sha256_file(destination) == sha256
    return True


def download_to_temporary(
    url: str,
    destination: Path,
    temporary: Path,
    limit: int,
    headers: dict[str, str] | None,
) -> None:
    request = urllib.request.Request(url, headers=headers or {})
    with urllib.request.urlopen(request, timeout=120) as response, temporary.open("wb") as stream:
        total = 0
        while True:
            chunk = response.read(1024 * 1024)
            if not chunk:
                break
            total += len(chunk)
            # 異常に大きな応答でディスクが圧迫されないよう、読み込み中も上限を確認する。
            if total > limit:
                raise RuntimeError(
                    f"download too large: {destination.name} exceeds {limit} bytes"
                )
            stream.write(chunk)


def verify_downloaded_file(
    destination: Path,
    temporary: Path,
    size: int | None,
    sha256: str | None,
) -> None:
    if size is not None and temporary.stat().st_size != size:
        raise RuntimeError(
            f"size mismatch: {destination.name} "
            f"({temporary.stat().st_size} != {size})"
        )
    if sha256 is not None:
        actual = sha256_file(temporary)
        if actual != sha256:
            raise RuntimeError(
                f"sha256 mismatch: {destination.name} ({actual} != {sha256})"
            )


def download_verified(
    url: str,
    destination: Path,
    size: int | None = None,
    sha256: str | None = None,
    headers: dict[str, str] | None = None,
) -> None:
    destination.parent.mkdir(parents=True, exist_ok=True)
    if destination.exists():
        if is_valid_cached_download(destination, size, sha256):
            print("cached", destination)
            return
        print("invalid cache, removing", destination)
        destination.unlink()

    print("downloading", url)
    temporary = destination.with_name(destination.name + ".part")
    limit = size if size is not None else MAX_DOWNLOAD_BYTES
    try:
        download_to_temporary(url, destination, temporary, limit, headers)
        verify_downloaded_file(destination, temporary, size, sha256)
        temporary.replace(destination)
    except Exception:
        temporary.unlink(missing_ok=True)
        raise


def download_runtime() -> Path:
    download_verified(
        PYTHON_EMBED_URL,
        PYTHON_EMBED_ZIP,
        size=PYTHON_EMBED_SIZE,
        sha256=PYTHON_EMBED_SHA256,
        headers=USER_AGENT,
    )
    return PYTHON_EMBED_ZIP


def extract_runtime(destination: Path) -> None:
    if destination.exists():
        shutil.rmtree(destination)
    destination.mkdir(parents=True)
    with zipfile.ZipFile(download_runtime()) as archive:
        archive.extractall(destination)
    for name in ("pythonw.exe", "python.cat"):
        path = destination / name
        if path.exists():
            path.unlink()
    runtime_python = destination / PYTHON_EXECUTABLE
    if not runtime_python.exists():
        raise RuntimeError(f"python.exe was not found in {destination}")
    result = subprocess.run(
        [str(runtime_python), "-I", "-c", "import sys; print('%d.%d' % sys.version_info[:2])"],
        capture_output=True,
        text=True,
    )
    if result.returncode != 0 or result.stdout.strip() != "3.13":
        raise RuntimeError(f"unexpected embedded Python: {result.stdout.strip()}")


def is_blocked(name: str) -> bool:
    lower = name.casefold()
    if lower in BLOCK_NAMES:
        return True
    return any(lower.startswith(prefix) for prefix in BLOCK_PREFIXES)


def copy_tree(source: Path, destination: Path) -> None:
    shutil.copytree(source, destination, ignore=IGNORE)


def copy_site_packages(
    source: Path,
    destination: Path,
    base_names: set[str] | None = None,
) -> None:
    destination.mkdir(parents=True, exist_ok=True)
    for entry in source.iterdir():
        name = entry.name
        lower = name.casefold()
        if lower in {value.casefold() for value in BLOCK_NAMES}:
            continue
        if is_blocked(name):
            continue
        if base_names is not None and lower in base_names:
            continue
        target = destination / name
        if entry.is_dir():
            copy_tree(entry, target)
        else:
            if lower == "isympy.py":
                continue
            shutil.copy2(entry, target)


def remove_empty_dirs(root: Path) -> None:
    for directory in sorted((path for path in root.rglob("*") if path.is_dir()), reverse=True):
        try:
            directory.rmdir()
        except OSError:
            pass


def model_dir(venv_python: Path, package: str) -> Path:
    code = (
        "from spacy.util import get_package_path;"
        f"p=get_package_path({package!r});"
        "print(p)"
    )
    result = subprocess.run(
        [str(venv_python), "-c", code],
        capture_output=True,
        text=True,
        check=True,
    )
    path = Path(result.stdout.strip())
    if (path / "config.cfg").exists():
        return path
    for child in path.iterdir():
        if child.is_dir() and (child / "config.cfg").exists():
            return child
    raise RuntimeError(f"model package not found: {package} ({path})")


def copy_model(source: Path, destination: Path) -> None:
    if destination.exists():
        shutil.rmtree(destination)
    shutil.copytree(source, destination)


def render_hq_bat() -> str:
    """高精度版セットアップ.batの内容を返す。"""
    template = SETUP_HQ_BAT_TEMPLATE.read_text(encoding="utf-8")
    if "@@" in template:
        raise RuntimeError("setup_hq.bat.in must not contain placeholders")
    return template.replace("\r\n", "\n").replace("\n", "\r\n")


def normalize_distribution_name(name: str) -> str:
    return re.sub(r"[-_.]+", "-", name).lower()


def extract_license(message: email.message.Message) -> str:
    license_value = (message.get("License-Expression") or "").strip()
    if not license_value:
        raw_license = (message.get("License") or "").strip()
        if raw_license:
            license_value = raw_license.splitlines()[0].strip()
    if not license_value:
        for classifier in message.get_all("Classifier") or []:
            if classifier.startswith("License ::"):
                return classifier.rsplit("::", 1)[-1].strip()
    return license_value


def extract_project_url(message: email.message.Message) -> str:
    url = (message.get("Home-page") or "").strip()
    if url:
        return url
    project_urls = message.get_all("Project-URL") or []
    for project_url in project_urls:
        parts = [part.strip() for part in project_url.split(",", 1)]
        if len(parts) == 2 and parts[0].lower() in {"homepage", "source", "repository"}:
            url = parts[1]
            break
    if not url and project_urls and "," in project_urls[0]:
        url = project_urls[0].split(",", 1)[1].strip()
    return url


def parse_distribution_metadata(dist_info: Path) -> dict[str, object]:
    metadata_path = dist_info / "METADATA"
    if not metadata_path.exists():
        return {
            "name": dist_info.name[: -len(DIST_INFO_SUFFIX)],
            "version": "",
            "license": "",
            "url": "",
        }
    message = email.parser.Parser().parsestr(
        metadata_path.read_text(encoding="utf-8", errors="replace")
    )
    return {
        "name": (message.get("Name") or dist_info.name[: -len(DIST_INFO_SUFFIX)]).strip(),
        "version": (message.get("Version") or "").strip(),
        "license": extract_license(message) or "See license files",
        "url": extract_project_url(message),
    }


def collect_distribution_license_files(dist_info: Path) -> list[tuple[Path, str]]:
    collected: list[tuple[Path, str]] = []
    for path in sorted(dist_info.rglob("*")):
        if not path.is_file():
            continue
        relative = path.relative_to(dist_info)
        if relative.parts[0] == "licenses" or path.name in LICENSE_FILE_NAMES:
            collected.append((path, relative.as_posix()))
    return collected


def write_python_dependencies_markdown(
    destination: Path, rows: list[tuple[str, str, str, str, list[str]]]
) -> None:
    lines = [
        "# Python dependencies",
        "",
        "This package bundles the Python distributions listed below.",
        "The full license texts and notice files are stored under `python/`.",
        "",
        "| Name | Version | License | Project URL | License files |",
        "|------|---------|---------|-------------|---------------|",
    ]
    for name, version, license_value, url, files in sorted(rows, key=lambda item: item[0].casefold()):
        escaped_name = name.replace("|", "\\|")
        escaped_license = license_value.replace("|", "\\|").replace("\n", " ")
        file_list = ", ".join(f"`{path}`" for path in files) if files else "-"
        lines.append(f"| {escaped_name} | {version} | {escaped_license} | {url} | {file_list} |")
    lines.append("")
    (destination / "PYTHON-DEPENDENCIES.md").write_text("\n".join(lines), encoding="utf-8")


def generate_licenses(
    destination: Path,
    site_packages: Path,
    model_notices: list[str] | None = None,
    include_native: bool = False,
) -> None:
    if destination.exists():
        shutil.rmtree(destination)
    destination.mkdir(parents=True)
    # PSDToolKit上流のLICENSE原文を配置する (本アドオンのLICENSEとは別物)。
    shutil.copy2(LICENSE_SOURCE / "PSDTOOLKIT-LICENSE.txt", destination / "PSDTOOLKIT-LICENSE.txt")

    if include_native:
        native_destination = destination / "native"
        native_destination.mkdir(parents=True)
        for name in NATIVE_LICENSE_FILES:
            shutil.copy2(LICENSE_SOURCE / "native" / name, native_destination / name)

    for notice_name in model_notices or []:
        shutil.copy2(LICENSE_SOURCE / notice_name, destination / notice_name)

    python_destination = destination / "python"
    python_destination.mkdir(parents=True)
    rows: list[tuple[str, str, str, str, list[str]]] = []
    dist_infos = sorted(path for path in site_packages.glob("*.dist-info") if path.is_dir())
    for dist_info in dist_infos:
        info = parse_distribution_metadata(dist_info)
        name = str(info["name"])
        version = str(info["version"])
        normalized = normalize_distribution_name(name)
        target_dir_name = dist_info.name[: -len(DIST_INFO_SUFFIX)]
        target_dir = python_destination / target_dir_name
        target_dir.mkdir(parents=True, exist_ok=True)

        recorded_files: list[str] = []
        for source_path, relative_name in collect_distribution_license_files(dist_info):
            target_path = target_dir / relative_name
            target_path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source_path, target_path)
            recorded_files.append(f"python/{target_dir_name}/{relative_name}")

        for extra_name, extra_source in STATIC_PYTHON_LICENSES.get(normalized, ()):
            target_path = target_dir / extra_name
            target_path.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(extra_source, target_path)
            recorded_files.append(f"python/{target_dir_name}/{extra_name}")

        if not recorded_files:
            raise RuntimeError(f"license file not found for bundled distribution: {dist_info.name}")
        rows.append((name, version, str(info["license"]), str(info["url"]), sorted(recorded_files)))

    write_python_dependencies_markdown(destination, rows)


def printable(text: str, stream) -> str:
    encoding = getattr(stream, "encoding", None) or "utf-8"
    return text.encode(encoding, "replace").decode(encoding, "replace")


def run_selftest(
    runtime: Path,
    script: Path,
    model: Path,
    hf_dir: Path | None = None,
) -> None:
    command = [
        runtime / PYTHON_EXECUTABLE,
        "-I",
        "-u",
        "-B",
        script,
        "--selftest",
        "--model",
        model,
    ]
    if hf_dir is not None:
        command += ["--hf-dir", hf_dir]
    print("selftest:", " ".join(str(item) for item in command))
    environment = {**os.environ, "PYTHONIOENCODING": "utf-8"}
    result = subprocess.run(
        command,
        cwd=str(script.parent),
        capture_output=True,
        env=environment,
    )
    stdout = result.stdout.decode("utf-8", "replace")
    stderr = result.stderr.decode("utf-8", "replace")
    print(printable(stdout.strip(), sys.stdout))
    if result.returncode != 0:
        print(printable(stderr.strip(), sys.stderr), file=sys.stderr)
        raise RuntimeError(f"selftest failed: {script}")


def zip_dir(source: Path, destination: Path) -> None:
    if destination.exists():
        destination.unlink()
    run([SEVEN_ZIP, "a", "-tzip", "-mx=1", destination, "*"], cwd=source)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Build the GiNZA add-on packages.")
    parser.add_argument("--python", default="", help="64-bit Python 3.13.x used to create the build venvs")
    parser.add_argument("--refresh", action="store_true", help="Recreate the build venvs and redownload cached files")
    parser.add_argument("--no-zip", action="store_true", help="Create the staging directories but not the zip files")
    args = parser.parse_args(argv)

    for path in (
        SEVEN_ZIP,
        NATIVE_DLL,
        NATIVE_WARMUP_AUF,
        DOC,
        LOCK_BASE,
        LOCK_ELECTRA,
        LOCK_BERT_LARGE,
        HF_MANIFEST,
        HF_BERT_LARGE_MANIFEST,
        SETUP_HQ_BAT_TEMPLATE,
        SETUP_HQ_SCRIPT,
        README_HQ,
        LICENSE_SOURCE / "PSDTOOLKIT-LICENSE.txt",
        LICENSE_SOURCE / "ELECTRA-MODEL.txt",
        LICENSE_SOURCE / BERT_LARGE_MODEL_NOTICE,
        LICENSE_SOURCE / JA_GINZA_MODEL_NOTICE,
        LICENSE_SOURCE / SUDACHI_DICT_LEGAL_NOTICE,
        LICENSE_SOURCE / "native",
        LICENSE_SOURCE / "python",
        ROOT / "LICENSE",
    ):
        if not path.exists():
            raise RuntimeError(f"required file not found: {path}")

    python_exe = find_python(args.python)
    print("build python:", python_exe)
    if args.refresh and CACHE.exists():
        print("removing", CACHE)
        shutil.rmtree(CACHE)
    base_python = ensure_venv(VENV_BASE, LOCK_BASE, python_exe, args.refresh)
    electra_python = ensure_venv(VENV_ELECTRA, LOCK_ELECTRA, python_exe, args.refresh)
    bert_large_python = ensure_venv(VENV_BERT_LARGE, LOCK_BERT_LARGE, python_exe, args.refresh)

    if BUILD.exists():
        shutil.rmtree(BUILD)
    if not args.no_zip and DIST.exists():
        shutil.rmtree(DIST)

    lite = BUILD / "lite"
    hq = BUILD / "hq"
    ginza_lite = lite / "script" / "PSDToolKit" / "ginza"
    ginza_lite.mkdir(parents=True)

    print("assembling runtime")
    extract_runtime(ginza_lite / "runtime")

    print("assembling base site-packages")
    copy_site_packages(venv_site_packages(base_python), ginza_lite / "site-packages")
    remove_empty_dirs(ginza_lite / "site-packages")
    base_names = {path.name.casefold() for path in (ginza_lite / "site-packages").iterdir()}

    print("copying standard model")
    copy_model(model_dir(base_python, "ja_ginza"), ginza_lite / "models" / "ja_ginza")

    print("generating license lists")
    generate_licenses(
        ginza_lite / "LICENSES",
        ginza_lite / "site-packages",
        [JA_GINZA_MODEL_NOTICE, SUDACHI_DICT_LEGAL_NOTICE],
        include_native=True,
    )

    print("copying entry scripts and add-on files")
    shutil.copy2(GINZA / GINZA_SERVER_SCRIPT, ginza_lite / GINZA_SERVER_SCRIPT)

    (lite / "PSDToolKit").mkdir(parents=True, exist_ok=True)
    shutil.copy2(
        GINZA.parent / "exa" / "SubtitleGinza.exa",
        lite / "PSDToolKit" / "字幕表示（GiNZA）.exa",
    )
    shutil.copy2(
        GINZA.parent / "exa" / "SubtitleFastGinza.exa",
        lite / "PSDToolKit" / "字幕表示（キャッシュ）（GiNZA）.exa",
    )
    shutil.copy2(
        GINZA.parent / "lua" / "PSDToolKitGinza.lua",
        lite / "script" / "PSDToolKit" / "PSDToolKitGinza.lua",
    )
    shutil.copy2(
        GINZA.parent / "lua" / "PSDToolKitGinzaSettings.lua",
        lite / "script" / "PSDToolKit" / "PSDToolKitGinzaSettings.lua",
    )
    shutil.copy2(
        GINZA.parent / "lua" / "GinzaWarmup.lua",
        lite / "script" / "PSDToolKit" / "GinzaWarmup.lua",
    )
    shutil.copy2(NATIVE_DLL, lite / "script" / "PSDToolKit" / "PSDToolKitGinzaNative.dll")
    (lite / "Plugins").mkdir(parents=True, exist_ok=True)
    shutil.copy2(NATIVE_WARMUP_AUF, lite / "Plugins" / "GinzaWarmup.auf")
    shutil.copy2(ROOT / "LICENSE", lite / LICENSE_TXT_FILENAME)
    shutil.copy2(DOC, lite / "README.md")

    print("assembling hq package")
    shutil.copytree(lite, hq)
    ginza_hq = hq / "script" / "PSDToolKit" / "ginza"

    print("assembling Electra site-packages")
    copy_site_packages(
        venv_site_packages(electra_python),
        ginza_hq / "site-packages-electra",
        base_names,
    )
    remove_empty_dirs(ginza_hq / "site-packages-electra")
    electra_names = base_names | {
        path.name.casefold() for path in (ginza_hq / "site-packages-electra").iterdir()
    }

    # hqでは共通のTransformer実行環境をsite-packages-electraに集約し、
    # site-packages-bert-largeにはBERT Large固有のパッケージだけを配置する。
    print("assembling BERT Large site-packages")
    copy_site_packages(
        venv_site_packages(bert_large_python),
        ginza_hq / "site-packages-bert-large",
        electra_names,
    )
    remove_empty_dirs(ginza_hq / "site-packages-bert-large")

    print("copying high-accuracy models")
    copy_model(model_dir(electra_python, "ja_ginza_electra"), ginza_hq / "models" / "ja_ginza_electra")
    copy_model(
        model_dir(bert_large_python, "ja_ginza_bert_large"),
        ginza_hq / "models" / "ja_ginza_bert_large",
    )

    print("generating high-accuracy license lists")
    generate_licenses(
        ginza_hq / "LICENSES-electra",
        ginza_hq / "site-packages-electra",
        [JA_GINZA_MODEL_NOTICE, "ELECTRA-MODEL.txt", SUDACHI_DICT_LEGAL_NOTICE],
    )
    generate_licenses(
        ginza_hq / "LICENSES-bert-large",
        ginza_hq / "site-packages-bert-large",
        [JA_GINZA_MODEL_NOTICE, BERT_LARGE_MODEL_NOTICE, SUDACHI_DICT_LEGAL_NOTICE],
    )

    print("copying high-accuracy entry scripts and setup files")
    shutil.copy2(GINZA / GINZA_SERVER_ELECTRA_SCRIPT, ginza_hq / GINZA_SERVER_ELECTRA_SCRIPT)
    shutil.copy2(
        GINZA / "ginza_server_bert_large.py", ginza_hq / "ginza_server_bert_large.py"
    )
    shutil.copy2(SETUP_HQ_SCRIPT, ginza_hq / SETUP_HQ_SCRIPT.name)
    shutil.copy2(HF_MANIFEST, ginza_hq / HF_MANIFEST.name)
    shutil.copy2(HF_BERT_LARGE_MANIFEST, ginza_hq / HF_BERT_LARGE_MANIFEST.name)
    shutil.copy2(README_HQ, hq / "README-HQ.txt")
    # バッチファイル内の日本語メッセージをコンソールで正しく表示するため、Shift_JIS（CP932）で出力する。
    (ginza_hq / "高精度版セットアップ.bat").write_text(
        render_hq_bat(),
        encoding="cp932",
        newline="",
    )

    print("running selftests")
    run_selftest(
        ginza_lite / "runtime",
        ginza_lite / GINZA_SERVER_SCRIPT,
        ginza_lite / "models" / "ja_ginza",
    )

    if not args.no_zip:
        DIST.mkdir(parents=True, exist_ok=True)
        zip_dir(lite, DIST / "PSDToolKit-GiNZA-lite.zip")
        zip_dir(hq, DIST / "PSDToolKit-GiNZA-hq.zip")

    for label, path in (("lite", lite), ("hq", hq)):
        size = sum(file.stat().st_size for file in path.rglob("*") if file.is_file())
        print(f"{label}: {size / 1048576:.1f} MB")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
