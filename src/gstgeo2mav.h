#pragma once

#include <gst/gst.h>

G_BEGIN_DECLS
#define GST_TYPE_GEO2_MAV (gst_geo2_mav_get_type ())
G_DECLARE_FINAL_TYPE (GstGeo2Mav, gst_geo2_mav, GST, GEO2_MAV, GstElement)
GST_ELEMENT_REGISTER_DECLARE (geo2mav)
G_END_DECLS