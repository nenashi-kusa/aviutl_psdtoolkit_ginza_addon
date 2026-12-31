# PSDToolKit GiNZAアドオン

既存の[PSDToolKit](https://github.com/oov/aviutl_psdtoolkit)にファイルを追加するだけで、[GiNZA](https://github.com/megagonlabs/ginza)の文節境界を使った自動折り返しを
利用できるようにするアドオンです。
既存のPSDToolkitのファイルは変更しません。

## 動作環境

- AviUtl 1.10
- 拡張編集0.92
- PSDToolKit 0.2.0beta72
- patch.aul (r43謎さうなフォーク版73) と共存可能

## パッケージ構成

- `PSDToolKit-GiNZA-lite.zip`
  - 最小構成パッケージ。標準モデル`ja_ginza`を使う`mode 11`用です。
  - 高精度モデル (Electra / BERT Large) は含みません。
- `PSDToolKit-GiNZA-hq.zip`
  - フルパッケージ。標準モデルに加えて、Electra (`mode 12`) とBERT Large (`mode 13`) を含みます。
  - 最小構成 (lite) の内容をすべて含むため、liteが展開済みのAviUtlフォルダへそのまま上書きできます。
  - 重複を省くため、共通の実行環境を`site-packages-electra`に集約し、`site-packages-bert-large`にはBERT Large固有のパッケージだけを配置しています。
  - ElectraとBERT Largeの解析用のデータは含まないため、`mode 12` / `mode 13`を使う場合は`高精度版セットアップ.bat`の実行が必要です。

使えるmode:

- liteのみ: `mode 11`
- hq: `mode 11 / 12 / 13`

hqはliteを内包しているため、hqだけを展開しても`mode 11〜13`を使えます。
liteを展開した後にhqを上書き展開しても同じ内容になります (AviUtlを終了してから展開してください) 。

## インストール

1. PSDToolKit導入済みのAviUtlフォルダに、アドオンのzipを展開します。
   hqだけを展開する場合はliteの展開は不要です。liteが展開済みの場合は、そのままhqで上書きできます。
2. 次のファイルが追加されます (lite / hq共通) 。

```text
PSDToolKit/
  字幕表示 (GiNZA) .exa
  字幕表示 (キャッシュ)  (GiNZA) .exa
Plugins/
  GinzaWarmup.auf
script/
  PSDToolKit/
    PSDToolKitGinza.lua
    PSDToolKitGinzaSettings.lua
    GinzaWarmup.lua
    PSDToolKitGinzaNative.dll
    ginza/
      runtime/
      site-packages/
      ginza_server.py
      models/ja_ginza/
      LICENSES/
```

hqを展開すると、次が追加されます。

```text
script/
  PSDToolKit/
    ginza/
      site-packages-electra/
      site-packages-bert-large/
      ginza_server_electra.py
      ginza_server_bert_large.py
      models/ja_ginza_electra/
      models/ja_ginza_bert_large/
      hf-electra.json
      hf-bert-large.json
      setup_hq.py
      高精度版セットアップ.bat
      LICENSES-electra/
      LICENSES-bert-large/
README-HQ.txt
```

Electra / BERT Largeの解析用のデータはどのパッケージにも含まれていません。
`script\PSDToolKit\ginza\高精度版セットアップ.bat`を実行すると、`%USERPROFILE%\.cache\huggingface\hub`に作成されます。

## 起動時ウォームアップ

`Plugins\GinzaWarmup.auf`は、AviUtlの起動時にインストール済みのGiNZAサーバーを
バックグラウンドで事前起動します。バッチ出力を開始する前にモデルの読み込みを済ませておくことで、
プロジェクト読み込み直後の出力でも冒頭から折り返し結果を使えるようにします。

AviUtl本体の起動を遅らせることはありません。モデルの準備が完了するまでは、
文字単位の改行 (mode 1) で折り返します。

起動時にウォームアップするサーバーは、AviUtlの`設定`メニュー → `GiNZA Warmupの設定`にある
チェックボックスで切り替えられます。

- `AviUtl起動時にウォームアップする`
  - `標準GiNZA (mode 11) `
  - `GiNZA Electra (mode 12) `
  - `GiNZA BERT Large (mode 13) `

設定は`script\PSDToolKit\ginza\GinzaWarmup.ini`に保存され、次回のAviUtl起動時から反映されます。
liteのみの環境や、解析用のデータが未取得のElectra / BERT Largeは自動的にスキップされます。
複数のモデルを同時に常駐させるとメモリ使用量が増えます。必要に応じてチェックを外してください。

### GiNZA Monitor

AviUtlの`表示`メニュー → `GiNZA Monitorの表示`から、各GiNZAサーバーの起動状態を
確認できるウィンドウを表示できます。

- 標準GiNZA (mode 11) / GiNZA Electra (mode 12) / GiNZA BERT Large (mode 13) のそれぞれについて、
  状態と詳細を表示します。
- 状態は`未導入`、`停止中`、`起動中`、`準備完了`、`エラー`のいずれかです。
  準備完了時は読み込まれたモデル名とGiNZA / spaCy (GiNZAの実行基盤) のバージョン、エラー時はエラーの内容を表示します。
  未導入の場合は理由 (実行環境なし、解析用のデータ未取得、モデルファイルなし) を表示します。
- 表示中は1秒ごとに自動更新されます。閉じてもバックグラウンドで常駐は続きます。

## 使い方

`メディアオブジェクトの追加` → `PSDToolKit`から次のオブジェクトを選びます。

- `字幕表示（GiNZA）`
- `字幕表示（キャッシュ）（GiNZA） `

テキスト欄の`wordwrap.mode`を`11`にするとGiNZAの文節境界で折り返します。
`12`にすると高精度モデル`ja_ginza_electra`、`13`にすると最高精度モデル`ja_ginza_bert_large`で折り返します。

```lua
wordwrap = {
    mode = 11,            -- 0しない | 1する | 2禁則処理 | 3文節区切り | 11 GiNZA | 12 GiNZA Electra | 13 GiNZA BERT Large
    width = 800,          -- 折り返しの最大幅
    no_wrap_width = 0,    -- 改行なしの最大幅 (0無制限) 
    balance_ratio = 100,  -- 行の長さのばらつき許容値 (%) 。100無効 | 0均等
    model = "ja",         -- mode 3用。mode 11〜13では使いません
},
```

- **mode 0〜3**は既存のPSDToolKitの折り返しをそのまま使用します。
- **mode 11**は`PSDToolKitGinzaNative.dll`が`ja_ginza`で処理します。
- **mode 12**はhqの`ja_ginza_electra`で処理します。解析用のデータのダウンロードが必要です。
- **mode 13**はhqの`ja_ginza_bert_large`で処理します。解析用のデータのダウンロードが必要です。
- 指定したmodeに対応するGiNZAサーバーが利用できない場合は、文字単位の改行 (mode 1) で折り返します。
- フォールバックが発生すると、`debug_print`経由で理由とともに`ptk: ginza: fallback ...`をコンソール出力します。コンソール出力は[patch.aul](https://github.com/nazonoSAUNA/patch.aul)のコンソール表示機能で確認できます。同じフォールバック状態が続く間は再出力しません。ネイティブ処理に復帰したときは`ptk: ginza: recovered ...`を出力します。
- `no_wrap_width`はmode 11〜13用です。テキスト全体が`width`以内で`no_wrap_width`を超える場合、`no_wrap_width`付近で1回だけ改行します。`width`を超えるテキストでは無視されます。可視文字の間に既存の改行や絶対座標がある場合は適用されません (先頭・末尾の改行は無視されます)。`0`で無効、負数も無効、`width`を超える値は`width`扱いです。
- `balance_ratio`はmode 11〜13用です。行数を増やさない範囲で行幅を揃えます。`no_wrap_width`で入れた改行位置は`width`まで動かせます。目標の比率を満たせない場合は、行数を増やさない範囲で達成できる比率に緩和されます。`0`未満は`0`、`100`超は`100`として扱います。

### 高精度モデルの解析用のデータのセットアップ (mode 12 / 13) 

`PSDToolKit-GiNZA-hq.zip`には、ElectraとBERT Largeの解析用のデータが含まれていません。
hqを展開した後、次のbatファイルを実行してダウンロードしてください。

```bat
script\PSDToolKit\ginza\高精度版セットアップ.bat
```

batを実行すると、ダウンロードする対象を選択するメニューが表示されます。

- `1: 両方` (ElectraとBERT Large) 
- `2: Electraのみ`
- `3: BERT Largeのみ`

選択した対象がすでにダウンロード済みの場合は、ダウンロードをスキップします。
両方を選択して片方がダウンロード済みの場合も、ダウンロード済みのものだけスキップされます。

- ダウンロード先: `%USERPROFILE%\.cache\huggingface\hub`
  - Hugging Face Hubの標準キャッシュに、モデルごとのフォルダ (`models--megagonlabs--...`) として保存されます。
  - アドオンのフォルダ (`script\PSDToolKit\ginza\`) には保存されません。
  - AviUtlを別のユーザーで実行する場合は、そのユーザーの`%USERPROFILE%\.cache\huggingface\hub`を参照します。
- 必要な空き容量: Electra約0.4GB / BERT Large約1.3GB (両方で約1.7GB) 
- インターネット接続が必要です。
- Hugging Face Hubの固定リビジョンから取得し、各ファイルはサイズとSHA-256で検証されます。
- 失敗した場合は同じbatをもう一度実行してください。途中から再開できます。

#### 管理者権限 (UAC) と保存先について

`高精度版セットアップ.bat`を実行すると、**UACの確認ダイアログ**が表示されます。
これは、Hugging Faceのキャッシュでファイルの実体を共有する**シンボリックリンク**を作成する際に、管理者権限が必要なためです。

Hugging Faceのキャッシュは、実体ファイル (`blobs`) と、モデルごとの参照用フォルダ (`snapshots`) を
シンボリックリンクで共有する構造になっています。Windowsではシンボリックリンクの作成に
管理者権限 (またはWindowsの開発者モード) が必要です。管理者権限で実行すると、
同じデータを二重に持たずにキャッシュできます。

保存先は `%USERPROFILE%\.cache\huggingface\hub` です。状況ごとの動作は次のとおりです。

| 状況 | シンボリックリンク | 保存先と動作 |
| --- | --- | --- |
| 管理者権限を許可した場合 | 作成される | `%USERPROFILE%\.cache\huggingface\hub` の `blobs` に実体ファイルを1つだけ保存し、`snapshots` からシンボリックリンクで参照します。 |
| UACをキャンセルした場合 (管理者権限なし)  | 作成されない | batはそのまま続行し、実体ファイルを `snapshots` に直接保存します。通常は容量は増えませんが、同じファイルを複数のスナップショットから参照する場合はコピーが作られることがあります。 |
| 保存先がFAT32の場合 | 作成されない | ファイルシステムがシンボリックリンクに対応しないため、管理者権限で実行しても作成されません。管理者権限なしの場合と同様に実体ファイルとして保存されます。FAT32の1ファイル4GBまでという上限に対し、最大のファイルはBERT Largeの `model.safetensors` (約1.35GB) なので保存できます。 |
| 保存先がexFATの場合 | 作成されない | FAT32と同様にシンボリックリンクは作成されず、実体ファイルとして保存されます。1ファイルのサイズ上限はありません。 |
| 保存先がネットワークドライブの場合 | 作成されない (または失敗する)  | 実体ファイルとして保存されます。ネットワークが切断されているとモデルの読み込みに失敗します。 |
| 別ユーザーの管理者権限でUACを許可した場合 | 作成される | batは昇格前のユーザーの `%USERPROFILE%` を引き継ぐため、保存先は元のユーザーの `%USERPROFILE%\.cache\huggingface\hub` のままです。 |

- UACをキャンセルして管理者権限なしで実行しても動作に問題はありません。シンボリックリンクは作成されず、実体ファイルとして保存されます。
- 管理者権限で実行した場合でも、保存先がFAT32 / exFAT / ネットワークドライブの場合はシンボリックリンクが作成されず、実体ファイルとして保存されます。

### 高精度モデル (Electra) 

Electraはhqパッケージに含まれています。liteには含まれません。
`mode 12`を使うには、hqの展開と`高精度版セットアップ.bat`による解析用のデータの取得が必要です。
ダウンロード後は、実行時のネットワーク接続は不要です。
ウォームアップしていない場合、初回の`mode 12`使用時は、モデル読み込みのため数秒かかります。
読み込み中は文字単位の改行 (mode 1) で折り返し、準備完了後にmode 12の結果へ切り替わります。

`setting.lua` の設定例:

```lua
P.ginza_electra_model      = "ja_ginza_electra"
P.ginza_electra_timeout_ms = 2000
P.ginza_electra_preload    = false
```

高精度モデルは標準モデルより処理時間とメモリの使用量が多くなります。
GiNZA公式の目安では16GB以上のメモリが推奨されています。

### 最高精度モデル (BERT Large) 

BERT Largeはhqパッケージに含まれています。liteには含まれません。
`mode 13`を使うには、hqの展開と`高精度版セットアップ.bat`による解析用のデータの取得が必要です。
ウォームアップしていない場合、初回の`mode 13`使用時は、モデル読み込みのため数秒から数十秒かかります。
解析用のデータの準備ができるまでは文字単位の改行 (mode 1) で折り返します。

`setting.lua` の設定例:

```lua
P.ginza_bert_large_model       = "ja_ginza_bert_large"
P.ginza_bert_large_timeout_ms  = 5000
P.ginza_bert_large_preload     = false
```

BERT LargeはElectraよりさらに処理時間とメモリの使用量が多くなります。
GiNZA公式の目安では16GB以上のメモリが推奨されています。

### GiNZAの設定

`script\PSDToolKit\setting.lua` の `ginza_*` 設定が使えます。

```lua
P.ginza_model       = "ja_ginza"
P.ginza_timeout_ms  = 150
P.ginza_force_break = true
P.ginza_threads     = 1
P.ginza_preload     = true
```

同梱のヘルパースクリプトが自動で使われます。パスを設定する必要はありません。

オブジェクト単位で指定する場合は`wordwrap.ginza`を使います。

```lua
wordwrap = {
    mode = 11,            -- 12はElectra、13はBERT Large
    width = 800,
    no_wrap_width = 0,    -- 0で無効
    balance_ratio = 100,  -- 100で無効、0で均等
    ginza = {
        timeout_ms = 150,   -- mode 12は2000、mode 13は5000程度を推奨
        force_break = true,
    },
},
```

## 注意

- ファイルログは出力しません。エラーはstderrへ送られます。
- ウォームアップしていない場合、最初にmode 11を使ったとき、GiNZAモデルの読み込みに数秒かかることがあります。
  読み込みが終わるまでは文字単位の改行 (mode 1) で折り返します。
- mode 12 / 13はhqパッケージと `高精度版セットアップ.bat` による解析用のデータ (重み)の取得が必要です。
  liteのみの場合や、解析用のデータが未取得の場合、またはGiNZAサーバーがREADY状態でない場合はmode 1で折り返します。
- 高精度モデルは標準モデルより処理時間とメモリの使用量が多くなります。BERT Largeは特に多くのメモリを使用します。
- 起動時ウォームアップを有効にすると、選択したモデルはAviUtl起動中は常駐し続けます。メモリが不足する場合は設定画面で不要なモデルのチェックを外してください。
- 本アドオンは既存の`PSDToolKit.lua`の`subtitle:mes` / `mesfast2`を利用します。
  PSDToolKit側のAPIが変更された場合は、アドオン側の更新が必要になることがあります。
- ExEdit 0.92以外ではフォント情報の取得に失敗し、既定フォントで幅を計算する場合があります。

## アンインストール

追加した次のファイルとフォルダを削除してください。

- `PSDToolKit\字幕表示 (GiNZA) .exa`
- `PSDToolKit\字幕表示 (キャッシュ)  (GiNZA) .exa`
- `Plugins\GinzaWarmup.auf`
- `script\PSDToolKit\PSDToolKitGinza.lua`
- `script\PSDToolKit\PSDToolKitGinzaSettings.lua`
- `script\PSDToolKit\GinzaWarmup.lua`
- `script\PSDToolKit\PSDToolKitGinzaNative.dll`
- `script\PSDToolKit\ginza\`

hqを導入した場合も、`ginza`フォルダごと削除すれば高精度モデル用のファイル
 (`site-packages-electra`、`site-packages-bert-large`、`ginza_server_electra.py`、
`ginza_server_bert_large.py`、`models\ja_ginza_electra`、`models\ja_ginza_bert_large`、
`setup_hq.py`、`高精度版セットアップ.bat`、`hf-*.json`、`LICENSES-electra`、`LICENSES-bert-large`) も削除されます。
`README-HQ.txt`も不要であれば削除してください。

ダウンロードした解析用のデータはAviUtlのフォルダではなく、
`%USERPROFILE%\.cache\huggingface\hub`に残ります。削除する場合は、次のフォルダを削除してください
 (他の用途でHugging Face Hubを使っているモデルも同じ場所に保存されているため、必要なモデルのフォルダだけを削除してください) 。

- `%USERPROFILE%\.cache\huggingface\hub\models--megagonlabs--transformers-ud-japanese-electra-base-ginza-v5.3\`
- `%USERPROFILE%\.cache\huggingface\hub\models--megagonlabs--transformers-ud-japanese-bert-large-ginza\`

既存のPSDToolKitのファイルは変更されていないため、そのまま使い続けられます。

## トラブルシューティング

- 折り返されない
  - `script\PSDToolKit\ginza\runtime\python.exe`があるか確認してください。
  - `script\PSDToolKit\ginza\ginza_server.py`があるか確認してください。
  - `script\PSDToolKit\ginza\site-packages`があるか確認してください。
  - `P.ginza_preload = false`の場合は、初めてmode 11を使うときにモデルを読み込みます。
  - セキュリティソフトが`runtime\python.exe`やDLLをブロックしていないか確認してください。
- モデルが見つからない
  - `script\PSDToolKit\ginza\models\ja_ginza`があるか確認してください。
  - `P.ginza_model`の指定を確認してください。
- mode 12がmode 1になる
  - hqパッケージを展開しているか確認してください (liteには含まれません) 。
  - `script\PSDToolKit\ginza\高精度版セットアップ.bat`を実行し、完了しているか確認してください。
  - `script\PSDToolKit\ginza\ginza_server_electra.py`があるか確認してください。
  - `script\PSDToolKit\ginza\site-packages-electra`があるか確認してください。
  - `script\PSDToolKit\ginza\models\ja_ginza_electra`があるか確認してください。
  - `%USERPROFILE%\.cache\huggingface\hub\models--megagonlabs--transformers-ud-japanese-electra-base-ginza-v5.3\snapshots\`の下に`model.safetensors`があるか確認してください。
- mode 13がmode 1になる
  - hqパッケージを展開しているか確認してください (liteには含まれません) 。
  - `script\PSDToolKit\ginza\高精度版セットアップ.bat`を実行し、完了しているか確認してください。
  - `script\PSDToolKit\ginza\ginza_server_bert_large.py`があるか確認してください。
  - `script\PSDToolKit\ginza\site-packages-bert-large`と`site-packages-electra`があるか確認してください。
  - `script\PSDToolKit\ginza\models\ja_ginza_bert_large\config.cfg`があるか確認してください。
  - `%USERPROFILE%\.cache\huggingface\hub\models--megagonlabs--transformers-ud-japanese-bert-large-ginza\snapshots\`の下に`model.safetensors`があるか確認してください。
  - 高精度モデルは初回読み込みに数十秒かかることがあります。読み込み中は文字単位の改行 (mode 1) で折り返します。
  - `P.ginza_bert_large_model`の指定を確認してください。
- 起動時にウォームアップされない
  - `Plugins\GinzaWarmup.auf`があるか確認してください。
  - AviUtlの`設定`メニュー → `GiNZA Warmupの設定`のチェック状態を確認してください。
  - `script\PSDToolKit\ginza\GinzaWarmup.ini`の内容を確認してください。
  - liteのみの環境や、解析用のデータが未取得のElectra / BERT Largeは起動対象になりません。
  - AviUtlの`表示`メニュー → `GiNZA Monitorの表示`で、各サーバーの状態と理由を確認できます。
- 高精度モデルが重い
  - 初回のモデル読み込みには数秒から数十秒かかります。
  - `P.ginza_electra_preload = false` / `P.ginza_bert_large_preload = false`の場合は、それぞれのmodeを初めて使うときにモデルを読み込みます。
  - メモリ不足の場合はmode 12またはmode 11を使用してください。

## ビルド

ビルドにはPython 3.13.x 64-bitと、`build\tools`にあるCMake / Ninja / llvm-mingw / 7-Zipを使用します。

```powershell
.\build.ps1
```

### `build.ps1` のオプション

| オプション | 既定値 | 説明 |
| --- | --- | --- |
| `-ToolRoot <パス>` | `build\tools` | cmake / ninja / llvm-mingwを含むディレクトリ。省略時はリポジトリ内の`build\tools`を使います。 |
| `-SkipNative` | なし | ネイティブDLL (`PSDToolKitGinzaNative.dll`と`GinzaWarmup.auf`) のビルドを省略し、既存のビルド成果物を再利用してPortableパッケージのみをビルドします。このモードでは`-ToolRoot`配下のネイティブ用ツールは不要です。成果物がない場合はエラーになります。 |
| `-Refresh` | なし | Pythonのビルド環境を再作成し、キャッシュファイルを再取得します。 |
| `-NoZip` | なし | zipファイルを作成せず、ステージングディレクトリ (`build\ginza\packages\`配下) のみを作成します。 |
| `-Python <パス>` | PATHの`python` | ビルド環境の作成に使うPython 3.13.x 64-bitの実行ファイル。 |

例:

```powershell
# 既存のネイティブDLLを再利用し、zipを作らずにパッケージだけを再生成する
.\build.ps1 -SkipNative -NoZip

# キャッシュを無視して再取得する
.\build.ps1 -Refresh

# ツールとPythonの場所を指定する
.\build.ps1 -ToolRoot D:\tools -Python C:\Python313\python.exe
```

ネイティブDLLを再利用し、Portableパッケージだけをビルドする場合:

```powershell
.\build.ps1 -SkipNative
```

初回ビルド時は、python.orgの埋め込みPythonとPyPIの`ja_ginza` /
`ja_ginza_electra` / `ja_ginza_bert_large`などを取得します。
Electra / BERT Largeの解析用のデータはビルド時に取得しません。hq内の`高精度版セットアップ.bat`で取得します。
2回目以降は`build\ginza\cache`のキャッシュを利用します。
キャッシュを無視して再取得する場合は`-Refresh`を付けます。

出力:

- `build\ginza\packages\lite\`
- `build\ginza\packages\hq\`
- `dist\packages\PSDToolKit-GiNZA-lite.zip`
- `dist\packages\PSDToolKit-GiNZA-hq.zip`

## ライセンス

このアドオンの独自コードと、PSDToolKitの一部のコード (wordwrap / canvas / kerningなど) は
MITライセンスです。著作権表示とライセンス全文はリポジトリの`LICENSE`および
各パッケージの`LICENSE.txt`を参照してください。

配布パッケージにはサードパーティ製のランタイム、ライブラリ、辞書、学習済みモデルが含まれており、
それぞれの個別ライセンスが適用されます。ライセンス全文、著作権表示、NOTICEは次のフォルダに含まれます。

- lite / hq共通: `script\PSDToolKit\ginza\LICENSES\`
  - `PYTHON-DEPENDENCIES.md`: 同梱するPythonパッケージの一覧
  - `python/`: 各Pythonパッケージのライセンス・NOTICE
  - `native/`: `PSDToolKitGinzaNative.dll`、`GinzaWarmup.auf`、埋め込みPythonの依存ライセンス
  - `JA-GINZA-MODEL.txt`、`SUDACHI-DICT-LEGAL.txt`: 学習済みモデルと辞書の情報
- hqのElectra用: `script\PSDToolKit\ginza\LICENSES-electra\`
- hqのBERT Large用: `script\PSDToolKit\ginza\LICENSES-bert-large\`

GiNZAおよび`ja_ginza` / `ja_ginza_electra` / `ja_ginza_bert_large`モデルはMITライセンスです。
Microsoft Distributable CodeやIntel OpenMP Runtimeなど、再頒布条件が定められたバイナリも含まれます。
これらは各ライセンスの条件に従って同梱されています。本アドオンのMITライセンスとは別に適用されます。
