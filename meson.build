project(
  'geostream',
  'c',
  'cpp',
  version: '1.0.0',
  license: 'MIT',
  meson_version: '>=0.62.0',
  default_options: [
    'c_std=c11',
    'cpp_std=c++17',
    'warning_level=2',
  ],
)

gst_req = '>=1.22.0'
gst_dep = dependency('gstreamer-1.0', version: gst_req)
gst_base_dep = dependency('gstreamer-base-1.0', version: gst_req)
gst_video_dep = dependency('gstreamer-video-1.0', version: gst_req)
gst_app_dep = dependency('gstreamer-app-1.0', version: gst_req)
gdal_dep = dependency('gdal', version: '>=3.6.0')
opencv_headers = dependency('opencv4').partial_dependency(compile_args: true, includes: true)
cpp = meson.get_compiler('cpp')
opencv_dep = declare_dependency(
  dependencies: [
    opencv_headers,
    cpp.find_library('opencv_core'),
    cpp.find_library('opencv_imgproc'),
    cpp.find_library('opencv_calib3d'),
  ],
)
onnx_dep = dependency('libonnxruntime')
math_dep = meson.get_compiler('c').find_library('m', required: false)

gst_plugin_dir = gst_dep.get_variable(
  pkgconfig: 'pluginsdir',
  default_value: join_paths(get_option('libdir'), 'gstreamer-1.0'),
)

geostream_build_plugin_dir = join_paths(meson.current_build_dir(), 'src')

add_project_arguments(
  '-DG_LOG_DOMAIN="geostream"',
  language: 'c',
)

subdir('src')
subdir('tests')

summary(
  {
    'version': meson.project_version(),
    'gstreamer requirement': gst_req,
    'GDAL requirement': '>=3.6.0',
    'plugin install dir': gst_plugin_dir,
  },
  section: 'geostream',
)