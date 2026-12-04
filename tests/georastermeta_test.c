#include "gstgeorastermeta.h"

#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/video/gstvideometa.h>
#include <gst/video/video.h>

static const gdouble test_geotransform[6] = {
  100.0, 2.0, 0.25, 200.0, -0.5, -4.0,
};

static void
assert_meta_matches (GstGeoRasterMeta *meta, const gdouble geotransform[6])
{
  guint index;

  g_assert_nonnull (meta);
  g_assert_cmpstr (meta->crs, ==, "EPSG:32635");
  g_assert_true (meta->has_nodata);
  g_assert_cmpfloat (meta->nodata, ==, -9999.0);
  g_assert_cmpuint (meta->query_id, ==, 73);
  for (index = 0; index < G_N_ELEMENTS (meta->geotransform); index++) {
    g_assert_cmpfloat (meta->geotransform[index], ==, geotransform[index]);
  }
}

static void
test_full_buffer_copy (void)
{
  GstBuffer *source = gst_buffer_new_allocate (NULL, 16, NULL);
  GstGeoRasterMeta *source_meta = gst_buffer_add_geo_raster_meta (
      source, "EPSG:32635", test_geotransform, TRUE, -9999.0, 73);
  GstBuffer *copy;

  g_assert_nonnull (source_meta);
  copy = gst_buffer_copy_deep (source);
  assert_meta_matches (
      gst_buffer_get_geo_raster_meta (copy), test_geotransform);
  gst_buffer_unref (copy);
  gst_buffer_unref (source);
}

static void
test_partial_buffer_copy (void)
{
  GstBuffer *source = gst_buffer_new_allocate (NULL, 16, NULL);
  GstBuffer *copy;

  g_assert_nonnull (gst_buffer_add_geo_raster_meta (
      source, "EPSG:32635", test_geotransform, TRUE, -9999.0, 73));
  copy = gst_buffer_copy_region (source, GST_BUFFER_COPY_ALL, 0, 8);
  g_assert_nonnull (copy);
  g_assert_null (gst_buffer_get_geo_raster_meta (copy));
  gst_buffer_unref (copy);
  gst_buffer_unref (source);
}

static void
test_video_scale_transform (void)
{
  GstBuffer *source = gst_buffer_new_allocate (NULL, 16, NULL);
  GstBuffer *dest = gst_buffer_new_allocate (NULL, 4, NULL);
  GstGeoRasterMeta *source_meta = gst_buffer_add_geo_raster_meta (
      source, "EPSG:32635", test_geotransform, TRUE, -9999.0, 73);
  GstVideoInfo in_info;
  GstVideoInfo out_info;
  GstVideoMetaTransform transform;

  g_assert_nonnull (source_meta);
  gst_video_info_set_format (&in_info, GST_VIDEO_FORMAT_GRAY8, 4, 4);
  gst_video_info_set_format (&out_info, GST_VIDEO_FORMAT_GRAY8, 2, 2);
  transform.in_info = &in_info;
  transform.out_info = &out_info;
  g_assert_false (source_meta->meta.info->transform_func (
      dest,
      &source_meta->meta,
      source,
      gst_video_meta_transform_scale_get_quark (),
      &transform));
  g_assert_null (gst_buffer_get_geo_raster_meta (dest));
  gst_buffer_unref (dest);
  gst_buffer_unref (source);
}

static void
test_unknown_transform_drops_meta (void)
{
  GstBuffer *source = gst_buffer_new_allocate (NULL, 16, NULL);
  GstBuffer *dest = gst_buffer_new_allocate (NULL, 16, NULL);
  GstGeoRasterMeta *source_meta = gst_buffer_add_geo_raster_meta (
      source, "EPSG:32635", test_geotransform, TRUE, -9999.0, 73);

  g_assert_nonnull (source_meta);
  g_assert_false (source_meta->meta.info->transform_func (
      dest,
      &source_meta->meta,
      source,
      g_quark_from_static_string ("unsupported-transform"),
      NULL));
  g_assert_null (gst_buffer_get_geo_raster_meta (dest));
  gst_buffer_unref (dest);
  gst_buffer_unref (source);
}

