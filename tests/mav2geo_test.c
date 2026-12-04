#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gdal/cpl_conv.h>
#include <gdal/ogr_api.h>

#include <string.h>

typedef struct {
  const gchar *media_type;
  guint version;
  guint32 message_id;
  gdouble longitude;
  gdouble latitude;
} Mav2GeoTestCase;

static GstPlugin *
load_geostream_plugin (void)
{
  GError *error = NULL;
  GstPlugin *plugin = gst_plugin_load_file (GEOSTREAM_PLUGIN_FILE, &error);

  g_assert_no_error (error);
  g_assert_nonnull (plugin);
  return plugin;
}

static guint16
mavlink_crc_accumulate (guint16 crc, guint8 value)
{
  guint8 tmp = value ^ (crc & 0xff);

  tmp ^= tmp << 4;
  return (crc >> 8) ^ ((guint16) tmp << 8) ^ ((guint16) tmp << 3)
      ^ ((guint16) tmp >> 4);
}

static GstBuffer *
make_mavlink_frame (
  guint version,
  guint32 message_id,
  guint8 system_id,
  gdouble longitude,
  gdouble latitude,
  gfloat north,
  gfloat east)
{
  const gboolean is_global_position = message_id == 33;
  const gboolean is_origin = message_id == 49 || message_id == 242;
  const gboolean is_local_position = message_id == 32;
  const gboolean is_mission_item = message_id == 73;
  const guint8 payload_length = is_global_position
      ? (version == 1 ? 28 : 12)
    : (message_id == 49 ? (version == 1 ? 12 : 8)
      : (message_id == 242 ? (version == 1 ? 52 : 8)
        : (is_local_position ? (version == 1 ? 28 : 12)
          : (is_mission_item ? (version == 1 ? 37 : 38) : 9))));
  const guint header_length = version == 1 ? 6 : 10;
  const gsize frame_size = header_length + payload_length + 2;
  guint8 frame[80] = {0};
  guint16 crc = 0xffff;
  guint index;
  GstBuffer *buffer;
  GstMapInfo map;

  frame[0] = version == 1 ? 0xFE : 0xFD;
  frame[1] = payload_length;
  if (version == 1) {
    frame[2] = 1;
    frame[3] = system_id;
    frame[4] = 1;
    frame[5] = message_id;
  } else {
    frame[2] = 0;
    frame[3] = 0;
    frame[4] = system_id;
    frame[5] = 1;
    frame[6] = 1;
    frame[7] = message_id & 0xff;
    frame[8] = (message_id >> 8) & 0xff;
    frame[9] = (message_id >> 16) & 0xff;
  }

  if (is_global_position) {
    GST_WRITE_UINT32_LE (
        frame + header_length + 4, (guint32) ((gint32) (latitude * 1e7)));
    GST_WRITE_UINT32_LE (
        frame + header_length + 8, (guint32) ((gint32) (longitude * 1e7)));
    if (version == 1) {
      GST_WRITE_UINT32_LE (frame + header_length + 12, 123450);
      GST_WRITE_UINT32_LE (frame + header_length + 16, 50000);
    }
  } else if (is_origin) {
    GST_WRITE_UINT32_LE (
        frame + header_length, (guint32) ((gint32) (latitude * 1e7)));
    GST_WRITE_UINT32_LE (
        frame + header_length + 4, (guint32) ((gint32) (longitude * 1e7)));
    if (version == 1) GST_WRITE_UINT32_LE (frame + header_length + 8, 123450);
  } else if (is_local_position) {
    guint32 north_bits;
    guint32 east_bits;
    memcpy (&north_bits, &north, sizeof (north_bits));
    memcpy (&east_bits, &east, sizeof (east_bits));
    GST_WRITE_UINT32_LE (frame + header_length + 4, north_bits);
    GST_WRITE_UINT32_LE (frame + header_length + 8, east_bits);
    if (version == 1) {
      gfloat down = 10.0f;
      guint32 down_bits;
      memcpy (&down_bits, &down, sizeof (down_bits));
      GST_WRITE_UINT32_LE (frame + header_length + 12, down_bits);
    }
  } else if (is_mission_item) {
    GST_WRITE_UINT32_LE (
        frame + header_length + 16, (guint32) ((gint32) (latitude * 1e7)));
    GST_WRITE_UINT32_LE (
        frame + header_length + 20, (guint32) ((gint32) (longitude * 1e7)));
    {
      gfloat altitude = 123.5f;
      guint32 altitude_bits;
      memcpy (&altitude_bits, &altitude, sizeof (altitude_bits));
      GST_WRITE_UINT32_LE (frame + header_length + 24, altitude_bits);
    }
    GST_WRITE_UINT16_LE (frame + header_length + 30, 16);
    frame[header_length + 34] = 5;
  }

  for (index = 1; index < header_length + payload_length; index++) {
    crc = mavlink_crc_accumulate (crc, frame[index]);
  }
  crc = mavlink_crc_accumulate (
      crc, is_global_position || message_id == 242 ? 104
        : (message_id == 49 ? 39 : (is_local_position ? 185
            : (is_mission_item ? 38 : 50))));
  frame[header_length + payload_length] = crc & 0xff;
  frame[header_length + payload_length + 1] = crc >> 8;

  buffer = gst_buffer_new_allocate (NULL, frame_size, NULL);
  g_assert_nonnull (buffer);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_WRITE));
  memcpy (map.data, frame, frame_size);
  gst_buffer_unmap (buffer, &map);
  GST_BUFFER_PTS (buffer) = 123 * GST_MSECOND;
  GST_BUFFER_DTS (buffer) = 120 * GST_MSECOND;
  GST_BUFFER_DURATION (buffer) = 20 * GST_MSECOND;
  return buffer;
}

