#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gdal/ogr_api.h>
#include <gdal/gdal_version.h>
#include <gdal/cpl_conv.h>
#include <string.h>

static GstBuffer *
make_point (const gchar *media)
{
  OGRGeometryH point = OGR_G_CreateGeometry (wkbPoint25D);
  GstBuffer *buffer;
  GstMapInfo map;
  gchar *text;
  OGR_G_SetPoint (point, 0, -75, 40, 100);
  if (g_str_equal (media, "application/x-wkb")) {
    buffer = gst_buffer_new_allocate (NULL, OGR_G_WkbSizeEx (point), NULL);
    g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_WRITE));
    g_assert_cmpint (OGR_G_ExportToWkb (point, wkbNDR, map.data), ==, OGRERR_NONE);
    gst_buffer_unmap (buffer, &map);
  } else {
    text = g_str_equal (media, "application/geo+json")
        ? OGR_G_ExportToJson (point) : OGR_G_ExportToGML (point);
    g_assert_nonnull (text);
    buffer = gst_buffer_new_allocate (NULL, strlen (text), NULL);
    gst_buffer_fill (buffer, 0, text, strlen (text));
    CPLFree (text);
  }
  OGR_G_DestroyGeometry (point);
  GST_BUFFER_PTS (buffer) = 5 * GST_SECOND;
  return buffer;
}

static OGRGeometryH
decode (GstSample *sample)
{
  const gchar *media = gst_structure_get_name (gst_caps_get_structure (gst_sample_get_caps (sample), 0));
  GstBuffer *buffer = gst_sample_get_buffer (sample);
  GstMapInfo map;
  OGRGeometryH geometry = NULL;
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  if (g_str_equal (media, "application/x-wkb"))
    g_assert_cmpint (OGR_G_CreateFromWkb (map.data, NULL, &geometry, map.size), ==, OGRERR_NONE);
  else {
    gchar *text = g_strndup ((const gchar *) map.data, map.size);
    geometry = g_str_equal (media, "application/geo+json")
        ? OGR_G_CreateGeometryFromJson (text) : OGR_G_CreateFromGML (text);
    g_free (text);
  }
  gst_buffer_unmap (buffer, &map);
  g_assert_nonnull (geometry);
  return geometry;
}

static void
test_formats (void)
{
  const gchar *formats[] = { "application/geo+json", "application/x-wkb", "application/gml+xml" };
  guint in_index, out_index;
  for (in_index = 0; in_index < G_N_ELEMENTS (formats); in_index++) {
    for (out_index = 0; out_index < G_N_ELEMENTS (formats); out_index++) {
      GstElement *pipeline = gst_pipeline_new (NULL);
      GstElement *source = gst_element_factory_make ("appsrc", NULL);
      GstElement *convert = gst_element_factory_make ("geoconvert", NULL);
      GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
      GstElement *sink = gst_element_factory_make ("appsink", NULL);
      const gchar *input_crs = in_index == 0 ? "OGC:CRS84" : "EPSG:4326";
      GstCaps *input = gst_caps_new_simple (formats[in_index], "crs", G_TYPE_STRING, input_crs,
          "vertical-reference", G_TYPE_STRING, "custom:home", "vertical-unit", G_TYPE_STRING, "m", NULL);
      GstCaps *output = gst_caps_new_simple (formats[out_index], "crs", G_TYPE_STRING, "OGC:CRS84", NULL);
      GstSample *sample;
      OGRGeometryH point;
      g_assert_nonnull (convert);
      gst_app_src_set_caps (GST_APP_SRC (source), input);
      gst_caps_unref (input);
      g_object_set (convert, "output-crs", "OGC:CRS84", NULL);
      g_object_set (filter, "caps", output, NULL);
      gst_caps_unref (output);
      g_object_set (sink, "sync", FALSE, NULL);
      gst_bin_add_many (GST_BIN (pipeline), source, convert, filter, sink, NULL);
      g_assert_true (gst_element_link_many (source, convert, filter, sink, NULL));
      g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
      g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), make_point (formats[in_index])), ==, GST_FLOW_OK);
      sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
      g_assert_nonnull (sample);
      g_assert_cmpstr (gst_structure_get_name (gst_caps_get_structure (gst_sample_get_caps (sample), 0)), ==, formats[out_index]);
      g_assert_cmpstr (gst_structure_get_string (gst_caps_get_structure (gst_sample_get_caps (sample), 0), "vertical-reference"), ==, "custom:home");
      g_assert_cmpuint (GST_BUFFER_PTS (gst_sample_get_buffer (sample)), ==, 5 * GST_SECOND);
      point = decode (sample);
      g_assert_cmpfloat_with_epsilon (OGR_G_GetX (point, 0), -75, 1e-6);
      g_assert_cmpfloat_with_epsilon (OGR_G_GetY (point, 0), 40, 1e-6);
      g_assert_cmpfloat_with_epsilon (OGR_G_GetZ (point, 0), 100, 1e-6);
      OGR_G_DestroyGeometry (point);
      gst_sample_unref (sample);
      gst_element_set_state (pipeline, GST_STATE_NULL);
      gst_object_unref (pipeline);
    }
  }
}

