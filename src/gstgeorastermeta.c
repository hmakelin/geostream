#include "gstgeorastermeta.h"

#include <string.h>

static gboolean
gst_geo_raster_meta_init (GstMeta *meta, gpointer params, GstBuffer *buffer)
{
  GstGeoRasterMeta *raster_meta = (GstGeoRasterMeta *) meta;

  (void) params;
  (void) buffer;

  raster_meta->crs = NULL;
  memset (raster_meta->geotransform, 0, sizeof (raster_meta->geotransform));
  raster_meta->has_nodata = FALSE;
  raster_meta->nodata = 0.0;
  raster_meta->query_id = 0;
  return TRUE;
}

static void
gst_geo_raster_meta_free (GstMeta *meta, GstBuffer *buffer)
{
  GstGeoRasterMeta *raster_meta = (GstGeoRasterMeta *) meta;

  (void) buffer;
  g_free (raster_meta->crs);
}

static gboolean
gst_geo_raster_meta_transform (
    GstBuffer *dest,
    GstMeta *meta,
    GstBuffer *src,
    GQuark type,
    gpointer data)
{
  GstGeoRasterMeta *source_meta = (GstGeoRasterMeta *) meta;
  (void) src;

  if (GST_META_TRANSFORM_IS_COPY (type)) {
    const GstMetaTransformCopy *copy = data;

    if (copy != NULL && copy->region) {
      return FALSE;
    }
  } else {
    return FALSE;
  }

  return gst_buffer_add_geo_raster_meta (
      dest,
      source_meta->crs,
      source_meta->geotransform,
      source_meta->has_nodata,
      source_meta->nodata,
      source_meta->query_id) != NULL;
}

GType
gst_geo_raster_meta_api_get_type (void)
{
  static gsize type = 0;
  static const gchar *tags[] = {"video", "size", "orientation", NULL};

  if (g_once_init_enter (&type)) {
    const GType registered_type = gst_meta_api_type_register (
        "GstGeoRasterMetaAPI", tags);
    g_once_init_leave (&type, registered_type);
  }

  return (GType) type;
}

const GstMetaInfo *
gst_geo_raster_meta_get_info (void)
{
  static gsize info = 0;

  if (g_once_init_enter (&info)) {
    const GstMetaInfo *registered_info = gst_meta_register (
        GST_GEO_RASTER_META_API_TYPE,
        "GstGeoRasterMeta",
        sizeof (GstGeoRasterMeta),
        gst_geo_raster_meta_init,
        gst_geo_raster_meta_free,
        gst_geo_raster_meta_transform);
    g_once_init_leave (&info, (gsize) registered_info);
  }

  return (const GstMetaInfo *) info;
}

GstGeoRasterMeta *
gst_buffer_add_geo_raster_meta (
    GstBuffer *buffer,
    const gchar *crs,
    const gdouble geotransform[6],
    gboolean has_nodata,
    gdouble nodata,
    guint64 query_id)
{
  GstGeoRasterMeta *meta;

  g_return_val_if_fail (GST_IS_BUFFER (buffer), NULL);
  g_return_val_if_fail (crs != NULL, NULL);
  g_return_val_if_fail (geotransform != NULL, NULL);

  meta = (GstGeoRasterMeta *) gst_buffer_add_meta (
      buffer, GST_GEO_RASTER_META_INFO, NULL);
  if (meta == NULL) {
    return NULL;
  }

  meta->crs = g_strdup (crs);
  memcpy (meta->geotransform, geotransform, sizeof (meta->geotransform));
  meta->has_nodata = has_nodata;
  meta->nodata = nodata;
  meta->query_id = query_id;
  return meta;
}

GstGeoRasterMeta *
gst_buffer_get_geo_raster_meta (GstBuffer *buffer)
{
  g_return_val_if_fail (GST_IS_BUFFER (buffer), NULL);
  return (GstGeoRasterMeta *) gst_buffer_get_meta (
      buffer, GST_GEO_RASTER_META_API_TYPE);
}