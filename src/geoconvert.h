#pragma once

#include <glib.h>
#include <gdal/ogr_api.h>

gboolean geo_convert_geometry (OGRGeometryH geometry,
    const gchar *source_crs, const gchar *target_crs,
    const gchar *source_vertical, const gchar *target_vertical);