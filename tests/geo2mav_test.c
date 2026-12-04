#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gdal/cpl_conv.h>
#include <gdal/ogr_api.h>
#include <math.h>
#include <string.h>

static guint16
crc_update (guint16 crc, guint8 byte)
{
  guint index;
  crc ^= byte;
  for (index = 0; index < 8; index++)
    crc = (crc & 1) ? (crc >> 1) ^ 0x8408 : crc >> 1;
  return crc;
}

static GstBuffer *
geometry_buffer (const gchar *type, OGRGeometryH point)
{
  GstBuffer *buffer;
  if (g_str_equal (type, "application/x-wkb")) {
    GstMapInfo map;
    buffer = gst_buffer_new_allocate (NULL, OGR_G_WkbSizeEx (point), NULL);
    g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_WRITE));
    g_assert_cmpint (OGR_G_ExportToWkb (point, wkbNDR, map.data), ==, OGRERR_NONE);
    gst_buffer_unmap (buffer, &map);
  } else {
    gchar *text = g_str_equal (type, "application/geo+json")
        ? OGR_G_ExportToJson (point) : OGR_G_ExportToGML (point);
    g_assert_nonnull (text);
    buffer = gst_buffer_new_allocate (NULL, strlen (text), NULL);
    gst_buffer_fill (buffer, 0, text, strlen (text));
    CPLFree (text);
  }
  return buffer;
}

static void
test_format (gconstpointer format)
{
  const gchar *type = format;
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *convert = gst_element_factory_make ("geo2mav", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *caps = gst_caps_new_simple (type, "crs", G_TYPE_STRING,
      g_str_equal (type, "application/geo+json") ? "OGC:CRS84" : "EPSG:4326", NULL);
  OGRGeometryH point = OGR_G_CreateGeometry (wkbPoint);
  OGRGeometryH line = OGR_G_CreateGeometry (wkbLineString);
  GstBuffer *buffer;
  GstSample *sample;
  GstMapInfo map;
  guint16 crc;
  guint index;
  guint32 bits;
  gfloat value;

  g_assert_nonnull (convert);
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (source, "format", GST_FORMAT_TIME, NULL);
  g_object_set (convert, "message", 43003u, "target-system", 42u,
      "target-component", 7u, "system-id", 123u, "component-id", 45u, NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, convert, sink, NULL);
  g_assert_true (gst_element_link_many (source, convert, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  OGR_G_AddPoint_2D (line, 0, 0);
  OGR_G_AddPoint_2D (line, 1, 1);
  buffer = geometry_buffer (type, line);
  OGR_G_DestroyGeometry (line);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), buffer), ==, GST_FLOW_OK);
  if (g_str_equal (type, "application/gml+xml")) {
    const gchar *bad_gml = "<gml:Point xmlns:gml=\"http://www.opengis.net/gml\" "
        "srsName=\"EPSG:3857\"><gml:coordinates>1,2</gml:coordinates></gml:Point>";
    buffer = gst_buffer_new_allocate (NULL, strlen (bad_gml), NULL);
    gst_buffer_fill (buffer, 0, bad_gml, strlen (bad_gml));
    g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), buffer), ==, GST_FLOW_OK);
  }
  OGR_G_SetPoint_2D (point, 0, 181, 0);
  buffer = geometry_buffer (type, point);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), buffer), ==, GST_FLOW_OK);
  OGR_G_SetPoint_2D (point, 0, 24.5, -60.25);
  buffer = geometry_buffer (type, point);
  OGR_G_DestroyGeometry (point);
  GST_BUFFER_PTS (buffer) = 2 * GST_SECOND;
  GST_BUFFER_DURATION (buffer) = GST_SECOND;
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), buffer), ==, GST_FLOW_OK);
  gst_app_src_end_of_stream (GST_APP_SRC (source));
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  buffer = gst_sample_get_buffer (sample);
  g_assert_cmpuint (GST_BUFFER_PTS (buffer), ==, 2 * GST_SECOND);
  g_assert_cmpuint (GST_BUFFER_DURATION (buffer), ==, GST_SECOND);
  g_assert_cmpstr (gst_structure_get_name (gst_caps_get_structure (gst_sample_get_caps (sample), 0)),
      ==, "application/x-mavlink");
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  g_assert_cmpuint (map.size, ==, 44);
  g_assert_cmpuint (map.data[0], ==, 0xfd);
  g_assert_cmpuint (map.data[1], ==, 32);
  g_assert_cmpuint (map.data[4], ==, 0);
  g_assert_cmpuint (map.data[5], ==, 123);
  g_assert_cmpuint (map.data[6], ==, 45);
  g_assert_cmpuint (map.data[7], ==, 75);
  g_assert_cmpint ((gint32) GST_READ_UINT32_LE (map.data + 26), ==, -602500000);
  g_assert_cmpint ((gint32) GST_READ_UINT32_LE (map.data + 30), ==, 245000000);
  g_assert_cmpuint (GST_READ_UINT16_LE (map.data + 38), ==, 43003);
  g_assert_cmpuint (map.data[40], ==, 42);
  g_assert_cmpuint (map.data[41], ==, 7);
  bits = GST_READ_UINT32_LE (map.data + 10);
  memcpy (&value, &bits, sizeof (value));
  g_assert_cmpfloat (value, >=, 0);
  g_assert_cmpfloat (value, <, 240);
  bits = GST_READ_UINT32_LE (map.data + 14);
  memcpy (&value, &bits, sizeof (value));
  g_assert_cmpfloat (value, ==, 0);
  bits = GST_READ_UINT32_LE (map.data + 18);
  memcpy (&value, &bits, sizeof (value));
  g_assert_true (isnan (value));
  bits = GST_READ_UINT32_LE (map.data + 34);
  memcpy (&value, &bits, sizeof (value));
  g_assert_true (isnan (value));
  crc = 0xffff;
  for (index = 1; index < 42; index++) crc = crc_update (crc, map.data[index]);
  crc = crc_update (crc, 158);
  g_assert_cmpuint (GST_READ_UINT16_LE (map.data + 42), ==, crc);
  gst_buffer_unmap (buffer, &map);
  gst_sample_unref (sample);
  g_assert_null (gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND));
  g_assert_true (gst_app_sink_is_eos (GST_APP_SINK (sink)));
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

