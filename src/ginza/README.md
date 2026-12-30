# GiNZAヘルパー（Portable Python版）

`PSDToolKitGinzaNative.dll`から起動されるGiNZA推論ヘルパーです。
通常はアドオンのzipに含まれているため、単体で配置する必要はありません。

このディレクトリにはソースとビルド定義だけを置きます。
GiNZAのモデルパッケージ、依存wheel、埋め込みPythonはビルド時に取得し、
`build/ginza/`配下へ展開します。Electra / BERT LargeのTransformer解析用のデータ (重み) は
ビルド時には取得せず、インストール先の`高精度版セットアップ.bat`でHugging Face Hubから
`%USERPROFILE%\.cache\huggingface\hub`へ取得します。

## 必要なもの

- Python 3.13.x（64-bit）
- ネットワーク接続（初回ビルド時）
- 7-Zip（`build\tools\7z2603-windows\7za.exe`）
- `PSDToolKitGinzaNative.dll`（プロジェクトルートの`build.ps1`で生成）

Portable版は埋め込みPython 3.13.2を同梱するため、ビルド環境のPythonも
3.13.x 64-bitに合わせてください。3.12以下ではバイナリ互換性がありません。

## ビルド

プロジェクトルートで実行します。

```powershell
.\build.ps1 -SkipNative
```

ネイティブDLLも含めてビルドする場合:

```powershell
.\build.ps1
```

`build.ps1`には次のオプションがあります（詳細はプロジェクトルートの`README.md`の「ビルド」節も参照してください）。

- `-ToolRoot <パス>`: cmake / ninja / llvm-mingwを含むディレクトリ。既定は`build\tools`です。
- `-SkipNative`: ネイティブDLLのビルドを省略し、既存の成果物（`PSDToolKitGinzaNative.dll`と `GinzaWarmup.auf`）を再利用してPortableパッケージのみをビルドします。このモードでは`-ToolRoot`配下のネイティブ用ツールは不要です。
- `-Refresh`: Pythonのビルド環境を再作成し、キャッシュファイルを再取得します。
- `-NoZip`: zipファイルを作成せず、ステージングディレクトリのみを作成します。
- `-Python <パス>`: ビルド環境の作成に使うPython 3.13.x 64-bitの実行ファイル。省略時はPATHの`python`です。

キャッシュを無視して環境を作り直す場合:

```powershell
.\build.ps1 -SkipNative -Refresh
```

Pythonを明示する場合:

```powershell
.\build.ps1 -SkipNative -Python C:\Python313\python.exe
```

### ビルド時に取得するもの

- python.org: `python-3.13.2-embed-amd64.zip`
- PyPI: `requirements-lock.txt` / `requirements-electra-lock.txt` / `requirements-bert-large-lock.txt`のパッケージ

取得したファイルは`build/ginza/cache`に保存し、SHA-256を検証します。
`requirements*.txt`は入力用、`requirements*-lock.txt`は動作確認済みの固定バージョンです。
依存を更新する場合はロックファイルも更新してください。

Electra / BERT Largeの解析用のデータ (重み) はビルド時に取得しません。
`hf-electra.json` / `hf-bert-large.json`の固定リビジョン・サイズ・SHA-256をマニフェストとしてhqに同梱し、
インストール先の`高精度版セットアップ.bat`から`setup_hq.py`（同梱runtimeの `huggingface_hub`）で
`%USERPROFILE%\.cache\huggingface\hub`へダウンロードします。

### 出力

```text
build/ginza/
  venvs/
  cache/
  packages/
    lite/
    hq/
dist/packages/
  PSDToolKit-GiNZA-lite.zip
  PSDToolKit-GiNZA-hq.zip
```

`build/ginza/`は再生成可能です。リポジトリには含めません。

## 構成

liteパッケージ（hqも同じ内容を内包）:

```text
Plugins/
  GinzaWarmup.auf     起動時ウォームアップと設定画面
script/PSDToolKit/
  PSDToolKitGinza.lua
  PSDToolKitGinzaSettings.lua  設定読み込みの共有モジュール
  GinzaWarmup.lua     起動時ウォームアップ処理
  PSDToolKitGinzaNative.dll
  ginza/
    runtime/          Windows埋め込みPython
    site-packages/    標準モデル用の依存パッケージ
    ginza_server.py   エントリーポイント
    models/ja_ginza/
    LICENSES/
```

hqパッケージで追加されるもの:

```text
script/PSDToolKit/ginza/
  site-packages-electra/   共通のTransformer実行環境
  site-packages-bert-large/ BERT Large固有のパッケージ
  ginza_server_electra.py
  ginza_server_bert_large.py
  models/ja_ginza_electra/
  models/ja_ginza_bert_large/
  hf-electra.json
  hf-bert-large.json
  setup_hq.py             解析用のデータのダウンロードスクリプト
  高精度版セットアップ.bat  メニューを表示してsetup_hq.pyを実行する
  LICENSES-electra/
  LICENSES-bert-large/
README-HQ.txt
```

hqでは重複を省くため、共通のTransformer実行環境を`site-packages-electra`に集約し、
`site-packages-bert-large`にはBERT Large固有のパッケージだけを配置します。
解析用のデータ (重み) はlite / hqのどちらにも含めず、`setup_hq.py`が`huggingface_hub`の
`hf_hub_download`で`%USERPROFILE%\.cache\huggingface\hub`に取得します。
ダウンロード時にUACの確認が表示されるのは、キャッシュにシンボリックリンクを作成するためです。

