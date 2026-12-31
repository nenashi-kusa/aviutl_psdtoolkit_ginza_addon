#pragma once

#include <ovbase.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum ginza_state {
  ginza_state_stopped,
  ginza_state_starting,
  ginza_state_ready,
  ginza_state_failed,
};

/**
 * @brief GiNZAヘルパーの設定。
 *
 * server/modelの所有権は呼び出し側にある。ginza_client_configure() が複製する。
 */
struct ginza_options {
  struct wstr server;
  struct wstr model;
  uint32_t timeout_ms;
  int fallback;
  bool force_break;
  int threads;
  bool preload;
};

/**
 * @brief 1行分の文節境界。境界はPythonのコードポイント位置。
 */
struct ginza_result_line {
  uint32_t *boundaries;
  size_t count;
};

struct ginza_result {
  struct ginza_result_line *lines;
  size_t line_count;
};

struct ginza_client;

void ginza_options_init(struct ginza_options *opt);
void ginza_options_free(struct ginza_options *opt);
NODISCARD error ginza_options_copy(struct ginza_options *dest, struct ginza_options const *src);

NODISCARD error ginza_client_create(struct ginza_client **ctx);
void ginza_client_destroy(struct ginza_client **ctx);

/**
 * @brief設定を適用する。server / model / threadsが変わった場合はヘルパーを停止し、
 *        preloadが指定された場合に再起動する。
 */
NODISCARD error ginza_client_configure(struct ginza_client *ctx, struct ginza_options const *opt);

/**
 * @briefヘルパーを非同期で起動し、モデルのロードを開始する。
 *
 * 既に起動済みの場合は何もしない。
 */
NODISCARD error ginza_client_preload(struct ginza_client *ctx);

void ginza_client_stop(struct ginza_client *ctx);

enum ginza_state ginza_client_state(struct ginza_client *ctx);
bool ginza_client_is_ready(struct ginza_client *ctx);

/**
 * @brief可視文字列の行をGiNZAに送り、文節境界を受け取る。
 *
 * 成功時はoutに結果を格納する。呼び出し側はginza_result_free() で解放する。
 * timeout_msが0の場合は設定値を使う。
 */
NODISCARD error ginza_client_analyze(struct ginza_client *ctx,
                                     struct str const *lines_utf8,
                                     size_t line_count,
                                     uint32_t timeout_ms,
                                     struct ginza_result *out);

void ginza_result_free(struct ginza_result *res);

/**
 * @brief最後のエラー内容をコピーする。デバッグ・状態表示用。
 */
void ginza_client_last_error(struct ginza_client *ctx, struct wstr *dest);

/**
 * @brief最後のエラー内容を上書きする。起動前チェックの理由表示用。
 */
void ginza_client_set_last_error(struct ginza_client *ctx, wchar_t const *text);

/**
 * @briefREADYフレームで受け取ったモデル名とGiNZA/spaCyのバージョンを固定バッファへコピーする。
 *
 * 未取得の場合は空文字列になる。引数のポインタがNULLの場合はその項目をコピーしない。
 * 各バッファは必要に応じて切り詰められ、必ず終端処理される。
 */
void ginza_client_versions(struct ginza_client *ctx, wchar_t *model, size_t model_cap,
                           wchar_t *ginza_version, size_t ginza_version_cap,
                           wchar_t *spacy_version, size_t spacy_version_cap);

/**
 * @brief GiNZAサーバーを配置したディレクトリを返す。
 */
NODISCARD error ginza_get_install_dir(struct wstr *dir);
