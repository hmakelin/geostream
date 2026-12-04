#include "matchanything.hpp"
#include "gstgeorastermeta.h"
#include "gstgeoreference.h"

#include <gst/base/gstaggregator.h>
#include <gst/video/video.h>
#include <gdal/ogr_srs_api.h>
#include <gdal/ogr_api.h>
#include <opencv2/imgproc.hpp>

#include <cmath>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace {
constexpr const char* kGeoMeta = "GstGeoReferenceMeta";
constexpr const char* kMatchMeta = "GstGeoMatchMeta";
constexpr const char* kCaptureMeta = "GstGeoCaptureTimeMeta";
constexpr GParamFlags kFlags = static_cast<GParamFlags>(
    G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY);
using Buffer = std::unique_ptr<GstBuffer, decltype(&gst_buffer_unref)>;

const GstStructure* geo(GstBuffer* buffer) {
  auto* meta = gst_buffer_get_custom_meta(buffer, kGeoMeta);
  if (!meta) throw std::invalid_argument("Reference requires GstGeoReferenceMeta");
  return gst_custom_meta_get_structure(meta);
}

double number(const GstStructure* fields, const char* name) {
  double result;
  if (!gst_structure_get_double(fields, name, &result) || !std::isfinite(result)) {
    throw std::invalid_argument(std::string("Missing/nonfinite geo field: ") + name);
  }
  return result;
}

struct Grid {
  double west, south, east, north, dx, dy;
  std::string crs;
  guint64 id;
  bool has_id;
  bool has_nodata;
  double nodata;
};

Grid grid(GstBuffer* buffer, int width, int height) {
  if (const auto* meta = gst_buffer_get_geo_raster_meta(buffer)) {
    const auto* t = meta->geotransform;
    if (!meta->crs || !*meta->crs || !std::isfinite(t[0]) || !std::isfinite(t[1]) ||
        !std::isfinite(t[3]) || !std::isfinite(t[5]) || t[2] != 0 || t[4] != 0 ||
        t[1] <= 0 || t[5] >= 0) {
      throw std::invalid_argument("Raster requires a north-up geotransform and CRS");
    }
    return {t[0], t[3] + height * t[5], t[0] + width * t[1], t[3],
            t[1], -t[5], meta->crs, meta->query_id, true, meta->has_nodata != FALSE, meta->nodata};
  }
  const auto* fields = geo(buffer);
  const char* crs = gst_structure_get_string(fields, "crs");
  if (!crs || std::strcmp(crs, "EPSG:3857")) throw std::invalid_argument("Expected EPSG:3857 references");
  Grid result{number(fields, "west"), number(fields, "south"),
               number(fields, "east"), number(fields, "north"), 0, 0,
               crs, 0, false, false, 0};
  if (result.east <= result.west || result.north <= result.south) {
    throw std::invalid_argument("Reference bbox dimensions must be positive");
  }
  result.dx = (result.east - result.west) / width;
  result.dy = (result.north - result.south) / height;
  result.has_id = gst_structure_get_uint64(fields, "request-id", &result.id);
  return result;
}

struct Transform {
  OGRSpatialReferenceH source = nullptr, target = nullptr;
  OGRCoordinateTransformationH operation = nullptr;
  Transform(const std::string& from, const char* to) {
    source = OSRNewSpatialReference(nullptr);
    target = OSRNewSpatialReference(nullptr);
    if (!source || !target || OSRSetFromUserInput(source, from.c_str()) != OGRERR_NONE ||
        OSRSetFromUserInput(target, to) != OGRERR_NONE) {
      if (source) OSRDestroySpatialReference(source);
      if (target) OSRDestroySpatialReference(target);
      throw std::invalid_argument("Invalid raster CRS");
    }
    OSRSetAxisMappingStrategy(source, OAMS_TRADITIONAL_GIS_ORDER);
    OSRSetAxisMappingStrategy(target, OAMS_TRADITIONAL_GIS_ORDER);
    operation = OCTNewCoordinateTransformation(source, target);
    if (!operation) {
      OSRDestroySpatialReference(source);
      OSRDestroySpatialReference(target);
      throw std::invalid_argument("Cannot create raster CRS transformation");
    }
  }
  ~Transform() {
    OCTDestroyCoordinateTransformation(operation);
    OSRDestroySpatialReference(source);
    OSRDestroySpatialReference(target);
  }
  bool apply(double& x, double& y) const {
    return OCTTransform(operation, 1, &x, &y, nullptr) && std::isfinite(x) && std::isfinite(y);
  }
};

struct GlobalPosition { double latitude, longitude; };
GlobalPosition global_position(double origin_x, double origin_y, double east, double south) {
  constexpr double radius = 6378137.0;
  const double latitude = std::atan(std::sinh(origin_y / radius));
  const double scale = std::cos(latitude);
  if (!std::isfinite(origin_x) || !std::isfinite(origin_y) ||
      !std::isfinite(east) || !std::isfinite(south) ||
      std::abs(latitude) > 85.05112878 * G_PI / 180 || scale <= 0)
    throw std::invalid_argument("Invalid Web Mercator pose");
  const double x = origin_x + east / scale;
  const double y = origin_y - south / scale;
  if (std::abs(y / radius) > G_PI) throw std::invalid_argument("Pose outside Web Mercator");
  return {std::atan(std::sinh(y / radius)) * 180 / G_PI,
          std::remainder(x / radius * 180 / G_PI, 360.0)};
}