static GstBuffer *
make_mission_item (
    guint version, guint8 payload_length, guint16 command, guint8 frame,
    guint8 mission_type, gdouble longitude, gdouble latitude)
{
  GstBuffer *buffer = make_mavlink_frame (
      version, 73, 1, longitude, latitude, 0.0f, 0.0f);
  const guint header_length = version == 1 ? 6 : 10;
  GstMapInfo map;
  guint16 crc = 0xffff;
  guint index;

  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_WRITE));
  map.data[1] = payload_length;
  GST_WRITE_UINT16_LE (map.data + header_length + 30, command);
  map.data[header_length + 34] = frame;
  if (version == 2) {
    map.data[header_length + 37] = mission_type;
  }
  for (index = 1; index < header_length + payload_length; index++) {
    crc = mavlink_crc_accumulate (crc, map.data[index]);
  }
  crc = mavlink_crc_accumulate (crc, 38);
  map.data[header_length + payload_length] = crc & 0xff;
  map.data[header_length + payload_length + 1] = crc >> 8;
  gst_buffer_unmap (buffer, &map);
  gst_buffer_resize (buffer, 0, header_length + payload_length + 2);
  return buffer;
}

static OGRGeometryH
parse_geometry (
    const gchar *media_type, const guint8 *data, gsize size)
{
  OGRGeometryH geometry = NULL;

  if (g_str_equal (media_type, "application/x-wkb")) {
    g_assert_cmpint (
        OGR_G_CreateFromWkb (data, NULL, &geometry, size), ==, OGRERR_NONE);
  } else {
    gchar *text = g_strndup ((const gchar *) data, size);
    if (g_str_equal (media_type, "application/geo+json")) {
      geometry = OGR_G_CreateGeometryFromJson (text);
    } else {
      geometry = OGR_G_CreateFromGML (text);
    }
    g_free (text);
  }
  return geometry;
}

static void
test_segment_without_input_caps (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *converter = gst_element_factory_make ("mav2geo", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink = gst_element_factory_make ("appsink", NULL);
  GstCaps *caps = gst_caps_from_string ("application/x-wkb,crs=EPSG:4326");
  GstSample *sample;

  g_object_set (source, "format", GST_FORMAT_TIME, NULL);
  g_object_set (filter, "caps", caps, NULL);
  g_object_set (sink, "sync", FALSE, "async", FALSE, NULL);
  gst_caps_unref (caps);
  gst_bin_add_many (GST_BIN (pipeline), source, converter, filter, sink, NULL);
  g_assert_true (gst_element_link_many (source, converter, filter, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source),
      make_mavlink_frame (1, 33, 1, 24.5, 60.25, 0, 0)), ==, GST_FLOW_OK);
  gst_app_src_end_of_stream (GST_APP_SRC (source));
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 5 * GST_SECOND);
  g_assert_nonnull (sample);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

