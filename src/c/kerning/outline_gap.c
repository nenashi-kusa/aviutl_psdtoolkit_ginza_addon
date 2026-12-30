#include "outline_gap.h"

#include <float.h>
#include <math.h>

static double cross(struct point const a, struct point const b, struct point const c) {
  return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

static double distance_squared(struct point const a, struct point const b) {
  double const dx = b.x - a.x;
  double const dy = b.y - a.y;
  return dx * dx + dy * dy;
}

static double point_segment_distance_squared(struct point const p, struct point const a, struct point const b) {
  double const abx = b.x - a.x;
  double const aby = b.y - a.y;
  double const length_squared = abx * abx + aby * aby;
  if (length_squared <= 0.0) {
    return distance_squared(p, a);
  }
  double t = ((p.x - a.x) * abx + (p.y - a.y) * aby) / length_squared;
  if (t < 0.0) {
    t = 0.0;
  } else if (t > 1.0) {
    t = 1.0;
  }
  struct point const closest = {a.x + abx * t, a.y + aby * t};
  return distance_squared(p, closest);
}

static bool segment_intersect(struct point const a0,
                              struct point const a1,
                              struct point const b0,
                              struct point const b1) {
  double const c0 = cross(a0, a1, b0);
  double const c1 = cross(a0, a1, b1);
  double const c2 = cross(b0, b1, a0);
  double const c3 = cross(b0, b1, a1);
  if (((c0 > 0.0 && c1 < 0.0) || (c0 < 0.0 && c1 > 0.0)) &&
      ((c2 > 0.0 && c3 < 0.0) || (c2 < 0.0 && c3 > 0.0))) {
    return true;
  }
  // 端点が接する場合も交差として扱う。
  if (c0 == 0.0 && point_segment_distance_squared(b0, a0, a1) == 0.0) {
    return true;
  }
  if (c1 == 0.0 && point_segment_distance_squared(b1, a0, a1) == 0.0) {
    return true;
  }
  if (c2 == 0.0 && point_segment_distance_squared(a0, b0, b1) == 0.0) {
    return true;
  }
  if (c3 == 0.0 && point_segment_distance_squared(a1, b0, b1) == 0.0) {
    return true;
  }
  return false;
}

static double segment_segment_distance_squared(
    struct point const a0, struct point const a1, struct point const b0, struct point const b1) {
  if (segment_intersect(a0, a1, b0, b1)) {
    return 0.0;
  }
  double best = point_segment_distance_squared(a0, b0, b1);
  double const d1 = point_segment_distance_squared(a1, b0, b1);
  if (d1 < best) {
    best = d1;
  }
  double const d2 = point_segment_distance_squared(b0, a0, a1);
  if (d2 < best) {
    best = d2;
  }
  double const d3 = point_segment_distance_squared(b1, a0, a1);
  if (d3 < best) {
    best = d3;
  }
  return best;
}

static bool point_in_convex_polygon(struct point const p, struct point const *const poly, size_t const n) {
  if (n < 3) {
    return false;
  }
  bool has_positive = false;
  bool has_negative = false;
  for (size_t i = 0; i < n; ++i) {
    double const c = cross(poly[i], poly[(i + 1) % n], p);
    if (c > 0.0) {
      has_positive = true;
    } else if (c < 0.0) {
      has_negative = true;
    }
    if (has_positive && has_negative) {
      return false;
    }
  }
  return true;
}

static double convex_polygon_distance_squared(struct point const *const a,
                                              size_t const alen,
                                              struct point const *const b,
                                              size_t const blen) {
  if (alen == 1 && blen == 1) {
    return distance_squared(a[0], b[0]);
  }
  if (alen == 1) {
    if (point_in_convex_polygon(a[0], b, blen)) {
      return 0.0;
    }
    if (blen == 1) {
      return distance_squared(a[0], b[0]);
    }
    double best = DBL_MAX;
    for (size_t j = 0; j < blen; ++j) {
      double const d = point_segment_distance_squared(a[0], b[j], b[(j + 1) % blen]);
      if (d < best) {
        best = d;
      }
    }
    return best;
  }
  if (blen == 1) {
    return convex_polygon_distance_squared(b, blen, a, alen);
  }

  double best = DBL_MAX;
  for (size_t i = 0; i < alen; ++i) {
    struct point const a0 = a[i];
    struct point const a1 = a[(i + 1) % alen];
    for (size_t j = 0; j < blen; ++j) {
      struct point const b0 = b[j];
      struct point const b1 = b[(j + 1) % blen];
      double const d = segment_segment_distance_squared(a0, a1, b0, b1);
      if (d < best) {
        best = d;
      }
      if (best == 0.0) {
        return 0.0;
      }
    }
  }
  if (point_in_convex_polygon(a[0], b, blen) || point_in_convex_polygon(b[0], a, alen)) {
    return 0.0;
  }
  return best;
}

double outline_gap_calculate(enum distance_find_nearest_method method,
                             struct point const *const a,
                             size_t const alen,
                             struct point const *const b,
                             size_t const blen,
                             struct point const forward) {
  if (!a || !b || alen == 0 || blen == 0) {
    return 0.0;
  }
  double const forward_length_squared = forward.x * forward.x + forward.y * forward.y;
  if (forward_length_squared <= 0.0) {
    return 0.0;
  }

  if (method == dfnm_box) {
    double max_a = -DBL_MAX;
    double min_b = DBL_MAX;
    for (size_t i = 0; i < alen; ++i) {
      double const v = a[i].x * forward.x + a[i].y * forward.y;
      if (v > max_a) {
        max_a = v;
      }
    }
    for (size_t i = 0; i < blen; ++i) {
      double const v = b[i].x * forward.x + b[i].y * forward.y;
      if (v < min_b) {
        min_b = v;
      }
    }
    double const gap = (min_b - max_a) / forward_length_squared;
    return gap < 0.0 ? 0.0 : gap;
  }

  double const distance_sq = convex_polygon_distance_squared(a, alen, b, blen);
  return sqrt(distance_sq);
}
