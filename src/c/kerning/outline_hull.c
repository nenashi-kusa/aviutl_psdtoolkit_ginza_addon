#include "outline_hull.h"

#include <ovarray.h>

#include <stddef.h>

static bool point_equal(struct point const a, struct point const b) {
  return a.x == b.x && a.y == b.y;
}

static double cross(struct point const origin, struct point const a, struct point const b) {
  return (a.x - origin.x) * (b.y - origin.y) - (a.y - origin.y) * (b.x - origin.x);
}

static double distance_squared(struct point const a, struct point const b) {
  double const dx = b.x - a.x;
  double const dy = b.y - a.y;
  return dx * dx + dy * dy;
}

NODISCARD error outline_hull_build(struct point const *const points, size_t const count, struct point **const hull) {
  if (!hull || (!points && count != 0)) {
    return errg(err_invalid_arugment);
  }
  OV_ARRAY_SET_LENGTH(*hull, 0);
  if (count == 0) {
    return eok();
  }

  // 反時計回り／時計回りの扱いに依存しないよう、最も左下の点から出発する。
  size_t start = 0;
  for (size_t i = 1; i < count; ++i) {
    if (points[i].x < points[start].x || (points[i].x == points[start].x && points[i].y < points[start].y)) {
      start = i;
    }
  }

  error err = OV_ARRAY_GROW(hull, count);
  if (efailed(err)) {
    return err;
  }

  // ギフト包装法（Jarvis march）で外側の頂点だけを順に選ぶ。
  size_t current = start;
  size_t hull_len = 0;
  for (size_t step = 0; step < count; ++step) {
    (*hull)[hull_len++] = points[current];

    size_t next = SIZE_MAX;
    for (size_t i = 0; i < count; ++i) {
      if (i == current || point_equal(points[i], points[current])) {
        continue;
      }
      if (next == SIZE_MAX) {
        next = i;
        continue;
      }
      double const c = cross(points[current], points[next], points[i]);
      if (c > 0.0) {
        next = i;
        continue;
      }
      if (c == 0.0) {
        // 同一直線上にある点は、同じ向きでより遠い点を採用する。
        double const dx_next = points[next].x - points[current].x;
        double const dy_next = points[next].y - points[current].y;
        double const dx_i = points[i].x - points[current].x;
        double const dy_i = points[i].y - points[current].y;
        double const dot = dx_next * dx_i + dy_next * dy_i;
        if (dot > 0.0 && distance_squared(points[current], points[i]) > distance_squared(points[current], points[next])) {
          next = i;
        }
      }
    }

    if (next == SIZE_MAX || next == start || point_equal(points[next], points[start])) {
      break;
    }
    current = next;
  }

  OV_ARRAY_SET_LENGTH(*hull, hull_len);
  return eok();
}