static void
test_position_message (gconstpointer user_data)
{
  const Mav2GeoTestCase *test_case = user_data;
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *converter = gst_element_factory_make ("mav2geo", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink_element = gst_element_factory_make ("appsink", NULL);
  GstAppSrc *appsrc = GST_APP_SRC (source);
  GstAppSink *appsink = GST_APP_SINK (sink_element);
  GstCaps *input_caps = gst_caps_new_empty_simple ("application/x-mavlink");
  GstCaps *output_caps;
  GstSample *sample;
  GstBuffer *buffer;
  GstMapInfo map;
  OGRGeometryH geometry;
  const GstCaps *sample_caps;
  const GstStructure *sample_structure;
  const gchar *actual_crs;
  const gchar *crs = g_str_equal (
      test_case->media_type, "application/geo+json")
      ? "OGC:CRS84" : "EPSG:4326";

  output_caps = gst_caps_new_simple (
      test_case->media_type,
      "crs", G_TYPE_STRING, crs,
      "framerate", GST_TYPE_FRACTION, 0, 1,
      NULL);
  g_assert_nonnull (pipeline);
  g_assert_nonnull (source);
  g_assert_nonnull (converter);
  g_assert_nonnull (filter);
  g_assert_nonnull (sink_element);
  g_object_set (appsrc, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
  g_object_set (filter, "caps", output_caps, NULL);
  g_object_set (appsink, "sync", FALSE, NULL);
  gst_caps_unref (input_caps);
  gst_caps_unref (output_caps);
  gst_bin_add_many (GST_BIN (pipeline), source, converter, filter, sink_element, NULL);
  g_assert_true (gst_element_link_many (
      source, converter, filter, sink_element, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
      GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (
      appsrc, make_mavlink_frame (
        test_case->version, test_case->message_id, 1,
        test_case->longitude, test_case->latitude, 0.0f, 0.0f)),
      ==, GST_FLOW_OK);
  g_assert_cmpint (gst_app_src_end_of_stream (appsrc), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (appsink, 3 * GST_SECOND);
  g_assert_nonnull (sample);
  buffer = gst_sample_get_buffer (sample);
  g_assert_cmpuint (GST_BUFFER_PTS (buffer), ==, 123 * GST_MSECOND);
  g_assert_cmpuint (GST_BUFFER_DTS (buffer), ==, 120 * GST_MSECOND);
  g_assert_cmpuint (GST_BUFFER_DURATION (buffer), ==, 20 * GST_MSECOND);
  sample_caps = gst_sample_get_caps (sample);
  sample_structure = gst_caps_get_structure (sample_caps, 0);
  g_assert_cmpstr (
      gst_structure_get_name (sample_structure), ==, test_case->media_type);
  actual_crs = gst_structure_get_string (sample_structure, "crs");
  g_assert_cmpstr (actual_crs, ==, crs);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  geometry = parse_geometry (test_case->media_type, map.data, map.size);
  gst_buffer_unmap (buffer, &map);
  g_assert_nonnull (geometry);
  g_assert_cmpint (wkbFlatten (OGR_G_GetGeometryType (geometry)), ==, wkbPoint);
  g_assert_true (OGR_G_Is3D (geometry));
  g_assert_cmpfloat_with_epsilon (OGR_G_GetZ (geometry, 0),
      test_case->message_id == 73 ? 123.5 : (test_case->version == 1 ? 123.45 : 0.0), 1e-5);
    g_assert_cmpfloat_with_epsilon (
      OGR_G_GetX (geometry, 0), test_case->longitude, 1e-7);
    g_assert_cmpfloat_with_epsilon (
      OGR_G_GetY (geometry, 0), test_case->latitude, 1e-7);
  OGR_G_DestroyGeometry (geometry);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

typedef struct {
  guint version;
  guint32 message_id;
  guint8 system_id;
  gdouble longitude;
  gdouble latitude;
  gfloat north;
  gfloat east;
} Mav2GeoSequenceFrame;

typedef struct {
  gdouble longitude;
  gdouble latitude;
  gdouble altitude;
} Mav2GeoCoordinate;

static GArray *
run_frame_sequence (
    const Mav2GeoSequenceFrame *frames,
    guint frame_count,
    guint expected_output_count)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *converter = gst_element_factory_make ("mav2geo", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink_element = gst_element_factory_make ("appsink", NULL);
  GstCaps *input_caps = gst_caps_new_empty_simple ("application/x-mavlink");
  GstCaps *output_caps = gst_caps_from_string (
      "application/x-wkb,crs=(string)EPSG:4326,"
      "framerate=(fraction)0/1");
  GstAppSrc *appsrc = GST_APP_SRC (source);
  GstAppSink *appsink = GST_APP_SINK (sink_element);
  GstBus *bus;
  GstMessage *message;
  GArray *coordinates = g_array_sized_new (
      FALSE, FALSE, sizeof (Mav2GeoCoordinate), expected_output_count);
  guint index;

  g_object_set (appsrc, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
  g_object_set (filter, "caps", output_caps, NULL);
  g_object_set (appsink, "sync", FALSE, NULL);
  gst_caps_unref (input_caps);
  gst_caps_unref (output_caps);
  gst_bin_add_many (GST_BIN (pipeline), source, converter, filter, sink_element, NULL);
  g_assert_true (gst_element_link_many (
      source, converter, filter, sink_element, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
      GST_STATE_CHANGE_FAILURE);
  for (index = 0; index < frame_count; index++) {
    g_assert_cmpint (gst_app_src_push_buffer (
        appsrc,
        make_mavlink_frame (
            frames[index].version,
            frames[index].message_id,
            frames[index].system_id,
            frames[index].longitude,
            frames[index].latitude,
            frames[index].north,
            frames[index].east)), ==, GST_FLOW_OK);
  }
  g_assert_cmpint (gst_app_src_end_of_stream (appsrc), ==, GST_FLOW_OK);

  for (index = 0; index < expected_output_count; index++) {
    GstSample *sample = gst_app_sink_try_pull_sample (appsink, 3 * GST_SECOND);
    GstMapInfo map;
    OGRGeometryH point;
    Mav2GeoCoordinate coordinate;

    g_assert_nonnull (sample);
    g_assert_true (gst_buffer_map (
        gst_sample_get_buffer (sample), &map, GST_MAP_READ));
    point = parse_geometry ("application/x-wkb", map.data, map.size);
    gst_buffer_unmap (gst_sample_get_buffer (sample), &map);
    g_assert_nonnull (point);
    coordinate.longitude = OGR_G_GetX (point, 0);
    coordinate.latitude = OGR_G_GetY (point, 0);
    g_assert_true (OGR_G_Is3D (point));
    coordinate.altitude = OGR_G_GetZ (point, 0);
    g_array_append_val (coordinates, coordinate);
    OGR_G_DestroyGeometry (point);
    gst_sample_unref (sample);
  }

  bus = gst_element_get_bus (pipeline);
  message = gst_bus_timed_pop_filtered (
      bus, 3 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
  g_assert_nonnull (message);
  g_assert_cmpint (GST_MESSAGE_TYPE (message), ==, GST_MESSAGE_EOS);
  g_assert_null (gst_app_sink_try_pull_sample (appsink, 0));
  gst_message_unref (message);
  gst_object_unref (bus);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
  return coordinates;
}

static void
test_local_position_with_home_fallback (void)
{
  const Mav2GeoSequenceFrame frames[] = {
    {1, 242, 7, 24.5, 60.25, 0.0f, 0.0f},
    {1, 32, 7, 0.0, 0.0, 1000.0f, 500.0f},
  };
  GArray *coordinates = run_frame_sequence (frames, G_N_ELEMENTS (frames), 2);
  const Mav2GeoCoordinate home = g_array_index (
      coordinates, Mav2GeoCoordinate, 0);
  const Mav2GeoCoordinate local = g_array_index (
      coordinates, Mav2GeoCoordinate, 1);

  g_assert_cmpfloat_with_epsilon (home.longitude, 24.5, 1e-7);
  g_assert_cmpfloat_with_epsilon (home.latitude, 60.25, 1e-7);
  g_assert_cmpfloat_with_epsilon (home.altitude, 123.45, 1e-5);
  g_assert_cmpfloat_with_epsilon (local.altitude, 113.45, 1e-5);
  g_assert_cmpfloat (local.longitude, >, home.longitude);
  g_assert_cmpfloat (local.latitude, >, home.latitude);
  g_array_unref (coordinates);
}

static void
test_origin_precedence_and_system_isolation (void)
{
  const Mav2GeoSequenceFrame frames[] = {
    {2, 242, 1, 20.0, 50.0, 0.0f, 0.0f},
    {2, 32, 1, 0.0, 0.0, 0.0f, 0.0f},
    {2, 49, 1, 24.5, 60.25, 0.0f, 0.0f},
    {2, 242, 1, 30.0, 55.0, 0.0f, 0.0f},
    {2, 32, 2, 0.0, 0.0, 0.0f, 0.0f},
    {2, 32, 1, 0.0, 0.0, 0.0f, 0.0f},
  };
  GArray *coordinates = run_frame_sequence (frames, G_N_ELEMENTS (frames), 5);
  const Mav2GeoCoordinate first_local = g_array_index (
      coordinates, Mav2GeoCoordinate, 1);
  const Mav2GeoCoordinate gps_origin = g_array_index (
      coordinates, Mav2GeoCoordinate, 2);
  const Mav2GeoCoordinate home_update = g_array_index (
      coordinates, Mav2GeoCoordinate, 3);
  const Mav2GeoCoordinate final_local = g_array_index (
      coordinates, Mav2GeoCoordinate, 4);

  g_assert_cmpfloat_with_epsilon (first_local.longitude, 20.0, 1e-7);
  g_assert_cmpfloat_with_epsilon (first_local.latitude, 50.0, 1e-7);
  g_assert_cmpfloat_with_epsilon (gps_origin.longitude, 24.5, 1e-7);
  g_assert_cmpfloat_with_epsilon (gps_origin.latitude, 60.25, 1e-7);
  g_assert_cmpfloat_with_epsilon (home_update.longitude, 30.0, 1e-7);
  g_assert_cmpfloat_with_epsilon (home_update.latitude, 55.0, 1e-7);
  g_assert_cmpfloat_with_epsilon (final_local.longitude, 24.5, 1e-7);
  g_assert_cmpfloat_with_epsilon (final_local.latitude, 60.25, 1e-7);
  g_array_unref (coordinates);
}

static void
test_local_position_without_origin_is_skipped (void)
{
  const Mav2GeoSequenceFrame frames[] = {
    {2, 32, 9, 0.0, 0.0, 10.0f, 20.0f},
  };
  GArray *coordinates = run_frame_sequence (frames, G_N_ELEMENTS (frames), 0);

  g_assert_cmpuint (coordinates->len, ==, 0);
  g_array_unref (coordinates);
}

  static void
  test_flush_clears_origins (void)
  {
    GstElement *pipeline = gst_pipeline_new (NULL);
    GstElement *source = gst_element_factory_make ("appsrc", NULL);
    GstElement *converter = gst_element_factory_make ("mav2geo", NULL);
    GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
    GstElement *sink_element = gst_element_factory_make ("appsink", NULL);
    GstCaps *input_caps = gst_caps_new_empty_simple ("application/x-mavlink");
    GstCaps *output_caps = gst_caps_from_string (
      "application/x-wkb,crs=(string)EPSG:4326,"
      "framerate=(fraction)0/1");
    GstAppSrc *appsrc = GST_APP_SRC (source);
    GstAppSink *appsink = GST_APP_SINK (sink_element);
    GstPad *source_pad;
    GstSample *sample;
    GstSegment segment;
    GstBus *bus;
    GstMessage *message;

    g_object_set (appsrc, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
    g_object_set (filter, "caps", output_caps, NULL);
    g_object_set (appsink, "sync", FALSE, NULL);
    gst_caps_unref (input_caps);
    gst_caps_unref (output_caps);
    gst_bin_add_many (GST_BIN (pipeline), source, converter, filter, sink_element, NULL);
    g_assert_true (gst_element_link_many (
      source, converter, filter, sink_element, NULL));
    g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
      GST_STATE_CHANGE_FAILURE);
    g_assert_cmpint (gst_app_src_push_buffer (
      appsrc, make_mavlink_frame (2, 49, 3, 24.5, 60.25, 0.0f, 0.0f)),
      ==, GST_FLOW_OK);
    sample = gst_app_sink_try_pull_sample (appsink, 3 * GST_SECOND);
    g_assert_nonnull (sample);
    gst_sample_unref (sample);

    source_pad = gst_element_get_static_pad (source, "src");
    g_assert_true (gst_pad_push_event (
        source_pad, gst_event_new_flush_start ()));
    g_assert_true (gst_pad_push_event (
      source_pad, gst_event_new_flush_stop (TRUE)));
    gst_segment_init (&segment, GST_FORMAT_TIME);
    g_assert_true (gst_pad_push_event (
      source_pad, gst_event_new_segment (&segment)));
    gst_object_unref (source_pad);

    g_assert_cmpint (gst_app_src_push_buffer (
      appsrc, make_mavlink_frame (2, 32, 3, 0.0, 0.0, 10.0f, 20.0f)),
      ==, GST_FLOW_OK);
    g_assert_cmpint (gst_app_src_end_of_stream (appsrc), ==, GST_FLOW_OK);
    bus = gst_element_get_bus (pipeline);
    message = gst_bus_timed_pop_filtered (
      bus, 3 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    g_assert_nonnull (message);
    g_assert_cmpint (GST_MESSAGE_TYPE (message), ==, GST_MESSAGE_EOS);
    g_assert_null (gst_app_sink_try_pull_sample (appsink, 0));
    gst_message_unref (message);
    gst_object_unref (bus);
    gst_element_set_state (pipeline, GST_STATE_NULL);
    gst_object_unref (pipeline);
  }

static void
test_unsupported_message_is_skipped (void)
{
  GstElement *pipeline = gst_pipeline_new (NULL);
  GstElement *source = gst_element_factory_make ("appsrc", NULL);
  GstElement *converter = gst_element_factory_make ("mav2geo", NULL);
  GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
  GstElement *sink_element = gst_element_factory_make ("appsink", NULL);
  GstCaps *input_caps = gst_caps_new_empty_simple ("application/x-mavlink");
  GstCaps *output_caps = gst_caps_from_string (
      "application/geo+json,crs=(string)OGC:CRS84,"
      "framerate=(fraction)0/1");
  GstBus *bus;
  GstMessage *message;

  g_object_set (source, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
  g_object_set (filter, "caps", output_caps, NULL);
  g_object_set (sink_element, "sync", FALSE, NULL);
  gst_caps_unref (input_caps);
  gst_caps_unref (output_caps);
  gst_bin_add_many (GST_BIN (pipeline), source, converter, filter, sink_element, NULL);
  g_assert_true (gst_element_link_many (
      source, converter, filter, sink_element, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
      GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (
      GST_APP_SRC (source), make_mavlink_frame (
        2, 0, 1, 0.0, 0.0, 0.0f, 0.0f)), ==, GST_FLOW_OK);
  g_assert_cmpint (gst_app_src_end_of_stream (GST_APP_SRC (source)), ==, GST_FLOW_OK);

  bus = gst_element_get_bus (pipeline);
  message = gst_bus_timed_pop_filtered (
      bus, 3 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
  g_assert_nonnull (message);
  g_assert_cmpint (GST_MESSAGE_TYPE (message), ==, GST_MESSAGE_EOS);
  g_assert_null (gst_app_sink_try_pull_sample (
      GST_APP_SINK (sink_element), 0));
  gst_message_unref (message);
  gst_object_unref (bus);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
}

  static void
  test_mission_item_filtering (void)
  {
    static const guint8 global_frames[] = {0, 3, 5, 6, 10, 11};
    GstElement *pipeline = gst_pipeline_new (NULL);
    GstElement *source = gst_element_factory_make ("appsrc", NULL);
    GstElement *converter = gst_element_factory_make ("mav2geo", NULL);
    GstElement *filter = gst_element_factory_make ("capsfilter", NULL);
    GstElement *sink_element = gst_element_factory_make ("appsink", NULL);
    GstAppSrc *appsrc = GST_APP_SRC (source);
    GstAppSink *appsink = GST_APP_SINK (sink_element);
    GstCaps *input_caps = gst_caps_new_empty_simple ("application/x-mavlink");
    GstCaps *output_caps = gst_caps_from_string (
      "application/x-wkb,crs=(string)EPSG:4326,framerate=(fraction)0/1");
    GstBus *bus;
    GstMessage *message;
    guint index;

    g_object_set (appsrc, "caps", input_caps, "format", GST_FORMAT_TIME, NULL);
    g_object_set (filter, "caps", output_caps, NULL);
    g_object_set (appsink, "sync", FALSE, NULL);
    gst_caps_unref (input_caps);
    gst_caps_unref (output_caps);
    gst_bin_add_many (GST_BIN (pipeline), source, converter, filter, sink_element, NULL);
    g_assert_true (gst_element_link_many (
      source, converter, filter, sink_element, NULL));
    g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
      GST_STATE_CHANGE_FAILURE);

    for (index = 0; index < G_N_ELEMENTS (global_frames); index++) {
    g_assert_cmpint (gst_app_src_push_buffer (appsrc, make_mission_item (
      2, 35, 16, global_frames[index], 0, -122.5, 37.25)), ==, GST_FLOW_OK);
    }
    g_assert_cmpint (gst_app_src_push_buffer (appsrc, make_mission_item (
      2, 31, 16, 0, 0, -122.5, 37.25)), ==, GST_FLOW_OK);
    g_assert_cmpint (gst_app_src_push_buffer (appsrc, make_mission_item (
      2, 38, 17, 5, 0, -122.5, 37.25)), ==, GST_FLOW_OK);
    g_assert_cmpint (gst_app_src_push_buffer (appsrc, make_mission_item (
      2, 38, 16, 1, 0, -122.5, 37.25)), ==, GST_FLOW_OK);
    g_assert_cmpint (gst_app_src_push_buffer (appsrc, make_mission_item (
      2, 38, 16, 5, 1, -122.5, 37.25)), ==, GST_FLOW_OK);
    g_assert_cmpint (gst_app_src_push_buffer (appsrc, make_mission_item (
      2, 38, 16, 5, 0, -122.5, 91.0)), ==, GST_FLOW_OK);
    g_assert_cmpint (gst_app_src_push_buffer (appsrc, make_mission_item (
      2, 30, 16, 5, 0, -122.5, 37.25)), ==, GST_FLOW_OK);
    g_assert_cmpint (gst_app_src_push_buffer (appsrc, make_mission_item (
      1, 36, 16, 5, 0, -122.5, 37.25)), ==, GST_FLOW_OK);
    g_assert_cmpint (gst_app_src_end_of_stream (appsrc), ==, GST_FLOW_OK);

    for (index = 0; index < G_N_ELEMENTS (global_frames) + 1; index++) {
    GstSample *sample = gst_app_sink_try_pull_sample (appsink, 3 * GST_SECOND);
    GstMapInfo map;
    OGRGeometryH point;

    g_assert_nonnull (sample);
    g_assert_true (gst_buffer_map (gst_sample_get_buffer (sample), &map, GST_MAP_READ));
    point = parse_geometry ("application/x-wkb", map.data, map.size);
    gst_buffer_unmap (gst_sample_get_buffer (sample), &map);
    g_assert_nonnull (point);
    g_assert_cmpfloat_with_epsilon (OGR_G_GetX (point, 0), -122.5, 1e-7);
    g_assert_cmpfloat_with_epsilon (OGR_G_GetY (point, 0), 37.25, 1e-7);
    g_assert_cmpfloat_with_epsilon (OGR_G_GetZ (point, 0), 123.5, 1e-5);
    OGR_G_DestroyGeometry (point);
    gst_sample_unref (sample);
    }
    bus = gst_element_get_bus (pipeline);
    message = gst_bus_timed_pop_filtered (
      bus, 3 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    g_assert_nonnull (message);
    g_assert_cmpint (GST_MESSAGE_TYPE (message), ==, GST_MESSAGE_EOS);
    g_assert_null (gst_app_sink_try_pull_sample (appsink, 0));
    gst_message_unref (message);
    gst_object_unref (bus);
    gst_element_set_state (pipeline, GST_STATE_NULL);
    gst_object_unref (pipeline);
  }

int
main (int argc, char **argv)
{
  static const Mav2GeoTestCase test_cases[] = {
    {"application/geo+json", 1, 33, 24.5, 60.25},
    {"application/x-wkb", 1, 33, 24.5, 60.25},
    {"application/gml+xml", 1, 33, 24.5, 60.25},
    {"application/geo+json", 2, 33, 24.5, 60.25},
    {"application/x-wkb", 2, 33, 24.5, 60.25},
    {"application/gml+xml", 2, 33, 24.5, 60.25},
    {"application/geo+json", 1, 49, 10.125, 59.875},
    {"application/x-wkb", 1, 49, 10.125, 59.875},
    {"application/gml+xml", 1, 49, 10.125, 59.875},
    {"application/geo+json", 2, 49, 10.125, 59.875},
    {"application/x-wkb", 2, 49, 10.125, 59.875},
    {"application/gml+xml", 2, 49, 10.125, 59.875},
    {"application/geo+json", 1, 242, 10.125, 59.875},
    {"application/x-wkb", 1, 242, 10.125, 59.875},
    {"application/gml+xml", 1, 242, 10.125, 59.875},
    {"application/geo+json", 2, 242, 10.125, 59.875},
    {"application/x-wkb", 2, 242, 10.125, 59.875},
    {"application/gml+xml", 2, 242, 10.125, 59.875},
    {"application/geo+json", 1, 73, -122.5, 37.25},
    {"application/x-wkb", 1, 73, -122.5, 37.25},
    {"application/gml+xml", 1, 73, -122.5, 37.25},
    {"application/geo+json", 2, 73, -122.5, 37.25},
    {"application/x-wkb", 2, 73, -122.5, 37.25},
    {"application/gml+xml", 2, 73, -122.5, 37.25},
  };
  guint index;
  GstPlugin *plugin;

  gst_init (&argc, &argv);
  plugin = load_geostream_plugin ();
  g_test_init (&argc, &argv, NULL);
  for (index = 0; index < G_N_ELEMENTS (test_cases); index++) {
    gchar *name = g_strdup_printf (
        "/geostream/mav2geo/message-%u/%s/v%u",
        test_cases[index].message_id,
        test_cases[index].media_type,
        test_cases[index].version);
    g_test_add_data_func (
        name, &test_cases[index], test_position_message);
    g_free (name);
  }
  g_test_add_func (
      "/geostream/mav2geo/unsupported-message",
      test_unsupported_message_is_skipped);
  g_test_add_func ("/geostream/mav2geo/segment-without-input-caps",
      test_segment_without_input_caps);
    g_test_add_func (
      "/geostream/mav2geo/mission-item-filtering",
      test_mission_item_filtering);
    g_test_add_func (
      "/geostream/mav2geo/local-position-home-fallback",
      test_local_position_with_home_fallback);
    g_test_add_func (
      "/geostream/mav2geo/origin-precedence-system-isolation",
      test_origin_precedence_and_system_isolation);
    g_test_add_func (
      "/geostream/mav2geo/local-position-without-origin",
      test_local_position_without_origin_is_skipped);
      g_test_add_func (
        "/geostream/mav2geo/flush-clears-origins",
        test_flush_clears_origins);
  g_object_unref (plugin);
  return g_test_run ();
}