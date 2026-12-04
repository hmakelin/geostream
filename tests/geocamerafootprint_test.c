#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gdal/cpl_conv.h>
#include <gdal/cpl_vsi.h>
#include <gdal/gdal.h>
#include <gdal/ogr_api.h>
#include <gdal/ogr_srs_api.h>
#include <math.h>
#include <string.h>

typedef struct {
  GstElement *pipeline;
  GstElement *source;
  GstElement *footprint;
  GstElement *filter;
  GstElement *sink;
} Fixture;

static const gchar *formats[] = {
  "application/geo+json", "application/x-wkb", "application/gml+xml"
};

static GstCaps *
geometry_caps (const gchar *format)
{
  return gst_caps_new_simple (format, "crs", G_TYPE_STRING,
      g_str_equal (format, "application/geo+json") ? "OGC:CRS84" : "EPSG:4326",
      "framerate", GST_TYPE_FRACTION, 10, 1, NULL);
}

static Fixture
fixture_new (const gchar *input_format, const gchar *output_format, gboolean use_aspect)
{
  Fixture fixture;
  GstElement *filter;
  GstCaps *caps;

  fixture.pipeline = gst_pipeline_new (NULL);
  fixture.source = gst_element_factory_make ("appsrc", NULL);
  fixture.footprint = gst_element_factory_make ("geocamerafootprint", NULL);
  fixture.sink = gst_element_factory_make ("appsink", NULL);
  filter = gst_element_factory_make ("capsfilter", NULL);
  fixture.filter = filter;
  g_assert_nonnull (fixture.pipeline);
  g_assert_nonnull (fixture.source);
  g_assert_nonnull (fixture.footprint);
  g_assert_nonnull (fixture.sink);
  g_assert_nonnull (filter);
  caps = geometry_caps (input_format);
  gst_app_src_set_caps (GST_APP_SRC (fixture.source), caps);
  gst_caps_unref (caps);
  caps = geometry_caps (output_format);
  g_object_set (filter, "caps", caps, NULL);
  gst_caps_unref (caps);
  g_object_set (fixture.source, "format", GST_FORMAT_TIME, NULL);
  g_object_set (fixture.sink, "sync", FALSE, NULL);
  g_object_set (fixture.footprint, "hfov", G_PI / 2.0, NULL);
  if (use_aspect)
    g_object_set (fixture.footprint, "aspect-ratio", sqrt (3.0), NULL);
  else
    g_object_set (fixture.footprint, "vfov", G_PI / 3.0, NULL);
  gst_bin_add_many (GST_BIN (fixture.pipeline), fixture.source,
      fixture.footprint, filter, fixture.sink, NULL);
  g_assert_true (gst_element_link_many (fixture.source, fixture.footprint,
      filter, fixture.sink, NULL));
  g_assert_cmpint (gst_element_set_state (fixture.pipeline, GST_STATE_PLAYING),
      !=, GST_STATE_CHANGE_FAILURE);
  return fixture;
}

static void
fixture_clear (Fixture *fixture)
{
  gst_element_set_state (fixture->pipeline, GST_STATE_NULL);
  gst_object_unref (fixture->pipeline);
}

static GstBuffer *
geometry_buffer (const gchar *format, OGRGeometryH geometry)
{
  GstBuffer *buffer;
  gchar *text;
  if (g_str_equal (format, "application/x-wkb")) {
    GstMapInfo map;
    buffer = gst_buffer_new_allocate (NULL, OGR_G_WkbSizeEx (geometry), NULL);
    g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_WRITE));
    g_assert_cmpint (OGR_G_ExportToWkb (geometry, wkbNDR, map.data), ==, OGRERR_NONE);
    gst_buffer_unmap (buffer, &map);
    return buffer;
  }
  text = g_str_equal (format, "application/geo+json")
      ? OGR_G_ExportToJson (geometry) : OGR_G_ExportToGML (geometry);
  g_assert_nonnull (text);
  buffer = gst_buffer_new_allocate (NULL, strlen (text), NULL);
  gst_buffer_fill (buffer, 0, text, strlen (text));
  CPLFree (text);
  return buffer;
}

