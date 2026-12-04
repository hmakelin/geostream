#include "gstgeorastermeta.h"

#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <gdal/cpl_conv.h>
#include <gdal/gdal.h>
#include <gdal/ogr_api.h>
#include <gdal/ogr_srs_api.h>
#include <gdal/cpl_vsi.h>

#include <string.h>

#define TEST_DATASET_PATH "/vsimem/geostream-query-test.tif"

static GstGeoRasterMeta *
get_geo_raster_meta (GstBuffer *buffer)
{
  const GstMetaInfo *info = gst_meta_get_info ("GstGeoRasterMeta");
  g_assert_nonnull (info);
  return (GstGeoRasterMeta *) gst_buffer_get_meta (buffer, info->api);
}

static GstPlugin *
load_geostream_plugin (void)
{
  GError *error = NULL;
  GstPlugin *plugin = gst_plugin_load_file (GEOSTREAM_PLUGIN_FILE, &error);

  g_assert_no_error (error);
  g_assert_nonnull (plugin);
  return plugin;
}

static void
create_test_dataset (const gchar *crs, const gdouble geotransform[6])
{
  GDALDriverH driver;
  GDALDatasetH dataset;
  OGRSpatialReferenceH srs;
  gchar *projection = NULL;
  const gfloat pixels[16] = {
    1.0f, 2.0f, 3.0f, 4.0f,
    5.0f, 6.0f, 7.0f, 8.0f,
    9.0f, 10.0f, 11.0f, 12.0f,
    13.0f, 14.0f, 15.0f, 16.0f,
  };

  GDALAllRegister ();
  driver = GDALGetDriverByName ("GTiff");
  g_assert_nonnull (driver);
  dataset = GDALCreate (
      driver, TEST_DATASET_PATH, 4, 4, 1, GDT_Float32, NULL);
  g_assert_nonnull (dataset);
  g_assert_cmpint (GDALSetGeoTransform (dataset, (double *) geotransform), ==, CE_None);

  srs = OSRNewSpatialReference (NULL);
  g_assert_nonnull (srs);
  g_assert_cmpint (OSRSetFromUserInput (srs, crs), ==, OGRERR_NONE);
  OSRSetAxisMappingStrategy (srs, OAMS_TRADITIONAL_GIS_ORDER);
  g_assert_cmpint (OSRExportToWkt (srs, &projection), ==, OGRERR_NONE);
  g_assert_cmpint (GDALSetProjection (dataset, projection), ==, CE_None);
  CPLFree (projection);
  OSRDestroySpatialReference (srs);

  g_assert_cmpint (
      GDALSetRasterNoDataValue (GDALGetRasterBand (dataset, 1), -9999.0),
      ==,
      CE_None);
  g_assert_cmpint (
      GDALRasterIO (
          GDALGetRasterBand (dataset, 1),
          GF_Write,
          0,
          0,
          4,
          4,
          (void *) pixels,
          4,
          4,
          GDT_Float32,
          0,
          0),
      ==,
      CE_None);
  GDALClose (dataset);
}

static GstBuffer *
make_query_buffer (const gchar *media_type, const gchar *query_wkt)
{
  OGRGeometryH geometry = NULL;
  gchar *wkt = g_strdup (query_wkt);
  gchar *cursor = wkt;
  gchar *serialized = NULL;
  gsize size;
  GstBuffer *buffer;
  GstMapInfo map;

  if (query_wkt[0] == '{') {
    geometry = OGR_G_CreateGeometryFromJson (query_wkt);
  } else {
    g_assert_cmpint (
        OGR_G_CreateFromWkt (&cursor, NULL, &geometry), ==, OGRERR_NONE);
  }
  g_assert_nonnull (geometry);
  if (g_str_equal (media_type, "application/x-wkb")) {
    size = OGR_G_WkbSizeEx (geometry);
  } else if (g_str_equal (media_type, "application/geo+json")) {
    serialized = OGR_G_ExportToJson (geometry);
    g_assert_nonnull (serialized);
    size = strlen (serialized);
  } else {
    serialized = OGR_G_ExportToGML (geometry);
    g_assert_nonnull (serialized);
    size = strlen (serialized);
  }
  buffer = gst_buffer_new_allocate (NULL, size, NULL);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_WRITE));
  if (g_str_equal (media_type, "application/x-wkb")) {
    g_assert_cmpint (
        OGR_G_ExportToWkb (geometry, wkbNDR, map.data), ==, OGRERR_NONE);
  } else {
    memcpy (map.data, serialized, size);
  }
  gst_buffer_unmap (buffer, &map);
  CPLFree (serialized);
  g_free (wkt);
  OGR_G_DestroyGeometry (geometry);
  GST_BUFFER_PTS (buffer) = 250 * GST_MSECOND;
  GST_BUFFER_DURATION (buffer) = GST_SECOND;
  return buffer;
}

