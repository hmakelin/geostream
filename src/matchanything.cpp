#include "matchanything.hpp"

#include <opencv2/calib3d.hpp>
#include <opencv2/imgproc.hpp>

#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace geostream {
namespace {
constexpr std::array<const char*, 2> kInputs{"image0", "image1"};
constexpr std::array<const char*, 3> kOutputs{"keypoints0", "keypoints1", "confidence"};

cv::Mat preprocess(const cv::Mat& image, cv::Size size) {
  if (image.type() != CV_8UC1 || image.empty()) {
    throw std::invalid_argument("MatchAnything requires nonempty GRAY8 inputs");
  }
  cv::Mat resized, normalized;
  cv::resize(image, resized, size, 0, 0, cv::INTER_LINEAR);
  resized.convertTo(normalized, CV_32F, 1.0 / 255.0);
  return normalized;
}

double cost(const std::vector<cv::Point3d>& objects,
             const std::vector<cv::Point2d>& pixels, const cv::Matx33d& k,
             const cv::Vec3d& translation) {
  std::vector<cv::Point2d> projected;
  cv::projectPoints(objects, cv::Vec3d(0, 0, 0), translation, k, cv::noArray(), projected);
  double result = 0;
  for (size_t i = 0; i < pixels.size(); ++i) {
    for (double r : {projected[i].x - pixels[i].x, projected[i].y - pixels[i].y}) {
      result += 2 * (std::sqrt(1 + r * r) - 1);
    }
  }
  return result;
}

bool refine_translation(const std::vector<cv::Point3d>& objects,
                         const std::vector<cv::Point2d>& pixels,
                         const cv::Matx33d& k, cv::Vec3d* translation) {
  double damping = 1e-3;
  double previous = cost(objects, pixels, k, *translation);
  for (int iteration = 0; iteration < 100; ++iteration) {
    std::vector<cv::Point2d> projected;
    cv::Mat jacobian;
    cv::projectPoints(objects, cv::Vec3d(0, 0, 0), *translation, k,
                      cv::noArray(), projected, jacobian);
    cv::Matx33d normal = cv::Matx33d::zeros();
    cv::Vec3d gradient(0, 0, 0);
    for (size_t i = 0; i < pixels.size(); ++i) {
      for (int axis = 0; axis < 2; ++axis) {
        const double r = axis == 0 ? projected[i].x - pixels[i].x : projected[i].y - pixels[i].y;
        const double weight = 1 / std::sqrt(1 + r * r);
        const double* row = jacobian.ptr<double>(2 * i + axis) + 3;
        const cv::Vec3d j(row[0], row[1], row[2]);
        normal += weight * cv::Matx33d(j * j.t());
        gradient += weight * r * j;
      }
    }
    if (cv::norm(gradient) < 1e-8) return true;
    for (int i = 0; i < 3; ++i) normal(i, i) += damping;
    cv::Vec3d delta;
    if (!cv::solve(normal, -gradient, delta, cv::DECOMP_CHOLESKY)) return false;
    const cv::Vec3d next = *translation + delta;
    const double next_cost = cost(objects, pixels, k, next);
    if (std::isfinite(next_cost) && next_cost < previous) {
      *translation = next;
      if (cv::norm(delta) < 1e-8 || previous - next_cost < 1e-10) return true;
      previous = next_cost;
      damping = std::max(damping / 3, 1e-12);
    } else {
      damping *= 10;
      if (damping > 1e12) return false;
    }
  }
  return false;
}
}  // namespace

MatchAnything::MatchAnything(const std::string& path)
    : environment_(ORT_LOGGING_LEVEL_WARNING, "georeference"), session_(nullptr) {
  Ort::SessionOptions options;
  options.SetIntraOpNumThreads(4);
  options.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
  session_ = Ort::Session(environment_, path.c_str(), options);
  if (session_.GetInputCount() != 2 || session_.GetOutputCount() != 3) {
    throw std::invalid_argument("Expected MatchAnything image0/image1 -> keypoints0/keypoints1/confidence");
  }
  Ort::AllocatorWithDefaultOptions allocator;
  for (size_t i = 0; i < 2; ++i) {
    auto name = session_.GetInputNameAllocated(i, allocator);
    if (std::string(name.get()) != kInputs[i]) throw std::invalid_argument("Unexpected ONNX image input");
    const auto type = session_.GetInputTypeInfo(i);
    const auto tensor = type.GetTensorTypeAndShapeInfo();
    const auto shape = tensor.GetShape();
    if (tensor.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
        shape.size() != 4 || shape[0] != 1 || shape[1] != 1 ||
        shape[2] < 32 || shape[2] > 2048 || shape[3] < 32 || shape[3] > 2048) {
      throw std::invalid_argument("Expected fixed FP32 [1,1,H,W] image inputs, dimensions in [32,2048]");
    }
    const cv::Size size(shape[3], shape[2]);
    if (i && size != size_) throw std::invalid_argument("Image input dimensions must agree");
    size_ = size;
  }
  for (size_t i = 0; i < 3; ++i) {
    auto name = session_.GetOutputNameAllocated(i, allocator);
    const auto type = session_.GetOutputTypeInfo(i);
    const auto tensor = type.GetTensorTypeAndShapeInfo();
    const auto shape = tensor.GetShape();
    if (std::string(name.get()) != kOutputs[i] ||
        tensor.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
        shape.size() != (i == 2 ? 1u : 2u) || (i != 2 && shape[1] != 2)) {
      throw std::invalid_argument("Expected FP32 keypoints0/1 [N,2] and confidence [N]");
    }
  }
}