cv::Mat read_gray(GstAggregatorPad* pad, GstBuffer* buffer) {
  GstCaps* caps = gst_pad_get_current_caps(GST_PAD(pad));
  GstVideoInfo info;
  const bool valid = caps && gst_video_info_from_caps(&info, caps);
  if (caps) gst_caps_unref(caps);
  if (!valid || GST_VIDEO_INFO_FORMAT(&info) != GST_VIDEO_FORMAT_GRAY8) {
    throw std::invalid_argument("Image inputs require negotiated GRAY8");
  }
  GstVideoFrame frame;
  if (!gst_video_frame_map(&frame, &info, buffer, GST_MAP_READ)) {
    throw std::runtime_error("Could not map image buffer");
  }
  cv::Mat result;
  try {
    result = cv::Mat(info.height, info.width, CV_8UC1,
                      GST_VIDEO_FRAME_PLANE_DATA(&frame, 0),
                      GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0)).clone();
  } catch (const cv::Exception&) {
    gst_video_frame_unmap(&frame);
    throw;
  }
  gst_video_frame_unmap(&frame);
  return result;
}

cv::Mat read_dem(GstAggregatorPad* pad, GstBuffer* buffer) {
  GstCaps* caps = gst_pad_get_current_caps(GST_PAD(pad));
  int width = 0, height = 0;
  const bool valid = caps &&
      gst_structure_get_int(gst_caps_get_structure(caps, 0), "width", &width) &&
      gst_structure_get_int(gst_caps_get_structure(caps, 0), "height", &height);
  if (caps) gst_caps_unref(caps);
  if (!valid || width < 1 || height < 1 ||
      gst_buffer_get_size(buffer) != static_cast<gsize>(width) * height * sizeof(float)) {
    throw std::invalid_argument("DEM must be tightly packed F32LE matching negotiated dimensions");
  }
  if (!gst_buffer_get_geo_raster_meta(buffer)) {
    const auto* fields = geo(buffer);
    const char* units = gst_structure_get_string(fields, "elevation-units");
    const char* datum = gst_structure_get_string(fields, "vertical-datum");
    if (!units || std::strcmp(units, "metres") || !datum || !*datum)
      throw std::invalid_argument("DEM metadata requires elevation-units=metres and vertical-datum");
  }
  cv::Mat result(height, width, CV_32FC1);
  gst_buffer_extract(buffer, 0, result.data, gst_buffer_get_size(buffer));
  for (int row = 0; row < height; ++row) {
    for (int col = 0; col < width; ++col) {
      guint32 bits;
      std::memcpy(&bits, &result.at<float>(row, col), 4);
      if (!gst_buffer_get_geo_raster_meta(buffer)) bits = GUINT32_FROM_LE(bits);
      std::memcpy(&result.at<float>(row, col), &bits, 4);
    }
  }
  return result;
}

GstClockTime running_time(GstAggregatorPad* pad, GstBuffer* buffer) {
  if (pad->segment.format != GST_FORMAT_TIME || !GST_BUFFER_PTS_IS_VALID(buffer)) {
    throw std::invalid_argument("All inputs require TIME segments and valid PTS");
  }
  const auto time = gst_segment_to_running_time(&pad->segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer));
  if (!GST_CLOCK_TIME_IS_VALID(time)) throw std::invalid_argument("PTS is outside the input segment");
  return time;
}
}  // namespace

typedef struct _GstGeoReference {
  GstAggregator parent;
  GstAggregatorPad *query, *ortho, *dem;
  gchar* model_path;
  guint tolerance_ms;
  gdouble minimum_confidence, reprojection_error, fx, fy, cx, cy;
  gboolean lock_orientation, visualize_matches;
  geostream::MatchAnything* model;
  GstPad* visualization;
  gboolean visualization_started;
  GstPad* raster;
  gboolean raster_started;
} GstGeoReference;

typedef struct _GstGeoReferenceClass {
  GstAggregatorClass parent_class;
} GstGeoReferenceClass;

G_DEFINE_TYPE(GstGeoReference, gst_geo_reference, GST_TYPE_AGGREGATOR)

enum { PROP_0, PROP_MODEL, PROP_CONFIDENCE, PROP_ERROR, PROP_TOLERANCE,
       PROP_FX, PROP_FY, PROP_CX, PROP_CY, PROP_LOCK, PROP_VISUALIZE };

#define GRAY_CAPS "video/x-raw,format=GRAY8,width=(int)[1,8192],height=(int)[1,8192]"
static GstStaticPadTemplate query_template = GST_STATIC_PAD_TEMPLATE(
    "query", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(GRAY_CAPS));
