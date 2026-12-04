#include "georastersample.h"

#include <gdal/ogr_srs_api.h>
#include <math.h>

gboolean
geo_raster_sample_height (GDALDatasetH dataset, gint band_index,
    const gchar *point_crs, gdouble longitude, gdouble latitude,
    gdouble altitude, gdouble *height)
{
  OGRSpatialReferenceH source = NULL, target = NULL;
  OGRCoordinateTransformationH transform = NULL;
  GDALRasterBandH band;
  gdouble affine[6], inverse[6], pixel_x, pixel_y, value, nodata;
  gint has_nodata = FALSE;
  gint column, row;
  gboolean success = FALSE;
  const gchar *projection;

  if (dataset == NULL || point_crs == NULL || height == NULL
      || !isfinite (longitude) || !isfinite (latitude) || !isfinite (altitude)) return FALSE;
  band = GDALGetRasterBand (dataset, band_index);
  projection = GDALGetProjectionRef (dataset);
  if (band == NULL || projection == NULL || *projection == '\0'
      || GDALGetGeoTransform (dataset, affine) != CE_None
      || !GDALInvGeoTransform (affine, inverse)) return FALSE;
  source = OSRNewSpatialReference (NULL);
  target = OSRNewSpatialReference (NULL);
  if (source == NULL || target == NULL
      || OSRSetFromUserInput (source, point_crs) != OGRERR_NONE
      || OSRSetFromUserInput (target, projection) != OGRERR_NONE) goto done;
  OSRSetAxisMappingStrategy (source, OAMS_TRADITIONAL_GIS_ORDER);
  OSRSetAxisMappingStrategy (target, OAMS_TRADITIONAL_GIS_ORDER);
  transform = OCTNewCoordinateTransformation (source, target);
  if (transform == NULL || !OCTTransform (transform, 1, &longitude, &latitude, NULL)
      || !isfinite (longitude) || !isfinite (latitude)) goto done;
  GDALApplyGeoTransform (inverse, longitude, latitude, &pixel_x, &pixel_y);
  if (!isfinite (pixel_x) || !isfinite (pixel_y) || pixel_x < 0 || pixel_y < 0
      || pixel_x >= GDALGetRasterXSize (dataset) || pixel_y >= GDALGetRasterYSize (dataset)) goto done;
  column = (gint) floor (pixel_x);
  row = (gint) floor (pixel_y);
  if (GDALRasterIO (band, GF_Read, column, row, 1, 1, &value, 1, 1,
          GDT_Float64, 0, 0) != CE_None) goto done;
  nodata = GDALGetRasterNoDataValue (band, &has_nodata);
  if (!isfinite (value) || (has_nodata && value == nodata)) goto done;
  if (!(GDALGetMaskFlags (band) & GMF_ALL_VALID)) {
    guint8 valid = 0;
    if (GDALRasterIO (GDALGetMaskBand (band), GF_Read, column, row, 1, 1,
            &valid, 1, 1, GDT_Byte, 0, 0) != CE_None || valid == 0) goto done;
  }
  value = value * GDALGetRasterScale (band, NULL) + GDALGetRasterOffset (band, NULL);
  if (!isfinite (value) || !isfinite (altitude - value)) goto done;
  *height = altitude - value;
  success = TRUE;

done:
  if (transform != NULL) OCTDestroyCoordinateTransformation (transform);
  if (source != NULL) OSRDestroySpatialReference (source);
  if (target != NULL) OSRDestroySpatialReference (target);
  return success;
}