static OGRGeometryH
sample_geometry (GstSample *sample, const gchar *format)
{
  GstMapInfo map;
  OGRGeometryH geometry = NULL;
  GstBuffer *buffer = gst_sample_get_buffer (sample);
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  if (g_str_equal (format, "application/x-wkb")) {
    g_assert_cmpint (OGR_G_CreateFromWkb (map.data, NULL, &geometry, map.size),
        ==, OGRERR_NONE);
  } else {
    gchar *text = g_strndup ((const gchar *) map.data, map.size);
    geometry = g_str_equal (format, "application/geo+json")
        ? OGR_G_CreateGeometryFromJson (text) : OGR_G_CreateFromGML (text);
    g_free (text);
  }
  gst_buffer_unmap (buffer, &map);
  return geometry;
}

static void
test_formats (void)
{
  guint input_index, output_index;
  for (input_index = 0; input_index < G_N_ELEMENTS (formats); input_index++) {
    for (output_index = 0; output_index < G_N_ELEMENTS (formats); output_index++) {
      Fixture fixture = fixture_new (formats[input_index], formats[output_index],
          (input_index + output_index) % 2 == 0);
      OGRGeometryH point = OGR_G_CreateGeometry (wkbPoint);
      OGRGeometryH polygon;
      OGREnvelope envelope;
      GstBuffer *buffer;
      GstSample *sample;
      gint numerator, denominator;
      OGR_G_SetPoint (point, 0, 0.0, 0.0, 100.0);
      buffer = geometry_buffer (formats[input_index], point);
      OGR_G_DestroyGeometry (point);
      GST_BUFFER_PTS (buffer) = 2 * GST_SECOND;
      GST_BUFFER_DTS (buffer) = GST_SECOND;
      GST_BUFFER_DURATION (buffer) = GST_SECOND / 10;
      GST_BUFFER_OFFSET (buffer) = 42;
      g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (fixture.source), buffer),
          ==, GST_FLOW_OK);
      sample = gst_app_sink_try_pull_sample (GST_APP_SINK (fixture.sink), 3 * GST_SECOND);
      g_assert_nonnull (sample);
      buffer = gst_sample_get_buffer (sample);
      g_assert_cmpuint (GST_BUFFER_PTS (buffer), ==, 2 * GST_SECOND);
      g_assert_cmpuint (GST_BUFFER_DTS (buffer), ==, GST_SECOND);
      g_assert_cmpuint (GST_BUFFER_DURATION (buffer), ==, GST_SECOND / 10);
      g_assert_cmpuint (GST_BUFFER_OFFSET (buffer), ==, 42);
      g_assert_cmpstr (gst_structure_get_name (gst_caps_get_structure (
          gst_sample_get_caps (sample), 0)), ==, formats[output_index]);
      g_assert_true (gst_structure_get_fraction (gst_caps_get_structure (
          gst_sample_get_caps (sample), 0), "framerate", &numerator, &denominator));
      g_assert_cmpint (numerator, ==, 10);
      g_assert_cmpint (denominator, ==, 1);
      polygon = sample_geometry (sample, formats[output_index]);
      g_assert_nonnull (polygon);
      g_assert_cmpint (wkbFlatten (OGR_G_GetGeometryType (polygon)), ==, wkbPolygon);
      OGR_G_GetEnvelope (polygon, &envelope);
      g_assert_cmpfloat_with_epsilon ((envelope.MaxX - envelope.MinX) * 111319.49,
          200.0, 0.2);
      g_assert_cmpfloat_with_epsilon ((envelope.MaxY - envelope.MinY) * 110574.28,
          200.0 / sqrt (3.0), 0.2);
      OGR_G_DestroyGeometry (polygon);
      gst_sample_unref (sample);
      fixture_clear (&fixture);
    }
  }
}

