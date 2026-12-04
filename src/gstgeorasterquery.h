#pragma once

#include <gst/gst.h>

G_BEGIN_DECLS

#define GST_TYPE_GEO_RASTER_QUERY (gst_geo_raster_query_get_type ())
G_DECLARE_FINAL_TYPE (
    GstGeoRasterQuery,
    gst_geo_raster_query,
    GST,
    GEO_RASTER_QUERY,
    GstElement)

GST_ELEMENT_REGISTER_DECLARE (georasterquery)

G_END_DECLS