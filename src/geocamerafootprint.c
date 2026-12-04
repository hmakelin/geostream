#include "geocamerafootprint.h"

#include <gdal/ogr_srs_api.h>
#include <math.h>

OGRGeometryH
geo_camera_footprint_create (gdouble longitude, gdouble latitude,
    gdouble height, gdouble horizontal_fov, gdouble vertical_fov)
{
  OGRSpatialReferenceH local = NULL;
  OGRSpatialReferenceH geographic = NULL;
  OGRCoordinateTransformationH transform = NULL;
  OGRCoordinateTransformationH to_local = NULL;
  OGRGeometryH ring = NULL;
  OGRGeometryH polygon = NULL;
  gchar *definition = NULL;
  gchar latitude_text[G_ASCII_DTOSTR_BUF_SIZE];
  gchar longitude_text[G_ASCII_DTOSTR_BUF_SIZE];
  gdouble half_width;
  gdouble half_height;
  gdouble x[5];
  gdouble y[5];
  gboolean success = FALSE;
  guint index;

  if (!isfinite (longitude) || !isfinite (latitude) || !isfinite (height)
      || !isfinite (horizontal_fov) || !isfinite (vertical_fov)
      || longitude < -180.0 || longitude > 180.0
      || latitude <= -90.0 || latitude >= 90.0 || height <= 0.0
      || horizontal_fov <= 0.0 || horizontal_fov >= G_PI
      || vertical_fov <= 0.0 || vertical_fov >= G_PI) {
    return NULL;
  }
  half_width = height * tan (horizontal_fov / 2.0);
  half_height = height * tan (vertical_fov / 2.0);
    if (!isfinite (half_width) || !isfinite (half_height)
      || half_width <= 0.0 || half_height <= 0.0
      || hypot (half_width, half_height) >= 10000000.0) {
    return NULL;
  }

  local = OSRNewSpatialReference (NULL);
  geographic = OSRNewSpatialReference (NULL);
    g_ascii_dtostr (latitude_text, sizeof (latitude_text), latitude);
    g_ascii_dtostr (longitude_text, sizeof (longitude_text), longitude);
    definition = g_strdup_printf (
      "+proj=aeqd +lat_0=%s +lon_0=%s +datum=WGS84 +units=m +no_defs",
      latitude_text, longitude_text);
  if (local == NULL || geographic == NULL
      || OSRSetFromUserInput (local, definition) != OGRERR_NONE
      || OSRSetFromUserInput (geographic, "EPSG:4326") != OGRERR_NONE) {
    goto done;
  }
  OSRSetAxisMappingStrategy (local, OAMS_TRADITIONAL_GIS_ORDER);
  OSRSetAxisMappingStrategy (geographic, OAMS_TRADITIONAL_GIS_ORDER);
  transform = OCTNewCoordinateTransformation (local, geographic);
  to_local = OCTNewCoordinateTransformation (geographic, local);
  if (transform == NULL || to_local == NULL) {
    goto done;
  }

  for (index = 0; index < 2; index++) {
    gdouble pole_x = longitude;
    gdouble pole_y = index == 0 ? 90.0 : -90.0;
    if (!OCTTransform (to_local, 1, &pole_x, &pole_y, NULL)) {
      goto done;
    }
    if (fabs (pole_x) <= half_width && fabs (pole_y) <= half_height) {
      goto done;
    }
  }

  x[0] = -half_width; y[0] = -half_height;
  x[1] = half_width; y[1] = -half_height;
  x[2] = half_width; y[2] = half_height;
  x[3] = -half_width; y[3] = half_height;
  x[4] = x[0]; y[4] = y[0];
  if (!OCTTransform (transform, 5, x, y, NULL)) {
    goto done;
  }
  for (index = 0; index < 5; index++) {
    if (!isfinite (x[index]) || !isfinite (y[index])
        || x[index] < -180.0 || x[index] > 180.0
        || y[index] <= -90.0 || y[index] >= 90.0
        || (index > 0 && fabs (x[index] - x[index - 1]) >= 180.0)) {
      goto done;
    }
  }
  ring = OGR_G_CreateGeometry (wkbLinearRing);
  polygon = OGR_G_CreateGeometry (wkbPolygon);
  if (ring == NULL || polygon == NULL) {
    goto done;
  }
  for (index = 0; index < 5; index++) {
    OGR_G_AddPoint_2D (ring, x[index], y[index]);
  }
  if (OGR_G_AddGeometryDirectly (polygon, ring) != OGRERR_NONE) {
    goto done;
  }
  ring = NULL;
  success = TRUE;

done:
  if (ring != NULL) OGR_G_DestroyGeometry (ring);
  if (!success && polygon != NULL) {
    OGR_G_DestroyGeometry (polygon);
    polygon = NULL;
  }
  if (transform != NULL) OCTDestroyCoordinateTransformation (transform);
  if (to_local != NULL) OCTDestroyCoordinateTransformation (to_local);
  if (local != NULL) OSRDestroySpatialReference (local);
  if (geographic != NULL) OSRDestroySpatialReference (geographic);
  g_free (definition);
  return polygon;
}