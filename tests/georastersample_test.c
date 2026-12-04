#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gdal/gdal.h>
#include <gdal/ogr_api.h>
#include <gdal/ogr_srs_api.h>
#include <gdal/cpl_conv.h>
#include <gdal/cpl_vsi.h>

#define TEST_PATH "/vsimem/georastersample.tif"

static void
create_dataset (void)
{
  GDALDatasetH dataset;
  OGRSpatialReferenceH srs;
  gchar *wkt = NULL;
  gdouble affine[6] = { -0.02, 0.01, 0, 0.02, 0, -0.01 };
  gfloat first[16], second[16];
  guint index;
  GDALAllRegister ();
  dataset = GDALCreate (GDALGetDriverByName ("GTiff"), TEST_PATH, 4, 4, 2, GDT_Float32, NULL);
  g_assert_nonnull (dataset);
  g_assert_cmpint (GDALSetGeoTransform (dataset, affine), ==, CE_None);
  srs = OSRNewSpatialReference (NULL);
  g_assert_cmpint (OSRSetFromUserInput (srs, "EPSG:4326"), ==, OGRERR_NONE);
  g_assert_cmpint (OSRExportToWkt (srs, &wkt), ==, OGRERR_NONE);
  g_assert_cmpint (GDALSetProjection (dataset, wkt), ==, CE_None);
  CPLFree (wkt);
  OSRDestroySpatialReference (srs);
  for (index = 0; index < 16; index++) { first[index] = 10; second[index] = 60; }
  second[0] = -9999;
  g_assert_cmpint (GDALSetRasterNoDataValue (GDALGetRasterBand (dataset, 2), -9999), ==, CE_None);
  g_assert_cmpint (GDALRasterIO (GDALGetRasterBand (dataset, 1), GF_Write, 0, 0, 4, 4,
      first, 4, 4, GDT_Float32, 0, 0), ==, CE_None);
  g_assert_cmpint (GDALRasterIO (GDALGetRasterBand (dataset, 2), GF_Write, 0, 0, 4, 4,
      second, 4, 4, GDT_Float32, 0, 0), ==, CE_None);
  GDALClose (dataset);
}

static GstBuffer *
point_2d_buffer (gdouble longitude, gdouble latitude)
{
  OGRGeometryH point = OGR_G_CreateGeometry (wkbPoint);
  GstBuffer *buffer;
  GstMapInfo map;
  OGR_G_SetPoint_2D (point, 0, longitude, latitude);
  buffer = gst_buffer_new_allocate (NULL, OGR_G_WkbSizeEx (point), NULL);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_WRITE));
  g_assert_cmpint (OGR_G_ExportToWkb (point, wkbNDR, map.data), ==, OGRERR_NONE);
  gst_buffer_unmap (buffer, &map);
  OGR_G_DestroyGeometry (point);
  GST_BUFFER_PTS (buffer) = GST_SECOND;
  return buffer;
}

static GstBuffer *
point_buffer (gdouble longitude, gdouble latitude, gdouble altitude)
{
  OGRGeometryH point = OGR_G_CreateGeometry (wkbPoint25D);
  GstBuffer *buffer;
  GstMapInfo map;
  OGR_G_SetPoint (point, 0, longitude, latitude, altitude);
  buffer = gst_buffer_new_allocate (NULL, OGR_G_WkbSizeEx (point), NULL);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_WRITE));
  g_assert_cmpint (OGR_G_ExportToWkb (point, wkbNDR, map.data), ==, OGRERR_NONE);
  gst_buffer_unmap (buffer, &map);
  OGR_G_DestroyGeometry (point);
  GST_BUFFER_PTS (buffer) = 2 * GST_SECOND;
  return buffer;
}

