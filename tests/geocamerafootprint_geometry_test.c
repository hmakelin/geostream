#include "geocamerafootprint.h"

#include <math.h>

static void
test_dimensions (void)
{
  OGRGeometryH polygon = geo_camera_footprint_create (
      0.0, 0.0, 100.0, G_PI / 2.0, G_PI / 3.0);
  OGREnvelope envelope;

  g_assert_nonnull (polygon);
  g_assert_cmpint (wkbFlatten (OGR_G_GetGeometryType (polygon)), ==, wkbPolygon);
  OGR_G_GetEnvelope (polygon, &envelope);
  g_assert_cmpfloat_with_epsilon ((envelope.MaxX - envelope.MinX) * 111319.49,
      200.0, 0.1);
  g_assert_cmpfloat_with_epsilon ((envelope.MaxY - envelope.MinY) * 110574.28,
      200.0 / sqrt (3.0), 0.1);
  g_assert_cmpfloat_with_epsilon (envelope.MinX, -envelope.MaxX, 1e-8);
  g_assert_cmpfloat_with_epsilon (envelope.MinY, -envelope.MaxY, 1e-8);
  OGR_G_DestroyGeometry (polygon);
}

static void
test_invalid_and_boundaries (void)
{
  OGRGeometryH polygon;

  g_assert_null (geo_camera_footprint_create (0, 0, 0, 1, 1));
  g_assert_null (geo_camera_footprint_create (0, 0, NAN, 1, 1));
  g_assert_null (geo_camera_footprint_create (0, 0, 1, G_PI, 1));
  g_assert_null (geo_camera_footprint_create (0, 90, 1, 1, 1));
  g_assert_null (geo_camera_footprint_create (179.9999, 0, 100, 1, 1));
  g_assert_null (geo_camera_footprint_create (0, 89.9999, 100, 1, 1));
  g_assert_null (geo_camera_footprint_create (0, -89.9999, 100, 1, 1));
  g_assert_null (geo_camera_footprint_create (0, 0, 100000000, 1, 1));
  polygon = geo_camera_footprint_create (179.0, 80.0, 100, 1, 1);
  g_assert_nonnull (polygon);
  OGR_G_DestroyGeometry (polygon);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/footprint/dimensions", test_dimensions);
  g_test_add_func ("/footprint/boundaries", test_invalid_and_boundaries);
  return g_test_run ();
}