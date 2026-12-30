#pragma once

#include <stddef.h>

#include "point.h"

enum distance_find_nearest_method {
  dfnm_convex_hull,
  dfnm_box,
};

/**
 * @brief 2 つの凸多角形の間の距離を計算する。
 *
 * dfnm_convex_hull では凸多角形同士の最短距離を返す。
 * dfnm_box では forward 方向の投影範囲の隙間を返す。
 * どの方式でも重なり合っている場合は 0 を返す。
 *
 * @param method 計算方式。
 * @param a 1 つ目の凸多角形の頂点列。
 * @param alen 1 つ目の頂点数。
 * @param b 2 つ目の凸多角形の頂点列。
 * @param blen 2 つ目の頂点数。
 * @param forward 基準となる進行方向ベクトル。
 * @return 距離。
 */
double outline_gap_calculate(enum distance_find_nearest_method method,
                             struct point const *const a,
                             size_t const alen,
                             struct point const *const b,
                             size_t const blen,
                             struct point const forward);
