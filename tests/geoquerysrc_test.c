#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gdal/ogr_api.h>

#include <string.h>

static GstPlugin *
load_geostream_plugin (void)
{
  GError *error = NULL;
  GstPlugin *plugin = gst_plugin_load_file (GEOSTREAM_PLUGIN_FILE, &error);

  g_assert_no_error (error);
  g_assert_nonnull (plugin);
  return plugin;
}

static GstSample *
run_geometry_source (
  const gchar *media_type,
  const gchar *crs,
  const gchar *geometry_text)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("geoquerysrc", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink_element = gst_element_factory_make ("appsink", NULL);
  GstAppSink *sink = GST_APP_SINK (sink_element);
  GstCaps *caps = gst_caps_new_simple (
      media_type,
      "crs", G_TYPE_STRING, crs,
      NULL);
  GstSample *sample;
  GstBus *bus;
  GstMessage *message;

  g_assert_nonnull (pipeline);
  g_assert_nonnull (source);
  g_assert_nonnull (filter);
  g_assert_nonnull (sink_element);

  g_object_set (
      source,
      "geometry", geometry_text,
      "crs", crs,
      NULL);
  g_object_set (filter, "caps", caps, NULL);
  gst_caps_unref (caps);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, filter, sink_element, NULL);
  g_assert_true (gst_element_link_many (source, filter, sink_element, NULL));
  g_assert_cmpint (
      gst_element_set_state (pipeline, GST_STATE_PLAYING),
      !=,
      GST_STATE_CHANGE_FAILURE);

  sample = gst_app_sink_try_pull_sample (sink, 2 * GST_SECOND);
  g_assert_nonnull (sample);
    g_assert_cmpstr (
      gst_structure_get_name (gst_caps_get_structure (
        gst_sample_get_caps (sample), 0)),
      ==,
      media_type);
    {
    gint numerator;
    gint denominator;
    const GstStructure *sample_caps = gst_caps_get_structure (
      gst_sample_get_caps (sample), 0);
    g_assert_true (gst_structure_get_fraction (
      sample_caps, "framerate", &numerator, &denominator));
    g_assert_cmpint (numerator, ==, 0);
    g_assert_cmpint (denominator, ==, 1);
    }

  bus = gst_element_get_bus (pipeline);
  message = gst_bus_timed_pop_filtered (
      bus, 2 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
  g_assert_nonnull (message);
  g_assert_cmpint (GST_MESSAGE_TYPE (message), ==, GST_MESSAGE_EOS);
  gst_message_unref (message);
  gst_object_unref (bus);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
  return sample;
}

static void
test_wkb_output (void)
{
  GstSample *sample = run_geometry_source (
  "application/x-wkb", "EPSG:4326", "POINT (24.5 60.25)");
  GstBuffer *buffer = gst_sample_get_buffer (sample);
  GstMapInfo map;
  OGRGeometryH geometry = NULL;

  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  g_assert_cmpint (
      OGR_G_CreateFromWkb (map.data, NULL, &geometry, map.size),
      ==,
      OGRERR_NONE);
  g_assert_cmpint (wkbFlatten (OGR_G_GetGeometryType (geometry)), ==, wkbPoint);
  OGR_G_DestroyGeometry (geometry);
  gst_buffer_unmap (buffer, &map);
  gst_sample_unref (sample);
}

static void
test_geojson_output (void)
{
  GstSample *sample = run_geometry_source (
      "application/geo+json",
      "OGC:CRS84",
      "{\"type\":\"Point\",\"coordinates\":[24.5,60.25]}");
  GstBuffer *buffer = gst_sample_get_buffer (sample);
  GstMapInfo map;
  gchar *text;

  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  text = g_strndup ((const gchar *) map.data, map.size);
  g_assert_nonnull (strstr (text, "\"type\": \"Point\""));
  g_free (text);
  gst_buffer_unmap (buffer, &map);
  gst_sample_unref (sample);
}

static void
test_gml_output (void)
{
  GstSample *sample = run_geometry_source (
      "application/gml+xml", "EPSG:4326", "POINT (24.5 60.25)");
  GstBuffer *buffer = gst_sample_get_buffer (sample);
  GstMapInfo map;
  gchar *text;
  OGRGeometryH geometry;

  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  text = g_strndup ((const gchar *) map.data, map.size);
  geometry = OGR_G_CreateFromGML (text);
  g_assert_nonnull (geometry);
  g_assert_cmpint (wkbFlatten (OGR_G_GetGeometryType (geometry)), ==, wkbPoint);
  OGR_G_DestroyGeometry (geometry);
  g_free (text);
  gst_buffer_unmap (buffer, &map);
  gst_sample_unref (sample);
}

int
main (int argc, char **argv)
{
  GstPlugin *plugin;

  gst_init (&argc, &argv);
  plugin = load_geostream_plugin ();
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/geostream/geoquerysrc/wkb", test_wkb_output);
  g_test_add_func ("/geostream/geoquerysrc/geojson", test_geojson_output);
  g_test_add_func ("/geostream/geoquerysrc/gml", test_gml_output);
  const gint result = g_test_run ();
  gst_object_unref (plugin);
  return result;
}