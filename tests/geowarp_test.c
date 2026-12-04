#include "gstgeorastermeta.h"
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gdal/ogr_srs_api.h>
#include <gdal/gdal.h>
#include <gdal/cpl_conv.h>
#include <gdal/cpl_vsi.h>
#include <gmodule.h>
#include <math.h>
#include <string.h>

typedef GstGeoRasterMeta *(*AddMeta) (GstBuffer *, const gchar *, const gdouble *, gboolean, gdouble, guint64);
static AddMeta add_meta;

static void
test_warp (gconstpointer target_data)
{
  const gchar *target = target_data;
  const gfloat pixels[16] = { -9999, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
  const gdouble transform[6] = { -2, 1, 0, 2, 0, -1 };
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *warp = gst_element_factory_make ("geowarp", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *caps = gst_caps_new_simple ("application/x-georaster", "datatype", G_TYPE_STRING, "f32",
      "bands", G_TYPE_INT, 1, "width", G_TYPE_INT, 4, "height", G_TYPE_INT, 4,
      "layout", G_TYPE_STRING, "pixel-interleaved", "framerate", GST_TYPE_FRACTION, 10, 1, NULL);
  GstBuffer *buffer = gst_buffer_new_allocate (NULL, sizeof (pixels), NULL);
  GstSample *sample;
  GstMapInfo map;
  const GstMetaInfo *info;
  GstGeoRasterMeta *meta;
  OGRSpatialReferenceH actual, expected;
  guint index;
  gboolean has_valid = FALSE, has_nodata = FALSE;
  g_assert_nonnull (pipeline);
  g_assert_nonnull (source);
  g_assert_nonnull (warp);
  g_assert_nonnull (sink);
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (source, "format", GST_FORMAT_TIME, NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  g_object_set (warp, "output-crs", target, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, warp, sink, NULL);
  g_assert_true (gst_element_link_many (source, warp, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  gst_buffer_fill (buffer, 0, pixels, sizeof (pixels));
  g_assert_nonnull (add_meta (buffer, "EPSG:4326", transform, TRUE, -9999, 27));
  GST_BUFFER_PTS (buffer) = 2 * GST_SECOND;
  GST_BUFFER_DURATION (buffer) = GST_SECOND / 10;
  GST_BUFFER_OFFSET (buffer) = 42;
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), buffer), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  buffer = gst_sample_get_buffer (sample);
  g_assert_cmpuint (GST_BUFFER_PTS (buffer), ==, 2 * GST_SECOND);
  g_assert_cmpuint (GST_BUFFER_DURATION (buffer), ==, GST_SECOND / 10);
  g_assert_cmpuint (GST_BUFFER_OFFSET (buffer), ==, 42);
  info = gst_meta_get_info ("GstGeoRasterMeta");
  g_assert_nonnull (info);
  meta = (GstGeoRasterMeta *) gst_buffer_get_meta (buffer, info->api);
  g_assert_nonnull (meta);
  g_assert_cmpuint (meta->query_id, ==, 27);
  g_assert_true (meta->has_nodata);
  g_assert_cmpfloat (meta->nodata, ==, -9999);
  actual = OSRNewSpatialReference (NULL);
  expected = OSRNewSpatialReference (NULL);
  g_assert_cmpint (OSRSetFromUserInput (actual, meta->crs), ==, OGRERR_NONE);
  g_assert_cmpint (OSRSetFromUserInput (expected, target), ==, OGRERR_NONE);
  g_assert_true (OSRIsSame (actual, expected));
  OSRDestroySpatialReference (actual);
  OSRDestroySpatialReference (expected);
  if (g_str_equal (target, "EPSG:3857")) {
    const gdouble expected_transform[6] = {
      -222638.98158654716, 111330.79809717732, 0,
      222684.20850554455, 0, -111330.79809717732
    };
    for (index = 0; index < 6; index++)
      g_assert_cmpfloat_with_epsilon (meta->geotransform[index], expected_transform[index], 0.1);
  } else {
    for (index = 0; index < 6; index++)
      g_assert_cmpfloat_with_epsilon (meta->geotransform[index], transform[index], 1e-8);
  }
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  g_assert_cmpuint (map.size, ==, sizeof (pixels));
  for (index = 0; index < 16; index++) {
    gfloat value;
    memcpy (&value, map.data + index * sizeof (value), sizeof (value));
    if (value == -9999) has_nodata = TRUE;
    else {
      g_assert_cmpfloat (value, >=, 2);
      g_assert_cmpfloat (value, <=, 16);
      has_valid = TRUE;
    }
    g_assert_cmpfloat (value, ==, pixels[index]);
  }
  g_assert_true (has_valid);
  g_assert_true (has_nodata);
  gst_buffer_unmap (buffer, &map);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

static void
test_rotated_reprojection (void)
{
  const gint width = 8, height = 6;
  const gdouble transform[6] = { 9.0, 0.18, 0.07, 61.0, 0.04, -0.15 };
  gdouble inverse[6];
  gfloat pixels[48];
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *warp = gst_element_factory_make ("geowarp", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *caps = gst_caps_new_simple ("application/x-georaster", "datatype", G_TYPE_STRING, "f32",
      "bands", G_TYPE_INT, 1, "width", G_TYPE_INT, width, "height", G_TYPE_INT, height,
      "layout", G_TYPE_STRING, "pixel-interleaved", "framerate", GST_TYPE_FRACTION, 10, 1, NULL);
  GstBuffer *buffer = gst_buffer_new_allocate (NULL, sizeof (pixels), NULL);
  GstSample *sample;
  GstMapInfo map;
  const GstMetaInfo *info;
  GstGeoRasterMeta *meta;
  OGRSpatialReferenceH input_srs = OSRNewSpatialReference (NULL);
  OGRSpatialReferenceH output_srs = OSRNewSpatialReference (NULL);
  OGRCoordinateTransformationH to_input;
  gint row, column, valid_count = 0, uncovered_count = 0, nodata_count = 0;

  g_assert_true (GDALInvGeoTransform ((double *) transform, inverse));
  g_assert_cmpint (OSRSetFromUserInput (input_srs, "EPSG:4326"), ==, OGRERR_NONE);
  g_assert_cmpint (OSRSetFromUserInput (output_srs, "EPSG:32632"), ==, OGRERR_NONE);
  OSRSetAxisMappingStrategy (input_srs, OAMS_TRADITIONAL_GIS_ORDER);
  OSRSetAxisMappingStrategy (output_srs, OAMS_TRADITIONAL_GIS_ORDER);
  to_input = OCTNewCoordinateTransformation (output_srs, input_srs);
  g_assert_nonnull (to_input);
  for (row = 0; row < height; row++) {
    for (column = 0; column < width; column++)
      pixels[row * width + column] = row == 2 && column == 3 ? -9999 : row * width + column + 1;
  }
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (warp, "output-crs", "EPSG:32632", NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, warp, sink, NULL);
  g_assert_true (gst_element_link_many (source, warp, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  gst_buffer_fill (buffer, 0, pixels, sizeof (pixels));
  g_assert_nonnull (add_meta (buffer, "EPSG:4326", transform, TRUE, -9999, 123));
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), buffer), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  buffer = gst_sample_get_buffer (sample);
  info = gst_meta_get_info ("GstGeoRasterMeta");
  g_assert_nonnull (info);
  meta = (GstGeoRasterMeta *) gst_buffer_get_meta (buffer, info->api);
  g_assert_nonnull (meta);
  {
    OGRSpatialReferenceH result_srs = OSRNewSpatialReference (NULL);
    g_assert_cmpint (OSRSetFromUserInput (result_srs, meta->crs), ==, OGRERR_NONE);
    g_assert_true (OSRIsSame (result_srs, output_srs));
    OSRDestroySpatialReference (result_srs);
  }
  g_assert_cmpuint (meta->query_id, ==, 123);
  g_assert_true (meta->has_nodata);
  g_assert_cmpfloat (meta->nodata, ==, -9999);
  g_assert_cmpfloat (meta->geotransform[1], >, 0);
  g_assert_cmpfloat (meta->geotransform[5], <, 0);
  g_assert_cmpfloat (meta->geotransform[2], ==, 0);
  g_assert_cmpfloat (meta->geotransform[4], ==, 0);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  g_assert_cmpuint (map.size, ==, sizeof (pixels));
  for (row = 0; row < height; row++) {
    for (column = 0; column < width; column++) {
      gdouble x = meta->geotransform[0] + (column + 0.5) * meta->geotransform[1]
          + (row + 0.5) * meta->geotransform[2];
      gdouble y = meta->geotransform[3] + (column + 0.5) * meta->geotransform[4]
          + (row + 0.5) * meta->geotransform[5];
      gdouble input_x, input_y;
      gint source_column, source_row;
      gfloat actual, expected = -9999;
      g_assert_true (OCTTransform (to_input, 1, &x, &y, NULL));
      GDALApplyGeoTransform (inverse, x, y, &input_x, &input_y);
      source_column = (gint) floor (input_x);
      source_row = (gint) floor (input_y);
      if (source_column >= 0 && source_column < width && source_row >= 0 && source_row < height) {
        expected = pixels[source_row * width + source_column];
        if (expected == -9999) nodata_count++;
        else valid_count++;
      } else {
        uncovered_count++;
      }
      memcpy (&actual, map.data + (row * width + column) * sizeof (actual), sizeof (actual));
      g_assert_cmpfloat (actual, ==, expected);
    }
  }
  g_assert_cmpint (valid_count, >, 0);
  g_assert_cmpint (uncovered_count, >, 0);
  g_assert_cmpint (nodata_count, >, 0);
  gst_buffer_unmap (buffer, &map);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
  OCTDestroyCoordinateTransformation (to_input);
  OSRDestroySpatialReference (input_srs);
  OSRDestroySpatialReference (output_srs);
}

static void
test_sample_types (void)
{
  const gchar *types[] = { "f64", "i16", "u16", "f32" };
  const gdouble values_f64[4] = { 0, 5, 6, 7 };
  const gint16 values_i16[4] = { 0, -5, 6, 7 };
  const guint16 values_u16[4] = { 0, 5, 6, 7 };
  const gfloat values_f32[4] = { NAN, 5, 6, 7 };
  gconstpointer values[] = { values_f64, values_i16, values_u16, values_f32 };
  const gsize sizes[] = { sizeof (values_f64), sizeof (values_i16), sizeof (values_u16), sizeof (values_f32) };
  const gdouble transform[6] = { 0, 1, 0, 2, 0, -1 };
  guint index;
  for (index = 0; index < G_N_ELEMENTS (types); index++) {
    GstElement *pipeline = gst_pipeline_new (NULL);
    GstElement *source = gst_element_factory_make ("appsrc", NULL);
    GstElement *warp = gst_element_factory_make ("geowarp", NULL);
    GstElement *sink = gst_element_factory_make ("appsink", NULL);
    GstCaps *caps = gst_caps_new_simple ("application/x-georaster", "datatype", G_TYPE_STRING, types[index],
        "bands", G_TYPE_INT, 1, "width", G_TYPE_INT, 2, "height", G_TYPE_INT, 2,
        "layout", G_TYPE_STRING, "pixel-interleaved", "framerate", GST_TYPE_FRACTION, 1, 1, NULL);
    GstBuffer *buffer = gst_buffer_new_allocate (NULL, sizes[index], NULL);
    GstSample *sample;
    GstMapInfo map;
    gst_app_src_set_caps (GST_APP_SRC (source), caps);
    gst_caps_unref (caps);
    g_object_set (warp, "output-crs", "EPSG:4326", NULL);
    g_object_set (sink, "sync", FALSE, NULL);
    gst_bin_add_many (GST_BIN (pipeline), source, warp, sink, NULL);
    g_assert_true (gst_element_link_many (source, warp, sink, NULL));
    g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
    gst_buffer_fill (buffer, 0, values[index], sizes[index]);
    g_assert_nonnull (add_meta (buffer, "EPSG:4326", transform, TRUE,
      g_str_equal (types[index], "f32") ? NAN : 0, 1));
    g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), buffer), ==, GST_FLOW_OK);
    sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
    g_assert_nonnull (sample);
    g_assert_true (gst_buffer_map (gst_sample_get_buffer (sample), &map, GST_MAP_READ));
    g_assert_cmpuint (map.size, ==, sizes[index]);
    if (g_str_equal (types[index], "f32")) {
      gfloat actual[4];
      memcpy (actual, map.data, sizeof (actual));
      g_assert_true (isnan (actual[0]));
      g_assert_cmpfloat (actual[1], ==, 5);
      g_assert_cmpfloat (actual[2], ==, 6);
      g_assert_cmpfloat (actual[3], ==, 7);
    } else {
      g_assert_cmpmem (map.data, map.size, values[index], sizes[index]);
    }
    gst_buffer_unmap (gst_sample_get_buffer (sample), &map);
    gst_sample_unref (sample);
    gst_element_set_state (pipeline, GST_STATE_NULL);
    gst_object_unref (pipeline);
  }
}

static void
test_missing_nodata (void)
{
  const gdouble transform[6] = { -2, 1, 0, 2, 0, -1 };
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *warp = gst_element_factory_make ("geowarp", NULL);
  GstElement *sink = gst_element_factory_make ("fakesink", NULL);
  GstCaps *caps = gst_caps_new_simple ("application/x-georaster", "datatype", G_TYPE_STRING, "f32",
      "bands", G_TYPE_INT, 1, "width", G_TYPE_INT, 4, "height", G_TYPE_INT, 4,
      "layout", G_TYPE_STRING, "pixel-interleaved", "framerate", GST_TYPE_FRACTION, 10, 1, NULL);
  GstBuffer *buffer = gst_buffer_new_allocate (NULL, 16 * sizeof (gfloat), NULL);
  GstBus *bus;
  GstMessage *message;
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (warp, "output-crs", "EPSG:3857", NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, warp, sink, NULL);
  g_assert_true (gst_element_link_many (source, warp, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  g_assert_nonnull (add_meta (buffer, "EPSG:4326", transform, FALSE, 0, 1));
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), buffer), ==, GST_FLOW_OK);
  bus = gst_element_get_bus (pipeline);
  message = gst_bus_timed_pop_filtered (bus, 3 * GST_SECOND, GST_MESSAGE_ERROR);
  g_assert_nonnull (message);
  gst_message_unref (message);
  gst_object_unref (bus);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

static void
test_query_pipeline (void)
{
  const gchar *path = "/vsimem/geowarp-query.tif";
  const gdouble transform[6] = { -2, 1, 0, 2, 0, -1 };
  const gfloat pixels[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
  GDALDatasetH dataset;
  OGRSpatialReferenceH srs;
  gchar *wkt = NULL;
  GstElement *pipeline, *sink;
  GstSample *sample;
  GstMapInfo map;
  guint index;
  GstGeoRasterMeta *meta;
  const GstMetaInfo *info;
  GError *error = NULL;

  GDALAllRegister ();
  dataset = GDALCreate (GDALGetDriverByName ("GTiff"), path, 4, 4, 1, GDT_Float32, NULL);
  g_assert_nonnull (dataset);
  g_assert_cmpint (GDALSetGeoTransform (dataset, (double *) transform), ==, CE_None);
  srs = OSRNewSpatialReference (NULL);
  g_assert_cmpint (OSRSetFromUserInput (srs, "EPSG:4326"), ==, OGRERR_NONE);
  g_assert_cmpint (OSRExportToWkt (srs, &wkt), ==, OGRERR_NONE);
  g_assert_cmpint (GDALSetProjection (dataset, wkt), ==, CE_None);
  CPLFree (wkt);
  OSRDestroySpatialReference (srs);
  g_assert_cmpint (GDALSetRasterNoDataValue (GDALGetRasterBand (dataset, 1), -9999), ==, CE_None);
  g_assert_cmpint (GDALRasterIO (GDALGetRasterBand (dataset, 1), GF_Write, 0, 0, 4, 4,
      (void *) pixels, 4, 4, GDT_Float32, 0, 0), ==, CE_None);
  GDALClose (dataset);
  pipeline = gst_parse_launch (
      "geoquerysrc geometry=\"POLYGON ((-2 -2, 2 -2, 2 2, -2 2, -2 -2))\" ! "
      "application/x-wkb,crs=EPSG:4326 ! "
      "georasterquery dataset=/vsimem/geowarp-query.tif ! "
      "application/x-georaster,datatype=f32,bands=1,width=4,height=4 ! "
      "geowarp output-crs=EPSG:3857 ! appsink name=sink sync=false", &error);
  g_assert_no_error (error);
  g_assert_nonnull (pipeline);
  sink = gst_bin_get_by_name (GST_BIN (pipeline), "sink");
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  info = gst_meta_get_info ("GstGeoRasterMeta");
  meta = (GstGeoRasterMeta *) gst_buffer_get_meta (gst_sample_get_buffer (sample), info->api);
  g_assert_nonnull (meta);
  g_assert_cmpfloat_with_epsilon (meta->geotransform[0], -222638.98, 1.0);
  g_assert_true (gst_buffer_map (gst_sample_get_buffer (sample), &map, GST_MAP_READ));
  g_assert_cmpuint (map.size, ==, sizeof (pixels));
  for (index = 0; index < G_N_ELEMENTS (pixels); index++) {
    gfloat actual;
    memcpy (&actual, map.data + index * sizeof (actual), sizeof (actual));
    g_assert_cmpfloat (actual, ==, pixels[index]);
  }
  gst_buffer_unmap (gst_sample_get_buffer (sample), &map);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (sink);
  gst_object_unref (pipeline);

  pipeline = gst_parse_launch (
      "geoquerysrc geometry=\"POLYGON ((-3 -2, 3 -2, 3 2, -3 2, -3 -2))\" ! "
      "application/x-wkb,crs=EPSG:4326 ! "
      "georasterquery dataset=/vsimem/geowarp-query.tif ! "
      "application/x-georaster,datatype=f32,bands=1,width=6,height=4 ! "
      "geowarp output-crs=EPSG:4326 ! appsink name=sink sync=false", &error);
  g_assert_no_error (error);
  g_assert_nonnull (pipeline);
  sink = gst_bin_get_by_name (GST_BIN (pipeline), "sink");
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  meta = (GstGeoRasterMeta *) gst_buffer_get_meta (gst_sample_get_buffer (sample), info->api);
  g_assert_nonnull (meta);
  g_assert_cmpfloat_with_epsilon (meta->geotransform[0], -3, 1e-8);
  g_assert_cmpfloat_with_epsilon (meta->geotransform[1], 1, 1e-8);
  g_assert_cmpfloat_with_epsilon (meta->geotransform[2], 0, 1e-8);
  g_assert_cmpfloat_with_epsilon (meta->geotransform[3], 2, 1e-8);
  g_assert_cmpfloat_with_epsilon (meta->geotransform[4], 0, 1e-8);
  g_assert_cmpfloat_with_epsilon (meta->geotransform[5], -1, 1e-8);
  g_assert_true (meta->has_nodata);
  g_assert_cmpfloat (meta->nodata, ==, -9999);
  g_assert_true (gst_buffer_map (gst_sample_get_buffer (sample), &map, GST_MAP_READ));
  g_assert_cmpuint (map.size, ==, 24 * sizeof (gfloat));
  for (index = 0; index < 24; index++) {
    guint column = index % 6;
    guint row = index / 6;
    gfloat actual;
    gfloat expected = column == 0 || column == 5 ? -9999 : pixels[row * 4 + column - 1];
    memcpy (&actual, map.data + index * sizeof (actual), sizeof (actual));
    g_assert_cmpfloat (actual, ==, expected);
  }
  gst_buffer_unmap (gst_sample_get_buffer (sample), &map);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (sink);
  gst_object_unref (pipeline);
  VSIUnlink (path);
}

static void
test_invalid_target (void)
{
  GstElement *warp = gst_element_factory_make ("geowarp", NULL);
  g_assert_nonnull (warp);
  g_object_set (warp, "output-crs", "NOT_A_CRS", NULL);
  g_assert_cmpint (gst_element_set_state (warp, GST_STATE_PAUSED), ==, GST_STATE_CHANGE_FAILURE);
  gst_element_set_state (warp, GST_STATE_NULL);
  gst_object_unref (warp);
}

int
main (int argc, char **argv)
{
  GError *error = NULL;
  GstPlugin *plugin;
  GModule *module;
  gint result;
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  plugin = gst_plugin_load_file (GEOSTREAM_PLUGIN_FILE, &error);
  g_assert_no_error (error);
  g_assert_nonnull (plugin);
  module = g_module_open (GEOSTREAM_PLUGIN_FILE, G_MODULE_BIND_LAZY);
  g_assert_nonnull (module);
  g_assert_true (g_module_symbol (module, "gst_buffer_add_geo_raster_meta", (gpointer *) &add_meta));
  g_test_add_data_func ("/geowarp/identity", "EPSG:4326", test_warp);
  g_test_add_data_func ("/geowarp/webmercator", "EPSG:3857", test_warp);
  g_test_add_func ("/geowarp/rotated-reprojection", test_rotated_reprojection);
  g_test_add_func ("/geowarp/invalid-target", test_invalid_target);
  g_test_add_func ("/geowarp/sample-types", test_sample_types);
  g_test_add_func ("/geowarp/missing-nodata", test_missing_nodata);
  g_test_add_func ("/geowarp/query-pipeline", test_query_pipeline);
  result = g_test_run ();
  g_module_close (module);
  gst_object_unref (plugin);
  return result;
}