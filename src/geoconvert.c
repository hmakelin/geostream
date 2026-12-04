#include "geoconvert.h"

#include <gdal/gdal_version.h>
#include <gdal/ogr_srs_api.h>

gboolean
geo_convert_geometry (OGRGeometryH geometry, const gchar *source_crs,
    const gchar *target_crs, const gchar *source_vertical,
    const gchar *target_vertical)
{
  OGRSpatialReferenceH source = NULL, target = NULL;
  OGRSpatialReferenceH source_height = NULL, target_height = NULL;
  OGRSpatialReferenceH source_compound = NULL, target_compound = NULL;
  OGRCoordinateTransformationH transform = NULL;
  OGRCoordinateTransformationOptionsH options = NULL;
  gboolean vertical_change, result = FALSE;

  if (geometry == NULL || source_crs == NULL || target_crs == NULL) return FALSE;
  vertical_change = g_strcmp0 (source_vertical, target_vertical) != 0;
  if (vertical_change && (!OGR_G_Is3D (geometry) || source_vertical == NULL
          || !*source_vertical || target_vertical == NULL || !*target_vertical)) return FALSE;
#if GDAL_VERSION_NUM < 3080000
  if (vertical_change) return FALSE;
#endif
  source = OSRNewSpatialReference (NULL);
  target = OSRNewSpatialReference (NULL);
  if (source == NULL || target == NULL
      || OSRSetFromUserInput (source, source_crs) != OGRERR_NONE
      || OSRSetFromUserInput (target, target_crs) != OGRERR_NONE) goto done;
  OSRSetAxisMappingStrategy (source, OAMS_TRADITIONAL_GIS_ORDER);
  OSRSetAxisMappingStrategy (target, OAMS_TRADITIONAL_GIS_ORDER);
  if (vertical_change) {
    source_height = OSRNewSpatialReference (NULL);
    target_height = OSRNewSpatialReference (NULL);
    source_compound = OSRNewSpatialReference (NULL);
    target_compound = OSRNewSpatialReference (NULL);
    if (source_height == NULL || target_height == NULL
        || source_compound == NULL || target_compound == NULL
        || OSRSetFromUserInput (source_height, source_vertical) != OGRERR_NONE
        || OSRSetFromUserInput (target_height, target_vertical) != OGRERR_NONE
        || !OSRIsVertical (source_height) || !OSRIsVertical (target_height)
        || OSRSetCompoundCS (source_compound, "source", source, source_height) != OGRERR_NONE
        || OSRSetCompoundCS (target_compound, "target", target, target_height) != OGRERR_NONE) goto done;
    OSRSetAxisMappingStrategy (source_compound, OAMS_TRADITIONAL_GIS_ORDER);
    OSRSetAxisMappingStrategy (target_compound, OAMS_TRADITIONAL_GIS_ORDER);
  }
  options = OCTNewCoordinateTransformationOptions ();
  if (options == NULL || !OCTCoordinateTransformationOptionsSetBallparkAllowed (options, FALSE)) goto done;
#if GDAL_VERSION_NUM >= 3080000
  if (!OCTCoordinateTransformationOptionsSetOnlyBest (options, TRUE)) goto done;
#endif
  transform = OCTNewCoordinateTransformationEx (
      vertical_change ? source_compound : source,
      vertical_change ? target_compound : target, options);
  if (transform != NULL && OGR_G_Transform (geometry, transform) == OGRERR_NONE)
    result = TRUE;

done:
  if (transform != NULL) OCTDestroyCoordinateTransformation (transform);
  if (options != NULL) OCTDestroyCoordinateTransformationOptions (options);
  if (source_compound != NULL) OSRDestroySpatialReference (source_compound);
  if (target_compound != NULL) OSRDestroySpatialReference (target_compound);
  if (source_height != NULL) OSRDestroySpatialReference (source_height);
  if (target_height != NULL) OSRDestroySpatialReference (target_height);
  if (source != NULL) OSRDestroySpatialReference (source);
  if (target != NULL) OSRDestroySpatialReference (target);
  return result;
}