static void
test_pipeline (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *sampler = gst_element_factory_make ("georastersample", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *caps = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326,"
      "vertical-reference=(string)MSL,vertical-unit=(string)m,framerate=(fraction)1/1");
  GstSample *sample;
  GstBuffer *buffer;
  GstMapInfo map;
  OGRGeometryH point = NULL;
  const GstStructure *structure;
  g_assert_nonnull (sampler);
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (source, "format", GST_FORMAT_TIME, NULL);
  g_object_set (sampler, "dataset", TEST_PATH, "band", 2, "terrain-reference", "MSL", NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, sampler, sink, NULL);
  g_assert_true (gst_element_link_many (source, sampler, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), point_buffer (-0.015, 0.015, 180)), ==, GST_FLOW_OK);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), point_buffer (0, 0, 180)), ==, GST_FLOW_OK);
  gst_app_src_end_of_stream (GST_APP_SRC (source));
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  structure = gst_caps_get_structure (gst_sample_get_caps (sample), 0);
  g_assert_cmpstr (gst_structure_get_string (structure, "vertical-reference"), ==, "AGL");
  buffer = gst_sample_get_buffer (sample);
  g_assert_cmpuint (GST_BUFFER_PTS (buffer), ==, 2 * GST_SECOND);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  g_assert_cmpint (OGR_G_CreateFromWkb (map.data, NULL, &point, map.size), ==, OGRERR_NONE);
  gst_buffer_unmap (buffer, &map);
  g_assert_true (OGR_G_Is3D (point));
  g_assert_cmpfloat (OGR_G_GetZ (point, 0), ==, 120);
  OGR_G_DestroyGeometry (point);
  gst_sample_unref (sample);
  g_assert_null (gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND));
  g_assert_true (gst_app_sink_is_eos (GST_APP_SINK (sink)));
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

static void
test_mixed_dimensions (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *sampler = gst_element_factory_make ("georastersample", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *caps = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326,"
      "vertical-reference=(string)MSL,vertical-unit=(string)m,framerate=(fraction)1/1");
  guint index;
  const gchar *references[] = { "MSL", "AGL", "MSL" };
  const gdouble heights[] = { 60, 120, 60 };
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (source, "format", GST_FORMAT_TIME, NULL);
  g_object_set (sampler, "dataset", TEST_PATH, "band", 2, "terrain-reference", "MSL", NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, sampler, sink, NULL);
  g_assert_true (gst_element_link_many (source, sampler, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  for (index = 0; index < G_N_ELEMENTS (heights); index++) {
    GstBuffer *buffer = index == 1 ? point_buffer (0, 0, 180) : point_2d_buffer (0, 0);
    GstSample *sample;
    GstMapInfo map;
    OGRGeometryH point = NULL;
    GST_BUFFER_PTS (buffer) = (index + 1) * GST_SECOND;
    g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), buffer), ==, GST_FLOW_OK);
    sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
    g_assert_nonnull (sample);
    g_assert_cmpstr (gst_structure_get_string (gst_caps_get_structure (
        gst_sample_get_caps (sample), 0), "vertical-reference"), ==, references[index]);
    g_assert_cmpuint (GST_BUFFER_PTS (gst_sample_get_buffer (sample)), ==, (index + 1) * GST_SECOND);
    g_assert_true (gst_buffer_map (gst_sample_get_buffer (sample), &map, GST_MAP_READ));
    g_assert_cmpint (OGR_G_CreateFromWkb (map.data, NULL, &point, map.size), ==, OGRERR_NONE);
    gst_buffer_unmap (gst_sample_get_buffer (sample), &map);
    g_assert_true (OGR_G_Is3D (point));
    g_assert_cmpfloat (OGR_G_GetZ (point, 0), ==, heights[index]);
    OGR_G_DestroyGeometry (point);
    gst_sample_unref (sample);
  }
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