## 設定

設定はアドオン側の`script\PSDToolKit\setting.lua`で行います。

```lua
P.ginza_model       = "ja_ginza"
P.ginza_timeout_ms  = 150
P.ginza_force_break = true
P.ginza_threads     = 1
P.ginza_preload     = true
```

高精度モデル（mode 12）用の設定:

```lua
P.ginza_electra_model      = "ja_ginza_electra"
P.ginza_electra_timeout_ms = 2000
P.ginza_electra_preload    = false
```

最高精度モデル（mode 13）用の設定:

```lua
P.ginza_bert_large_model       = "ja_ginza_bert_large"
P.ginza_bert_large_timeout_ms  = 5000
P.ginza_bert_large_preload     = false
```

- 同梱のヘルパースクリプトが自動で使われます。パスを設定する必要はありません。
- `P.ginza_model`は`models\`配下のフォルダ名、またはモデルフォルダへのパスです。
- 標準では`ja_ginza`を同梱しています。`ja_ginza_electra`と`ja_ginza_bert_large`はhqパッケージに含まれます。
- Electra / BERT LargeのTransformer解析用のデータ (重み) はhqにも含まれないため、別途`高精度版セットアップ.bat`を実行してください。
- モデルにはGiNZAの`bunsetu_recognizer`が必要です。
- 指定したmodeに対応するGiNZAサーバーが利用できない場合は、文字単位の改行（mode 1）で折り返します。
- フォールバックが発生すると、`debug_print`経由で理由とともに`ptk: ginza: fallback ...`をコンソール出力します。コンソール出力は[patch.aul](https://github.com/nazonoSAUNA/patch.aul)の機能を使用すれば確認できます。同じフォールバック状態が続く間は再出力しません。ネイティブ処理に復帰したときは`ptk: ginza: recovered ...`を出力します。

### 起動時ウォームアップ

AviUtl起動時に`Plugins/GinzaWarmup.auf`が`GinzaWarmup.lua`を実行し、インストール済みで、設定画面で有効になっているサーバーを非同期で起動します。起動対象はAviUtlの
`設定`メニュー → `GiNZA Warmupの設定`にあるチェックボックスで切り替えられます。
設定は`script/PSDToolKit/ginza/GinzaWarmup.ini`に保存されます。
起動時ウォームアップは`setting.lua`ではなく、この設定画面で管理します。

## トラブルシューティング

- **折り返されない**: `runtime\python.exe`、`ginza_server.py`、`site-packages`、
  `models\ja_ginza`があるか確認してください。
- **モデルが見つからない**: `P.ginza_model`が正しいか確認してください。
- **mode 12がmode 1になる**: hqの展開と`高精度版セットアップ.bat`の実行を確認し、
  `ginza_server_electra.py`、`site-packages-electra`、`models\ja_ginza_electra`、
  `%USERPROFILE%\.cache\huggingface\hub\models--megagonlabs--transformers-ud-japanese-electra-base-ginza-v5.3\snapshots\`
  の`model.safetensors`を確認してください。
- **mode 13がmode 1になる**: hqの展開と`高精度版セットアップ.bat`の実行を確認し、
  `ginza_server_bert_large.py`、`site-packages-bert-large`、`site-packages-electra`、`models\ja_ginza_bert_large`、
  `%USERPROFILE%\.cache\huggingface\hub\models--megagonlabs--transformers-ud-japanese-bert-large-ginza\snapshots\`
  の`model.safetensors`を確認してください。
- **起動が遅い**: ウォームアップしていない場合は、初めてmode 11を使うときにモデルを読み込むため、数秒かかります。mode 13は数十秒かかることがあります。
- **起動時にウォームアップされない**: `Plugins/GinzaWarmup.auf`と`GinzaWarmup.lua`の有無、
 `GinzaWarmup.ini`の内容と設定画面のチェック状態、lite / hqの別、解析用のデータ (重み)の有無を確認してください。

## ライセンス

このアドオンの独自コードと、PSDToolKitの一部のコード（wordwrap / canvas / kerningなど）はMITライセンスです。
著作権表示とライセンス全文はリポジトリの`LICENSE`および各パッケージの`LICENSE.txt`を参照してください。

配布パッケージにはサードパーティ製のランタイム、ライブラリ、辞書、学習済みモデルが含まれており、
それぞれの個別ライセンスが適用されます。ライセンス全文、著作権表示、NOTICEは次のフォルダに含まれます。

- lite / hq共通: `script\PSDToolKit\ginza\LICENSES\`
  - `PYTHON-DEPENDENCIES.md`: 同梱するPythonパッケージの一覧
  - `python/`: 各Pythonパッケージのライセンス・NOTICE
  - `native/`: ネイティブDLL・プラグイン・埋め込みPythonの依存ライセンス
  - `JA-GINZA-MODEL.txt`、`SUDACHI-DICT-LEGAL.txt`: 学習済みモデルと辞書の情報
- hqのElectra用: `script\PSDToolKit\ginza\LICENSES-electra\`
- hqのBERT Large用: `script\PSDToolKit\ginza\LICENSES-bert-large\`

GiNZAおよび`ja_ginza` / `ja_ginza_electra` / `ja_ginza_bert_large`モデルはMITライセンスです。
Microsoft Distributable CodeやIntel OpenMP Runtimeなど、再頒布条件が定められたバイナリも含まれます。
これらは各ライセンスの条件に従って同梱されています。本アドオンのMITライセンスとは別に適用されます。