static void
test_dynamic_height (void)
{
  guint format_index;
  for (format_index = 0; format_index < G_N_ELEMENTS (formats); format_index++) {
    Fixture fixture = fixture_new (formats[format_index], formats[1], FALSE);
    OGRGeometryH point = OGR_G_CreateGeometry (wkbPoint25D);
    const gdouble heights[] = { 50.0, 200.0 };
    guint index;
    for (index = 0; index < G_N_ELEMENTS (heights); index++) {
      GstBuffer *buffer;
      GstSample *sample;
      OGRGeometryH polygon;
      OGREnvelope envelope;
      OGR_G_SetPoint (point, 0, 0, 0, heights[index]);
      buffer = geometry_buffer (formats[format_index], point);
      GST_BUFFER_PTS (buffer) = (index + 1) * GST_SECOND;
      g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (fixture.source), buffer), ==, GST_FLOW_OK);
      sample = gst_app_sink_try_pull_sample (GST_APP_SINK (fixture.sink), 3 * GST_SECOND);
      g_assert_nonnull (sample);
      g_assert_cmpuint (GST_BUFFER_PTS (gst_sample_get_buffer (sample)), ==, (index + 1) * GST_SECOND);
      polygon = sample_geometry (sample, formats[1]);
      g_assert_nonnull (polygon);
      OGR_G_GetEnvelope (polygon, &envelope);
      g_assert_cmpfloat_with_epsilon ((envelope.MaxX - envelope.MinX) * 111319.49,
          2.0 * heights[index], 0.2);
      OGR_G_DestroyGeometry (polygon);
      gst_sample_unref (sample);
    }
    OGR_G_DestroyGeometry (point);
    fixture_clear (&fixture);
  }
}

static void
test_invalid_geometry (void)
{
  Fixture fixture = fixture_new (formats[1], formats[1], FALSE);
  OGRGeometryH geometry = OGR_G_CreateGeometry (wkbLineString);
  GstBuffer *buffer;
  GstSample *sample;

  OGR_G_AddPoint_2D (geometry, 0, 0);
  OGR_G_AddPoint_2D (geometry, 1, 1);
  buffer = geometry_buffer (formats[1], geometry);
  OGR_G_DestroyGeometry (geometry);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (fixture.source), buffer), ==, GST_FLOW_OK);
  geometry = OGR_G_CreateGeometry (wkbPoint);
  OGR_G_SetPoint_2D (geometry, 0, 0, 0);
  buffer = geometry_buffer (formats[1], geometry);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (fixture.source), buffer), ==, GST_FLOW_OK);
  {
    const gdouble invalid_heights[] = { 0.0, -1.0, NAN, INFINITY };
    guint index;
    for (index = 0; index < G_N_ELEMENTS (invalid_heights); index++) {
      OGR_G_SetPoint (geometry, 0, 0, 0, invalid_heights[index]);
      buffer = geometry_buffer (formats[1], geometry);
      g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (fixture.source), buffer), ==, GST_FLOW_OK);
    }
  }
  OGR_G_SetPoint (geometry, 0, 179.9999, 0, 100);
  buffer = geometry_buffer (formats[1], geometry);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (fixture.source), buffer), ==, GST_FLOW_OK);
  OGR_G_SetPoint (geometry, 0, 0, 0, 100);
  buffer = geometry_buffer (formats[1], geometry);
  OGR_G_DestroyGeometry (geometry);
  GST_BUFFER_PTS (buffer) = 5 * GST_SECOND;
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (fixture.source), buffer), ==, GST_FLOW_OK);
  gst_app_src_end_of_stream (GST_APP_SRC (fixture.source));
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (fixture.sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  g_assert_cmpuint (GST_BUFFER_PTS (gst_sample_get_buffer (sample)), ==, 5 * GST_SECOND);
  gst_sample_unref (sample);
  g_assert_null (gst_app_sink_try_pull_sample (GST_APP_SINK (fixture.sink), 3 * GST_SECOND));
  g_assert_true (gst_app_sink_is_eos (GST_APP_SINK (fixture.sink)));
  fixture_clear (&fixture);
}

