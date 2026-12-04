#pragma once

#include <glib.h>
#include <gdal/ogr_api.h>

OGRGeometryH geo_camera_footprint_create (
    gdouble longitude, gdouble latitude, gdouble height,
    gdouble horizontal_fov, gdouble vertical_fov);