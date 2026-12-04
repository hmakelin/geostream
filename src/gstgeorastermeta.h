#pragma once

#include <gst/gst.h>

G_BEGIN_DECLS

typedef struct _GstGeoRasterMeta GstGeoRasterMeta;

struct _GstGeoRasterMeta {
  GstMeta meta;
  gchar *crs;
  gdouble geotransform[6];
  gboolean has_nodata;
  gdouble nodata;
  guint64 query_id;
};

#define GST_GEO_RASTER_META_API_TYPE (gst_geo_raster_meta_api_get_type ())
#define GST_GEO_RASTER_META_INFO (gst_geo_raster_meta_get_info ())

GType gst_geo_raster_meta_api_get_type (void);
const GstMetaInfo *gst_geo_raster_meta_get_info (void);

GstGeoRasterMeta *gst_buffer_add_geo_raster_meta (
    GstBuffer *buffer,
    const gchar *crs,
    const gdouble geotransform[6],
    gboolean has_nodata,
    gdouble nodata,
    guint64 query_id);

GstGeoRasterMeta *gst_buffer_get_geo_raster_meta (GstBuffer *buffer);

G_END_DECLS