static void
test_settings (void)
{
  GstElement *element = gst_element_factory_make ("geocamerafootprint", NULL);
  g_assert_nonnull (element);
  g_assert_null (g_object_class_find_property (G_OBJECT_GET_CLASS (element), "height-above-ground"));
  g_assert_null (g_object_class_find_property (G_OBJECT_GET_CLASS (element), "height-from-point"));
  g_assert_cmpint (gst_element_set_state (element, GST_STATE_PAUSED), ==, GST_STATE_CHANGE_FAILURE);
  gst_element_set_state (element, GST_STATE_NULL);
  g_object_set (element, "hfov", G_PI, "vfov", 1.0, NULL);
  g_assert_cmpint (gst_element_set_state (element, GST_STATE_PAUSED), ==, GST_STATE_CHANGE_FAILURE);
  gst_element_set_state (element, GST_STATE_NULL);
  g_object_set (element, "hfov", 1.0, "aspect-ratio", 1.0, NULL);
  g_assert_cmpint (gst_element_set_state (element, GST_STATE_PAUSED), ==, GST_STATE_CHANGE_FAILURE);
  gst_element_set_state (element, GST_STATE_NULL);
  g_object_set (element, "vfov", 0.0, NULL);
  g_assert_cmpint (gst_element_set_state (element, GST_STATE_PAUSED), !=, GST_STATE_CHANGE_FAILURE);
  gst_element_set_state (element, GST_STATE_NULL);
  gst_object_unref (element);
}

static void
test_gml_crs (void)
{
  Fixture fixture = fixture_new (formats[2], formats[1], FALSE);
  const gchar *mismatched = "<gml:Point xmlns:gml=\"http://www.opengis.net/gml\" "
      "srsName=\"EPSG:3857\"><gml:coordinates>0,0,100</gml:coordinates></gml:Point>";
  const gchar *valid = "<gml:Point xmlns:gml=\"http://www.opengis.net/gml\" "
      "srsName=\"EPSG:4326\"><gml:coordinates>0,0,100</gml:coordinates></gml:Point>";
  GstBuffer *buffer = gst_buffer_new_allocate (NULL, strlen (mismatched), NULL);
  GstSample *sample;
  gst_buffer_fill (buffer, 0, mismatched, strlen (mismatched));
  GST_BUFFER_PTS (buffer) = GST_SECOND;
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (fixture.source), buffer), ==, GST_FLOW_OK);
  buffer = gst_buffer_new_allocate (NULL, strlen (valid), NULL);
  gst_buffer_fill (buffer, 0, valid, strlen (valid));
  GST_BUFFER_PTS (buffer) = 2 * GST_SECOND;
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (fixture.source), buffer), ==, GST_FLOW_OK);
  gst_app_src_end_of_stream (GST_APP_SRC (fixture.source));
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (fixture.sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  g_assert_cmpuint (GST_BUFFER_PTS (gst_sample_get_buffer (sample)), ==, 2 * GST_SECOND);
  gst_sample_unref (sample);
  g_assert_null (gst_app_sink_try_pull_sample (GST_APP_SINK (fixture.sink), 3 * GST_SECOND));
  fixture_clear (&fixture);
}

static void
test_geojson_feature (void)
{
  Fixture fixture = fixture_new (formats[0], formats[1], FALSE);
  const gchar *feature = "{\"type\":\"Feature\",\"properties\":{},"
        "\"geometry\":{\"type\":\"Point\",\"coordinates\":[0,0,100]}}";
      const gchar *point = "{\"type\":\"Point\",\"coordinates\":[0,0,100]}";
  GstBuffer *buffer = gst_buffer_new_allocate (NULL, strlen (feature), NULL);
  GstSample *sample;
  gst_buffer_fill (buffer, 0, feature, strlen (feature));
  GST_BUFFER_PTS (buffer) = GST_SECOND;
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (fixture.source), buffer), ==, GST_FLOW_OK);
  buffer = gst_buffer_new_allocate (NULL, strlen (point), NULL);
  gst_buffer_fill (buffer, 0, point, strlen (point));
  GST_BUFFER_PTS (buffer) = 2 * GST_SECOND;
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (fixture.source), buffer), ==, GST_FLOW_OK);
  gst_app_src_end_of_stream (GST_APP_SRC (fixture.source));
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (fixture.sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  g_assert_cmpuint (GST_BUFFER_PTS (gst_sample_get_buffer (sample)), ==, 2 * GST_SECOND);
  gst_sample_unref (sample);
  g_assert_null (gst_app_sink_try_pull_sample (GST_APP_SINK (fixture.sink), 3 * GST_SECOND));
  fixture_clear (&fixture);
}

