#pragma once

#include "visualization.hpp"

#include <onnxruntime_cxx_api.h>
#include <opencv2/core.hpp>

#include <string>
#include <vector>

namespace geostream {

class MatchAnything {
 public:
  explicit MatchAnything(const std::string& path);
  std::vector<Match> match(const cv::Mat& query, const cv::Mat& reference,
                           double minimum_confidence);
  cv::Size input_size() const { return size_; }

 private:
  Ort::Env environment_;
  Ort::Session session_;
  cv::Size size_;
};

struct Pose {
  cv::Vec3d rotation{0, 0, 0};
  cv::Vec3d camera_position{0, 0, 0};
  unsigned int inliers = 0;
  std::vector<size_t> inlier_indices;
  double rmse = 0;
};

bool solve_pose(const std::vector<cv::Point3d>& objects,
                const std::vector<cv::Point2d>& pixels,
                const cv::Matx33d& intrinsics, bool lock_orientation,
                double threshold, Pose* pose);

}  // namespace geostream