static void
test_required_settings (void)
{
  GstElement *element = gst_element_factory_make ("geo2mav", NULL);
  g_assert_nonnull (element);
  g_assert_cmpint (gst_element_set_state (element, GST_STATE_PAUSED), ==, GST_STATE_CHANGE_FAILURE);
  gst_element_set_state (element, GST_STATE_NULL);
  g_object_set (element, "message", 43003u, NULL);
  g_assert_cmpint (gst_element_set_state (element, GST_STATE_PAUSED), ==, GST_STATE_CHANGE_FAILURE);
  gst_element_set_state (element, GST_STATE_NULL);
  g_object_set (element, "target-system", 1u, "message", 75u, NULL);
  g_assert_cmpint (gst_element_set_state (element, GST_STATE_PAUSED), ==, GST_STATE_CHANGE_FAILURE);
  gst_element_set_state (element, GST_STATE_NULL);
  gst_object_unref (element);
}

static void
test_capture_delay (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *queue = gst_element_factory_make ("queue", NULL);
  GstElement *convert = gst_element_factory_make ("geo2mav", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *caps = gst_caps_from_string ("application/x-wkb,crs=(string)EPSG:4326");
  GstClock *clock = gst_system_clock_obtain ();
  GstClockTime now = gst_clock_get_time (clock);
  OGRGeometryH point = OGR_G_CreateGeometry (wkbPoint);
  GstBuffer *buffer;
  GstCustomMeta *meta;
  GstSample *sample;
  GstMapInfo map;
  guint32 bits;
  gfloat delay;

  gst_pipeline_use_clock (GST_PIPELINE (pipeline), clock);
  gst_object_unref (clock);
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  g_object_set (source, "format", GST_FORMAT_TIME, NULL);
  g_object_set (convert, "message", 43003u, "target-system", 1u, NULL);
  g_object_set (sink, "sync", FALSE, "async", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, queue, convert, sink, NULL);
  g_assert_true (gst_element_link_many (source, queue, convert, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  OGR_G_SetPoint_2D (point, 0, 24.5, 60.25);
  buffer = geometry_buffer ("application/x-wkb", point);
  OGR_G_DestroyGeometry (point);
  meta = gst_buffer_add_custom_meta (buffer, "GstGeoCaptureTimeMeta");
  g_assert_nonnull (meta);
  gst_structure_set (gst_custom_meta_get_structure (meta),
      "clock-time", G_TYPE_UINT64, now - 2 * GST_SECOND, NULL);
  {
    GstBuffer *copy = gst_buffer_copy_deep (buffer);
    g_assert_nonnull (copy);
    gst_buffer_unref (buffer);
    buffer = copy;
  }
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), buffer), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 5 * GST_SECOND);
  g_assert_nonnull (sample);
  buffer = gst_sample_get_buffer (sample);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  bits = GST_READ_UINT32_LE (map.data + 14);
  memcpy (&delay, &bits, sizeof (delay));
  g_assert_cmpfloat (delay, >=, 2.0);
  g_assert_cmpfloat (delay, <, 7.0);
  gst_buffer_unmap (buffer, &map);
  gst_sample_unref (sample);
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
  g_test_add_data_func ("/geo2mav/wkb", "application/x-wkb", test_format);
  g_test_add_data_func ("/geo2mav/geojson", "application/geo+json", test_format);
  g_test_add_data_func ("/geo2mav/gml", "application/gml+xml", test_format);
  g_test_add_func ("/geo2mav/settings", test_required_settings);
  g_test_add_func ("/geo2mav/capture-delay", test_capture_delay);
  result = g_test_run ();
  gst_object_unref (plugin);
  return result;
}