static GstStaticPadTemplate ortho_template = GST_STATIC_PAD_TEMPLATE(
    "ortho", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(GRAY_CAPS));
static GstStaticPadTemplate dem_template = GST_STATIC_PAD_TEMPLATE(
    "dem", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(
    "application/x-geodem,format=F32LE,width=(int)[1,8192],height=(int)[1,8192];"
    "application/x-georaster,datatype=f32,bands=(int)1,layout=pixel-interleaved,width=(int)[1,8192],height=(int)[1,8192]"));
static GstStaticPadTemplate result_template = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("application/x-wkb,crs=(string)EPSG:4326"));
static GstStaticPadTemplate visualization_template = GST_STATIC_PAD_TEMPLATE(
    "visualization", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(
    "video/x-raw,format=(string){GRAY8,BGR},width=(int)[1,16384],height=(int)[1,8192]"));
static GstStaticPadTemplate raster_template = GST_STATIC_PAD_TEMPLATE(
    "raster", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(
    "application/x-georaster,datatype=(string)u8,bands=(int)1,layout=(string)pixel-interleaved,"
    "width=(int)[1,8192],height=(int)[1,8192]"));

static void set_property(GObject* object, guint id, const GValue* value, GParamSpec* pspec) {
  auto* self = reinterpret_cast<GstGeoReference*>(object);
  if (GST_STATE(self) > GST_STATE_READY) {
    GST_WARNING_OBJECT(self, "Change matcher properties only in NULL or READY");
    return;
  }
  switch (id) {
    case PROP_MODEL: g_free(self->model_path); self->model_path = g_value_dup_string(value); break;
    case PROP_CONFIDENCE: self->minimum_confidence = g_value_get_double(value); break;
    case PROP_ERROR: self->reprojection_error = g_value_get_double(value); break;
    case PROP_TOLERANCE: self->tolerance_ms = g_value_get_uint(value); break;
    case PROP_FX: self->fx = g_value_get_double(value); break;
    case PROP_FY: self->fy = g_value_get_double(value); break;
    case PROP_CX: self->cx = g_value_get_double(value); break;
    case PROP_CY: self->cy = g_value_get_double(value); break;
    case PROP_LOCK: self->lock_orientation = g_value_get_boolean(value); break;
    case PROP_VISUALIZE: self->visualize_matches = g_value_get_boolean(value); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID(object, id, pspec);
  }
}

static void get_property(GObject* object, guint id, GValue* value, GParamSpec* pspec) {
  auto* self = reinterpret_cast<GstGeoReference*>(object);
  switch (id) {
    case PROP_MODEL: g_value_set_string(value, self->model_path); break;
    case PROP_CONFIDENCE: g_value_set_double(value, self->minimum_confidence); break;
    case PROP_ERROR: g_value_set_double(value, self->reprojection_error); break;
    case PROP_TOLERANCE: g_value_set_uint(value, self->tolerance_ms); break;
    case PROP_FX: g_value_set_double(value, self->fx); break;
    case PROP_FY: g_value_set_double(value, self->fy); break;
    case PROP_CX: g_value_set_double(value, self->cx); break;
    case PROP_CY: g_value_set_double(value, self->cy); break;
    case PROP_LOCK: g_value_set_boolean(value, self->lock_orientation); break;
    case PROP_VISUALIZE: g_value_set_boolean(value, self->visualize_matches); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID(object, id, pspec);
  }
}

static gboolean start(GstAggregator* aggregator) {
  auto* self = reinterpret_cast<GstGeoReference*>(aggregator);
  if (!self->model_path || !*self->model_path || self->fx <= 0 || self->fy <= 0) {
    GST_ELEMENT_ERROR(self, RESOURCE, SETTINGS,
        ("Set model-path and positive focal-length-x/focal-length-y"),
        ("Intrinsics must describe the nadir-warped query before internal model resizing"));
    return FALSE;
  }
  try {
    auto model = std::make_unique<geostream::MatchAnything>(self->model_path);
    self->model = model.release();
    self->visualization_started = FALSE;
    self->raster_started = FALSE;
    return TRUE;
  } catch (const std::exception& error) {
    GST_ELEMENT_ERROR(self, RESOURCE, OPEN_READ, ("Could not initialize matcher model"), ("%s", error.what()));
    return FALSE;
  }
}

static gboolean stop(GstAggregator* aggregator) {
  auto* self = reinterpret_cast<GstGeoReference*>(aggregator);
  delete self->model;
  self->model = nullptr;
  return TRUE;
}