static void
test_renegotiation (void)
{
  Fixture fixture = fixture_new (formats[1], formats[1], FALSE);
  GstCaps *caps = gst_caps_new_simple (formats[1], "crs", G_TYPE_STRING,
      "EPSG:4326", NULL);
  OGRGeometryH point = OGR_G_CreateGeometry (wkbPoint);
  GstSample *sample;
  GstBuffer *buffer;
  gint numerator, denominator;

  g_object_set (fixture.filter, "caps", caps, NULL);
  gst_caps_unref (caps);
  OGR_G_SetPoint (point, 0, 0, 0, 100);
  buffer = geometry_buffer (formats[1], point);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (fixture.source), buffer), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (fixture.sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  gst_sample_unref (sample);
  caps = gst_caps_new_simple (formats[1], "crs", G_TYPE_STRING, "EPSG:4326",
      "framerate", GST_TYPE_FRACTION, 20, 1, NULL);
  gst_app_src_set_caps (GST_APP_SRC (fixture.source), caps);
  gst_caps_unref (caps);
  buffer = geometry_buffer (formats[1], point);
  OGR_G_DestroyGeometry (point);
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (fixture.source), buffer), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (fixture.sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  g_assert_true (gst_structure_get_fraction (gst_caps_get_structure (
      gst_sample_get_caps (sample), 0), "framerate", &numerator, &denominator));
  g_assert_cmpint (numerator, ==, 20);
  g_assert_cmpint (denominator, ==, 1);
  gst_sample_unref (sample);
  fixture_clear (&fixture);
}

