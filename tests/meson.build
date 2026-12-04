georeference_visualization_test = executable(
  'georeference_visualization_test',
  'georeference_visualization_test.cpp', '../src/visualization.cpp',
  dependencies: [opencv_dep],
  include_directories: include_directories('../src'),
)
test('georeference-visualization', georeference_visualization_test)

georeference_test = executable(
  'georeference_test',
  'georeference_test.cpp',
  dependencies: [gst_dep, gst_video_dep, gst_app_dep, gdal_dep, opencv_dep],
  include_directories: include_directories('../src'),
  cpp_args: ['-DGEOSTREAM_PLUGIN_FILE="@0@"'.format(
    join_paths(geostream_build_plugin_dir, 'libgstgeostream.so'))],
)
test('georeference', georeference_test, depends: geostream_plugin, timeout: 180)

geoquerysrc_test = executable(
  'geoquerysrc_test',
  'geoquerysrc_test.c',
  dependencies: [gst_dep, gst_app_dep, gdal_dep],
  c_args: [
    '-DGEOSTREAM_PLUGIN_FILE="@0@"'.format(
      join_paths(geostream_build_plugin_dir, 'libgstgeostream.so')),
  ],
)

test('geoquerysrc', geoquerysrc_test, depends: geostream_plugin)

georastermeta_test = executable(
  'georastermeta_test',
  'georastermeta_test.c',
  '../src/gstgeorastermeta.c',
  dependencies: [gst_dep, gst_video_dep, gst_app_dep],
  include_directories: include_directories('../src'),
)

test('georastermeta', georastermeta_test)

georasterquery_test = executable(
  'georasterquery_test',
  'georasterquery_test.c',
  dependencies: [gst_dep, gst_video_dep, gst_app_dep, gdal_dep],
  include_directories: include_directories('../src'),
  c_args: [
    '-DGEOSTREAM_PLUGIN_FILE="@0@"'.format(
      join_paths(geostream_build_plugin_dir, 'libgstgeostream.so')),
  ],
)

test('georasterquery', georasterquery_test, depends: geostream_plugin)

mav2geo_test = executable(
  'mav2geo_test',
  'mav2geo_test.c',
  dependencies: [gst_dep, gst_app_dep, gdal_dep],
  c_args: [
    '-DGEOSTREAM_PLUGIN_FILE="@0@"'.format(
      join_paths(geostream_build_plugin_dir, 'libgstgeostream.so')),
  ],
)

test('mav2geo', mav2geo_test, depends: geostream_plugin)

geocamerafootprint_geometry_test = executable(
  'geocamerafootprint_geometry_test',
  'geocamerafootprint_geometry_test.c',
  '../src/geocamerafootprint.c',
  dependencies: [gst_dep, gdal_dep, math_dep],
  include_directories: include_directories('../src'),
)

test('geocamerafootprint-geometry', geocamerafootprint_geometry_test)

geocamerafootprint_test = executable(
  'geocamerafootprint_test',
  'geocamerafootprint_test.c',
  dependencies: [gst_dep, gst_app_dep, gdal_dep, math_dep],
  c_args: [
    '-DGEOSTREAM_PLUGIN_FILE="@0@"'.format(
      join_paths(geostream_build_plugin_dir, 'libgstgeostream.so')),
  ],
)

test('geocamerafootprint', geocamerafootprint_test, depends: geostream_plugin)

geowarp_test = executable(
  'geowarp_test',
  'geowarp_test.c',
  dependencies: [gst_dep, gst_app_dep, gdal_dep, math_dep, dependency('gmodule-2.0')],
  include_directories: include_directories('../src'),
  c_args: ['-DGEOSTREAM_PLUGIN_FILE="@0@"'.format(
    join_paths(geostream_build_plugin_dir, 'libgstgeostream.so'))],
)

test('geowarp', geowarp_test, depends: geostream_plugin)

geo2mavframe_test = executable('geo2mavframe_test',
  'geo2mavframe_test.c', '../src/geo2mavframe.c',
  dependencies: [gst_dep, math_dep],
  include_directories: include_directories('../src'))
test('geo2mavframe', geo2mavframe_test)

geo2mav_test = executable('geo2mav_test', 'geo2mav_test.c',
  dependencies: [gst_dep, gst_app_dep, gdal_dep],
  c_args: ['-DGEOSTREAM_PLUGIN_FILE="@0@"'.format(
    join_paths(geostream_build_plugin_dir, 'libgstgeostream.so'))])
test('geo2mav', geo2mav_test, depends: geostream_plugin)

georastersample_geometry_test = executable('georastersample_geometry_test',
  'georastersample_geometry_test.c', '../src/georastersample.c',
  dependencies: [gst_dep, gdal_dep, math_dep],
  include_directories: include_directories('../src'))
test('georastersample-geometry', georastersample_geometry_test)

georastersample_test = executable('georastersample_test', 'georastersample_test.c',
  dependencies: [gst_dep, gst_app_dep, gdal_dep],
  c_args: ['-DGEOSTREAM_PLUGIN_FILE="@0@"'.format(
    join_paths(geostream_build_plugin_dir, 'libgstgeostream.so'))])
test('georastersample', georastersample_test, depends: geostream_plugin)

geoconvert_geometry_test = executable('geoconvert_geometry_test',
  'geoconvert_geometry_test.c', '../src/geoconvert.c',
  dependencies: [gst_dep, gdal_dep], include_directories: include_directories('../src'))
test('geoconvert-geometry', geoconvert_geometry_test)

geoconvert_test = executable('geoconvert_test', 'geoconvert_test.c',
  dependencies: [gst_dep, gst_app_dep, gdal_dep],
  c_args: ['-DGEOSTREAM_PLUGIN_FILE="@0@"'.format(
    join_paths(geostream_build_plugin_dir, 'libgstgeostream.so'))])
test('geoconvert', geoconvert_test, depends: geostream_plugin)