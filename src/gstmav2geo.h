#pragma once

#include <gst/gst.h>

G_BEGIN_DECLS

#define GST_TYPE_MAV2_GEO (gst_mav2_geo_get_type ())
G_DECLARE_FINAL_TYPE (
    GstMav2Geo,
    gst_mav2_geo,
    GST,
    MAV2_GEO,
    GstElement)

GST_ELEMENT_REGISTER_DECLARE (mav2geo)

G_END_DECLS