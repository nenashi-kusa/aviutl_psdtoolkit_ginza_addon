#include <ovarray.h>
#include <ovtest.h>

#include <math.h>
#include <stddef.h>

#include "outline_gap.h"
#include "outline_hull.h"

static bool point_in_list(struct point const *const points, size_t const count, struct point const p) {
  for (size_t i = 0; i < count; ++i) {
    if (fabs(points[i].x - p.x) < 1e-9 && fabs(points[i].y - p.y) < 1e-9) {
      return true;
    }
  }
  return false;
}

static void test_outline_hull_square_with_interior_and_duplicates(void) {
  struct point const points[] = {
      {1.0, 1.0}, {0.0, 0.0}, {2.0, 0.0}, {2.0, 2.0}, {0.0, 2.0}, {1.0, 0.0}, {0.0, 0.0}, {0.5, 1.5},
  };
  struct point *hull = NULL;
  TEST_SUCCEEDED_F(outline_hull_build(points, sizeof(points) / sizeof(points[0]), &hull));
  TEST_CHECK(OV_ARRAY_LENGTH(hull) == 4);
  TEST_CHECK(point_in_list(hull, OV_ARRAY_LENGTH(hull), (struct point){0.0, 0.0}));
  TEST_CHECK(point_in_list(hull, OV_ARRAY_LENGTH(hull), (struct point){2.0, 0.0}));
  TEST_CHECK(point_in_list(hull, OV_ARRAY_LENGTH(hull), (struct point){2.0, 2.0}));
  TEST_CHECK(point_in_list(hull, OV_ARRAY_LENGTH(hull), (struct point){0.0, 2.0}));
  OV_ARRAY_DESTROY(&hull);
}

static void test_outline_hull_collinear_and_single_point(void) {
  struct point const line[] = {{0.0, 0.0}, {1.0, 1.0}, {2.0, 2.0}, {3.0, 3.0}};
  struct point *hull = NULL;
  TEST_SUCCEEDED_F(outline_hull_build(line, sizeof(line) / sizeof(line[0]), &hull));
  TEST_CHECK(OV_ARRAY_LENGTH(hull) == 2);
  TEST_CHECK(point_in_list(hull, OV_ARRAY_LENGTH(hull), (struct point){0.0, 0.0}));
  TEST_CHECK(point_in_list(hull, OV_ARRAY_LENGTH(hull), (struct point){3.0, 3.0}));
  OV_ARRAY_DESTROY(&hull);

  struct point const single[] = {{1.0, 2.0}, {1.0, 2.0}};
  TEST_SUCCEEDED_F(outline_hull_build(single, sizeof(single) / sizeof(single[0]), &hull));
  TEST_CHECK(OV_ARRAY_LENGTH(hull) == 1);
  TEST_CHECK(point_in_list(hull, OV_ARRAY_LENGTH(hull), (struct point){1.0, 2.0}));
  OV_ARRAY_DESTROY(&hull);

  TEST_SUCCEEDED_F(outline_hull_build(NULL, 0, &hull));
  TEST_CHECK(OV_ARRAY_LENGTH(hull) == 0);
  OV_ARRAY_DESTROY(&hull);
}

static void test_outline_gap_convex_hull(void) {
  struct point const a[] = {{0.0, 0.0}, {2.0, 0.0}, {2.0, 2.0}, {0.0, 2.0}};
  struct point const b[] = {{5.0, 0.0}, {7.0, 0.0}, {7.0, 2.0}, {5.0, 2.0}};
  double const gap = outline_gap_calculate(dfnm_convex_hull, a, 4, b, 4, (struct point){1.0, 0.0});
  TEST_CHECK(fabs(gap - 3.0) < 1e-9);

  struct point const diagonal[] = {{5.0, 5.0}, {6.0, 5.0}, {6.0, 6.0}, {5.0, 6.0}};
  double const diagonal_gap = outline_gap_calculate(dfnm_convex_hull, a, 4, diagonal, 4, (struct point){1.0, 0.0});
  TEST_CHECK(fabs(diagonal_gap - sqrt(18.0)) < 1e-9);

  struct point const overlapping[] = {{1.0, 1.0}, {3.0, 1.0}, {3.0, 3.0}, {1.0, 3.0}};
  double const overlap_gap = outline_gap_calculate(dfnm_convex_hull, a, 4, overlapping, 4, (struct point){1.0, 0.0});
  TEST_CHECK(fabs(overlap_gap) < 1e-9);
}

static void test_outline_gap_box_and_small_polygons(void) {
  struct point const a[] = {{0.0, 0.0}, {2.0, 0.0}, {2.0, 2.0}, {0.0, 2.0}};
  struct point const b[] = {{5.0, 0.0}, {7.0, 0.0}, {7.0, 2.0}, {5.0, 2.0}};
  double const box_gap = outline_gap_calculate(dfnm_box, a, 4, b, 4, (struct point){1.0, 0.0});
  TEST_CHECK(fabs(box_gap - 3.0) < 1e-9);
  double const diagonal_box_gap = outline_gap_calculate(dfnm_box, a, 4, b, 4, (struct point){1.0, 1.0});
  TEST_CHECK(fabs(diagonal_box_gap - 0.5) < 1e-9);

  struct point const p0[] = {{-3.0, 1.0}};
  struct point const p1[] = {{4.0, 0.0}};
  TEST_CHECK(fabs(outline_gap_calculate(dfnm_convex_hull, p0, 1, p1, 1, (struct point){1.0, 0.0}) - sqrt(50.0)) < 1e-9);
  TEST_CHECK(fabs(outline_gap_calculate(dfnm_convex_hull, p0, 1, a, 4, (struct point){1.0, 0.0}) - 3.0) < 1e-9);
}

TEST_LIST = {
    {"test_outline_hull_square_with_interior_and_duplicates",
     test_outline_hull_square_with_interior_and_duplicates},
    {"test_outline_hull_collinear_and_single_point", test_outline_hull_collinear_and_single_point},
    {"test_outline_gap_convex_hull", test_outline_gap_convex_hull},
    {"test_outline_gap_box_and_small_polygons", test_outline_gap_box_and_small_polygons},
    {0},
};
