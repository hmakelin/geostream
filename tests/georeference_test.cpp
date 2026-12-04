#include "gstgeorastermeta.h"

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/video/video.h>
#include <gdal/cpl_conv.h>
#include <gdal/cpl_vsi.h>
#include <gdal/gdal.h>
#include <gdal/ogr_api.h>
#include <gdal/ogr_srs_api.h>
#include <opencv2/imgproc.hpp>

#include <cmath>
#include <cstring>

namespace {

void check_point(GstSample* sample, GstClockTime pts = GST_SECOND) {
  const GstStructure* caps = gst_caps_get_structure(gst_sample_get_caps(sample), 0);
  g_assert_cmpstr(gst_structure_get_name(caps), ==, "application/x-wkb");
  g_assert_cmpstr(gst_structure_get_string(caps, "crs"), ==, "EPSG:4326");
  GstBuffer* buffer = gst_sample_get_buffer(sample);
  g_assert_cmpuint(GST_BUFFER_PTS(buffer), ==, pts);
  g_assert_cmpuint(GST_BUFFER_DURATION(buffer), ==, GST_SECOND / 5);
  GstMapInfo map;
  g_assert_true(gst_buffer_map(buffer, &map, GST_MAP_READ));
  OGRGeometryH point = nullptr;
  g_assert_cmpint(OGR_G_CreateFromWkb(map.data, nullptr, &point, map.size), ==, OGRERR_NONE);
  g_assert_cmpint(OGR_G_GetGeometryType(point), ==, wkbPoint);
  g_assert_cmpint(OGR_G_GetCoordinateDimension(point), ==, 2);
  constexpr double pixel_degrees = 1.0 / 111319.49079327358;
  g_assert_cmpfloat(std::abs(OGR_G_GetX(point, 0) - 320 * pixel_degrees), <, 50 * pixel_degrees);
  g_assert_cmpfloat(std::abs(OGR_G_GetY(point, 0) - 240 * pixel_degrees), <, 50 * pixel_degrees);
  OGR_G_DestroyGeometry(point);
  gst_buffer_unmap(buffer, &map);
}

void check_raster(GstSample* sample, const cv::Mat& image, GstClockTime pts = GST_SECOND) {
  const GstStructure* caps = gst_caps_get_structure(gst_sample_get_caps(sample), 0);
  g_assert_cmpstr(gst_structure_get_name(caps), ==, "application/x-georaster");
  g_assert_cmpstr(gst_structure_get_string(caps, "datatype"), ==, "u8");
  GstBuffer* buffer = gst_sample_get_buffer(sample);
  g_assert_cmpuint(GST_BUFFER_PTS(buffer), ==, pts);
  g_assert_cmpuint(gst_buffer_get_size(buffer), ==, image.total());
  GstMapInfo map;
  g_assert_true(gst_buffer_map(buffer, &map, GST_MAP_READ));
  g_assert_cmpmem(map.data, map.size, image.data, image.total());
  gst_buffer_unmap(buffer, &map);
  auto* meta = reinterpret_cast<GstGeoRasterMeta*>(
      gst_buffer_get_meta(buffer, g_type_from_name("GstGeoRasterMetaAPI")));
  g_assert_nonnull(meta);
  g_assert_cmpstr(meta->crs, ==, "EPSG:3857");
  const double* t = meta->geotransform;
  for (int i = 0; i < 6; ++i) g_assert_true(std::isfinite(t[i]));
  g_assert_cmpfloat(std::abs(t[1] * t[5] - t[2] * t[4]), >, 1e-18);
  const double x = t[0] + 320 * t[1] + 240 * t[2];
  const double y = t[3] + 320 * t[4] + 240 * t[5];
  g_assert_cmpfloat(std::abs(x - 320), <, 50);
  g_assert_cmpfloat(std::abs(y - 240), <, 50);
  g_assert_cmpfloat(t[1], >, 0);
  g_assert_cmpfloat(t[5], <, 0);
  g_assert_cmpfloat(std::abs(t[1] - 1), <, 0.2);
  g_assert_cmpfloat(std::abs(t[5] + 1), <, 0.2);
}

GstBuffer* raster_buffer(const cv::Mat& image, guint64 id, bool native, bool dem) {
  GstBuffer* buffer = gst_buffer_new_allocate(nullptr, image.total() * image.elemSize(), nullptr);
  g_assert_nonnull(buffer);
  gst_buffer_fill(buffer, 0, image.data, image.total() * image.elemSize());
  GST_BUFFER_PTS(buffer) = GST_SECOND;
  GST_BUFFER_DURATION(buffer) = GST_SECOND / 5;
  if (native) {
    const GstMetaInfo* info = gst_meta_get_info("GstGeoRasterMeta");
    g_assert_nonnull(info);
    auto* meta = reinterpret_cast<GstGeoRasterMeta*>(gst_buffer_add_meta(buffer, info, nullptr));
    g_assert_nonnull(meta);
    meta->crs = g_strdup("EPSG:4326");
    constexpr double pixel = 1.0 / 111319.49079327358;
    const double transform[] = {0, pixel, 0, 480 * pixel, 0, -pixel};
    std::memcpy(meta->geotransform, transform, sizeof(transform));
    meta->query_id = id;
    meta->has_nodata = dem;
    meta->nodata = -9999;
  } else {
    auto* meta = gst_buffer_add_custom_meta(buffer, "GstGeoReferenceMeta");
    g_assert_nonnull(meta);
    gst_structure_set(gst_custom_meta_get_structure(meta),
        "crs", G_TYPE_STRING, "EPSG:3857",
        "west", G_TYPE_DOUBLE, 0.0, "south", G_TYPE_DOUBLE, 0.0,
        "east", G_TYPE_DOUBLE, 640.0, "north", G_TYPE_DOUBLE, 480.0,
        "request-id", G_TYPE_UINT64, id,
        "elevation-units", G_TYPE_STRING, "metres",
        "vertical-datum", G_TYPE_STRING, "test-datum", nullptr);
  }
  return buffer;
}

void check_frame(GstSample* sample, GstClockTime pts = GST_SECOND) {
  GstCaps* caps = gst_sample_get_caps(sample);
  g_assert_true(gst_caps_is_fixed(caps));
  g_assert_cmpstr(gst_structure_get_name(gst_caps_get_structure(caps, 0)), ==, "application/x-mavlink");
  GstBuffer* buffer = gst_sample_get_buffer(sample);
  g_assert_cmpuint(GST_BUFFER_PTS(buffer), ==, pts);
  GstMapInfo map;
  g_assert_true(gst_buffer_map(buffer, &map, GST_MAP_READ));
  g_assert_cmpuint(map.size, >=, 43);
  g_assert_cmpuint(map.data[0], ==, 0xfd);
  g_assert_cmpuint(map.data[7], ==, 75);
  g_assert_cmpuint(GST_READ_UINT16_LE(map.data + 38), ==, 43003);
  g_assert_cmpuint(map.data[5], ==, 42);
  g_assert_cmpuint(map.data[40], ==, 7);
  guint32 delay_bits = GST_READ_UINT32_LE(map.data + 14);
  float delay;
  std::memcpy(&delay, &delay_bits, sizeof(delay));
  g_assert_cmpfloat(delay, >, 0);
  const double latitude = static_cast<gint32>(GST_READ_UINT32_LE(map.data + 26)) / 1e7;
  const double longitude = static_cast<gint32>(GST_READ_UINT32_LE(map.data + 30)) / 1e7;
  constexpr double pixel_degrees = 1.0 / 111319.49079327358;
  g_assert_cmpfloat(std::abs(latitude - 240 * pixel_degrees), <, 50 * pixel_degrees);
  g_assert_cmpfloat(std::abs(longitude - 320 * pixel_degrees), <, 50 * pixel_degrees);
  guint16 crc = 0xffff;
  for (gsize i = 1; i < map.size - 2; ++i) {
    crc ^= map.data[i];
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0x8408 : 0);
  }
  crc ^= 158;
  for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0x8408 : 0);
  g_assert_cmpuint(GST_READ_UINT16_LE(map.data + map.size - 2), ==, crc);
  gst_buffer_unmap(buffer, &map);
}

