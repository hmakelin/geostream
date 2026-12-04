#include "visualization.hpp"

#include <opencv2/calib3d.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>

namespace geostream {
namespace {
bool clip_segment(cv::Point2d* a, cv::Point2d* b, cv::Size size) {
  const cv::Point2d start = *a, delta = *b - *a;
  double first = 0, last = 1;
  for (int axis = 0; axis < 2; ++axis) {
    const double origin = axis == 0 ? start.x : start.y;
    const double direction = axis == 0 ? delta.x : delta.y;
    const double maximum = axis == 0 ? size.width - 0.5 : size.height - 0.5;
    if (direction == 0) {
      if (origin < -0.5 || origin > maximum) return false;
      continue;
    }
    double near = (-0.5 - origin) / direction;
    double far = (maximum - origin) / direction;
    if (near > far) std::swap(near, far);
    first = std::max(first, near);
    last = std::min(last, far);
    if (first > last) return false;
  }
  *a = start + first * delta;
  *b = start + last * delta;
  return true;
}
}  // namespace

bool footprint_on_origin_plane(cv::Size query_size, cv::Size reference_size,
                               const FootprintProjection& p,
                               std::array<cv::Point2d, 4>* corners) {
  if (!corners || query_size.width < 1 || query_size.height < 1 ||
      reference_size.width < 1 || reference_size.height < 1 ||
      !cv::checkRange(cv::Mat(p.rotation)) ||
      !cv::checkRange(cv::Mat(p.camera_position)) ||
      !cv::checkRange(cv::Mat(p.intrinsics)) ||
      !std::isfinite(p.metres_per_pixel_x) || p.metres_per_pixel_x <= 0 ||
      !std::isfinite(p.metres_per_pixel_y) || p.metres_per_pixel_y <= 0 ||
      p.intrinsics(0, 0) <= 0 || p.intrinsics(1, 1) <= 0 ||
      p.camera_position[2] >= 0) return false;

  cv::Matx33d rotation;
  cv::Rodrigues(p.rotation, rotation);
  const std::array<cv::Point2d, 4> pixels{{
      {-0.5, -0.5}, {query_size.width - 0.5, -0.5},
      {query_size.width - 0.5, query_size.height - 0.5},
      {-0.5, query_size.height - 0.5}}};
  std::array<cv::Point2d, 4> result;
  for (size_t i = 0; i < pixels.size(); ++i) {
    const cv::Vec3d ray_camera((pixels[i].x - p.intrinsics(0, 2)) / p.intrinsics(0, 0),
                               (pixels[i].y - p.intrinsics(1, 2)) / p.intrinsics(1, 1), 1);
    const cv::Vec3d ray = rotation.t() * ray_camera;
    if (ray[2] <= 1e-10) return false;
    const cv::Vec3d point = p.camera_position + ray * (-p.camera_position[2] / ray[2]);
    result[i] = {(reference_size.width - 1) / 2.0 + point[0] / p.metres_per_pixel_x,
                 (reference_size.height - 1) / 2.0 + point[1] / p.metres_per_pixel_y};
    if (!std::isfinite(result[i].x) || !std::isfinite(result[i].y) ||
        std::abs(result[i].x) > 1e12 || std::abs(result[i].y) > 1e12) return false;
  }
  *corners = result;
  return true;
}

std::vector<Match> select_inlier_matches(const std::vector<Match>& matches,
                                         const std::vector<size_t>& terrain_match_indices,
                                         const std::vector<size_t>& inlier_indices) {
  std::vector<Match> result;
  result.reserve(inlier_indices.size());
  for (size_t index : inlier_indices) {
    result.push_back(matches.at(terrain_match_indices.at(index)));
  }
  return result;
}

cv::Mat draw_matches(const cv::Mat& query, const cv::Mat& reference,
                     const std::vector<Match>& matches,
                     const std::array<cv::Point2d, 4>* footprint) {
  cv::Mat visualization(std::max(query.rows, reference.rows), query.cols + reference.cols,
                        CV_8UC3, cv::Scalar::all(0));
  cv::Mat query_view = visualization(cv::Rect(0, 0, query.cols, query.rows));
  cv::Mat reference_view = visualization(cv::Rect(query.cols, 0, reference.cols, reference.rows));
  cv::cvtColor(query, query_view, cv::COLOR_GRAY2BGR);
  cv::cvtColor(reference, reference_view, cv::COLOR_GRAY2BGR);
  if (footprint) {
    for (size_t i = 0; i < footprint->size(); ++i) {
      auto a = (*footprint)[i], b = (*footprint)[(i + 1) % footprint->size()];
      if (clip_segment(&a, &b, reference.size())) {
        const auto pixel = [&reference](const cv::Point2d& p) {
          return cv::Point(std::clamp(cvRound(p.x), 0, reference.cols - 1),
                           std::clamp(cvRound(p.y), 0, reference.rows - 1));
        };
        cv::line(reference_view, pixel(a), pixel(b), cv::Scalar(255, 255, 0), 2, cv::LINE_AA);
      }
    }
  }
  for (const auto& match : matches) {
    const cv::Scalar color(0, 255 * match.confidence, 255 * (1 - match.confidence));
    cv::circle(query_view, match.query, 2, color, cv::FILLED, cv::LINE_AA);
    cv::circle(reference_view, match.reference, 2, color, cv::FILLED, cv::LINE_AA);
  }
  return visualization;
}
}  // namespace geostream