static void
test_vertical (void)
{
#if GDAL_VERSION_NUM >= 3080000
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *convert = gst_element_factory_make ("geoconvert", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *input = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326,vertical-reference=(string)EPSG:5703,vertical-unit=(string)m");
  GstCaps *output = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326,vertical-reference=(string)EPSG:6360,vertical-unit=(string)us-ft");
  GstSample *sample;
  OGRGeometryH point;
  gst_app_src_set_caps (GST_APP_SRC (source), input);
  gst_caps_unref (input);
  g_object_set (convert, "output-vertical-reference", "EPSG:6360", NULL);
  g_object_set (sink, "caps", output, "sync", FALSE, NULL);
  gst_caps_unref (output);
  gst_bin_add_many (GST_BIN (pipeline), source, convert, sink, NULL);
  g_assert_true (gst_element_link_many (source, convert, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), make_point ("application/x-wkb")), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  point = decode (sample);
  g_assert_cmpfloat_with_epsilon (OGR_G_GetZ (point, 0), 328.0833333333, 0.001);
  OGR_G_DestroyGeometry (point);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
#else
  g_test_skip ("Strict vertical operations require GDAL 3.8 or later");
#endif
}

static void
test_horizontal_custom (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *convert = gst_element_factory_make ("geoconvert", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *caps = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326,vertical-reference=(string)custom:home,vertical-unit=(string)m");
  GstSample *sample;
  OGRGeometryH point;
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (convert, "output-crs", "EPSG:3857", NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, convert, sink, NULL);
  g_assert_true (gst_element_link_many (source, convert, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  gst_app_src_push_buffer (GST_APP_SRC (source), make_point ("application/x-wkb"));
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  g_assert_cmpstr (gst_structure_get_string (gst_caps_get_structure (gst_sample_get_caps (sample), 0), "vertical-reference"), ==, "custom:home");
  point = decode (sample);
  g_assert_cmpfloat_with_epsilon (OGR_G_GetX (point, 0), -8348961.809, 0.1);
  g_assert_cmpfloat_with_epsilon (OGR_G_GetY (point, 0), 4865942.28, 0.1);
  g_assert_cmpfloat (OGR_G_GetZ (point, 0), ==, 100);
  OGR_G_DestroyGeometry (point);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

static void
test_unlabeled_cannot_be_labeled (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *convert = gst_element_factory_make ("geoconvert", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink = gst_element_factory_make ("fakesink", NULL);
  GstCaps *input = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326");
  GstCaps *output = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326,vertical-reference=(string)AGL");
  GstBus *bus;
  GstMessage *message;
  gst_app_src_set_caps (GST_APP_SRC (source), input);
  gst_caps_unref (input);
  g_object_set (filter, "caps", output, NULL);
  gst_caps_unref (output);
  gst_bin_add_many (GST_BIN (pipeline), source, convert, filter, sink, NULL);
  g_assert_true (gst_element_link_many (source, convert, filter, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  gst_app_src_push_buffer (GST_APP_SRC (source), make_point ("application/x-wkb"));
  bus = gst_element_get_bus (pipeline);
  message = gst_bus_timed_pop_filtered (bus, 3 * GST_SECOND, GST_MESSAGE_ERROR);
  g_assert_nonnull (message);
  gst_message_unref (message);
  gst_object_unref (bus);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

static void
test_custom_mismatch (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *convert = gst_element_factory_make ("geoconvert", NULL);
  GstElement *sink = gst_element_factory_make ("fakesink", NULL);
  GstCaps *caps = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326,vertical-reference=(string)custom:home");
  GstBus *bus;
  GstMessage *message;
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (convert, "output-vertical-reference", "EPSG:5703", NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, convert, sink, NULL);
  g_assert_true (gst_element_link_many (source, convert, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  gst_app_src_push_buffer (GST_APP_SRC (source), make_point ("application/x-wkb"));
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
  g_test_add_func ("/geoconvert/formats", test_formats);
  g_test_add_func ("/geoconvert/vertical", test_vertical);
  g_test_add_func ("/geoconvert/horizontal-custom", test_horizontal_custom);
  g_test_add_func ("/geoconvert/no-relabel", test_unlabeled_cannot_be_labeled);
  g_test_add_func ("/geoconvert/custom-mismatch", test_custom_mismatch);
  result = g_test_run ();
  gst_object_unref (plugin);
  return result;
}