std::vector<Match> MatchAnything::match(const cv::Mat& query, const cv::Mat& reference,
                                       double minimum_confidence) {
  cv::Mat image0 = preprocess(query, size_), image1 = preprocess(reference, size_);
  const std::array<int64_t, 4> shape{1, 1, size_.height, size_.width};
  const auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
  std::array<Ort::Value, 2> inputs{
      Ort::Value::CreateTensor<float>(memory, image0.ptr<float>(), image0.total(), shape.data(), 4),
      Ort::Value::CreateTensor<float>(memory, image1.ptr<float>(), image1.total(), shape.data(), 4)};
  auto outputs = session_.Run(Ort::RunOptions{nullptr}, kInputs.data(), inputs.data(), 2,
                               kOutputs.data(), 3);
  const auto confidence_shape = outputs[2].GetTensorTypeAndShapeInfo().GetShape();
  if (confidence_shape.size() != 1) throw std::runtime_error("Invalid confidence output rank");
  const auto count = confidence_shape[0];
  for (int i = 0; i < 2; ++i) {
    if (outputs[i].GetTensorTypeAndShapeInfo().GetShape() != std::vector<int64_t>{count, 2}) {
      throw std::runtime_error("ONNX correspondence counts differ");
    }
  }
  const float* points0 = outputs[0].GetTensorData<float>();
  const float* points1 = outputs[1].GetTensorData<float>();
  const float* confidence = outputs[2].GetTensorData<float>();
  std::vector<Match> matches;
  for (int64_t i = 0; i < count; ++i) {
    const double x0 = points0[2 * i], y0 = points0[2 * i + 1];
    const double x1 = points1[2 * i], y1 = points1[2 * i + 1];
    if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) ||
        !std::isfinite(y1) || !std::isfinite(confidence[i]) ||
        confidence[i] < 0 || confidence[i] > 1) {
      throw std::runtime_error("ONNX model returned invalid coordinates/confidence");
    }
    if (confidence[i] < minimum_confidence || x0 < 0 || y0 < 0 || x1 < 0 || y1 < 0 ||
        x0 >= size_.width || x1 >= size_.width || y0 >= size_.height || y1 >= size_.height) continue;
    // Invert OpenCV's half-pixel resize mapping before georeferencing or PnP.
    matches.push_back({{(x0 + 0.5) * query.cols / size_.width - 0.5,
                         (y0 + 0.5) * query.rows / size_.height - 0.5},
                        {(x1 + 0.5) * reference.cols / size_.width - 0.5,
                         (y1 + 0.5) * reference.rows / size_.height - 0.5}, confidence[i]});
  }
  return matches;
}

bool solve_pose(const std::vector<cv::Point3d>& objects,
                const std::vector<cv::Point2d>& pixels, const cv::Matx33d& k,
                bool lock_orientation, double threshold, Pose* pose) {
  *pose = Pose{};
  if (objects.size() < 4 || objects.size() != pixels.size()) return false;
  cv::Vec3d rotation, translation;
  std::vector<int> inliers;
  if (!cv::solvePnPRansac(objects, pixels, k, cv::noArray(), rotation, translation,
                          false, 100, threshold, 0.99, inliers, cv::SOLVEPNP_EPNP) ||
      inliers.size() < 4) return false;
  std::vector<cv::Point3d> inlier_objects;
  std::vector<cv::Point2d> inlier_pixels;
  for (int i : inliers) {
    inlier_objects.push_back(objects[i]);
    inlier_pixels.push_back(pixels[i]);
  }
  if (lock_orientation) {
    rotation = cv::Vec3d(0, 0, 0);
    if (!refine_translation(inlier_objects, inlier_pixels, k, &translation)) return false;
  } else if (!cv::solvePnP(inlier_objects, inlier_pixels, k, cv::noArray(),
                            rotation, translation, true, cv::SOLVEPNP_ITERATIVE)) return false;
  if (!cv::checkRange(cv::Mat(rotation)) || !cv::checkRange(cv::Mat(translation))) return false;
  cv::Matx33d r;
  cv::Rodrigues(rotation, r);
  std::vector<cv::Point2d> projected;
  cv::projectPoints(objects, rotation, translation, k, cv::noArray(), projected);
  double squared_error = 0;
  std::vector<size_t> inlier_indices;
  for (size_t i = 0; i < projected.size(); ++i) {
    const double error = cv::norm(projected[i] - pixels[i]);
    const auto point = r * cv::Vec3d(objects[i]) + translation;
    if (std::isfinite(error) && point[2] > 0 && error <= threshold) {
      inlier_indices.push_back(i);
      squared_error += error * error;
    }
  }
  if (inlier_indices.size() < 4) return false;
  pose->rotation = rotation;
  pose->camera_position = -r.t() * translation;
  pose->inliers = static_cast<unsigned int>(inlier_indices.size());
  pose->inlier_indices = std::move(inlier_indices);
  pose->rmse = std::sqrt(squared_error / pose->inliers);
  return true;
}
}  // namespace geostream