static void
run_same_crs_raster_query (
  const gchar *datatype,
  const gchar *media_type,
  const gchar *crs,
  const gdouble geotransform[6],
  const gchar *query_wkt)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *query = gst_element_factory_make ("georasterquery", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink_element = gst_element_factory_make ("appsink", NULL);
  GstAppSrc *appsrc = GST_APP_SRC (source);
  GstAppSink *appsink = GST_APP_SINK (sink_element);
  GstCaps *input_caps = gst_caps_new_simple (
      media_type,
      "crs", G_TYPE_STRING, crs,
      "framerate", GST_TYPE_FRACTION, 0, 1,
      NULL);
  GstCaps *output_caps = gst_caps_new_simple (
      "application/x-georaster",
      "datatype", G_TYPE_STRING, datatype,
      "bands", G_TYPE_INT, 1,
      "width", G_TYPE_INT, 4,
      "height", G_TYPE_INT, 4,
      "framerate", GST_TYPE_FRACTION, 0, 1,
      "layout", G_TYPE_STRING, "pixel-interleaved",
      NULL);
  GstSample *sample;
  GstBus *bus;
  GstMessage *message;
  GstBuffer *buffer;
  GstMapInfo map;
  GstGeoRasterMeta *meta;
  const gfloat expected_f32[16] = {
    1.0f, 2.0f, 3.0f, 4.0f,
    5.0f, 6.0f, 7.0f, 8.0f,
    9.0f, 10.0f, 11.0f, 12.0f,
    13.0f, 14.0f, 15.0f, 16.0f,
  };
  const gdouble expected_f64[16] = {
    1.0, 2.0, 3.0, 4.0,
    5.0, 6.0, 7.0, 8.0,
    9.0, 10.0, 11.0, 12.0,
    13.0, 14.0, 15.0, 16.0,
  };
  const gint16 expected_i16[16] = {
    1, 2, 3, 4,
    5, 6, 7, 8,
    9, 10, 11, 12,
    13, 14, 15, 16,
  };
  const guint16 expected_u16[16] = {
    1, 2, 3, 4,
    5, 6, 7, 8,
    9, 10, 11, 12,
    13, 14, 15, 16,
  };

  g_assert_nonnull (pipeline);
  g_assert_nonnull (source);
  g_assert_nonnull (query);
  g_assert_nonnull (filter);
  g_assert_nonnull (sink_element);
  create_test_dataset (crs, geotransform);

  g_object_set (appsrc, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
  g_object_set (query, "dataset", TEST_DATASET_PATH, "band", 1, NULL);
  g_object_set (filter, "caps", output_caps, NULL);
  g_object_set (appsink, "sync", FALSE, NULL);
  gst_caps_unref (input_caps);
  gst_caps_unref (output_caps);
  gst_bin_add_many (GST_BIN (pipeline), source, query, filter, sink_element, NULL);
  g_assert_true (gst_element_link_many (source, query, filter, sink_element, NULL));
  g_assert_cmpint (
      gst_element_set_state (pipeline, GST_STATE_PLAYING),
      !=,
      GST_STATE_CHANGE_FAILURE);
    g_assert_cmpint (
      gst_app_src_push_buffer (
        appsrc, make_query_buffer (media_type, query_wkt)),
      ==,
      GST_FLOW_OK);
  g_assert_cmpint (gst_app_src_end_of_stream (appsrc), ==, GST_FLOW_OK);

  sample = gst_app_sink_try_pull_sample (appsink, 3 * GST_SECOND);
  if (sample == NULL) {
    bus = gst_element_get_bus (pipeline);
    message = gst_bus_timed_pop_filtered (
        bus, GST_SECOND, GST_MESSAGE_ERROR);
    if (message != NULL) {
      GError *error = NULL;
      gchar *debug = NULL;
      gst_message_parse_error (message, &error, &debug);
      g_test_message ("pipeline error: %s (%s)", error->message, debug);
      g_clear_error (&error);
      g_free (debug);
      gst_message_unref (message);
    }
    gst_object_unref (bus);
  }
  g_assert_nonnull (sample);
  buffer = gst_sample_get_buffer (sample);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  if (g_str_equal (datatype, "f64")) {
    g_assert_cmpuint (map.size, ==, sizeof (expected_f64));
    g_assert_cmpmem (map.data, map.size, expected_f64, sizeof (expected_f64));
  } else if (g_str_equal (datatype, "i16")) {
    g_assert_cmpuint (map.size, ==, sizeof (expected_i16));
    g_assert_cmpmem (map.data, map.size, expected_i16, sizeof (expected_i16));
  } else if (g_str_equal (datatype, "u16")) {
    g_assert_cmpuint (map.size, ==, sizeof (expected_u16));
    g_assert_cmpmem (map.data, map.size, expected_u16, sizeof (expected_u16));
  } else {
    g_assert_cmpuint (map.size, ==, sizeof (expected_f32));
    g_assert_cmpmem (map.data, map.size, expected_f32, sizeof (expected_f32));
  }
  gst_buffer_unmap (buffer, &map);

  meta = get_geo_raster_meta (buffer);
  g_assert_nonnull (meta);
  g_assert_nonnull (meta->crs);
  g_assert_cmpfloat (meta->geotransform[0], ==, geotransform[0]);
  g_assert_cmpfloat (meta->geotransform[1], ==, geotransform[1]);
  g_assert_cmpfloat (meta->geotransform[3], ==, geotransform[3]);
  g_assert_cmpfloat (meta->geotransform[5], ==, geotransform[5]);
  g_assert_true (meta->has_nodata);
  g_assert_cmpfloat (meta->nodata, ==,
      g_str_equal (datatype, "u16") ? 0.0 : -9999.0);
  g_assert_cmpuint (meta->query_id, ==, 0);

  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
  VSIUnlink (TEST_DATASET_PATH);
}

static void
test_wkb_query (void)
{
  const gdouble geotransform[6] = {100.0, 1.0, 0.0, 200.0, 0.0, -1.0};
  run_same_crs_raster_query (
      "f32",
      "application/x-wkb",
      "EPSG:32635",
      geotransform,
      "POLYGON ((100 196, 104 196, 104 200, 100 200, 100 196))");
}

static void
test_geojson_query (void)
{
  const gdouble geotransform[6] = {24.0, 1.0, 0.0, 64.0, 0.0, -1.0};
  run_same_crs_raster_query (
      "f32",
      "application/geo+json",
      "OGC:CRS84",
      geotransform,
      "POLYGON ((24 60, 28 60, 28 64, 24 64, 24 60))");
}

static void
test_gml_query (void)
{
  const gdouble geotransform[6] = {100.0, 1.0, 0.0, 200.0, 0.0, -1.0};
  run_same_crs_raster_query (
      "f32",
      "application/gml+xml",
      "EPSG:32635",
      geotransform,
      "POLYGON ((100 196, 104 196, 104 200, 100 200, 100 196))");
}

    static void
    test_f64_query (void)
    {
      const gdouble geotransform[6] = {100.0, 1.0, 0.0, 200.0, 0.0, -1.0};
      run_same_crs_raster_query (
      "f64",
      "application/x-wkb",
      "EPSG:32635",
      geotransform,
      "POLYGON ((100 196, 104 196, 104 200, 100 200, 100 196))");
    }

static void
test_i16_query (void)
{
  const gdouble geotransform[6] = {100.0, 1.0, 0.0, 200.0, 0.0, -1.0};
  run_same_crs_raster_query (
      "i16", "application/x-wkb", "EPSG:32635", geotransform,
      "POLYGON ((100 196, 104 196, 104 200, 100 200, 100 196))");
}

    static void
    test_u16_query (void)
    {
      const gdouble geotransform[6] = {100.0, 1.0, 0.0, 200.0, 0.0, -1.0};
      run_same_crs_raster_query (
      "u16", "application/x-wkb", "EPSG:32635", geotransform,
      "POLYGON ((100 196, 104 196, 104 200, 100 200, 100 196))");
    }

static void
check_16bit_edges (gboolean mask, gboolean is_unsigned)
{
  const gdouble geotransform[6] = {100.0, 1.0, 0.0, 200.0, 0.0, -1.0};
  const gfloat pixels[16] = {
    -2, 40000, 3, 4,
    70000, 6, 7, 8,
    -9, 10, 11, 12,
    -13, 14, 15, 16,
  };
  const gint16 padded[12] = {
    -32768, -2, 32767,
    -32768, 32767, 6,
    -32768, -9, 10,
    -32768, -13, 14,
  };
  const gint16 masked[12] = {
    -2, -32768, -32768,
    32767, -32768, -32768,
    -9, -32768, -32768,
    -13, -32768, -32768,
  };
  const guint16 unsigned_padded[12] = {
    0, 0, 40000,
    0, 65535, 6,
    0, 0, 10,
    0, 0, 14,
  };
  const guint16 unsigned_masked[12] = {
    0, 0, 0,
    65535, 0, 0,
    0, 0, 0,
    0, 0, 0,
  };
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *query = gst_element_factory_make ("georasterquery", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *input_caps = gst_caps_from_string (
      "application/x-wkb,crs=(string)EPSG:32635,framerate=(fraction)0/1");
    GstCaps *output_caps = gst_caps_new_simple (
      "application/x-georaster", "datatype", G_TYPE_STRING,
      is_unsigned ? "u16" : "i16", "bands", G_TYPE_INT, 1,
      "width", G_TYPE_INT, 3, "height", G_TYPE_INT, 4,
      "framerate", GST_TYPE_FRACTION, 0, 1,
      "layout", G_TYPE_STRING, "pixel-interleaved", NULL);
  GDALDatasetH dataset;
  GDALRasterBandH band;
  GstSample *sample;
  GstBuffer *buffer;
  GstMapInfo map;
  GstGeoRasterMeta *meta;

  create_test_dataset ("EPSG:32635", geotransform);
  dataset = GDALOpen (TEST_DATASET_PATH, GA_Update);
  g_assert_nonnull (dataset);
  band = GDALGetRasterBand (dataset, 1);
  g_assert_cmpint (GDALRasterIO (band, GF_Write, 0, 0, 4, 4,
      (void *) pixels, 4, 4, GDT_Float32, 0, 0), ==, CE_None);
  if (mask) {
    g_assert_cmpint (GDALDeleteRasterNoDataValue (band), ==, CE_None);
  } else {
    g_assert_cmpint (GDALSetRasterNoDataValue (band, -40000), ==, CE_None);
  }
  GDALClose (dataset);

  g_object_set (source, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
  g_object_set (query, "dataset", TEST_DATASET_PATH,
      "mask", mask, "fill", -40000.0, NULL);
  g_object_set (filter, "caps", output_caps, NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_caps_unref (input_caps);
  gst_caps_unref (output_caps);
  gst_bin_add_many (GST_BIN (pipeline), source, query, filter, sink, NULL);
  g_assert_true (gst_element_link_many (source, query, filter, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
      GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source),
      make_query_buffer ("application/x-wkb", mask
          ? "MULTIPOLYGON (((100 196, 101 196, 101 200, 100 200, 100 196)), "
            "((102.75 196, 103 196, 103 200, 102.75 200, 102.75 196)))"
          : "POLYGON ((99 196, 102 196, 102 200, 99 200, 99 196))")),
      ==, GST_FLOW_OK);
  g_assert_cmpint (gst_app_src_end_of_stream (GST_APP_SRC (source)), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  buffer = gst_sample_get_buffer (sample);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  if (is_unsigned) {
    g_assert_cmpmem (map.data, map.size,
        mask ? unsigned_masked : unsigned_padded, sizeof (unsigned_padded));
  } else {
    g_assert_cmpmem (map.data, map.size, mask ? masked : padded, sizeof (padded));
  }
  gst_buffer_unmap (buffer, &map);
  meta = get_geo_raster_meta (buffer);
  g_assert_nonnull (meta);
  g_assert_cmpint (meta->has_nodata, ==, !mask);
  if (!mask) {
    g_assert_cmpfloat (meta->nodata, ==, is_unsigned ? 0.0 : -32768.0);
  }
  g_assert_cmpfloat (meta->geotransform[0], ==, mask ? 100.0 : 99.0);
  g_assert_cmpfloat (meta->geotransform[1], ==, 1.0);
  g_assert_cmpfloat (meta->geotransform[3], ==, 200.0);
  g_assert_cmpfloat (meta->geotransform[5], ==, -1.0);
  g_assert_cmpuint (GST_BUFFER_PTS (buffer), ==, 250 * GST_MSECOND);
  g_assert_cmpuint (GST_BUFFER_DURATION (buffer), ==, GST_SECOND);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
  VSIUnlink (TEST_DATASET_PATH);
}

static void
test_i16_padding (void)
{
  check_16bit_edges (FALSE, FALSE);
}

static void
test_i16_mask (void)
{
  check_16bit_edges (TRUE, FALSE);
}

static void
test_u16_padding (void)
{
  check_16bit_edges (FALSE, TRUE);
}

static void
test_u16_mask (void)
{
  check_16bit_edges (TRUE, TRUE);
}

static void
test_point_radius_projected (void)
{
  const gdouble geotransform[6] = {500000.0, 1.0, 0.0, 6700000.0, 0.0, -1.0};
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *query = gst_element_factory_make ("georasterquery", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *input_caps = gst_caps_from_string (
      "application/x-wkb,crs=(string)EPSG:32635,framerate=(fraction)0/1");
  GstCaps *output_caps = gst_caps_from_string (
      "application/x-georaster,datatype=(string)f32,bands=(int)1,"
      "width=(int)4,height=(int)4,framerate=(fraction)0/1,"
      "layout=(string)pixel-interleaved");
  const gfloat expected[16] = {
    1, 2, 3, 4, 5, 6, 7, 8,
    9, 10, 11, 12, 13, 14, 15, 16,
  };
  GstSample *sample;
  GstBuffer *buffer;
  GstMapInfo map;
  GstGeoRasterMeta *meta;
  gdouble configured_radius = 0.0;

  create_test_dataset ("EPSG:32635", geotransform);
  g_object_set (source, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
  g_object_set (query, "dataset", TEST_DATASET_PATH, "point-radius", 2.0, NULL);
  g_object_get (query, "point-radius", &configured_radius, NULL);
  g_assert_cmpfloat (configured_radius, ==, 2.0);
  g_object_set (filter, "caps", output_caps, NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_caps_unref (input_caps);
  gst_caps_unref (output_caps);
  gst_bin_add_many (GST_BIN (pipeline), source, query, filter, sink, NULL);
  g_assert_true (gst_element_link_many (source, query, filter, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
      GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source),
      make_query_buffer ("application/x-wkb", "POINT (500002 6699998)")), ==, GST_FLOW_OK);
  g_assert_cmpint (gst_app_src_end_of_stream (GST_APP_SRC (source)), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  buffer = gst_sample_get_buffer (sample);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  meta = get_geo_raster_meta (buffer);
  g_assert_cmpmem (map.data, map.size, expected, sizeof (expected));
  gst_buffer_unmap (buffer, &map);
  g_assert_nonnull (meta);
  g_assert_cmpfloat (meta->geotransform[0], ==, 500000.0);
  g_assert_cmpfloat (meta->geotransform[1], ==, 1.0);
  g_assert_cmpfloat (meta->geotransform[3], ==, 6700000.0);
  g_assert_cmpfloat (meta->geotransform[5], ==, -1.0);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
  VSIUnlink (TEST_DATASET_PATH);
}

static void
test_point_radius_geographic (void)
{
  OGRSpatialReferenceH geographic_srs = OSRNewSpatialReference (NULL);
  OGRSpatialReferenceH mercator_srs = OSRNewSpatialReference (NULL);
  OGRCoordinateTransformationH to_mercator;
  gdouble longitude = 0.01;
  gdouble latitude = 0.01;
  gdouble altitude = 0.0;
  gdouble geotransform[6];
  const gfloat expected[16] = {
    2, 2, 3, 3,
    6, 6, 7, 7,
    10, 10, 11, 11,
    14, 14, 15, 15,
  };
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *query = gst_element_factory_make ("georasterquery", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *input_caps = gst_caps_from_string (
      "application/geo+json,crs=(string)OGC:CRS84,framerate=(fraction)0/1");
  GstCaps *output_caps = gst_caps_from_string (
      "application/x-georaster,datatype=(string)f32,bands=(int)1,"
      "width=(int)4,height=(int)4,framerate=(fraction)0/1,"
      "layout=(string)pixel-interleaved");
  GstSample *sample;
  GstBuffer *buffer;
  GstMapInfo map;
  GstGeoRasterMeta *meta;

  g_assert_cmpint (OSRSetFromUserInput (geographic_srs, "EPSG:4326"), ==, OGRERR_NONE);
  g_assert_cmpint (OSRSetFromUserInput (mercator_srs, "EPSG:3857"), ==, OGRERR_NONE);
  OSRSetAxisMappingStrategy (geographic_srs, OAMS_TRADITIONAL_GIS_ORDER);
  OSRSetAxisMappingStrategy (mercator_srs, OAMS_TRADITIONAL_GIS_ORDER);
  to_mercator = OCTNewCoordinateTransformation (geographic_srs, mercator_srs);
  g_assert_nonnull (to_mercator);
  g_assert_true (OCTTransform (to_mercator, 1, &longitude, &latitude, &altitude));
  OCTDestroyCoordinateTransformation (to_mercator);
  OSRDestroySpatialReference (geographic_srs);
  OSRDestroySpatialReference (mercator_srs);

  geotransform[0] = longitude - 2.0;
  geotransform[1] = 1.0;
  geotransform[2] = 0.0;
  geotransform[3] = latitude + 2.0;
  geotransform[4] = 0.0;
  geotransform[5] = -1.0;
  create_test_dataset ("EPSG:3857", geotransform);
  g_object_set (source, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
  g_object_set (query, "dataset", TEST_DATASET_PATH, "point-radius", 1.0, NULL);
  g_object_set (filter, "caps", output_caps, NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_caps_unref (input_caps);
  gst_caps_unref (output_caps);
  gst_bin_add_many (GST_BIN (pipeline), source, query, filter, sink, NULL);
  g_assert_true (gst_element_link_many (source, query, filter, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
      GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source),
      make_query_buffer ("application/geo+json",
          "{\"type\":\"Point\",\"coordinates\":[0.01,0.01]}")),
      ==, GST_FLOW_OK);
  g_assert_cmpint (gst_app_src_end_of_stream (GST_APP_SRC (source)), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  buffer = gst_sample_get_buffer (sample);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  meta = get_geo_raster_meta (buffer);
  g_assert_nonnull (meta);
  g_assert_cmpmem (map.data, map.size, expected, sizeof (expected));
  gst_buffer_unmap (buffer, &map);
  g_assert_cmpfloat_with_epsilon (meta->geotransform[0], longitude - 1.0, 1e-5);
  g_assert_cmpfloat (meta->geotransform[1], ==, 0.5);
  g_assert_cmpfloat (meta->geotransform[3], ==, geotransform[3]);
  g_assert_cmpfloat (meta->geotransform[5], ==, -1.0);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
  VSIUnlink (TEST_DATASET_PATH);
}

    static void
    test_reproject_geometry (gconstpointer media_type_data)
    {
      const gchar *media_type = media_type_data;
      const gchar *input_crs = g_str_equal (media_type, "application/geo+json")
          ? "OGC:CRS84" : "EPSG:4326";
      const gdouble geotransform[6] = {0.0, 1000.0, 0.0, 4000.0, 0.0, -1000.0};
      const gfloat expected[16] = {
      1, 2, 3, 4, 5, 6, 7, 8,
      9, 10, 11, 12, 13, 14, 15, 16,
      };
      OGRSpatialReferenceH source_crs = OSRNewSpatialReference (NULL);
      OGRSpatialReferenceH geographic_crs = OSRNewSpatialReference (NULL);
      OGRCoordinateTransformationH transform;
      gdouble east = 4000.0;
      gdouble north = 4000.0;
      gdouble altitude = 0.0;
      gchar *wkt;
      GstElement *pipeline = gst_pipeline_new (NULL);
      GstElement *source = gst_element_factory_make ("appsrc", NULL);
      GstElement *query = gst_element_factory_make ("georasterquery", NULL);
      GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
      GstElement *sink = gst_element_factory_make ("appsink", NULL);
        GstCaps *input_caps = gst_caps_new_simple (media_type,
          "crs", G_TYPE_STRING, input_crs,
          "framerate", GST_TYPE_FRACTION, 0, 1, NULL);
      GstCaps *output_caps = gst_caps_from_string (
        "application/x-georaster,datatype=(string)f32,bands=(int)1,"
        "width=(int)4,height=(int)4,framerate=(fraction)0/1,"
        "layout=(string)pixel-interleaved");
      GstSample *sample;
      GstBuffer *buffer;
      GstMapInfo map;
      GstGeoRasterMeta *meta;
      OGRSpatialReferenceH result_crs;

      g_assert_cmpint (OSRSetFromUserInput (source_crs, "EPSG:3857"), ==, OGRERR_NONE);
      g_assert_cmpint (OSRSetFromUserInput (geographic_crs, "EPSG:4326"), ==, OGRERR_NONE);
      OSRSetAxisMappingStrategy (source_crs, OAMS_TRADITIONAL_GIS_ORDER);
      OSRSetAxisMappingStrategy (geographic_crs, OAMS_TRADITIONAL_GIS_ORDER);
      transform = OCTNewCoordinateTransformation (source_crs, geographic_crs);
      g_assert_nonnull (transform);
      g_assert_true (OCTTransform (transform, 1, &east, &north, &altitude));
      wkt = g_strdup_printf ("POLYGON ((0 0, %.17g 0, %.17g %.17g, 0 %.17g, 0 0))",
        east, east, north, north);
      OCTDestroyCoordinateTransformation (transform);
      OSRDestroySpatialReference (geographic_crs);

      create_test_dataset ("EPSG:3857", geotransform);
      g_object_set (source, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
      g_object_set (query, "dataset", TEST_DATASET_PATH, NULL);
      g_object_set (filter, "caps", output_caps, NULL);
      g_object_set (sink, "sync", FALSE, NULL);
      gst_caps_unref (input_caps);
      gst_caps_unref (output_caps);
      gst_bin_add_many (GST_BIN (pipeline), source, query, filter, sink, NULL);
      g_assert_true (gst_element_link_many (source, query, filter, sink, NULL));
      g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
        GST_STATE_CHANGE_FAILURE);
      g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source),
        make_query_buffer (media_type, wkt)), ==, GST_FLOW_OK);
      g_free (wkt);
      g_assert_cmpint (gst_app_src_end_of_stream (GST_APP_SRC (source)), ==, GST_FLOW_OK);
      sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
      g_assert_nonnull (sample);
      buffer = gst_sample_get_buffer (sample);
      g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
      g_assert_cmpmem (map.data, map.size, expected, sizeof (expected));
      gst_buffer_unmap (buffer, &map);
      meta = get_geo_raster_meta (buffer);
      g_assert_nonnull (meta);
      g_assert_cmpfloat (meta->geotransform[0], ==, 0.0);
      g_assert_cmpfloat (meta->geotransform[1], ==, 1000.0);
      g_assert_cmpfloat (meta->geotransform[3], ==, 4000.0);
      g_assert_cmpfloat (meta->geotransform[5], ==, -1000.0);
      result_crs = OSRNewSpatialReference (meta->crs);
      g_assert_nonnull (result_crs);
      OSRSetAxisMappingStrategy (result_crs, OAMS_TRADITIONAL_GIS_ORDER);
      g_assert_true (OSRIsSame (source_crs, result_crs));
      OSRDestroySpatialReference (result_crs);
      OSRDestroySpatialReference (source_crs);
      gst_sample_unref (sample);
      gst_element_set_state (pipeline, GST_STATE_NULL);
      gst_object_unref (pipeline);
      VSIUnlink (TEST_DATASET_PATH);
    }

static void
test_reproject_densified_boundary (void)
{
  const gdouble pixel_size = 5000.0;
  OGRSpatialReferenceH source_crs = OSRNewSpatialReference (NULL);
  OGRSpatialReferenceH dataset_crs = OSRNewSpatialReference (NULL);
  OGRCoordinateTransformationH transform;
  gdouble west_x = -10.0;
  gdouble west_y = 70.0;
  gdouble east_x = 10.0;
  gdouble east_y = 70.0;
  gdouble third_x = 0.0;
  gdouble third_y = 70.1;
  gdouble middle_x = 0.0;
  gdouble middle_y = 70.0;
  gdouble altitude = 0.0;
  gdouble geotransform[6];
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *query = gst_element_factory_make ("georasterquery", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *input_caps = gst_caps_from_string (
      "application/x-wkb,crs=(string)EPSG:4326,framerate=(fraction)0/1");
  GstCaps *output_caps = gst_caps_from_string (
      "application/x-georaster,datatype=(string)f32,bands=(int)1,"
      "width=(int)512,height=(int)512,framerate=(fraction)0/1,"
      "layout=(string)pixel-interleaved");
  GstSample *sample;
  GstBuffer *buffer;
  GstMapInfo map;
  gboolean has_raster_data = FALSE;
  guint i;

  g_assert_cmpint (OSRSetFromUserInput (source_crs, "EPSG:4326"), ==, OGRERR_NONE);
  g_assert_cmpint (OSRSetFromUserInput (dataset_crs, "EPSG:32631"), ==, OGRERR_NONE);
  OSRSetAxisMappingStrategy (source_crs, OAMS_TRADITIONAL_GIS_ORDER);
  OSRSetAxisMappingStrategy (dataset_crs, OAMS_TRADITIONAL_GIS_ORDER);
  transform = OCTNewCoordinateTransformation (source_crs, dataset_crs);
  g_assert_nonnull (transform);
  g_assert_true (OCTTransform (transform, 1, &west_x, &west_y, &altitude));
  altitude = 0.0;
  g_assert_true (OCTTransform (transform, 1, &east_x, &east_y, &altitude));
  altitude = 0.0;
    g_assert_true (OCTTransform (transform, 1, &third_x, &third_y, &altitude));
    altitude = 0.0;
  g_assert_true (OCTTransform (transform, 1, &middle_x, &middle_y, &altitude));
    g_assert_true (middle_y < MIN (MIN (west_y, east_y), third_y)
      || middle_y > MAX (MAX (west_y, east_y), third_y)
      || middle_x < MIN (MIN (west_x, east_x), third_x)
      || middle_x > MAX (MAX (west_x, east_x), third_x));
  OCTDestroyCoordinateTransformation (transform);
  OSRDestroySpatialReference (source_crs);
  OSRDestroySpatialReference (dataset_crs);

  geotransform[0] = middle_x - 2.0 * pixel_size;
  geotransform[1] = pixel_size;
  geotransform[2] = 0.0;
  geotransform[3] = middle_y + 2.0 * pixel_size;
  geotransform[4] = 0.0;
  geotransform[5] = -pixel_size;
  create_test_dataset ("EPSG:32631", geotransform);
  g_object_set (source, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
  g_object_set (query, "dataset", TEST_DATASET_PATH, NULL);
  g_object_set (filter, "caps", output_caps, NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_caps_unref (input_caps);
  gst_caps_unref (output_caps);
  gst_bin_add_many (GST_BIN (pipeline), source, query, filter, sink, NULL);
  g_assert_true (gst_element_link_many (source, query, filter, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
      GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source),
      make_query_buffer ("application/x-wkb",
          "POLYGON ((-10 70, 10 70, 0 70.1, -10 70))")), ==, GST_FLOW_OK);
  g_assert_cmpint (gst_app_src_end_of_stream (GST_APP_SRC (source)), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  buffer = gst_sample_get_buffer (sample);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  for (i = 0; i < map.size / sizeof (gfloat); i++) {
    if (((gfloat *) map.data)[i] != -9999.0f) {
      has_raster_data = TRUE;
      break;
    }
  }
  gst_buffer_unmap (buffer, &map);
  g_assert_true (has_raster_data);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
  VSIUnlink (TEST_DATASET_PATH);
}

static void
check_outside_query (const gchar *wkt, const gfloat expected[16],
  gdouble expected_origin_x, gdouble expected_origin_y, gdouble pixel_size,
  gboolean use_nodata, gdouble fill)
{
  const gdouble geotransform[6] = {100.0, 1.0, 0.0, 200.0, 0.0, -1.0};
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *query = gst_element_factory_make ("georasterquery", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *input_caps = gst_caps_from_string (
      "application/x-wkb,crs=(string)EPSG:32635,framerate=(fraction)0/1");
  GstCaps *output_caps = gst_caps_from_string (
      "application/x-georaster,datatype=(string)f32,bands=(int)1,"
      "width=(int)4,height=(int)4,framerate=(fraction)0/1,"
      "layout=(string)pixel-interleaved");
  GstSample *sample;
  GstBuffer *buffer;
  GstMapInfo map;
  GstGeoRasterMeta *meta;

  create_test_dataset ("EPSG:32635", geotransform);
  if (!use_nodata) {
    GDALDatasetH dataset = GDALOpen (TEST_DATASET_PATH, GA_Update);
    g_assert_nonnull (dataset);
    g_assert_cmpint (GDALDeleteRasterNoDataValue (GDALGetRasterBand (dataset, 1)), ==, CE_None);
    GDALClose (dataset);
  }
  g_object_set (source, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
  g_object_set (query, "dataset", TEST_DATASET_PATH, "fill", fill, NULL);
  g_object_set (filter, "caps", output_caps, NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_caps_unref (input_caps);
  gst_caps_unref (output_caps);
  gst_bin_add_many (GST_BIN (pipeline), source, query, filter, sink, NULL);
  g_assert_true (gst_element_link_many (source, query, filter, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
      GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source),
      make_query_buffer ("application/x-wkb", wkt)), ==, GST_FLOW_OK);
  g_assert_cmpint (gst_app_src_end_of_stream (GST_APP_SRC (source)), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  buffer = gst_sample_get_buffer (sample);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  g_assert_cmpmem (map.data, map.size, expected, 16 * sizeof (gfloat));
  gst_buffer_unmap (buffer, &map);
  meta = get_geo_raster_meta (buffer);
  g_assert_nonnull (meta);
  g_assert_cmpint (meta->has_nodata, ==, use_nodata);
  if (use_nodata) {
    g_assert_cmpfloat (meta->nodata, ==, -9999.0);
  }
  g_assert_cmpfloat (meta->geotransform[0], ==, expected_origin_x);
  g_assert_cmpfloat (meta->geotransform[1], ==, pixel_size);
  g_assert_cmpfloat (meta->geotransform[3], ==, expected_origin_y);
  g_assert_cmpfloat (meta->geotransform[5], ==, -pixel_size);
  g_assert_cmpuint (GST_BUFFER_PTS (buffer), ==, 250 * GST_MSECOND);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
  VSIUnlink (TEST_DATASET_PATH);
}

static void
test_invalid_query_crs (void)
{
  const gdouble geotransform[6] = {0.0, 1000.0, 0.0, 4000.0, 0.0, -1000.0};
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *query = gst_element_factory_make ("georasterquery", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *input_caps = gst_caps_from_string (
      "application/x-wkb,crs=(string)INVALID_CRS,framerate=(fraction)0/1");
  GstCaps *output_caps = gst_caps_from_string (
      "application/x-georaster,datatype=(string)f32,bands=(int)1,"
      "width=(int)4,height=(int)4,framerate=(fraction)0/1,"
      "layout=(string)pixel-interleaved");
  GstBus *bus;
  GstMessage *message;
  GError *error = NULL;

  create_test_dataset ("EPSG:3857", geotransform);
  g_object_set (source, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
  g_object_set (query, "dataset", TEST_DATASET_PATH, NULL);
  g_object_set (filter, "caps", output_caps, NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_caps_unref (input_caps);
  gst_caps_unref (output_caps);
  gst_bin_add_many (GST_BIN (pipeline), source, query, filter, sink, NULL);
  g_assert_true (gst_element_link_many (source, query, filter, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
      GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source),
      make_query_buffer ("application/x-wkb",
          "POLYGON ((0 0, 1 0, 1 1, 0 1, 0 0))")), ==, GST_FLOW_OK);
  bus = gst_element_get_bus (pipeline);
  message = gst_bus_timed_pop_filtered (bus, 3 * GST_SECOND, GST_MESSAGE_ERROR);
  g_assert_nonnull (message);
  gst_message_parse_error (message, &error, NULL);
  g_assert_error (error, GST_STREAM_ERROR, GST_STREAM_ERROR_FORMAT);
  g_clear_error (&error);
  gst_message_unref (message);
  gst_object_unref (bus);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
  VSIUnlink (TEST_DATASET_PATH);
}

static void
test_partial_overlap (void)
{
  const gfloat expected[16] = {
    -9999, -9999, -9999, -9999,
    -9999, 1, 2, 3,
    -9999, 5, 6, 7,
    -9999, 9, 10, 11,
  };
  check_outside_query ("POLYGON ((99 197, 103 197, 103 201, 99 201, 99 197))",
      expected, 99.0, 201.0, 1.0, TRUE, 42.0);
}

static void
test_fully_outside (void)
{
  const gfloat expected[16] = {
    -9999, -9999, -9999, -9999,
    -9999, -9999, -9999, -9999,
    -9999, -9999, -9999, -9999,
    -9999, -9999, -9999, -9999,
  };
  check_outside_query ("POLYGON ((110 196, 114 196, 114 200, 110 200, 110 196))",
      expected, 110.0, 200.0, 1.0, TRUE, 42.0);
}

static void
test_partial_overlap_resampled (void)
{
  const gfloat expected[16] = {
    -9999, -9999, -9999, -9999,
    -9999, 6, 8, -9999,
    -9999, 14, 16, -9999,
    -9999, -9999, -9999, -9999,
  };
  check_outside_query ("POLYGON ((98 194, 106 194, 106 202, 98 202, 98 194))",
      expected, 98.0, 202.0, 2.0, TRUE, 0.0);
}

static void
test_outside_without_nodata (void)
{
  const gfloat expected[16] = {
    42, 42, 42, 42,
    42, 1, 2, 3,
    42, 5, 6, 7,
    42, 9, 10, 11,
  };
  check_outside_query ("POLYGON ((99 197, 103 197, 103 201, 99 201, 99 197))",
      expected, 99.0, 201.0, 1.0, FALSE, 42.0);
}

    static void
    test_polygon_mask (void)
    {
      const gdouble geotransform[6] = {100.0, 1.0, 0.0, 200.0, 0.0, -1.0};
      const gfloat expected[16] = {
      1, 2, -9999, -9999,
      5, 6, -9999, -9999,
      9, 10, -9999, -9999,
      13, 14, -9999, -9999,
      };
      GstElement *pipeline = gst_pipeline_new (NULL);
      GstElement *source = gst_element_factory_make ("appsrc", NULL);
      GstElement *query = gst_element_factory_make ("georasterquery", NULL);
      GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
      GstElement *sink = gst_element_factory_make ("appsink", NULL);
      GstCaps *input_caps = gst_caps_from_string (
        "application/x-wkb,crs=(string)EPSG:32635,framerate=(fraction)0/1");
      GstCaps *output_caps = gst_caps_from_string (
        "application/x-georaster,datatype=(string)f32,bands=(int)1,"
        "width=(int)4,height=(int)4,framerate=(fraction)0/1,"
        "layout=(string)pixel-interleaved");
      GstSample *sample;
      GstBuffer *buffer;
      GstMapInfo map;
      GstGeoRasterMeta *meta;

      create_test_dataset ("EPSG:32635", geotransform);
      g_object_set (source, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
      g_object_set (query, "dataset", TEST_DATASET_PATH, "mask", TRUE, NULL);
      g_object_set (filter, "caps", output_caps, NULL);
      g_object_set (sink, "sync", FALSE, NULL);
      gst_caps_unref (input_caps);
      gst_caps_unref (output_caps);
      gst_bin_add_many (GST_BIN (pipeline), source, query, filter, sink, NULL);
      g_assert_true (gst_element_link_many (source, query, filter, sink, NULL));
      g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
        GST_STATE_CHANGE_FAILURE);
      g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source),
        make_query_buffer ("application/x-wkb",
            "MULTIPOLYGON (((100 196, 102 196, 102 200, 100 200, 100 196)), "
            "((103.75 196, 104 196, 104 200, 103.75 200, 103.75 196)))")),
        ==, GST_FLOW_OK);
      g_assert_cmpint (gst_app_src_end_of_stream (GST_APP_SRC (source)), ==, GST_FLOW_OK);
      sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
      g_assert_nonnull (sample);
      buffer = gst_sample_get_buffer (sample);
      g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
      g_assert_cmpmem (map.data, map.size, expected, sizeof (expected));
      gst_buffer_unmap (buffer, &map);
      meta = get_geo_raster_meta (buffer);
      g_assert_nonnull (meta);
      g_assert_cmpfloat (meta->geotransform[0], ==, 100.0);
      g_assert_cmpfloat (meta->geotransform[1], ==, 1.0);
      g_assert_true (meta->has_nodata);
      gst_sample_unref (sample);
      gst_element_set_state (pipeline, GST_STATE_NULL);
      gst_object_unref (pipeline);
      VSIUnlink (TEST_DATASET_PATH);
    }

static void
check_odd_width_video (const gchar *format, gboolean partial)
{
  const gdouble geotransform[6] = {100.0, 1.0, 0.0, 200.0, 0.0, -1.0};
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *query = gst_element_factory_make ("georasterquery", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *input_caps = gst_caps_from_string (
      "application/x-wkb,crs=(string)EPSG:32635,framerate=(fraction)0/1");
  GstCaps *output_caps = gst_caps_new_simple (
      "video/x-raw", "format", G_TYPE_STRING, format,
      "width", G_TYPE_INT, 3, "height", G_TYPE_INT, 4,
      "framerate", GST_TYPE_FRACTION, 0, 1, NULL);
  GstSample *sample;
  GstGeoRasterMeta *meta;
  GstVideoInfo info;
  GstVideoFrame frame;
  guint row;
  guint column;

  create_test_dataset ("EPSG:32635", geotransform);
  g_assert_true (gst_video_info_from_caps (&info, output_caps));
  g_object_set (source, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
  g_object_set (query, "dataset", TEST_DATASET_PATH, NULL);
  g_object_set (filter, "caps", output_caps, NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_caps_unref (input_caps);
  gst_caps_unref (output_caps);
  gst_bin_add_many (GST_BIN (pipeline), source, query, filter, sink, NULL);
  g_assert_true (gst_element_link_many (source, query, filter, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
      GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source),
      make_query_buffer ("application/x-wkb",
        partial ? "POLYGON ((99 196, 102 196, 102 200, 99 200, 99 196))"
            : "POLYGON ((100 196, 103 196, 103 200, 100 200, 100 196))")),
      ==, GST_FLOW_OK);
  g_assert_cmpint (gst_app_src_end_of_stream (GST_APP_SRC (source)), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  g_assert_cmpuint (GST_BUFFER_PTS (gst_sample_get_buffer (sample)), ==, 250 * GST_MSECOND);
  g_assert_cmpuint (GST_BUFFER_DURATION (gst_sample_get_buffer (sample)), ==, GST_SECOND);
  meta = get_geo_raster_meta (gst_sample_get_buffer (sample));
  g_assert_nonnull (meta);
  g_assert_cmpfloat (meta->geotransform[0], ==, partial ? 99.0 : 100.0);
  g_assert_cmpfloat (meta->geotransform[1], ==, 1.0);
  g_assert_cmpfloat (meta->geotransform[3], ==, 200.0);
  g_assert_cmpfloat (meta->geotransform[5], ==, -1.0);
  if (partial) {
    g_assert_true (meta->has_nodata);
    g_assert_cmpfloat (meta->nodata, ==, 0.0);
  }
  g_assert_cmpuint (gst_buffer_get_size (gst_sample_get_buffer (sample)), >=, info.size);
  g_assert_true (gst_video_frame_map (&frame, &info, gst_sample_get_buffer (sample), GST_MAP_READ));
  for (row = 0; row < 4; row++) {
    const guint8 *pixels = (const guint8 *) GST_VIDEO_FRAME_PLANE_DATA (&frame, 0)
        + row * GST_VIDEO_FRAME_PLANE_STRIDE (&frame, 0);
    for (column = 0; column < 3; column++) {
      guint value = g_str_equal (format, "GRAY8") ? pixels[column]
          : GST_READ_UINT16_LE (pixels + 2 * column);
        guint expected = partial && column == 0 ? 0
          : 1 + row * 4 + column - (partial ? 1 : 0);
        g_assert_cmpuint (value, ==, expected);
    }
  }
  gst_video_frame_unmap (&frame);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
  VSIUnlink (TEST_DATASET_PATH);
}

static void
test_odd_width_gray8 (void)
{
  check_odd_width_video ("GRAY8", FALSE);
}

static void
test_odd_width_gray16 (void)
{
  check_odd_width_video ("GRAY16_LE", FALSE);
}

static void
test_partial_gray8 (void)
{
  check_odd_width_video ("GRAY8", TRUE);
}

static void
test_partial_gray16 (void)
{
  check_odd_width_video ("GRAY16_LE", TRUE);
}

static void
test_live_caps_renegotiation (void)
{
  const gdouble geotransform[6] = {100.0, 1.0, 0.0, 200.0, 0.0, -1.0};
  const guint8 first_pixels[16] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16
  };
  const gdouble expected_pixels[4] = {6.0, 8.0, 14.0, 16.0};
  const guint16 video_pixels[6] = {5, 7, 8, 13, 15, 16};
  const gchar *geometry = "POLYGON ((100 196, 104 196, 104 200, 100 200, 100 196))";
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *query = gst_element_factory_make ("georasterquery", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *input_caps = gst_caps_from_string (
    "application/x-wkb,crs=(string)EPSG:32635,framerate=(fraction)0/1");
  GstCaps *first_caps = gst_caps_from_string (
    "video/x-raw,format=(string)GRAY8,width=(int)4,height=(int)4,"
    "framerate=(fraction)0/1");
  GstCaps *second_caps = gst_caps_from_string (
    "application/x-georaster,datatype=(string)f64,bands=(int)1,"
    "width=(int)2,height=(int)2,framerate=(fraction)0/1,"
    "layout=(string)pixel-interleaved");
    GstCaps *third_caps = gst_caps_from_string (
      "video/x-raw,format=(string)GRAY16_LE,width=(int)3,height=(int)2,"
      "framerate=(fraction)0/1");
  GstSample *sample;
  GstBuffer *buffer;
  GstMapInfo map;
  GstGeoRasterMeta *meta;
  GstBus *bus;
  GstMessage *message;
  GstVideoInfo info;
  GstVideoFrame frame;
  guint row;
  guint column;

  create_test_dataset ("EPSG:32635", geotransform);
  g_object_set (source, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
  g_object_set (query, "dataset", TEST_DATASET_PATH, NULL);
  g_object_set (filter, "caps", first_caps, NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_caps_unref (input_caps);
  gst_bin_add_many (GST_BIN (pipeline), source, query, filter, sink, NULL);
  g_assert_true (gst_element_link_many (source, query, filter, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
    GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source),
    make_query_buffer ("application/x-wkb", geometry)), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  g_assert_true (gst_caps_is_equal (gst_sample_get_caps (sample), first_caps));
  buffer = gst_sample_get_buffer (sample);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  g_assert_cmpmem (map.data, map.size, first_pixels, sizeof (first_pixels));
  gst_buffer_unmap (buffer, &map);
  meta = get_geo_raster_meta (gst_sample_get_buffer (sample));
  g_assert_nonnull (meta);
  g_assert_cmpuint (meta->query_id, ==, 0);
  g_assert_cmpfloat (meta->geotransform[1], ==, 1.0);
  gst_sample_unref (sample);

  g_object_set (filter, "caps", second_caps, NULL);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source),
    make_query_buffer ("application/x-wkb", geometry)), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  g_assert_true (gst_caps_is_equal (gst_sample_get_caps (sample), second_caps));
  buffer = gst_sample_get_buffer (sample);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  g_assert_cmpmem (map.data, map.size, expected_pixels, sizeof (expected_pixels));
  gst_buffer_unmap (buffer, &map);
  meta = get_geo_raster_meta (buffer);
  g_assert_nonnull (meta);
  g_assert_cmpuint (meta->query_id, ==, 1);
  g_assert_cmpfloat (meta->geotransform[0], ==, 100.0);
  g_assert_cmpfloat (meta->geotransform[1], ==, 2.0);
  g_assert_cmpfloat (meta->geotransform[3], ==, 200.0);
  g_assert_cmpfloat (meta->geotransform[5], ==, -2.0);
  g_assert_true (meta->has_nodata);
  g_assert_cmpfloat (meta->nodata, ==, -9999.0);
  g_assert_cmpuint (GST_BUFFER_PTS (buffer), ==, 250 * GST_MSECOND);
  g_assert_cmpuint (GST_BUFFER_DURATION (buffer), ==, GST_SECOND);
  gst_sample_unref (sample);

  g_object_set (filter, "caps", third_caps, NULL);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source),
      make_query_buffer ("application/x-wkb", geometry)), ==, GST_FLOW_OK);
  g_assert_cmpint (gst_app_src_end_of_stream (GST_APP_SRC (source)), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  g_assert_true (gst_caps_is_equal (gst_sample_get_caps (sample), third_caps));
  buffer = gst_sample_get_buffer (sample);
  g_assert_true (gst_video_info_from_caps (&info, third_caps));
  g_assert_cmpuint (gst_buffer_get_size (buffer), ==, info.size);
  g_assert_true (gst_video_frame_map (&frame, &info, buffer, GST_MAP_READ));
  for (row = 0; row < 2; row++) {
    const guint8 *pixels = (const guint8 *) GST_VIDEO_FRAME_PLANE_DATA (&frame, 0)
        + row * GST_VIDEO_FRAME_PLANE_STRIDE (&frame, 0);
    for (column = 0; column < 3; column++) {
      g_assert_cmpuint (GST_READ_UINT16_LE (pixels + 2 * column), ==,
          video_pixels[row * 3 + column]);
    }
  }
  gst_video_frame_unmap (&frame);
  meta = get_geo_raster_meta (buffer);
  g_assert_nonnull (meta);
  g_assert_cmpuint (meta->query_id, ==, 2);
  g_assert_cmpfloat_with_epsilon (meta->geotransform[1], 4.0 / 3.0, 1e-12);
  g_assert_cmpfloat (meta->geotransform[5], ==, -2.0);
  g_assert_true (meta->has_nodata);
  g_assert_cmpfloat (meta->nodata, ==, 0.0);
  g_assert_cmpuint (GST_BUFFER_PTS (buffer), ==, 250 * GST_MSECOND);
  g_assert_cmpuint (GST_BUFFER_DURATION (buffer), ==, GST_SECOND);
  gst_sample_unref (sample);
  bus = gst_element_get_bus (pipeline);
  message = gst_bus_timed_pop_filtered (
    bus, 3 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
  g_assert_nonnull (message);
  g_assert_cmpint (GST_MESSAGE_TYPE (message), ==, GST_MESSAGE_EOS);
  gst_message_unref (message);
  gst_object_unref (bus);
  gst_caps_unref (first_caps);
  gst_caps_unref (second_caps);
  gst_caps_unref (third_caps);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
  VSIUnlink (TEST_DATASET_PATH);
}

int
main (int argc, char **argv)
{
  GstPlugin *plugin;

  gst_init (&argc, &argv);
  plugin = load_geostream_plugin ();
  g_test_init (&argc, &argv, NULL);
    g_test_add_func (
      "/geostream/georasterquery/f64",
      test_f64_query);
  g_test_add_func ("/geostream/georasterquery/i16", test_i16_query);
  g_test_add_func ("/geostream/georasterquery/u16", test_u16_query);
  g_test_add_func ("/geostream/georasterquery/i16-padding", test_i16_padding);
  g_test_add_func ("/geostream/georasterquery/i16-mask", test_i16_mask);
  g_test_add_func ("/geostream/georasterquery/u16-padding", test_u16_padding);
  g_test_add_func ("/geostream/georasterquery/u16-mask", test_u16_mask);
  g_test_add_func ("/geostream/georasterquery/live-caps-renegotiation",
      test_live_caps_renegotiation);
  g_test_add_func (
      "/geostream/georasterquery/wkb",
      test_wkb_query);
    g_test_add_func (
      "/geostream/georasterquery/geojson",
      test_geojson_query);
    g_test_add_func (
      "/geostream/georasterquery/gml",
      test_gml_query);
      g_test_add_func (
        "/geostream/georasterquery/point-radius-projected",
        test_point_radius_projected);
        g_test_add_func (
          "/geostream/georasterquery/point-radius-geographic",
          test_point_radius_geographic);
  g_test_add_func ("/geostream/georasterquery/odd-width-gray8", test_odd_width_gray8);
  g_test_add_func ("/geostream/georasterquery/odd-width-gray16", test_odd_width_gray16);
  g_test_add_func ("/geostream/georasterquery/partial-gray8", test_partial_gray8);
  g_test_add_func ("/geostream/georasterquery/partial-gray16", test_partial_gray16);
  g_test_add_func ("/geostream/georasterquery/partial-overlap", test_partial_overlap);
  g_test_add_func ("/geostream/georasterquery/fully-outside", test_fully_outside);
  g_test_add_func ("/geostream/georasterquery/partial-overlap-resampled", test_partial_overlap_resampled);
  g_test_add_func ("/geostream/georasterquery/outside-without-nodata", test_outside_without_nodata);
  g_test_add_func ("/geostream/georasterquery/polygon-mask", test_polygon_mask);
    g_test_add_data_func ("/geostream/georasterquery/reproject-wkb",
      "application/x-wkb", test_reproject_geometry);
    g_test_add_data_func ("/geostream/georasterquery/reproject-geojson",
      "application/geo+json", test_reproject_geometry);
    g_test_add_data_func ("/geostream/georasterquery/reproject-gml",
      "application/gml+xml", test_reproject_geometry);
    g_test_add_func ("/geostream/georasterquery/reproject-densified-boundary",
      test_reproject_densified_boundary);
    g_test_add_func ("/geostream/georasterquery/invalid-query-crs", test_invalid_query_crs);
  const gint result = g_test_run ();
  gst_object_unref (plugin);
  return result;
}