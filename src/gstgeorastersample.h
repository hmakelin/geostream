#pragma once
#include <gst/gst.h>
G_BEGIN_DECLS
#define GST_TYPE_GEO_RASTER_SAMPLE (gst_geo_raster_sample_get_type ())
G_DECLARE_FINAL_TYPE (GstGeoRasterSample, gst_geo_raster_sample, GST, GEO_RASTER_SAMPLE, GstElement)
GST_ELEMENT_REGISTER_DECLARE (georastersample)
G_END_DECLS