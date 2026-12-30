# BERT Large用のポータブルPythonエントリーポイント。
#
# 標準パックのruntime/python.exeから -I付きで起動されるため、
# スクリプトディレクトリをsys.pathに追加してからginza_serverを読み込む。
# 実際の処理はginza_server.pyと共通で、CONFIGのモデル名に応じて
# site-packages-bert-largeが追加される。

from __future__ import annotations

import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from ginza_server import main  # noqa: E402


if __name__ == "__main__":
    raise SystemExit(main())