static cv::Mat match_buffers(GstGeoReference* self, GstBuffer* query_buffer,
                             GstBuffer* ortho_buffer, GstBuffer* dem_buffer, GstBuffer* output,
                             bool* solved_out, GlobalPosition* position_out,
                             double* raster_transform, bool* raster_valid, guint64* query_id) {
  const cv::Mat query = read_gray(self->query, query_buffer);
  const cv::Mat ortho = read_gray(self->ortho, ortho_buffer);
  const cv::Mat dem = read_dem(self->dem, dem_buffer);
  const Grid ortho_grid = grid(ortho_buffer, ortho.cols, ortho.rows);
  const Grid dem_grid = grid(dem_buffer, dem.cols, dem.rows);
  *query_id = ortho_grid.id;
  *raster_valid = false;
  if (ortho_grid.has_id != dem_grid.has_id ||
      (ortho_grid.has_id && ortho_grid.id != dem_grid.id)) {
    throw std::invalid_argument("Ortho/DEM request-id mismatch");
  }
  Transform ortho_to_mercator(ortho_grid.crs, "EPSG:3857");
  Transform ortho_to_dem(ortho_grid.crs, dem_grid.crs.c_str());
  const auto matches = self->model->match(query, ortho, self->minimum_confidence);
  double origin_x = (ortho_grid.west + ortho_grid.east) / 2;
  double origin_y = (ortho_grid.south + ortho_grid.north) / 2;
  if (!ortho_to_mercator.apply(origin_x, origin_y))
    throw std::invalid_argument("Cannot reproject reference center to Web Mercator");
  const double scale = std::cos(std::atan(std::sinh(origin_y / 6378137.0)));
  std::vector<cv::Point3d> objects;
  std::vector<cv::Point2d> pixels;
  std::vector<size_t> terrain_match_indices;
  double elevation_origin = 0;
  for (size_t i = 0; i < matches.size(); ++i) {
    const auto& match = matches[i];
    const double source_x = ortho_grid.west + (match.reference.x + 0.5) * ortho_grid.dx;
    const double source_y = ortho_grid.north - (match.reference.y + 0.5) * ortho_grid.dy;
    double dem_x = source_x, dem_y = source_y;
    double x = source_x, y = source_y;
    if (!ortho_to_dem.apply(dem_x, dem_y) || !ortho_to_mercator.apply(x, y)) continue;
    if (dem_x < dem_grid.west || dem_x >= dem_grid.east ||
        dem_y <= dem_grid.south || dem_y > dem_grid.north) continue;
    const int col = std::floor((dem_x - dem_grid.west) / dem_grid.dx);
    const int row = std::floor((dem_grid.north - dem_y) / dem_grid.dy);
    if (row < 0 || row >= dem.rows || col < 0 || col >= dem.cols) continue;
    const float elevation = dem.at<float>(row, col);
    if (!std::isfinite(elevation) || (dem_grid.has_nodata && elevation == dem_grid.nodata)) continue;
    if (objects.empty()) elevation_origin = elevation;
    objects.emplace_back((x - origin_x) * scale, (origin_y - y) * scale,
                          elevation_origin - elevation);
    pixels.push_back(match.query);
    terrain_match_indices.push_back(i);
  }
  const double cx = self->cx >= 0 ? self->cx : (query.cols - 1) / 2.0;
  const double cy = self->cy >= 0 ? self->cy : (query.rows - 1) / 2.0;
  const cv::Matx33d k(self->fx, 0, cx, 0, self->fy, cy, 0, 0, 1);
  geostream::Pose pose;
  const bool solved = geostream::solve_pose(objects, pixels, k, self->lock_orientation,
                                             self->reprojection_error, &pose);
  auto* meta = gst_buffer_add_custom_meta(output, kMatchMeta);
  if (!meta) throw std::runtime_error("Could not attach match metadata");
  auto* fields = gst_custom_meta_get_structure(meta);
  gst_structure_set(fields, "status", G_TYPE_STRING, solved ? "matched" : "no-match",
      "query-pts", G_TYPE_UINT64, GST_BUFFER_PTS(query_buffer),
      "reference-pts", G_TYPE_UINT64, GST_BUFFER_PTS(ortho_buffer),
      "correspondences", G_TYPE_UINT, static_cast<guint>(matches.size()),
      "terrain-points", G_TYPE_UINT, static_cast<guint>(objects.size()),
      "inliers", G_TYPE_UINT, pose.inliers, nullptr);
  if (ortho_grid.has_id) gst_structure_set(fields, "request-id", G_TYPE_UINT64, ortho_grid.id, nullptr);
  *solved_out = solved;
  if (solved) {
    const auto position = global_position(
        origin_x, origin_y, pose.camera_position[0], pose.camera_position[1]);
    *position_out = position;
    gst_structure_set(fields,
        "latitude", G_TYPE_DOUBLE, position.latitude,
        "longitude", G_TYPE_DOUBLE, position.longitude,
        "camera-elevation", G_TYPE_DOUBLE, elevation_origin - pose.camera_position[2],
        "coordinate-frame", G_TYPE_STRING, "local-east-south-down",
        "origin-mercator-x", G_TYPE_DOUBLE, origin_x,
        "origin-mercator-y", G_TYPE_DOUBLE, origin_y,
        "origin-elevation", G_TYPE_DOUBLE, elevation_origin,
        "camera-east", G_TYPE_DOUBLE, pose.camera_position[0],
        "camera-south", G_TYPE_DOUBLE, pose.camera_position[1],
        "camera-down", G_TYPE_DOUBLE, pose.camera_position[2],
        "rotation-x", G_TYPE_DOUBLE, pose.rotation[0],
        "rotation-y", G_TYPE_DOUBLE, pose.rotation[1],
        "rotation-z", G_TYPE_DOUBLE, pose.rotation[2],
        "reprojection-rmse", G_TYPE_DOUBLE, pose.rmse, nullptr);
  } else {
    GST_WARNING_OBJECT(self, "No valid pose from %zu terrain correspondences", objects.size());
  }
  if (!self->visualize_matches && !gst_pad_is_linked(self->raster)) return cv::Mat();
  std::array<cv::Point2d, 4> footprint;
  double east_x = (ortho_grid.west + ortho_grid.east) / 2 + ortho_grid.dx;
  double east_y = (ortho_grid.north + ortho_grid.south) / 2;
  double south_x = east_x - ortho_grid.dx, south_y = east_y - ortho_grid.dy;
  if (!ortho_to_mercator.apply(east_x, east_y) || !ortho_to_mercator.apply(south_x, south_y))
    throw std::invalid_argument("Cannot reproject reference pixel size");
  const geostream::FootprintProjection projection{
      pose.rotation, pose.camera_position, k, std::hypot(east_x - origin_x, east_y - origin_y) * scale,
      std::hypot(south_x - origin_x, south_y - origin_y) * scale};
  const bool have_footprint = solved &&
      geostream::footprint_on_origin_plane(query.size(), ortho.size(), projection, &footprint);
  if (solved && !have_footprint) {
    GST_WARNING_OBJECT(self, "Cannot project the camera footprint onto the origin elevation plane");
  }
  if (have_footprint && gst_pad_is_linked(self->raster)) {
    // Fit an affine to the four projected corners; perspective makes this approximate.
    std::array<cv::Point2d, 4> corners;
    for (size_t i = 0; i < corners.size(); ++i) {
      corners[i] = {
          origin_x + (footprint[i].x - (ortho.cols - 1) / 2.0) * projection.metres_per_pixel_x / scale,
          origin_y - (footprint[i].y - (ortho.rows - 1) / 2.0) * projection.metres_per_pixel_y / scale};
    }
    const cv::Point2d center = (corners[0] + corners[1] + corners[2] + corners[3]) * 0.25;
    const cv::Point2d xstep = (corners[1] + corners[2] - corners[0] - corners[3]) * (0.5 / query.cols);
    const cv::Point2d ystep = (corners[2] + corners[3] - corners[0] - corners[1]) * (0.5 / query.rows);
    const cv::Point2d corner = center - xstep * (query.cols * 0.5) - ystep * (query.rows * 0.5);
    const double transform[] = {corner.x, xstep.x, ystep.x, corner.y, xstep.y, ystep.y};
    const double determinant = xstep.x * ystep.y - xstep.y * ystep.x;
    *raster_valid = std::isfinite(determinant) && std::abs(determinant) > 1e-18;
    for (double value : transform) *raster_valid = *raster_valid && std::isfinite(value);
    if (*raster_valid) std::memcpy(raster_transform, transform, sizeof(transform));
    else GST_WARNING_OBJECT(self, "Cannot calculate an approximate raster geotransform");
  }
  if (!self->visualize_matches) return cv::Mat();
  std::vector<geostream::Match> inlier_matches;
  if (solved) {
    inlier_matches = geostream::select_inlier_matches(matches, terrain_match_indices, pose.inlier_indices);
  }
  return geostream::draw_matches(query, ortho, inlier_matches, have_footprint ? &footprint : nullptr);
}

