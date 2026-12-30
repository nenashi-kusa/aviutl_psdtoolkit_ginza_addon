#pragma once

#include <ovbase.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ginza.h"
#include "glyph.h"

/**
 * @brief可視文字列をGiNZAに送り、返された文節境界をglyphに反映する。
 *
 * タグ、<kern>、<wbr>、<nobr> は可視文字列から除外する。
 * \nと絶対座標 <p> は行区切りとして扱う。
 *
 * @param text元のテキスト
 * @param glyphs create_glyph_metrics_list() が作ったglyph列
 * @param num_glyphs glyph数
 * @param client GiNZAクライアント
 * @param timeout_msタイムアウト。0ならクライアント設定値（設定値も0なら150ms）
 * @param analyzed解析を実行した場合true。glyphがない場合は解析せずにtrue
 */
NODISCARD error ginza_write_markers(struct wstr const *text,
                                    struct glyph *glyphs,
                                    size_t num_glyphs,
                                    struct ginza_client *client,
                                    uint32_t timeout_ms,
                                    bool *analyzed);