static void
check_video_element (const gchar *description, const gchar *element, gboolean borders)
{
  GError *error = NULL;
  GstElement *pipeline = gst_parse_launch (description, &error);
  GstElement *source;
  GstElement *sink;
  GstBuffer *buffer;
  GstSample *sample;
  GstGeoRasterMeta *meta;
  GstBus *bus;
  GstMessage *message;
  GstVideoInfo info;
  GstVideoFrame frame;
  GstMapInfo map;
  guint index;

  g_assert_no_error (error);
  g_assert_nonnull (pipeline);
  source = gst_bin_get_by_name (GST_BIN (pipeline), "source");
  sink = gst_bin_get_by_name (GST_BIN (pipeline), "sink");
  g_assert_nonnull (source);
  g_assert_nonnull (sink);
  buffer = gst_buffer_new_allocate (NULL, 16, NULL);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_WRITE));
  for (index = 0; index < 16; index++) {
    map.data[index] = index + 1;
  }
  gst_buffer_unmap (buffer, &map);
  g_assert_nonnull (gst_buffer_add_geo_raster_meta (
      buffer, "EPSG:32635", test_geotransform, TRUE, -9999.0, 73));
  GST_BUFFER_PTS (buffer) = 0;
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=,
      GST_STATE_CHANGE_FAILURE);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), buffer), ==,
      GST_FLOW_OK);
  g_assert_cmpint (gst_app_src_end_of_stream (GST_APP_SRC (source)), ==,
      GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  meta = gst_buffer_get_geo_raster_meta (gst_sample_get_buffer (sample));
  g_assert_null (meta);
  g_assert_true (gst_video_info_from_caps (&info, gst_sample_get_caps (sample)));
  g_assert_true (gst_video_frame_map (
      &frame, &info, gst_sample_get_buffer (sample), GST_MAP_READ));
  if (borders) {
    const guint8 *pixels = GST_VIDEO_FRAME_PLANE_DATA (&frame, 0);
    g_assert_cmpint (GST_VIDEO_INFO_WIDTH (&info), ==, 8);
    g_assert_cmpint (GST_VIDEO_INFO_HEIGHT (&info), ==, 4);
    g_assert_cmpuint (pixels[0], ==, pixels[1]);
    g_assert_cmpuint (pixels[0], ==, pixels[6]);
    g_assert_cmpuint (pixels[0], ==, pixels[7]);
    g_assert_cmpuint (pixels[0], !=, pixels[2]);
  }
  if (g_str_equal (element, "videocrop") || g_str_equal (element, "videoflip")) {
    gint row;
    gint column;
    for (row = 0; row < GST_VIDEO_INFO_HEIGHT (&info); row++) {
      const guint8 *pixels = (const guint8 *) GST_VIDEO_FRAME_PLANE_DATA (&frame, 0)
          + row * GST_VIDEO_FRAME_PLANE_STRIDE (&frame, 0);
      for (column = 0; column < GST_VIDEO_INFO_WIDTH (&info); column++) {
        guint expected_pixel = g_str_equal (element, "videocrop")
            ? row * 4 + column + 2 : (3 - column) * 4 + row + 1;
        g_assert_cmpuint (pixels[column], ==, expected_pixel);
      }
    }
  }
  gst_video_frame_unmap (&frame);
  gst_sample_unref (sample);
  bus = gst_element_get_bus (pipeline);
  message = gst_bus_timed_pop_filtered (
      bus, 3 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
  g_assert_nonnull (message);
  g_assert_cmpint (GST_MESSAGE_TYPE (message), ==, GST_MESSAGE_EOS);
  gst_message_unref (message);
  gst_object_unref (bus);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (source);
  gst_object_unref (sink);
  gst_object_unref (pipeline);
}

static void
test_video_elements (gconstpointer user_data)
{
  const gchar *element = user_data;
  GstElementFactory *factory = gst_element_factory_find (element);
  gboolean scale = g_str_equal (element, "videoscale")
      || g_str_equal (element, "videoconvertscale");
  gchar *description;

  if (factory == NULL) {
    g_test_skip ("Required video element is not installed");
    return;
  }
  gst_object_unref (factory);
  description = g_strdup_printf (
      "appsrc name=source format=time caps=video/x-raw,format=GRAY8,width=4,height=4,framerate=1/1,pixel-aspect-ratio=1/1 ! "
      "%s ! video/x-raw,format=GRAY8,width=%d,height=%d,pixel-aspect-ratio=1/1 ! appsink name=sink sync=false",
      g_str_equal (element, "videocrop") ? "videocrop left=1" :
      (g_str_equal (element, "videoflip") ? "videoflip video-direction=90r" :
       (g_str_equal (element, "videoscale") ? "videoscale add-borders=false" :
        "videoconvertscale add-borders=false")),
      scale ? 2 : (g_str_equal (element, "videocrop") ? 3 : 4),
      scale ? 1 : 4);

  check_video_element (description, element, FALSE);
  if (scale) {
    g_free (description);
    description = g_strdup_printf (
        "appsrc name=source format=time caps=video/x-raw,format=GRAY8,width=4,height=4,framerate=1/1,pixel-aspect-ratio=1/1 ! "
        "%s add-borders=true ! video/x-raw,format=GRAY8,width=8,height=4,pixel-aspect-ratio=1/1 ! appsink name=sink sync=false",
        element);
    check_video_element (description, element, TRUE);
  }
  g_free (description);
}

int
main (int argc, char **argv)
{
  gst_init (&argc, &argv);
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/geostream/georastermeta/full-copy", test_full_buffer_copy);
  g_test_add_func ("/geostream/georastermeta/partial-copy", test_partial_buffer_copy);
  g_test_add_func ("/geostream/georastermeta/video-scale", test_video_scale_transform);
  g_test_add_func ("/geostream/georastermeta/unknown-transform", test_unknown_transform_drops_meta);
  g_test_add_data_func ("/geostream/georastermeta/videoscale", "videoscale", test_video_elements);
  g_test_add_data_func ("/geostream/georastermeta/videoconvertscale", "videoconvertscale", test_video_elements);
  g_test_add_data_func ("/geostream/georastermeta/videocrop", "videocrop", test_video_elements);
  g_test_add_data_func ("/geostream/georastermeta/videoflip", "videoflip", test_video_elements);
  return g_test_run ();
}