static gboolean start_aux_stream(GstGeoReference* self, GstPad* pad, const char* suffix) {
  gchar* upstream_id = gst_pad_get_stream_id(GST_PAD(self->query));
  if (!upstream_id) upstream_id = g_uuid_string_random();
  gchar* stream_id = g_strdup_printf("%s/georeference-%s", upstream_id, suffix);
  g_free(upstream_id);
  const gboolean ok = gst_pad_push_event(pad, gst_event_new_stream_start(stream_id));
  g_free(stream_id);
  return ok;
}

static GstFlowReturn aggregate(GstAggregator* aggregator, gboolean) {
  auto* self = reinterpret_cast<GstGeoReference*>(aggregator);
  Buffer query(gst_aggregator_pad_peek_buffer(self->query), gst_buffer_unref);
  Buffer ortho(gst_aggregator_pad_peek_buffer(self->ortho), gst_buffer_unref);
  Buffer dem(gst_aggregator_pad_peek_buffer(self->dem), gst_buffer_unref);
  for (auto* pad : {self->query, self->ortho, self->dem}) {
    if (!gst_aggregator_pad_has_buffer(pad)) {
      if (gst_aggregator_pad_is_eos(pad)) {
        const std::pair<GstPad*, gboolean*> auxiliary[] = {
            {self->visualization, &self->visualization_started},
            {self->raster, &self->raster_started}};
        for (const auto& item : auxiliary) {
          if (!gst_pad_is_linked(item.first)) continue;
          if (!*item.second && !start_aux_stream(self, item.first, GST_PAD_NAME(item.first))) {
            GST_ELEMENT_ERROR(self, STREAM, FAILED, ("Could not start auxiliary stream"), (nullptr));
            return GST_FLOW_ERROR;
          }
          if (!gst_pad_push_event(item.first, gst_event_new_eos())) {
            GST_ELEMENT_ERROR(self, STREAM, FAILED, ("Could not end auxiliary stream"), (nullptr));
            return GST_FLOW_ERROR;
          }
          *item.second = FALSE;
        }
        return GST_FLOW_EOS;
      }
      return GST_AGGREGATOR_FLOW_NEED_DATA;
    }
  }
  try {
    const auto query_time = running_time(self->query, query.get());
    const auto ortho_time = running_time(self->ortho, ortho.get());
    const auto dem_time = running_time(self->dem, dem.get());
    if (ortho_time != dem_time) {
      auto* older = ortho_time < dem_time ? self->ortho : self->dem;
      GST_WARNING_OBJECT(self, "Dropping unpaired reference on %s", GST_PAD_NAME(older));
      gst_aggregator_pad_drop_buffer(older);
      return GST_FLOW_OK;
    }
    const auto difference = query_time > ortho_time ? query_time - ortho_time : ortho_time - query_time;
    if (difference > self->tolerance_ms * GST_MSECOND) {
      GST_WARNING_OBJECT(self, "Dropping input outside sync-tolerance-ms");
      if (query_time < ortho_time) gst_aggregator_pad_drop_buffer(self->query);
      else {
        gst_aggregator_pad_drop_buffer(self->ortho);
        gst_aggregator_pad_drop_buffer(self->dem);
      }
      return GST_FLOW_OK;
    }
    Buffer output(gst_buffer_copy(query.get()), gst_buffer_unref);
    if (!output) throw std::runtime_error("Could not copy query buffer");
    bool solved = false;
    bool raster_valid = false;
    double raster_transform[6];
    guint64 query_id = 0;
    GlobalPosition position{};
    const cv::Mat visualization =
        match_buffers(self, query.get(), ortho.get(), dem.get(), output.get(), &solved, &position,
                      raster_transform, &raster_valid, &query_id);
    GST_BUFFER_PTS(output.get()) = query_time;
    GST_BUFFER_DTS(output.get()) = GST_CLOCK_TIME_NONE;
    if (!visualization.empty() && gst_pad_is_linked(self->visualization)) {
      if (auto* video_meta = gst_buffer_get_video_meta(output.get())) {
        gst_buffer_remove_meta(output.get(), &video_meta->meta);
      }
      GstCaps* caps = gst_pad_get_current_caps(GST_PAD(self->query));
      if (!caps) throw std::runtime_error("Missing query caps for visualization");
      caps = gst_caps_make_writable(caps);
      gst_structure_set(gst_caps_get_structure(caps, 0),
          "format", G_TYPE_STRING, "BGR",
          "width", G_TYPE_INT, visualization.cols,
          "height", G_TYPE_INT, visualization.rows, nullptr);
      GstVideoInfo info;
      if (!gst_video_info_from_caps(&info, caps)) {
        gst_caps_unref(caps);
        throw std::runtime_error("Invalid visualization video caps");
      }
      gst_buffer_remove_all_memory(output.get());
      auto* memory = gst_allocator_alloc(nullptr, info.size, nullptr);
      if (!memory) {
        gst_caps_unref(caps);
        throw std::runtime_error("Could not allocate match visualization");
      }
      gst_buffer_append_memory(output.get(), memory);
      GstVideoFrame frame;
      if (!gst_video_frame_map(&frame, &info, output.get(), GST_MAP_WRITE)) {
        gst_caps_unref(caps);
        throw std::runtime_error("Could not map match visualization");
      }
      for (int row = 0; row < visualization.rows; ++row) {
        auto* dest = static_cast<guint8*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0)) +
            row * GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
        std::memcpy(dest, visualization.ptr(row), visualization.cols * visualization.elemSize());
      }
      gst_video_frame_unmap(&frame);
      if (!self->visualization_started) {
        if (!start_aux_stream(self, self->visualization, "visualization")) {
          gst_caps_unref(caps);
          throw std::runtime_error("Could not start visualization stream");
        }
      }
      if (!gst_pad_set_caps(self->visualization, caps)) {
        gst_caps_unref(caps);
        throw std::runtime_error("Could not negotiate visualization caps");
      }
      gst_caps_unref(caps);
      if (!self->visualization_started) {
        GstSegment segment;
        gst_segment_init(&segment, GST_FORMAT_TIME);
        if (!gst_pad_push_event(self->visualization, gst_event_new_segment(&segment)))
          throw std::runtime_error("Could not set visualization segment");
        self->visualization_started = TRUE;
      }
      const auto flow = gst_pad_push(self->visualization, output.release());
      if (flow != GST_FLOW_OK && flow != GST_FLOW_NOT_LINKED) return flow;
    }
    if (raster_valid && gst_pad_is_linked(self->raster)) {
      const cv::Mat image = read_gray(self->query, query.get());
      Buffer raster(gst_buffer_new_allocate(nullptr, image.total(), nullptr), gst_buffer_unref);
      if (!raster || gst_buffer_fill(raster.get(), 0, image.data, image.total()) != image.total() ||
          !gst_buffer_add_geo_raster_meta(raster.get(), "EPSG:3857", raster_transform, FALSE, 0, query_id))
        throw std::runtime_error("Cannot create georeferenced query raster");
      GST_BUFFER_PTS(raster.get()) = query_time;
      GST_BUFFER_DURATION(raster.get()) = GST_BUFFER_DURATION(query.get());
      if (!self->raster_started && !start_aux_stream(self, self->raster, "raster"))
        throw std::runtime_error("Could not start raster stream");
      GstCaps* caps = gst_caps_new_simple("application/x-georaster",
          "datatype", G_TYPE_STRING, "u8", "bands", G_TYPE_INT, 1,
          "layout", G_TYPE_STRING, "pixel-interleaved", "width", G_TYPE_INT, image.cols,
          "height", G_TYPE_INT, image.rows, nullptr);
      const gboolean negotiated = gst_pad_set_caps(self->raster, caps);
      gst_caps_unref(caps);
      if (!negotiated) throw std::runtime_error("Could not negotiate raster caps");
      if (!self->raster_started) {
        GstSegment segment;
        gst_segment_init(&segment, GST_FORMAT_TIME);
        if (!gst_pad_push_event(self->raster, gst_event_new_segment(&segment)))
          throw std::runtime_error("Could not set raster segment");
        self->raster_started = TRUE;
      }
      const auto flow = gst_pad_push(self->raster, raster.release());
      if (flow != GST_FLOW_OK && flow != GST_FLOW_NOT_LINKED) return flow;
    }
    for (auto* pad : {self->query, self->ortho, self->dem}) gst_aggregator_pad_drop_buffer(pad);
    if (!solved) return GST_FLOW_OK;
    std::unique_ptr<void, decltype(&OGR_G_DestroyGeometry)> point(
        OGR_G_CreateGeometry(wkbPoint), OGR_G_DestroyGeometry);
    if (!point) throw std::runtime_error("Cannot create WGS84 point");
    OGR_G_SetPoint_2D(point.get(), 0, position.longitude, position.latitude);
    Buffer geometry(gst_buffer_new_allocate(nullptr, OGR_G_WkbSizeEx(point.get()), nullptr), gst_buffer_unref);
    if (!geometry) throw std::runtime_error("Cannot allocate WKB point");
    GstMapInfo map;
    if (!gst_buffer_map(geometry.get(), &map, GST_MAP_WRITE))
      throw std::runtime_error("Cannot map WKB point");
    const auto result = OGR_G_ExportToWkb(point.get(), wkbNDR, map.data);
    gst_buffer_unmap(geometry.get(), &map);
    if (result != OGRERR_NONE) throw std::runtime_error("Cannot encode WKB point");
    GST_BUFFER_PTS(geometry.get()) = query_time;
    GST_BUFFER_DURATION(geometry.get()) = GST_BUFFER_DURATION(query.get());
    GstClock* clock = gst_element_get_clock(GST_ELEMENT(self));
    if (clock) {
      const auto now = gst_clock_get_time(clock);
      const auto base = gst_element_get_base_time(GST_ELEMENT(self));
      if (GST_CLOCK_TIME_IS_VALID(base) && now >= base && now - base >= query_time) {
        auto* meta = gst_buffer_add_custom_meta(geometry.get(), kCaptureMeta);
        if (!meta) {
          gst_object_unref(clock);
          throw std::runtime_error("Cannot attach capture time metadata");
        }
        gst_structure_set(gst_custom_meta_get_structure(meta),
            "clock-time", G_TYPE_UINT64, base + query_time, nullptr);
      } else GST_WARNING_OBJECT(self, "Cannot estimate capture time from query timestamp and pipeline clock");
      gst_object_unref(clock);
    } else GST_WARNING_OBJECT(self, "No pipeline clock available for capture time");
    GstCaps* caps = gst_caps_new_simple("application/x-wkb", "crs", G_TYPE_STRING, "EPSG:4326", nullptr);
    gst_aggregator_set_src_caps(aggregator, caps);
    gst_caps_unref(caps);
    return gst_aggregator_finish_buffer(aggregator, geometry.release());
  } catch (const std::exception& error) {
    GST_ELEMENT_ERROR(self, STREAM, FAILED, ("MatchAnything matching failed"), ("%s", error.what()));
    return GST_FLOW_ERROR;
  }
}

