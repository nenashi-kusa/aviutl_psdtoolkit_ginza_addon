#pragma once

#include <ovbase.h>

#include "point.h"

/**
 * @brief 点列から凸包を計算し、頂点列を可変長配列 (*hull) に格納する。
 *
 * 頂点列は OV_ARRAY_GROW で確保した配列へ書き込む。
 * 呼び出し側は OV_ARRAY_DESTROY で解放する。
 *
 * @param points 入力点列。
 * @param count 入力点の数。
 * @param hull 出力先の可変長配列へのポインタ。
 * @return エラーコード。
 */
NODISCARD error outline_hull_build(struct point const *const points, size_t const count, struct point **const hull);
