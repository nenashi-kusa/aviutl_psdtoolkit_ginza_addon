#pragma once

// GinzaWarmup.aufのGiNZA Monitorウィンドウ用に、ネイティブDLLが公開する状態取得API。
// .auf側はLoadLibraryWとGetProcAddressで呼び出すため、構造体レイアウトは
// このヘッダーをDLL側と.auf側の両方でインクルードして共有する。

#include <stddef.h>

// DLL側はこのマクロを__declspec(dllexport)にしてからインクルードする。
// .auf側など呼び出し側では既定の空マクロが使われる。
#ifndef PSDTOOLKIT_GINZA_MONITOR_API
#define PSDTOOLKIT_GINZA_MONITOR_API
#endif

enum psdtoolkit_ginza_monitor_state {
  psdtoolkit_ginza_monitor_not_installed = 0, // GiNZAサーバー一式が未導入
  psdtoolkit_ginza_monitor_runtime_missing,   // 実行環境(site-packages等)が未導入
  psdtoolkit_ginza_monitor_transformer_missing, // 解析用のデータ(重み)未取得
  psdtoolkit_ginza_monitor_model_missing,     // モデルファイルが未導入
  psdtoolkit_ginza_monitor_stopped,           // 停止中
  psdtoolkit_ginza_monitor_starting,          // 起動中
  psdtoolkit_ginza_monitor_ready,             // 準備完了
  psdtoolkit_ginza_monitor_failed,            // エラー
};

struct psdtoolkit_ginza_monitor_info {
  int state; // enum psdtoolkit_ginza_monitor_state
  wchar_t active_model[128]; // 準備完了時に読み込まれているモデル名
  wchar_t ginza_version[64]; // GiNZAのバージョン (準備完了時のみ)
  wchar_t spacy_version[64]; // spaCyのバージョン (準備完了時のみ)
  wchar_t last_error[1024];  // エラー詳細 (エラー時のみ)
};

// kindは0=標準GiNZA、1=Electra、2=BERT Large (GinzaWarmupのflagsビットに対応)。
// 成功時は0を返しinfoに状態を格納する。失敗時は0以外を返す。
PSDTOOLKIT_GINZA_MONITOR_API int psdtoolkit_ginza_monitor_get(int kind,
                                                               struct psdtoolkit_ginza_monitor_info *info);