static void finalize(GObject* object) {
  auto* self = reinterpret_cast<GstGeoReference*>(object);
  g_free(self->model_path);
  delete self->model;
  G_OBJECT_CLASS(gst_geo_reference_parent_class)->finalize(object);
}

static void gst_geo_reference_class_init(GstGeoReferenceClass* klass) {
  auto* object = G_OBJECT_CLASS(klass);
  object->set_property = set_property;
  object->get_property = get_property;
  object->finalize = finalize;
  g_object_class_install_property(object, PROP_MODEL, g_param_spec_string(
      "model-path", "Model path", "External MatchAnything ELoFTR ONNX model", nullptr, kFlags));
  g_object_class_install_property(object, PROP_CONFIDENCE, g_param_spec_double(
      "min-confidence", "Minimum confidence", "Minimum model match confidence", 0, 1, 0.1, kFlags));
  g_object_class_install_property(object, PROP_ERROR, g_param_spec_double(
      "reprojection-error", "Reprojection error", "PnP RANSAC pixel threshold", 0.01, 100, 4, kFlags));
  g_object_class_install_property(object, PROP_TOLERANCE, g_param_spec_uint(
      "sync-tolerance-ms", "Sync tolerance", "Maximum query/reference running-time difference", 0, 10000, 50, kFlags));
  g_object_class_install_property(object, PROP_FX, g_param_spec_double(
      "focal-length-x", "Focal length x", "Calibrated query fx before model resizing", 0, G_MAXDOUBLE, 0, kFlags));
  g_object_class_install_property(object, PROP_FY, g_param_spec_double(
      "focal-length-y", "Focal length y", "Calibrated query fy before model resizing", 0, G_MAXDOUBLE, 0, kFlags));
  g_object_class_install_property(object, PROP_CX, g_param_spec_double(
      "principal-point-x", "Principal point x", "Query cx; -1 selects image center", -1, G_MAXDOUBLE, -1, kFlags));
  g_object_class_install_property(object, PROP_CY, g_param_spec_double(
      "principal-point-y", "Principal point y", "Query cy; -1 selects image center", -1, G_MAXDOUBLE, -1, kFlags));
  g_object_class_install_property(object, PROP_LOCK, g_param_spec_boolean(
      "lock-orientation", "Lock orientation", "Translation-only refinement for north-aligned nadir queries", TRUE, kFlags));
  g_object_class_install_property(object, PROP_VISUALIZE, g_param_spec_boolean(
      "visualize-matches", "Visualize matches",
      "Output side-by-side BGR images on visualization pad",
      FALSE, kFlags));
  auto* element = GST_ELEMENT_CLASS(klass);
  for (auto* pad : {&query_template, &ortho_template, &dem_template, &result_template, &visualization_template, &raster_template}) {
    gst_element_class_add_static_pad_template(element, pad);
  }
  gst_element_class_set_static_metadata(element, "Geospatial MatchAnything georeference",
      "Filter/Analyzer/Video", "Timestamp-paired ELoFTR inference and terrain-aware PnP", "geostream");
  auto* aggregator = GST_AGGREGATOR_CLASS(klass);
  aggregator->start = start;
  aggregator->stop = stop;
  aggregator->aggregate = aggregate;
}

