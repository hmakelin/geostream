#pragma once

#include <gst/gst.h>

G_BEGIN_DECLS

#define GST_TYPE_GEO_CAMERA_FOOTPRINT (gst_geo_camera_footprint_get_type ())
G_DECLARE_FINAL_TYPE (GstGeoCameraFootprint, gst_geo_camera_footprint,
    GST, GEO_CAMERA_FOOTPRINT, GstElement)

GST_ELEMENT_REGISTER_DECLARE (geocamerafootprint)

G_END_DECLS