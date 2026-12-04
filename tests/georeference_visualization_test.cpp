#include "visualization.hpp"

#include <opencv2/calib3d.hpp>

#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

void test_flat_footprint() {
  const cv::Size query(200, 100), reference(400, 200);
  geostream::FootprintProjection p{
      {0, 0, 0}, {10, -20, -100}, {100, 0, 99.5, 0, 100, 49.5, 0, 0, 1}, 2, 4};
  std::array<cv::Point2d, 4> corners;
  require(geostream::footprint_on_origin_plane(query, reference, p, &corners),
          "Nadir footprint must project");
  const std::array<cv::Point2d, 4> expected{{
      {154.5, 82}, {254.5, 82}, {254.5, 107}, {154.5, 107}}};
  for (size_t i = 0; i < expected.size(); ++i) {
    require(cv::norm(corners[i] - expected[i]) < 1e-8, "Nadir corners must match geometry");
  }

  p.rotation = cv::Vec3d(0.1, -0.2, 0.3);
  require(geostream::footprint_on_origin_plane(query, reference, p, &corners),
          "Tilted footprint must project");
  cv::Matx33d r;
  cv::Rodrigues(p.rotation, r);
  const cv::Vec3d translation = -r * p.camera_position;
  std::vector<cv::Point3d> plane;
  for (const auto& corner : corners) {
    plane.emplace_back((corner.x - 199.5) * 2, (corner.y - 99.5) * 4, 0);
  }
  std::vector<cv::Point2d> image;
  cv::projectPoints(plane, p.rotation, translation, p.intrinsics, cv::noArray(), image);
  const std::array<cv::Point2d, 4> expected_pixels{{
      {-0.5, -0.5}, {199.5, -0.5}, {199.5, 99.5}, {-0.5, 99.5}}};
  for (size_t i = 0; i < image.size(); ++i) {
    require(cv::norm(image[i] - expected_pixels[i]) < 1e-7,
            "Tilted footprint must reproject to image edges");
  }

  p.rotation = cv::Vec3d(0, 1.5, 0);
  require(!geostream::footprint_on_origin_plane(query, reference, p, &corners),
          "Horizon-crossing camera must not produce a misleading polygon");
  p.rotation = cv::Vec3d(0, 0, 0);
  p.camera_position[2] = 5;
  require(!geostream::footprint_on_origin_plane(query, reference, p, &corners),
          "Camera below plane must not produce a footprint");
}

void test_rendering() {
  cv::Mat image(100, 200, CV_8UC1, cv::Scalar(10));
  const std::vector<geostream::Match> matches{{{20, 20}, {180, 80}, 1.0f}};
  const cv::Mat points = geostream::draw_matches(image, image, matches, nullptr);
  require(points.at<cv::Vec3b>(20, 20)[1] == 255, "Query point must be drawn");
  require(points.at<cv::Vec3b>(80, 380)[1] == 255, "Reference point must be drawn");
  require(points.at<cv::Vec3b>(50, 200) == cv::Vec3b(10, 10, 10),
          "Correspondences must not be joined by lines");
  const std::array<cv::Point2d, 4> polygon{{
      {-10, 30}, {150, 30}, {150, 70}, {-10, 70}}};
  const cv::Mat outlined = geostream::draw_matches(image, image, matches, &polygon);
  require(outlined.at<cv::Vec3b>(30, 250) == cv::Vec3b(255, 255, 0),
          "Footprint must appear on reference");
  require(outlined.at<cv::Vec3b>(30, 50) == cv::Vec3b(10, 10, 10),
          "Footprint must not spill onto query");
  require(outlined.at<cv::Vec3b>(50, 200) == cv::Vec3b(10, 10, 10),
          "Clipping must not invent a boundary at the image edge");
  const std::array<cv::Point2d, 4> full_frame{{
      {-0.5, -0.5}, {199.5, -0.5}, {199.5, 99.5}, {-0.5, 99.5}}};
  const cv::Mat border = geostream::draw_matches(image, image, {}, &full_frame);
  require(border.at<cv::Vec3b>(0, 250) == cv::Vec3b(255, 255, 0) &&
          border.at<cv::Vec3b>(99, 250) == cv::Vec3b(255, 255, 0),
          "Footprint on outer pixel edges must appear on the border");
}

void test_inlier_selection() {
  const std::vector<geostream::Match> matches{
      {{10, 10}, {10, 10}, 1.0f}, {{30, 10}, {30, 10}, 1.0f},
      {{50, 10}, {50, 10}, 1.0f}, {{70, 10}, {70, 10}, 1.0f},
      {{90, 10}, {90, 10}, 1.0f}};
  const auto selected = geostream::select_inlier_matches(matches, {0, 2, 3, 4}, {1, 3});
  require(selected.size() == 2 && selected[0].query == matches[2].query &&
          selected[1].query == matches[4].query,
          "Solver inliers must map through terrain filtering to the original matches");
  const cv::Mat image(30, 110, CV_8UC1, cv::Scalar(10));
  const auto rendered = geostream::draw_matches(image, image, selected, nullptr);
  for (int x : {10, 30, 70}) {
    require(rendered.at<cv::Vec3b>(10, x) == cv::Vec3b(10, 10, 10) &&
            rendered.at<cv::Vec3b>(10, x + 110) == cv::Vec3b(10, 10, 10),
            "Outliers and matches without terrain must not be drawn");
  }
  for (int x : {50, 90}) {
    require(rendered.at<cv::Vec3b>(10, x) == cv::Vec3b(0, 255, 0) &&
            rendered.at<cv::Vec3b>(10, x + 110) == cv::Vec3b(0, 255, 0),
            "Each selected inlier must be drawn on both images");
  }
  require(geostream::select_inlier_matches(matches, {0, 2, 3, 4}, {}).empty(),
          "Empty inlier set must select no matches");
}
}  // namespace

int main() {
  try {
    test_flat_footprint();
    test_rendering();
    test_inlier_selection();
    std::cout << "Visualization tests passed\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << "\n";
    return 1;
  }
}