static void gst_geo_reference_init(GstGeoReference* self) {
  auto add_pad = [&](const char* name) {
    auto* pad = GST_AGGREGATOR_PAD(g_object_new(GST_TYPE_AGGREGATOR_PAD,
        "name", name, "direction", GST_PAD_SINK,
        "template", gst_element_class_get_pad_template(GST_ELEMENT_GET_CLASS(self), name), nullptr));
    gst_element_add_pad(GST_ELEMENT(self), GST_PAD(pad));
    return pad;
  };
  self->query = add_pad("query");
  self->ortho = add_pad("ortho");
  self->dem = add_pad("dem");
  self->visualization = gst_pad_new_from_static_template(&visualization_template, "visualization");
  gst_element_add_pad(GST_ELEMENT(self), self->visualization);
  self->raster = gst_pad_new_from_static_template(&raster_template, "raster");
  gst_element_add_pad(GST_ELEMENT(self), self->raster);
  self->minimum_confidence = 0.1;
  self->reprojection_error = 4;
  self->tolerance_ms = 50;
  self->cx = self->cy = -1;
  self->lock_orientation = TRUE;
  self->visualize_matches = FALSE;
}

gboolean gst_georeference_register(GstPlugin* plugin) {
  if (!gst_geo_raster_meta_get_info()) return FALSE;
  if (!gst_meta_get_info(kGeoMeta)) {
    static const char* tags[] = {"geo", "video", nullptr};
    gst_meta_register_custom(kGeoMeta, tags, nullptr, nullptr, nullptr);
  }
  if (!gst_meta_get_info(kMatchMeta)) {
    static const char* tags[] = {"geo-match", nullptr};
    gst_meta_register_custom(kMatchMeta, tags, nullptr, nullptr, nullptr);
  }
  if (!gst_meta_get_info(kCaptureMeta)) {
    static const char* tags[] = {"timestamp", nullptr};
    if (!gst_meta_register_custom(kCaptureMeta, tags, nullptr, nullptr, nullptr)) return FALSE;
  }
  return gst_element_register(plugin, "georeference", GST_RANK_NONE,
                              gst_geo_reference_get_type());
}
