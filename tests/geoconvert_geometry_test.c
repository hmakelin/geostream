#include "geoconvert.h"
#include <gdal/gdal_version.h>

static void
test_vertical (void)
{
#if GDAL_VERSION_NUM >= 3080000
  OGRGeometryH point = OGR_G_CreateGeometry (wkbPoint25D);
  OGR_G_SetPoint (point, 0, -75, 40, 100);
  g_assert_true (geo_convert_geometry (point, "EPSG:4326", "EPSG:4326",
      "EPSG:5703", "EPSG:6360"));
  g_assert_cmpfloat_with_epsilon (OGR_G_GetZ (point, 0), 328.0833333333, 0.001);
  OGR_G_DestroyGeometry (point);
#else
  g_test_skip ("Strict vertical operations require GDAL 3.8 or later");
#endif
}

static void
test_custom_reference (void)
{
  OGRGeometryH point = OGR_G_CreateGeometry (wkbPoint25D);
  OGR_G_SetPoint (point, 0, 0, 0, 123);
  g_assert_true (geo_convert_geometry (point, "EPSG:4326", "EPSG:3857", "custom:home", "custom:home"));
  g_assert_cmpfloat (OGR_G_GetZ (point, 0), ==, 123);
  g_assert_false (geo_convert_geometry (point, "EPSG:3857", "EPSG:3857", "custom:home", "EPSG:5703"));
  OGR_G_DestroyGeometry (point);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/geoconvert/vertical", test_vertical);
  g_test_add_func ("/geoconvert/custom-reference", test_custom_reference);
  return g_test_run ();
}