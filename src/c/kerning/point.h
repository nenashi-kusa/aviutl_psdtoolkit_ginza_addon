#pragma once

#include <stdbool.h>
#include <stddef.h>

/**
 * @brief 2D 空間上の点。
 */
struct point {
  double x;
  double y;
};

/**
 * @brief 操作の種類。
 */
enum point_op {
  pop_move_to = 0,
  pop_line_to = 1,
  pop_close = 2,
};

/**
 * @brief 取得した点の各要素に対するコールバック関数。
 *
 * @param userdata ユーザーデータ。
 * @param op       操作の種類。
 * @param pt       要素の点。
 * @return true    処理を継続する。
 * @return false   処理を中断する。
 */
typedef bool (*point_op_fn)(void *const userdata, enum point_op const op, struct point const pt);
