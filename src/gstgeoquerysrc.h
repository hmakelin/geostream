#pragma once

#include <gst/base/gstbasesrc.h>

G_BEGIN_DECLS

#define GST_TYPE_GEO_QUERY_SRC (gst_geo_query_src_get_type ())
G_DECLARE_FINAL_TYPE (
    GstGeoQuerySrc,
    gst_geo_query_src,
    GST,
    GEO_QUERY_SRC,
    GstBaseSrc)

GST_ELEMENT_REGISTER_DECLARE (geoquerysrc)

G_END_DECLS