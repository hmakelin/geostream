#pragma once

#include <glib.h>
#include <gdal/gdal.h>

gboolean geo_raster_sample_height (GDALDatasetH dataset, gint band_index,
    const gchar *point_crs, gdouble longitude, gdouble latitude,
    gdouble altitude, gdouble *height);