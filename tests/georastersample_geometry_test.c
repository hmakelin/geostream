#include "georastersample.h"
#include <gdal/ogr_srs_api.h>
#include <gdal/cpl_conv.h>

static void
test_sample (void)
{
  const gdouble affine[6] = { 0, 1, 0, 2, 0, -1 };
  gdouble values[4] = { 10, 60, -9999, 40 };
  gdouble result;
  GDALDatasetH dataset;
  OGRSpatialReferenceH srs;
  gchar *wkt = NULL;
  GDALAllRegister ();
  dataset = GDALCreate (GDALGetDriverByName ("MEM"), "", 2, 2, 1, GDT_Float64, NULL);
  g_assert_nonnull (dataset);
  g_assert_cmpint (GDALSetGeoTransform (dataset, (gdouble *) affine), ==, CE_None);
  srs = OSRNewSpatialReference (NULL);
  g_assert_cmpint (OSRSetFromUserInput (srs, "EPSG:4326"), ==, OGRERR_NONE);
  g_assert_cmpint (OSRExportToWkt (srs, &wkt), ==, OGRERR_NONE);
  g_assert_cmpint (GDALSetProjection (dataset, wkt), ==, CE_None);
  CPLFree (wkt);
  OSRDestroySpatialReference (srs);
  g_assert_cmpint (GDALSetRasterNoDataValue (GDALGetRasterBand (dataset, 1), -9999), ==, CE_None);
  g_assert_cmpint (GDALRasterIO (GDALGetRasterBand (dataset, 1), GF_Write,
      0, 0, 2, 2, values, 2, 2, GDT_Float64, 0, 0), ==, CE_None);
  g_assert_true (geo_raster_sample_height (dataset, 1, "EPSG:4326", 1.5, 1.5, 180, &result));
  g_assert_cmpfloat (result, ==, 120);
  g_assert_false (geo_raster_sample_height (dataset, 1, "EPSG:4326", 0.5, 0.5, 180, &result));
  g_assert_false (geo_raster_sample_height (dataset, 1, "EPSG:4326", 2, 1, 180, &result));
  g_assert_true (geo_raster_sample_height (dataset, 1, "EPSG:3857",
      166979.23618991036, 166998.31375292226, 180, &result));
  g_assert_cmpfloat (result, ==, 120);
  g_assert_cmpint (GDALSetRasterScale (GDALGetRasterBand (dataset, 1), 2), ==, CE_None);
  g_assert_cmpint (GDALSetRasterOffset (GDALGetRasterBand (dataset, 1), 5), ==, CE_None);
  g_assert_true (geo_raster_sample_height (dataset, 1, "EPSG:4326", 1.5, 1.5, 180, &result));
  g_assert_cmpfloat (result, ==, 55);
  GDALClose (dataset);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/georastersample/height", test_sample);
  return g_test_run ();
}