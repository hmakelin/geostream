#pragma once
#include <gst/gst.h>
G_BEGIN_DECLS
#define GST_TYPE_GEO_CONVERT (gst_geo_convert_get_type ())
G_DECLARE_FINAL_TYPE (GstGeoConvert, gst_geo_convert, GST, GEO_CONVERT, GstElement)
GST_ELEMENT_REGISTER_DECLARE (geoconvert)
G_END_DECLS