static void
test_raster_pipeline (void)
{
  const gchar *path = "/vsimem/geostream-footprint-test.tif";
  const gdouble transform[6] = { -0.02, 0.01, 0, 0.02, 0, -0.01 };
  const gfloat pixels[16] = { 42, 42, 42, 42, 42, 42, 42, 42,
      42, 42, 42, 42, 42, 42, 42, 42 };
  GDALDatasetH dataset;
  OGRSpatialReferenceH srs;
  gchar *projection = NULL;
  GstElement *pipeline, *source, *footprint, *query, *filter, *sink;
  GstCaps *caps;
  GstBuffer *buffer;
  GstSample *sample;
  GstMapInfo map;
  OGRGeometryH point;
  const GstMetaInfo *meta_info;

  GDALAllRegister ();
  dataset = GDALCreate (GDALGetDriverByName ("GTiff"), path, 4, 4, 1, GDT_Float32, NULL);
  g_assert_nonnull (dataset);
  g_assert_cmpint (GDALSetGeoTransform (dataset, (double *) transform), ==, CE_None);
  srs = OSRNewSpatialReference (NULL);
  g_assert_cmpint (OSRSetFromUserInput (srs, "EPSG:4326"), ==, OGRERR_NONE);
  g_assert_cmpint (OSRExportToWkt (srs, &projection), ==, OGRERR_NONE);
  g_assert_cmpint (GDALSetProjection (dataset, projection), ==, CE_None);
  CPLFree (projection);
  OSRDestroySpatialReference (srs);
  g_assert_cmpint (GDALRasterIO (GDALGetRasterBand (dataset, 1), GF_Write,
      0, 0, 4, 4, (void *) pixels, 4, 4, GDT_Float32, 0, 0), ==, CE_None);
  GDALClose (dataset);

  pipeline = gst_pipeline_new (NULL);
  source = gst_element_factory_make ("appsrc", NULL);
  footprint = gst_element_factory_make ("geocamerafootprint", NULL);
  query = gst_element_factory_make ("georasterquery", NULL);
  filter = gst_element_factory_make ("capsfilter", NULL);
  sink = gst_element_factory_make ("appsink", NULL);
  g_assert_nonnull (pipeline);
  g_assert_nonnull (source);
  g_assert_nonnull (footprint);
  g_assert_nonnull (query);
  g_assert_nonnull (filter);
  g_assert_nonnull (sink);
  caps = geometry_caps (formats[1]);
  gst_app_src_set_caps (GST_APP_SRC (source), caps);
  gst_caps_unref (caps);
  caps = gst_caps_new_simple ("application/x-georaster", "datatype", G_TYPE_STRING, "f32",
      "bands", G_TYPE_INT, 1, "width", G_TYPE_INT, 4, "height", G_TYPE_INT, 4,
      "framerate", GST_TYPE_FRACTION, 10, 1, "layout", G_TYPE_STRING, "pixel-interleaved", NULL);
  g_object_set (filter, "caps", caps, NULL);
  gst_caps_unref (caps);
  g_object_set (source, "format", GST_FORMAT_TIME, NULL);
  g_object_set (footprint, "hfov", 1.0, "vfov", 1.0, NULL);
  g_object_set (query, "dataset", path, NULL);
  g_object_set (sink, "sync", FALSE, NULL);
  gst_bin_add_many (GST_BIN (pipeline), source, footprint, query, filter, sink, NULL);
  g_assert_true (gst_element_link_many (source, footprint, query, filter, sink, NULL));
  g_assert_cmpint (gst_element_set_state (pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  point = OGR_G_CreateGeometry (wkbPoint);
  OGR_G_SetPoint (point, 0, 0, 0, 100);
  buffer = geometry_buffer (formats[1], point);
  OGR_G_DestroyGeometry (point);
  GST_BUFFER_PTS (buffer) = GST_SECOND;
  g_assert_cmpint (gst_app_src_push_buffer (GST_APP_SRC (source), buffer), ==, GST_FLOW_OK);
  sample = gst_app_sink_try_pull_sample (GST_APP_SINK (sink), 3 * GST_SECOND);
  g_assert_nonnull (sample);
  buffer = gst_sample_get_buffer (sample);
  g_assert_cmpuint (GST_BUFFER_PTS (buffer), ==, GST_SECOND);
  meta_info = gst_meta_get_info ("GstGeoRasterMeta");
  g_assert_nonnull (meta_info);
  g_assert_nonnull (gst_buffer_get_meta (buffer, meta_info->api));
  g_assert_true (gst_buffer_map (buffer, &map, GST_MAP_READ));
  g_assert_cmpuint (map.size, ==, 16 * sizeof (gfloat));
  g_assert_cmpfloat (((const gfloat *) map.data)[5], ==, 42.0);
  gst_buffer_unmap (buffer, &map);
  gst_sample_unref (sample);
  gst_element_set_state (pipeline, GST_STATE_NULL);
  gst_object_unref (pipeline);
  VSIUnlink (path);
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
  g_test_add_func ("/footprint/formats", test_formats);
  g_test_add_func ("/footprint/dynamic-height", test_dynamic_height);
  g_test_add_func ("/footprint/invalid-geometry", test_invalid_geometry);
  g_test_add_func ("/footprint/settings", test_settings);
  g_test_add_func ("/footprint/gml-crs", test_gml_crs);
  g_test_add_func ("/footprint/geojson-feature", test_geojson_feature);
  g_test_add_func ("/footprint/renegotiation", test_renegotiation);
  g_test_add_func ("/footprint/raster-pipeline", test_raster_pipeline);
  result = g_test_run ();
  gst_object_unref (plugin);
  return result;
}