void pipeline_test(bool native, bool no_match, bool mismatch) {
  const gchar* model = g_getenv("GEOSTREAM_MODEL_PATH");
  if (!model || !*model) {
    g_test_skip("Set GEOSTREAM_MODEL_PATH to a MatchAnything ONNX model");
    return;
  }
  GError* error = nullptr;
  const char* dem_caps = native
      ? "application/x-georaster,datatype=f32,bands=1,layout=pixel-interleaved,width=640,height=480"
      : "application/x-geodem,format=F32LE,width=640,height=480";
  gchar* desc = g_strdup_printf(
      "appsrc name=q format=time caps=video/x-raw,format=GRAY8,width=640,height=480,framerate=5/1 ! m.query "
      "appsrc name=o format=time caps=video/x-raw,format=GRAY8,width=640,height=480,framerate=5/1 ! m.ortho "
      "appsrc name=d format=time caps=%s ! m.dem "
      "georeference name=m ! appsink name=out sync=false async=false "
      "m.visualization ! appsink name=viz sync=false async=false "
      "m.raster ! appsink name=raster sync=false async=false", dem_caps);
  GstElement* pipeline = gst_parse_launch(desc, &error);
  g_free(desc);
  g_assert_no_error(error);
  g_assert_nonnull(pipeline);
  GstElement* matcher = gst_bin_get_by_name(GST_BIN(pipeline), "m");
  g_object_set(matcher, "model-path", model, "focal-length-x", 500.0,
      "focal-length-y", 500.0, "min-confidence", no_match ? 1.0 : 0.1,
      "visualize-matches", TRUE, nullptr);
  auto* q = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(pipeline), "q"));
  auto* o = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(pipeline), "o"));
  auto* d = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(pipeline), "d"));
  auto* out = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "out"));
  auto* viz = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "viz"));
  auto* raster = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "raster"));
  g_assert_cmpint(gst_element_set_state(pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  cv::Mat small(120, 160, CV_8UC1), image;
  cv::RNG rng(1234);
  rng.fill(small, cv::RNG::UNIFORM, 0, 255);
  cv::resize(small, image, {640, 480}, 0, 0, cv::INTER_LINEAR);
  cv::Mat elevation(480, 640, CV_32FC1, cv::Scalar(100));
  g_assert_cmpint(gst_app_src_push_buffer(q, raster_buffer(image, 0, false, false)), ==, GST_FLOW_OK);
  g_assert_cmpint(gst_app_src_push_buffer(o, raster_buffer(image, 42, native, false)), ==, GST_FLOW_OK);
  g_assert_cmpint(gst_app_src_push_buffer(d, raster_buffer(elevation, mismatch ? 43 : 42, native, true)), ==, GST_FLOW_OK);
  for (auto* source : {q, o, d}) gst_app_src_end_of_stream(source);
  GstSample* visual = gst_app_sink_try_pull_sample(viz, mismatch ? 5 * GST_SECOND : 90 * GST_SECOND);
  GstSample* result = gst_app_sink_try_pull_sample(out, mismatch ? 0 : 90 * GST_SECOND);
  if (mismatch) {
    g_assert_null(visual);
    g_assert_null(result);
    GstBus* bus = gst_element_get_bus(pipeline);
    GstMessage* message = gst_bus_timed_pop_filtered(bus, GST_SECOND, GST_MESSAGE_ERROR);
    g_assert_nonnull(message);
    gst_message_unref(message);
    gst_object_unref(bus);
  } else {
    g_assert_nonnull(visual);
    GstVideoInfo info;
    g_assert_true(gst_video_info_from_caps(&info, gst_sample_get_caps(visual)));
    g_assert_cmpint(GST_VIDEO_INFO_FORMAT(&info), ==, GST_VIDEO_FORMAT_BGR);
    g_assert_cmpint(GST_VIDEO_INFO_WIDTH(&info), ==, 1280);
    GstBuffer* buffer = gst_sample_get_buffer(visual);
    auto* meta = gst_buffer_get_custom_meta(buffer, "GstGeoMatchMeta");
    g_assert_nonnull(meta);
    g_assert_cmpstr(gst_structure_get_string(gst_custom_meta_get_structure(meta), "status"),
        ==, no_match ? "no-match" : "matched");
    if (no_match) {
      g_assert_null(result);
      g_assert_null(gst_app_sink_try_pull_sample(raster, 5 * GST_SECOND));
      g_assert_true(gst_app_sink_is_eos(raster));
    } else {
      g_assert_nonnull(result);
      check_point(result);
      GstSample* raster_sample = gst_app_sink_try_pull_sample(raster, 90 * GST_SECOND);
      g_assert_nonnull(raster_sample);
      check_raster(raster_sample, image);
      gst_sample_unref(raster_sample);
    }
  }
  if (visual) gst_sample_unref(visual);
  if (result) gst_sample_unref(result);
  gst_element_set_state(pipeline, GST_STATE_NULL);
  for (auto* object : {GST_OBJECT(matcher), GST_OBJECT(q), GST_OBJECT(o), GST_OBJECT(d),
                       GST_OBJECT(out), GST_OBJECT(viz), GST_OBJECT(raster), GST_OBJECT(pipeline)})
    gst_object_unref(object);
}

void test_contract() {
  GstElement* element = gst_element_factory_make("georeference", nullptr);
  g_assert_nonnull(element);
  g_assert_cmpstr(G_OBJECT_TYPE_NAME(element), ==, "GstGeoReference");
  g_assert_nonnull(gst_meta_get_info("GstGeoReferenceMeta"));
  g_assert_nonnull(gst_meta_get_info("GstGeoMatchMeta"));
  for (const char* name : {"query", "ortho", "dem", "src", "visualization", "raster"}) {
    GstPad* pad = gst_element_get_static_pad(element, name);
    g_assert_nonnull(pad);
    gst_object_unref(pad);
  }
  GstPad* src = gst_element_get_static_pad(element, "src");
  GstCaps* caps = gst_pad_query_caps(src, nullptr);
  GstCaps* expected = gst_caps_from_string("application/x-wkb,crs=(string)EPSG:4326");
  g_assert_true(gst_caps_is_equal(caps, expected));
  gst_caps_unref(expected);
  gst_caps_unref(caps);
  gst_object_unref(src);
  GstPad* dem = gst_element_get_static_pad(element, "dem");
  caps = gst_pad_query_caps(dem, nullptr);
  expected = gst_caps_from_string(
      "application/x-geodem,format=F32LE,width=640,height=480");
  g_assert_true(gst_caps_is_subset(expected, caps));
  gst_caps_unref(expected);
  gst_caps_unref(caps);
  gst_object_unref(dem);
  g_assert_null(g_object_class_find_property(G_OBJECT_GET_CLASS(element), "udp-port"));
  g_assert_null(g_object_class_find_property(G_OBJECT_GET_CLASS(element), "mavlink-host"));
  g_assert_null(g_object_class_find_property(G_OBJECT_GET_CLASS(element), "system-id"));
  gst_object_unref(element);
}

void test_raster_query_pipeline() {
  const gchar* model = g_getenv("GEOSTREAM_MODEL_PATH");
  if (!model || !*model) {
    g_test_skip("Set GEOSTREAM_MODEL_PATH to a MatchAnything ONNX model");
    return;
  }
  GDALAllRegister();
  GDALDriverH driver = GDALGetDriverByName("GTiff");
  g_assert_nonnull(driver);
  cv::Mat small(120, 160, CV_8UC1), image;
  cv::RNG rng(1234);
  rng.fill(small, cv::RNG::UNIFORM, 0, 255);
  cv::resize(small, image, {640, 480}, 0, 0, cv::INTER_LINEAR);
  cv::Mat elevation(480, 640, CV_32FC1, cv::Scalar(100));
  constexpr double pixel = 1.0 / 111319.49079327358;
  double transform[] = {0, pixel, 0, 480 * pixel, 0, -pixel};
  OGRSpatialReferenceH srs = OSRNewSpatialReference(nullptr);
  g_assert_cmpint(OSRSetFromUserInput(srs, "EPSG:4326"), ==, OGRERR_NONE);
  char* wkt = nullptr;
  g_assert_cmpint(OSRExportToWkt(srs, &wkt), ==, OGRERR_NONE);
  for (int i = 0; i < 2; ++i) {
    const char* path = i == 0 ? "/vsimem/georeference-ortho.tif" : "/vsimem/georeference-dem.tif";
    GDALDatasetH dataset = GDALCreate(driver, path, 640, 480, 1, i == 0 ? GDT_Byte : GDT_Float32, nullptr);
    g_assert_nonnull(dataset);
    g_assert_cmpint(GDALSetGeoTransform(dataset, transform), ==, CE_None);
    g_assert_cmpint(GDALSetProjection(dataset, wkt), ==, CE_None);
    g_assert_cmpint(GDALRasterIO(GDALGetRasterBand(dataset, 1), GF_Write, 0, 0, 640, 480,
        i == 0 ? image.data : elevation.data, 640, 480, i == 0 ? GDT_Byte : GDT_Float32, 0, 0), ==, CE_None);
    GDALClose(dataset);
  }
  CPLFree(wkt);
  OSRDestroySpatialReference(srs);
  GError* error = nullptr;
  GstElement* pipeline = gst_parse_launch(
      "appsrc name=q format=time caps=video/x-raw,format=GRAY8,width=640,height=480,framerate=5/1 ! m.query "
      "appsrc name=geometry format=time caps=application/geo+json,crs=OGC:CRS84 ! tee name=t "
      "t. ! queue ! georasterquery dataset=/vsimem/georeference-ortho.tif ! "
      "video/x-raw,format=GRAY8,width=640,height=480,framerate=5/1 ! m.ortho "
      "t. ! queue ! georasterquery dataset=/vsimem/georeference-dem.tif ! "
      "application/x-georaster,datatype=f32,bands=1,layout=pixel-interleaved,width=640,height=480,framerate=5/1 ! m.dem "
      "georeference name=m ! tee name=p "
      "p. ! queue ! appsink name=out sync=false async=false "
      "p. ! queue ! geo2mav message=43003 target-system=7 system-id=42 ! appsink name=mav sync=false async=false "
      "m.raster ! queue ! appsink name=raster sync=false async=false "
      "m.visualization ! appsink name=viz sync=false async=false", &error);
  g_assert_no_error(error);
  g_assert_nonnull(pipeline);
  GstElement* matcher = gst_bin_get_by_name(GST_BIN(pipeline), "m");
  g_object_set(matcher, "model-path", model, "focal-length-x", 500.0,
      "focal-length-y", 500.0, nullptr);
  auto* q = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(pipeline), "q"));
  auto* geometry = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(pipeline), "geometry"));
  auto* out = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "out"));
  auto* viz = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "viz"));
  auto* mav = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "mav"));
  auto* raster = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "raster"));
  g_assert_cmpint(gst_element_set_state(pipeline, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
  GstBuffer* query = gst_buffer_new_allocate(nullptr, image.total(), nullptr);
  gst_buffer_fill(query, 0, image.data, image.total());
  GST_BUFFER_PTS(query) = 0;
  GST_BUFFER_DURATION(query) = GST_SECOND / 5;
  gchar* polygon = g_strdup_printf(
      "{\"type\":\"Polygon\",\"coordinates\":[[[0,0],[%.16f,0],[%.16f,%.16f],[0,%.16f],[0,0]]]}",
      640 * pixel, 640 * pixel, 480 * pixel, 480 * pixel);
  GstBuffer* region = gst_buffer_new_allocate(nullptr, strlen(polygon), nullptr);
  gst_buffer_fill(region, 0, polygon, strlen(polygon));
  g_free(polygon);
  GST_BUFFER_PTS(region) = 0;
  GST_BUFFER_DURATION(region) = GST_SECOND / 5;
  g_assert_cmpint(gst_app_src_push_buffer(q, query), ==, GST_FLOW_OK);
  g_assert_cmpint(gst_app_src_push_buffer(geometry, region), ==, GST_FLOW_OK);
  gst_app_src_end_of_stream(q);
  gst_app_src_end_of_stream(geometry);
  GstSample* result = gst_app_sink_try_pull_sample(out, 90 * GST_SECOND);
  g_assert_nonnull(result);
  check_point(result, 0);
  gst_sample_unref(result);
  result = gst_app_sink_try_pull_sample(mav, 90 * GST_SECOND);
  g_assert_nonnull(result);
  check_frame(result, 0);
  gst_sample_unref(result);
  result = gst_app_sink_try_pull_sample(raster, 90 * GST_SECOND);
  g_assert_nonnull(result);
  check_raster(result, image, 0);
  gst_sample_unref(result);
  g_assert_null(gst_app_sink_try_pull_sample(viz, 10 * GST_SECOND));
  g_assert_true(gst_app_sink_is_eos(viz));
  gst_element_set_state(pipeline, GST_STATE_NULL);
  for (auto* object : {GST_OBJECT(matcher), GST_OBJECT(q), GST_OBJECT(geometry),
                       GST_OBJECT(out), GST_OBJECT(viz), GST_OBJECT(mav),
                       GST_OBJECT(raster), GST_OBJECT(pipeline)})
    gst_object_unref(object);
  VSIUnlink("/vsimem/georeference-ortho.tif");
  VSIUnlink("/vsimem/georeference-dem.tif");
}
}

int main(int argc, char** argv) {
  gst_init(&argc, &argv);
  GError* error = nullptr;
  GstPlugin* plugin = gst_plugin_load_file(GEOSTREAM_PLUGIN_FILE, &error);
  g_assert_no_error(error);
  g_assert_nonnull(plugin);
  g_test_init(&argc, &argv, nullptr);
  g_test_add_func("/georeference/contract", test_contract);
  g_test_add_func("/georeference/raster-query", test_raster_query_pipeline);
  g_test_add_func("/georeference/native", [] { pipeline_test(true, false, false); });
  g_test_add_func("/georeference/custom-meta", [] { pipeline_test(false, false, false); });
  g_test_add_func("/georeference/no-match", [] { pipeline_test(true, true, false); });
  g_test_add_func("/georeference/mismatched-id", [] { pipeline_test(true, false, true); });
  int result = g_test_run();
  gst_object_unref(plugin);
  return result;
}