static void
test_2d_without_vertical_caps (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *sampler = gst_element_factory_make ("georastersample", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *caps = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326");
  GstSample *sample;
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (sampler, "dataset", TEST_PATH, "band", 2, "terrain-reference", "MSL", NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, sampler, sink, NULL);
  g_assert_true (gst_element_link_many (source, sampler, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), point_2d_buffer (0, 0)), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  g_assert_cmpstr (gst_structure_get_string (gst_caps_get_structure (
      gst_sample_get_caps (sample), 0), "vertical-reference"), ==, "MSL");
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

static void
test_footprint_pipeline (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *sampler = gst_element_factory_make ("georastersample", NULL);
  GstElement *footprint = gst_element_factory_make ("geocamerafootprint", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *caps = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326,"
      "vertical-reference=(string)MSL,vertical-unit=(string)m,framerate=(fraction)1/1");
  GstSample *sample;
  GstMapInfo map;
  OGRGeometryH polygon = NULL;
  OGREnvelope envelope;
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (source, "format", GST_FORMAT_TIME, NULL);
  g_object_set (sampler, "dataset", TEST_PATH, "band", 2, "terrain-reference", "MSL", NULL);
  g_object_set (footprint, "hfov", G_PI / 2, "vfov", G_PI / 2, NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, sampler, footprint, sink, NULL);
  g_assert_true (gst_element_link_many (source, sampler, footprint, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), point_buffer (0, 0, 180)), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  g_assert_cmpuint (GST_BUFFER_PTS (gst_sample_get_buffer (sample)), ==, 2 * GST_SECOND);
  g_assert_true (gst_buffer_map (gst_sample_get_buffer (sample), &map, GST_MAP_READ));
  {
    gchar *text = g_strndup ((const gchar *) map.data, map.size);
    polygon = OGR_G_CreateGeometryFromJson (text);
    g_free (text);
  }
  gst_buffer_unmap (gst_sample_get_buffer (sample), &map);
  g_assert_nonnull (polygon);
  OGR_G_GetEnvelope (polygon, &envelope);
  g_assert_cmpfloat_with_epsilon ((envelope.MaxX - envelope.MinX) * 111319.49, 240, 0.2);
  OGR_G_DestroyGeometry (polygon);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

static void
test_settings (void)
{
  GstElement *element = gst_element_factory_make ("georastersample", NULL);
  gint band = 0;
  g_assert_nonnull (element);
  g_object_get (element, "band", &band, NULL);
  g_assert_cmpint (band, ==, 1);
  g_assert_cmpint (gst_element_set_state (element, GST_STATE_PAUSED), ==, GST_STATE_CHANGE_FAILURE);
  gst_element_set_state (element, GST_STATE_NULL);
  g_object_set (element, "dataset", TEST_PATH, "terrain-reference", "unknown", NULL);
  g_assert_cmpint (gst_element_set_state (element, GST_STATE_PAUSED), ==, GST_STATE_CHANGE_FAILURE);
  gst_element_set_state (element, GST_STATE_NULL);
  g_object_set (element, "terrain-reference", "MSL", "band", 3, NULL);
  g_assert_cmpint (gst_element_set_state (element, GST_STATE_PAUSED), ==, GST_STATE_CHANGE_FAILURE);
  gst_element_set_state (element, GST_STATE_NULL);
  gst_object_unref (element);
}

static void
test_3d_without_reference (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *sampler = gst_element_factory_make ("georastersample", NULL);
  GstElement *sink = gst_element_factory_make ("fakesink", NULL);
  GstCaps *caps = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326");
  GstBus *bus;
  GstMessage *message;
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (sampler, "dataset", TEST_PATH, "terrain-reference", "MSL", NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, sampler, sink, NULL);
  g_assert_true (gst_element_link_many (source, sampler, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), point_buffer (0, 0, 180)), ==, GST_FLOW_OK);
  bus = gst_element_get_bus (pipeline);
  message = gst_bus_timed_pop_filtered (bus, 3 * GST_SECOND, GST_MESSAGE_ERROR);
  g_assert_nonnull (message);
  gst_message_unref (message);
  gst_object_unref (bus);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

static void
test_2d_rejected_by_footprint (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *sampler = gst_element_factory_make ("georastersample", NULL);
  GstElement *footprint = gst_element_factory_make ("geocamerafootprint", NULL);
  GstElement *sink = gst_element_factory_make ("fakesink", NULL);
  GstCaps *caps = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326");
  GstBus *bus;
  GstMessage *message;
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (sampler, "dataset", TEST_PATH, "terrain-reference", "MSL", NULL);
  g_object_set (footprint, "hfov", 1.0, "vfov", 1.0, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, sampler, footprint, sink, NULL);
  g_assert_true (gst_element_link_many (source, sampler, footprint, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), point_2d_buffer (0, 0)), ==, GST_FLOW_OK);
  bus = gst_element_get_bus (pipeline);
  message = gst_bus_timed_pop_filtered (bus, 3 * GST_SECOND, GST_MESSAGE_ERROR);
  g_assert_nonnull (message);
  gst_message_unref (message);
  gst_object_unref (bus);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

static void
test_2d_rejected_by_agl_caps (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *sampler = gst_element_factory_make ("georastersample", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink = gst_element_factory_make ("fakesink", NULL);
  GstCaps *input_caps = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326,"
      "vertical-reference=(string)MSL,vertical-unit=(string)m");
  GstCaps *output_caps = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326,"
      "vertical-reference=(string)AGL,vertical-unit=(string)m");
  GstBus *bus;
  GstMessage *message;
  gst_app_src_set_caps (GST_APP_SRC (source), input_caps);
  gst_caps_unref (input_caps);
  g_object_set (filter, "caps", output_caps, NULL);
  gst_caps_unref (output_caps);
  g_object_set (sampler, "dataset", TEST_PATH, "terrain-reference", "MSL", NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, sampler, filter, sink, NULL);
  g_assert_true (gst_element_link_many (source, sampler, filter, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), point_2d_buffer (0, 0)), ==, GST_FLOW_OK);
  bus = gst_element_get_bus (pipeline);
  message = gst_bus_timed_pop_filtered (bus, 3 * GST_SECOND, GST_MESSAGE_ERROR);
  g_assert_nonnull (message);
  gst_message_unref (message);
  gst_object_unref (bus);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

static void
test_reference_mismatch (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *sampler = gst_element_factory_make ("georastersample", NULL);
  GstElement *sink = gst_element_factory_make ("fakesink", NULL);
  GstCaps *caps = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326,"
      "vertical-reference=(string)ELLIPSOID,vertical-unit=(string)m");
  GstBus *bus;
  GstMessage *message;
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (sampler, "dataset", TEST_PATH, "terrain-reference", "MSL", NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, sampler, sink, NULL);
  g_assert_true (gst_element_link_many (source, sampler, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  gst_app_src_push_buffer (GST_APP_SRC (source), point_buffer (0, 0, 180));
  bus = gst_element_get_bus (pipeline);
  message = gst_bus_timed_pop_filtered (bus, 3 * GST_SECOND, GST_MESSAGE_ERROR);
  g_assert_nonnull (message);
  gst_message_unref (message);
  gst_object_unref (bus);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

int
main (int argc, char **argv)
{
  GError *error = NULL;
  GstPlugin *plugin;
  gint result;
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  plugin = gst_plugin_load_file (GEOSTREAM_PLUGIN_FILE, &error);
  g_assert_no_error (error);
  g_assert_nonnull (plugin);
  create_dataset ();
  g_test_add_func ("/georastersample/pipeline", test_pipeline);
  g_test_add_func ("/georastersample/mixed-dimensions", test_mixed_dimensions);
  g_test_add_func ("/georastersample/2d-no-vertical-caps", test_2d_without_vertical_caps);
  g_test_add_func ("/georastersample/3d-no-reference", test_3d_without_reference);
  g_test_add_func ("/georastersample/2d-footprint-rejected", test_2d_rejected_by_footprint);
  g_test_add_func ("/georastersample/2d-agl-caps-rejected", test_2d_rejected_by_agl_caps);
  g_test_add_func ("/georastersample/footprint", test_footprint_pipeline);
  g_test_add_func ("/georastersample/reference-mismatch", test_reference_mismatch);
  g_test_add_func ("/georastersample/settings", test_settings);
  result = g_test_run ();
  VSIUnlink (TEST_PATH);
  gst_object_unref (plugin);
  return result;
}