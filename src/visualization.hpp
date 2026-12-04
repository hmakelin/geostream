#pragma once

#include <opencv2/core.hpp>

#include <array>
#include <vector>

namespace geostream {

struct Match {
  cv::Point2d query;
  cv::Point2d reference;
  float confidence;
};

struct FootprintProjection {
  cv::Vec3d rotation;
  cv::Vec3d camera_position;
  cv::Matx33d intrinsics;
  double metres_per_pixel_x;
  double metres_per_pixel_y;
};

bool footprint_on_origin_plane(cv::Size query_size, cv::Size reference_size,
                               const FootprintProjection& projection,
                               std::array<cv::Point2d, 4>* corners);

std::vector<Match> select_inlier_matches(const std::vector<Match>& matches,
                                         const std::vector<size_t>& terrain_match_indices,
                                         const std::vector<size_t>& inlier_indices);

cv::Mat draw_matches(const cv::Mat& query, const cv::Mat& reference,
                     const std::vector<Match>& matches,
                     const std::array<cv::Point2d, 4>* footprint);

}  // namespace geostream
