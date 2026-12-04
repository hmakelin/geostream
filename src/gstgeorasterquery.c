#include "gstgeorasterquery.h"

#include "gstgeorastermeta.h"

#include <gst/video/video.h>
#include <gdal/cpl_conv.h>
#include <gdal/gdal.h>
#include <gdal/gdal_alg.h>
#include <gdal/ogr_api.h>
#include <gdal/ogr_srs_api.h>

#include <math.h>
#include <string.h>

struct _GstGeoRasterQuery {
  GstElement parent;
  GstPad *sinkpad;
  GstPad *srcpad;
  gchar *dataset_path;
  gint band_index;
  gdouble fill;
  gdouble point_radius;
  gboolean mask;
  GstCaps *input_caps;
  GDALDatasetH dataset;
  guint64 query_id;
};

G_DEFINE_TYPE (GstGeoRasterQuery, gst_geo_raster_query, GST_TYPE_ELEMENT)

GST_ELEMENT_REGISTER_DEFINE (
    georasterquery,
  "georasterquery",
    GST_RANK_NONE,
    GST_TYPE_GEO_RASTER_QUERY)

enum {
  PROP_0,
  PROP_DATASET,
  PROP_BAND,
  PROP_FILL,
  PROP_POINT_RADIUS,
  PROP_MASK,
};

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE (
    "sink",
    GST_PAD_SINK,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS (
        "application/geo+json; application/x-wkb; application/gml+xml"));

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE (
    "src",
    GST_PAD_SRC,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS (
        "video/x-raw, "
        "format=(string){GRAY8,GRAY16_LE}, "
        "width=(int)[1,MAX], height=(int)[1,MAX], "
        "framerate=(fraction)[0/1,MAX]; "
        "application/x-georaster, "
        "datatype=(string){f32,f64,i16,u16}, bands=(int)1, "
        "width=(int)[1,MAX], height=(int)[1,MAX], "
        "framerate=(fraction)[0/1,MAX], layout=(string)pixel-interleaved"));

typedef enum {
  GEO_QUERY_OUTPUT_GRAY8,
  GEO_QUERY_OUTPUT_GRAY16,
  GEO_QUERY_OUTPUT_F32,
  GEO_QUERY_OUTPUT_F64,
  GEO_QUERY_OUTPUT_I16,
  GEO_QUERY_OUTPUT_U16,
} GstGeoQueryOutput;

static CPLErr
gst_geo_raster_query_read_padded (
    GDALRasterBandH band, GDALDataType read_type, gint x_offset, gint y_offset,
    gint source_width, gint source_height, gint raster_width, gint raster_height,
    gint output_width, gint output_height, gint pixel_stride, gint row_stride,
    gdouble fill, guint8 *output)
{
  union { gdouble align; guint8 bytes[8]; } fill_pixel;
  gint64 left = MAX ((gint64) x_offset, 0);
  gint64 right = MIN ((gint64) x_offset + source_width, raster_width);
  guint8 *source_row = NULL;
  gint row;
  gint column;
  CPLErr result = CE_None;

  GDALCopyWords (&fill, GDT_Float64, 0, fill_pixel.bytes, read_type, 0, 1);
  if (right > left) {
    source_row = g_try_malloc_n ((gsize) (right - left), (gsize) pixel_stride);
    if (source_row == NULL) {
      return CE_Failure;
    }
  }
  for (row = 0; row < output_height; row++) {
    gint64 source_y = (gint64) y_offset + (gint64) floor (
        (row + 0.5) * source_height / output_height);
    guint8 *output_row = output + (gsize) row * row_stride;

    for (column = 0; column < output_width; column++) {
      memcpy (output_row + (gsize) column * pixel_stride, fill_pixel.bytes,
          pixel_stride);
    }
    if (source_row == NULL || source_y < 0 || source_y >= raster_height) {
      continue;
    }
    result = GDALRasterIO (band, GF_Read, (gint) left, (gint) source_y,
        (gint) (right - left), 1, source_row, (gint) (right - left), 1,
        read_type, pixel_stride, 0);
    if (result != CE_None) {
      break;
    }
    for (column = 0; column < output_width; column++) {
      gint64 source_x = (gint64) x_offset + (gint64) floor (
          (column + 0.5) * source_width / output_width);
      if (source_x >= left && source_x < right) {
        memcpy (output_row + (gsize) column * pixel_stride,
            source_row + (gsize) (source_x - left) * pixel_stride, pixel_stride);
      }
    }
  }
  g_free (source_row);
  return result;
}

static GstCaps *
gst_geo_raster_query_output_caps (GstGeoRasterQuery *self)
{
  GstCaps *allowed = gst_pad_peer_query_caps (self->srcpad, NULL);
  GstCaps *templ = gst_static_pad_template_get_caps (&src_template);
  GstCaps *caps;

  if (allowed == NULL) {
    allowed = gst_caps_ref (templ);
  }
  caps = gst_caps_intersect_full (templ, allowed, GST_CAPS_INTERSECT_FIRST);
  gst_caps_unref (templ);
  gst_caps_unref (allowed);
  return caps;
}

static gboolean
gst_geo_raster_query_prepare_output_caps (
    GstGeoRasterQuery *self,
    GstCaps **caps_out,
    GstGeoQueryOutput *output_type,
    gint *width,
    gint *height)
{
  GstCaps *caps = gst_geo_raster_query_output_caps (self);
  GstStructure *structure;
  const gchar *media_type;
  const gchar *format;
  gint fps_n = 0;
  gint fps_d = 1;

  if (caps == NULL || gst_caps_is_empty (caps)) {
    if (caps != NULL) {
      gst_caps_unref (caps);
    }
    return FALSE;
  }

  caps = gst_caps_make_writable (caps);
  caps = gst_caps_fixate (caps);
  structure = gst_caps_get_structure (caps, 0);
  media_type = gst_structure_get_name (structure);
  if (!gst_structure_get_int (structure, "width", width)
      || !gst_structure_get_int (structure, "height", height)) {
    gst_caps_unref (caps);
    return FALSE;
  }

  if (g_str_equal (media_type, "video/x-raw")) {
    format = gst_structure_get_string (structure, "format");
    if (g_strcmp0 (format, "GRAY8") == 0) {
      *output_type = GEO_QUERY_OUTPUT_GRAY8;
    } else if (g_strcmp0 (format, "GRAY16_LE") == 0) {
      *output_type = GEO_QUERY_OUTPUT_GRAY16;
    } else {
      gst_caps_unref (caps);
      return FALSE;
    }
  } else {
    const gchar *datatype = gst_structure_get_string (structure, "datatype");
    if (g_strcmp0 (datatype, "f32") == 0) {
      *output_type = GEO_QUERY_OUTPUT_F32;
    } else if (g_strcmp0 (datatype, "f64") == 0) {
      *output_type = GEO_QUERY_OUTPUT_F64;
    } else if (g_strcmp0 (datatype, "i16") == 0) {
      *output_type = GEO_QUERY_OUTPUT_I16;
    } else if (g_strcmp0 (datatype, "u16") == 0) {
      *output_type = GEO_QUERY_OUTPUT_U16;
    } else {
      gst_caps_unref (caps);
      return FALSE;
    }
  }

  if (!gst_structure_get_fraction (structure, "framerate", &fps_n, &fps_d)) {
    fps_n = 0;
    fps_d = 1;
    gst_structure_set (structure, "framerate", GST_TYPE_FRACTION, fps_n, fps_d, NULL);
  }

  if (!gst_pad_set_caps (self->srcpad, caps)) {
    gst_caps_unref (caps);
    return FALSE;
  }

  *caps_out = caps;
  return TRUE;
}

static gboolean
gst_geo_raster_query_densify_geometry (
    OGRGeometryH geometry, OGRSpatialReferenceH source_srs)
{
  gdouble max_segment_length;

  if (OSRIsGeographic (source_srs)) {
    const gdouble angular_units = OSRGetAngularUnits (source_srs, NULL);
    max_segment_length = (0.01 * G_PI / 180.0) / angular_units;
  } else {
    const gdouble linear_units = OSRGetLinearUnits (source_srs, NULL);
    max_segment_length = 1000.0 / linear_units;
  }

  if (!isfinite (max_segment_length) || max_segment_length <= 0.0) {
    return FALSE;
  }
  OGR_G_Segmentize (geometry, max_segment_length);
  return TRUE;
}

static gboolean
gst_geo_raster_query_transform_geometry (
    GstGeoRasterQuery *self, OGRGeometryH geometry, const gchar *input_crs)
{
  OGRSpatialReferenceH dataset_srs;
  OGRSpatialReferenceH input_srs;
  const gchar *projection = GDALGetProjectionRef (self->dataset);
  gboolean matches;
  gboolean success = FALSE;

  if (projection == NULL || *projection == '\0' || input_crs == NULL) {
    return FALSE;
  }

  dataset_srs = OSRNewSpatialReference (projection);
  input_srs = OSRNewSpatialReference (NULL);
  if (dataset_srs == NULL || input_srs == NULL
      || OSRSetFromUserInput (input_srs, input_crs) != OGRERR_NONE) {
    if (dataset_srs != NULL) {
      OSRDestroySpatialReference (dataset_srs);
    }
    if (input_srs != NULL) {
      OSRDestroySpatialReference (input_srs);
    }
    return FALSE;
  }

  OSRSetAxisMappingStrategy (dataset_srs, OAMS_TRADITIONAL_GIS_ORDER);
  OSRSetAxisMappingStrategy (input_srs, OAMS_TRADITIONAL_GIS_ORDER);
  matches = OSRIsSame (dataset_srs, input_srs) != 0;
  if (!matches && OSRIsGeographic (dataset_srs)
      && OSRIsGeographic (input_srs)) {
    matches = OSRIsSameGeogCS (dataset_srs, input_srs) != 0;
  }
  if (matches) {
    success = TRUE;
  } else {
    OGRCoordinateTransformationH transform =
        OCTNewCoordinateTransformation (input_srs, dataset_srs);
    if (transform != NULL) {
      success = gst_geo_raster_query_densify_geometry (geometry, input_srs)
          && OGR_G_Transform (geometry, transform) == OGRERR_NONE;
      OCTDestroyCoordinateTransformation (transform);
    }
  }
  OSRDestroySpatialReference (dataset_srs);
  OSRDestroySpatialReference (input_srs);
  return success;
}

static gboolean
gst_geo_raster_query_gml_crs_matches (
    OGRGeometryH geometry,
    const gchar *caps_crs)
{
  OGRSpatialReferenceH geometry_srs = OGR_G_GetSpatialReference (geometry);
  OGRSpatialReferenceH caps_srs;
  gboolean matches;

  if (geometry_srs == NULL) {
    return TRUE;
  }
  caps_srs = OSRNewSpatialReference (NULL);
  if (caps_srs == NULL
      || OSRSetFromUserInput (caps_srs, caps_crs) != OGRERR_NONE) {
    if (caps_srs != NULL) {
      OSRDestroySpatialReference (caps_srs);
    }
    return FALSE;
  }

  OSRSetAxisMappingStrategy (geometry_srs, OAMS_TRADITIONAL_GIS_ORDER);
  OSRSetAxisMappingStrategy (caps_srs, OAMS_TRADITIONAL_GIS_ORDER);
  matches = OSRIsSame (geometry_srs, caps_srs) != 0;
  if (!matches && OSRIsGeographic (geometry_srs)
      && OSRIsGeographic (caps_srs)) {
    matches = OSRIsSameGeogCS (geometry_srs, caps_srs) != 0;
  }
  OSRDestroySpatialReference (caps_srs);
  return matches;
}

static gboolean
gst_geo_raster_query_expand_point (
    GstGeoRasterQuery *self,
    OGRGeometryH *geometry_ptr,
    const gchar *input_crs)
{
  OGRGeometryH point = *geometry_ptr;
  OGRGeometryH ring = NULL;
  OGRGeometryH polygon = NULL;
  OGRSpatialReferenceH input_srs = NULL;
  OGRSpatialReferenceH geographic_srs = NULL;
  OGRSpatialReferenceH local_srs = NULL;
  OGRCoordinateTransformationH to_geographic = NULL;
  OGRCoordinateTransformationH to_input = NULL;
  gchar *local_definition = NULL;
  gdouble center_x = OGR_G_GetX (point, 0);
  gdouble center_y = OGR_G_GetY (point, 0);
  gdouble center_z = OGR_G_GetZ (point, 0);
  gboolean success = FALSE;
  if (!isfinite (self->point_radius) || self->point_radius <= 0.0) {
    GST_ELEMENT_ERROR (self, STREAM, FORMAT,
        ("Point queries require a positive point-radius in metres"), (NULL));
    return FALSE;
  }
  input_srs = OSRNewSpatialReference (NULL);
  geographic_srs = OSRNewSpatialReference (NULL);
  local_srs = OSRNewSpatialReference (NULL);
  if (input_srs == NULL || geographic_srs == NULL || local_srs == NULL
      || OSRSetFromUserInput (input_srs, input_crs) != OGRERR_NONE
      || OSRSetFromUserInput (geographic_srs, "EPSG:4326") != OGRERR_NONE) {
    GST_ELEMENT_ERROR (self, STREAM, FORMAT,
        ("Could not initialize point-radius coordinate systems"),
        ("input CRS: %s", input_crs));
    goto done;
  }
  OSRSetAxisMappingStrategy (input_srs, OAMS_TRADITIONAL_GIS_ORDER);
  OSRSetAxisMappingStrategy (geographic_srs, OAMS_TRADITIONAL_GIS_ORDER);
  to_geographic = OCTNewCoordinateTransformation (input_srs, geographic_srs);
  if (to_geographic == NULL
      || !OCTTransform (to_geographic, 1, &center_x, &center_y, &center_z)
      || !isfinite (center_x) || !isfinite (center_y)
      || center_y < -90.0 || center_y > 90.0) {
    GST_ELEMENT_ERROR (self, STREAM, FORMAT,
        ("Could not locate point in WGS 84 for metric radius expansion"), NULL);
    goto done;
  }

  local_definition = g_strdup_printf (
      "+proj=aeqd +lat_0=%.14g +lon_0=%.14g +datum=WGS84 +units=m +no_defs +type=crs",
      center_y, center_x);
  if (OSRSetFromUserInput (local_srs, local_definition) != OGRERR_NONE) {
    GST_ELEMENT_ERROR (self, STREAM, FORMAT,
        ("Could not create local metric CRS for point-radius expansion"), NULL);
    goto done;
  }
  OSRSetAxisMappingStrategy (local_srs, OAMS_TRADITIONAL_GIS_ORDER);

  ring = OGR_G_CreateGeometry (wkbLinearRing);
  polygon = OGR_G_CreateGeometry (wkbPolygon);
  if (ring == NULL || polygon == NULL) {
    GST_ELEMENT_ERROR (self, RESOURCE, NO_SPACE_LEFT,
        ("Could not allocate point-radius footprint geometry"), NULL);
    goto done;
  }
  OGR_G_AddPoint_2D (ring, -self->point_radius, -self->point_radius);
  OGR_G_AddPoint_2D (ring, self->point_radius, -self->point_radius);
  OGR_G_AddPoint_2D (ring, self->point_radius, self->point_radius);
  OGR_G_AddPoint_2D (ring, -self->point_radius, self->point_radius);
  OGR_G_AddPoint_2D (ring, -self->point_radius, -self->point_radius);
  if (OGR_G_AddGeometryDirectly (polygon, ring) != OGRERR_NONE) {
    GST_ELEMENT_ERROR (self, STREAM, FORMAT,
        ("Could not construct point-radius footprint polygon"), NULL);
    goto done;
  }
  ring = NULL;

  to_input = OCTNewCoordinateTransformation (local_srs, input_srs);
  if (to_input == NULL || OGR_G_Transform (polygon, to_input) != OGRERR_NONE) {
    GST_ELEMENT_ERROR (self, STREAM, FORMAT,
        ("Could not transform point-radius footprint to the input CRS"), NULL);
    goto done;
  }
  OGR_G_DestroyGeometry (point);
  *geometry_ptr = polygon;
  polygon = NULL;
  success = TRUE;

done:
  if (ring != NULL) {
    OGR_G_DestroyGeometry (ring);
  }
  if (polygon != NULL) {
    OGR_G_DestroyGeometry (polygon);
  }
  if (to_input != NULL) {
    OCTDestroyCoordinateTransformation (to_input);
  }
  if (to_geographic != NULL) {
    OCTDestroyCoordinateTransformation (to_geographic);
  }
  if (input_srs != NULL) {
    OSRDestroySpatialReference (input_srs);
  }
  if (geographic_srs != NULL) {
    OSRDestroySpatialReference (geographic_srs);
  }
  if (local_srs != NULL) {
    OSRDestroySpatialReference (local_srs);
  }
  g_free (local_definition);
  return success;
}

static gdouble
gst_geo_raster_query_snap_pixel (gdouble pixel)
{
  const gdouble nearest = nearbyint (pixel);
  return fabs (pixel - nearest) <= 1e-6 ? nearest : pixel;
}

static gboolean
gst_geo_raster_query_parse_request (
    GstGeoRasterQuery *self,
    GstBuffer *input,
    gchar **crs_out,
  OGREnvelope *envelope_out,
    OGRGeometryH *geometry_out)
{
  GstCaps *caps = self->input_caps != NULL
      ? gst_caps_ref (self->input_caps)
      : NULL;
  const GstStructure *structure;
  const gchar *media_type;
  const gchar *crs;
  OGRGeometryH geometry = NULL;
  GstMapInfo map;
  gboolean success = FALSE;

  *geometry_out = NULL;

  if (caps == NULL || gst_caps_is_empty (caps)) {
    if (caps != NULL) {
      gst_caps_unref (caps);
    }
    return FALSE;
  }
  structure = gst_caps_get_structure (caps, 0);
  media_type = gst_structure_get_name (structure);
  crs = gst_structure_get_string (structure, "crs");
  *crs_out = g_strdup (crs);
  if (*crs_out == NULL || !gst_buffer_map (input, &map, GST_MAP_READ)) {
    gst_caps_unref (caps);
    return FALSE;
  }

  if (g_str_equal (media_type, "application/x-wkb")) {
    if (OGR_G_CreateFromWkb (map.data, NULL, &geometry, map.size) != OGRERR_NONE) {
      geometry = NULL;
    }
  } else if (g_str_equal (media_type, "application/geo+json")) {
    if (g_str_equal (crs, "OGC:CRS84")) {
      gchar *json = g_strndup ((const gchar *) map.data, map.size);
      geometry = OGR_G_CreateGeometryFromJson (json);
      g_free (json);
    }
  } else if (g_str_equal (media_type, "application/gml+xml")) {
    gchar *gml = g_strndup ((const gchar *) map.data, map.size);
    geometry = OGR_G_CreateFromGML (gml);
    g_free (gml);
  }

  if (geometry != NULL && !OGR_G_IsEmpty (geometry)
      && (g_strcmp0 (media_type, "application/gml+xml") != 0
          || gst_geo_raster_query_gml_crs_matches (geometry, crs))) {
    if (wkbFlatten (OGR_G_GetGeometryType (geometry)) == wkbPoint
        && !gst_geo_raster_query_expand_point (self, &geometry, crs)) {
      success = FALSE;
    } else if (!gst_geo_raster_query_transform_geometry (self, geometry, crs)) {
      GST_ELEMENT_ERROR (self, STREAM, FORMAT,
          ("Could not transform query geometry into the dataset CRS"),
          ("input CRS: %s", crs));
    } else {
      OGR_G_GetEnvelope (geometry, envelope_out);
      if (wkbFlatten (OGR_G_GetGeometryType (geometry)) == wkbPolygon) {
        GST_WARNING_OBJECT (self, "query envelope=(%g,%g)-(%g,%g)",
            envelope_out->MinX, envelope_out->MinY,
            envelope_out->MaxX, envelope_out->MaxY);
      }
      success = isfinite (envelope_out->MinX) && isfinite (envelope_out->MinY)
          && isfinite (envelope_out->MaxX) && isfinite (envelope_out->MaxY)
          && envelope_out->MaxX > envelope_out->MinX
          && envelope_out->MaxY > envelope_out->MinY;
    }
  }

  gst_buffer_unmap (input, &map);
  gst_caps_unref (caps);
  if (success) {
    *geometry_out = geometry;
  } else if (geometry != NULL) {
    OGR_G_DestroyGeometry (geometry);
  }
  return success;
}

static gboolean
gst_geo_raster_query_apply_polygon_mask (
    GstGeoRasterQuery *self,
    OGRGeometryH geometry,
    const gdouble geotransform[6],
    gint width,
    gint height,
    GDALDataType data_type,
    gint pixel_stride,
    gint row_stride,
    gboolean has_nodata,
    gdouble nodata,
    guint8 *pixels)
{
  GDALDriverH memory_driver;
  GDALDatasetH mask_dataset;
  GDALRasterBandH mask_band;
  OGRGeometryH geometries[1];
  gint band_index = 1;
  gdouble burn_value = 1.0;
  guint8 *mask_pixels;
  union { gdouble align; guint8 bytes[8]; } fill_pixel;
  gdouble fill_value = has_nodata ? nodata : self->fill;
  gint row;
  gint column;
  OGRwkbGeometryType geometry_type = wkbFlatten (OGR_G_GetGeometryType (geometry));
  gboolean success = FALSE;

  if (geometry_type != wkbPolygon && geometry_type != wkbMultiPolygon) {
    GST_ELEMENT_ERROR (self, STREAM, FORMAT,
        ("Masking currently requires a Polygon or MultiPolygon query"), (NULL));
    return FALSE;
  }
  memory_driver = GDALGetDriverByName ("MEM");
  if (memory_driver == NULL) {
    GST_ELEMENT_ERROR (self, RESOURCE, NOT_FOUND,
        ("GDAL MEM driver is not available for polygon masking"), (NULL));
    return FALSE;
  }
  mask_dataset = GDALCreate (memory_driver, "", width, height, 1, GDT_Byte, NULL);
  if (mask_dataset == NULL) {
    GST_ELEMENT_ERROR (self, RESOURCE, NO_SPACE_LEFT,
        ("Could not allocate polygon mask raster"), (NULL));
    return FALSE;
  }
  if (GDALSetGeoTransform (mask_dataset, (gdouble *) geotransform) != CE_None
      || GDALSetProjection (mask_dataset, GDALGetProjectionRef (self->dataset)) != CE_None) {
    GST_ELEMENT_ERROR (self, RESOURCE, WRITE,
        ("Could not georeference polygon mask raster"), (NULL));
    goto done;
  }
  mask_band = GDALGetRasterBand (mask_dataset, 1);
  if (mask_band == NULL || GDALFillRaster (mask_band, 0.0, 0.0) != CE_None) {
    GST_ELEMENT_ERROR (self, RESOURCE, WRITE,
        ("Could not initialize polygon mask raster"), (NULL));
    goto done;
  }
  geometries[0] = geometry;
  if (GDALRasterizeGeometries (mask_dataset, 1, &band_index, 1, geometries,
          NULL, NULL, &burn_value, NULL, NULL, NULL) != CE_None) {
    GST_ELEMENT_ERROR (self, RESOURCE, WRITE,
        ("GDAL failed to rasterize query polygon"), ("%s", CPLGetLastErrorMsg ()));
    goto done;
  }

  mask_pixels = g_try_malloc ((gsize) width * height);
  if (mask_pixels == NULL) {
    GST_ELEMENT_ERROR (self, RESOURCE, NO_SPACE_LEFT,
        ("Could not allocate polygon mask pixels"), (NULL));
    goto done;
  }
  if (GDALRasterIO (mask_band, GF_Read, 0, 0, width, height, mask_pixels,
          width, height, GDT_Byte, 1, width) != CE_None) {
    GST_ELEMENT_ERROR (self, RESOURCE, READ,
        ("Could not read polygon mask pixels"), ("%s", CPLGetLastErrorMsg ()));
    g_free (mask_pixels);
    goto done;
  }
  GDALCopyWords (&fill_value, GDT_Float64, 0, fill_pixel.bytes, data_type, 0, 1);
  for (row = 0; row < height; row++) {
    guint8 *row_pixels = pixels + (gsize) row * row_stride;
    for (column = 0; column < width; column++) {
      if (mask_pixels[(gsize) row * width + column] == 0) {
        memcpy (row_pixels + (gsize) column * pixel_stride,
            fill_pixel.bytes, pixel_stride);
      }
    }
  }
  g_free (mask_pixels);
  success = TRUE;

done:
  GDALClose (mask_dataset);
  return success;
}

static GstFlowReturn
gst_geo_raster_query_chain (
    GstPad *pad,
    GstObject *parent,
    GstBuffer *input)
{
  GstGeoRasterQuery *self = GST_GEO_RASTER_QUERY (parent);
  gchar *input_crs = NULL;
  OGRGeometryH query_geometry = NULL;
  OGREnvelope envelope;
  gdouble geotransform[6];
  gint raster_width;
  gint raster_height;
  gint x_offset;
  gint y_offset;
  gint source_width;
  gint source_height;
  gint output_width;
  gint output_height;
  GstCaps *output_caps = NULL;
  GstGeoQueryOutput output_type;
  GstVideoInfo video_info;
  GDALRasterBandH band;
  GDALDataType read_type;
  gsize output_size;
  gint pixel_stride;
  gint row_stride;
  GstBuffer *output = NULL;
  GstMapInfo map;
  gboolean has_nodata = FALSE;
  int nodata_success = FALSE;
  gdouble nodata;
  gdouble output_transform[6];
  GstGeoRasterMeta *meta;
  CPLErr read_result;
  GstFlowReturn flow = GST_FLOW_ERROR;

  (void) pad;

    if (!gst_geo_raster_query_parse_request (
      self, input, &input_crs, &envelope, &query_geometry)) {
    GST_WARNING_OBJECT (self, "Dropping invalid or unsupported geometry query");
    goto done;
  }
  if (GDALGetGeoTransform (self->dataset, geotransform) != CE_None
      || fabs (geotransform[2]) > 1e-12
      || fabs (geotransform[4]) > 1e-12
      || fabs (geotransform[1]) < 1e-15
      || fabs (geotransform[5]) < 1e-15) {
    GST_ELEMENT_ERROR (
        self, STREAM, FORMAT,
        ("Dataset must have an axis-aligned, non-degenerate geotransform"),
        (NULL));
    goto done;
  }

  raster_width = GDALGetRasterXSize (self->dataset);
  raster_height = GDALGetRasterYSize (self->dataset);
  {
    const gdouble pixel_x0 = (envelope.MinX - geotransform[0]) / geotransform[1];
    const gdouble pixel_x1 = (envelope.MaxX - geotransform[0]) / geotransform[1];
    const gdouble pixel_y0 = (envelope.MinY - geotransform[3]) / geotransform[5];
    const gdouble pixel_y1 = (envelope.MaxY - geotransform[3]) / geotransform[5];
    const gdouble min_x = gst_geo_raster_query_snap_pixel (MIN (pixel_x0, pixel_x1));
    const gdouble max_x = gst_geo_raster_query_snap_pixel (MAX (pixel_x0, pixel_x1));
    const gdouble min_y = gst_geo_raster_query_snap_pixel (MIN (pixel_y0, pixel_y1));
    const gdouble max_y = gst_geo_raster_query_snap_pixel (MAX (pixel_y0, pixel_y1));

    if (!isfinite (min_x) || !isfinite (max_x) || !isfinite (min_y)
        || !isfinite (max_y) || min_x < G_MININT + 1.0
        || min_y < G_MININT + 1.0 || max_x > G_MAXINT - 1.0
        || max_y > G_MAXINT - 1.0 || max_x - min_x > G_MAXINT - 2.0
        || max_y - min_y > G_MAXINT - 2.0) {
      GST_ELEMENT_ERROR (self, STREAM, FORMAT,
          ("Query window is too large"), (NULL));
      goto done;
    }
    x_offset = (gint) floor (min_x);
    y_offset = (gint) floor (min_y);
    source_width = (gint) ceil (max_x - x_offset);
    source_height = (gint) ceil (max_y - y_offset);
  }
  if (source_width <= 0 || source_height <= 0) {
    GST_ELEMENT_ERROR (
        self, STREAM, FORMAT,
        ("Query window must have a positive size"),
        (NULL));
    goto done;
  }

  if (!gst_geo_raster_query_prepare_output_caps (
          self, &output_caps, &output_type, &output_width, &output_height)) {
    GST_ELEMENT_ERROR (
        self, CORE, NEGOTIATION,
        ("Downstream did not select a supported raster output format"),
        (NULL));
    goto done;
  }

  band = GDALGetRasterBand (self->dataset, self->band_index);
  if (band == NULL) {
    GST_ELEMENT_ERROR (
        self, RESOURCE, SETTINGS,
        ("Selected raster band does not exist"),
        ("band=%d", self->band_index));
    goto done;
  }
  nodata = GDALGetRasterNoDataValue (band, &nodata_success);
  has_nodata = nodata_success != FALSE;

  switch (output_type) {
    case GEO_QUERY_OUTPUT_GRAY8:
      read_type = GDT_Byte;
      pixel_stride = 1;
      break;
    case GEO_QUERY_OUTPUT_GRAY16:
      read_type = GDT_UInt16;
      pixel_stride = 2;
      break;
    case GEO_QUERY_OUTPUT_F32:
      read_type = GDT_Float32;
      pixel_stride = 4;
      break;
    case GEO_QUERY_OUTPUT_F64:
      read_type = GDT_Float64;
      pixel_stride = 8;
      break;
    case GEO_QUERY_OUTPUT_I16:
      read_type = GDT_Int16;
      pixel_stride = 2;
      break;
    case GEO_QUERY_OUTPUT_U16:
      read_type = GDT_UInt16;
      pixel_stride = 2;
      break;
    default:
      goto done;
  }

    if (output_type != GEO_QUERY_OUTPUT_GRAY8
      && output_type != GEO_QUERY_OUTPUT_GRAY16) {
    if ((gsize) output_width > (gsize) G_MAXINT / pixel_stride ||
        (gsize) output_height > G_MAXSIZE / ((gsize) output_width * pixel_stride)) {
      GST_ELEMENT_ERROR (self, RESOURCE, NO_SPACE_LEFT, ("Raster dimensions are too large"), (NULL));
      goto done;
    }
    row_stride = output_width * pixel_stride;
    output_size = (gsize) row_stride * output_height;
  } else {
    gst_video_info_init (&video_info);
    if (!gst_video_info_from_caps (&video_info, output_caps)) {
      GST_ELEMENT_ERROR (self, CORE, NEGOTIATION, ("Invalid video output layout"), (NULL));
      goto done;
    }
    row_stride = GST_VIDEO_INFO_PLANE_STRIDE (&video_info, 0);
    output_size = video_info.size;
  }
  output = gst_buffer_new_allocate (NULL, output_size, NULL);
  if (output == NULL || !gst_buffer_map (output, &map, GST_MAP_WRITE)) {
    GST_ELEMENT_ERROR (self, RESOURCE, NO_SPACE_LEFT, ("Could not allocate raster buffer"), (NULL));
    goto done;
  }

  memset (map.data, 0, map.size);
  if (x_offset >= 0 && y_offset >= 0
      && (gint64) x_offset + source_width <= raster_width
      && (gint64) y_offset + source_height <= raster_height) {
    read_result = GDALRasterIO (band, GF_Read, x_offset, y_offset,
        source_width, source_height, map.data, output_width, output_height,
        read_type, pixel_stride, row_stride);
  } else {
    read_result = gst_geo_raster_query_read_padded (band, read_type, x_offset,
        y_offset, source_width, source_height, raster_width, raster_height,
        output_width, output_height, pixel_stride, row_stride,
        has_nodata ? nodata : self->fill, map.data);
  }
  gst_buffer_unmap (output, &map);
  if (read_result != CE_None) {
    GST_ELEMENT_ERROR (
        self, RESOURCE, READ,
        ("GDAL failed to read the requested raster window"),
        ("%s", CPLGetLastErrorMsg ()));
    goto done;
  }

  if (has_nodata) {
    union { gdouble align; guint8 bytes[8]; } converted;
    GDALCopyWords (&nodata, GDT_Float64, 0, converted.bytes, read_type, 0, 1);
    GDALCopyWords (converted.bytes, read_type, 0, &nodata, GDT_Float64, 0, 1);
  }
  output_transform[0] = geotransform[0] + x_offset * geotransform[1];
  output_transform[1] = source_width * geotransform[1] / output_width;
  output_transform[2] = 0.0;
  output_transform[3] = geotransform[3] + y_offset * geotransform[5];
  output_transform[4] = 0.0;
  output_transform[5] = source_height * geotransform[5] / output_height;

  if (self->mask) {
    GstMapInfo masked_map;
    if (!gst_buffer_map (output, &masked_map, GST_MAP_WRITE)) {
      GST_ELEMENT_ERROR (self, RESOURCE, WRITE,
          ("Could not map raster for polygon masking"), (NULL));
      goto done;
    }
    if (!gst_geo_raster_query_apply_polygon_mask (
            self, query_geometry, output_transform, output_width, output_height,
            read_type, pixel_stride, row_stride, has_nodata, nodata,
            masked_map.data)) {
      gst_buffer_unmap (output, &masked_map);
      goto done;
    }
    gst_buffer_unmap (output, &masked_map);
  }
#if G_BYTE_ORDER == G_BIG_ENDIAN
  if (output_type == GEO_QUERY_OUTPUT_GRAY16) {
    GstMapInfo endian_map;
    gint row;
    gint column;
    if (!gst_buffer_map (output, &endian_map, GST_MAP_WRITE)) {
      GST_ELEMENT_ERROR (self, RESOURCE, WRITE,
          ("Could not map 16-bit raster for endian conversion"), (NULL));
      goto done;
    }
    for (row = 0; row < output_height; row++) {
      guint8 *line = endian_map.data + (gsize) row * row_stride;
      for (column = 0; column < output_width; column++) {
        guint8 *pixel = line + column * 2;
        guint16 value;
        memcpy (&value, pixel, sizeof (value));
        GST_WRITE_UINT16_LE (pixel, value);
      }
    }
    gst_buffer_unmap (output, &endian_map);
  }
#endif
  meta = gst_buffer_add_geo_raster_meta (
      output,
      GDALGetProjectionRef (self->dataset),
      output_transform,
      has_nodata,
      nodata,
      self->query_id++);
  if (meta == NULL) {
    GST_ELEMENT_ERROR (self, RESOURCE, NO_SPACE_LEFT, ("Could not attach georeferencing metadata"), (NULL));
    goto done;
  }

  GST_BUFFER_PTS (output) = GST_BUFFER_PTS (input);
  GST_BUFFER_DTS (output) = GST_BUFFER_DTS (input);
  GST_BUFFER_DURATION (output) = GST_BUFFER_DURATION (input);
  flow = gst_pad_push (self->srcpad, output);
  output = NULL;

done:
  g_free (input_crs);
  if (query_geometry != NULL) {
    OGR_G_DestroyGeometry (query_geometry);
  }
  if (output_caps != NULL) {
    gst_caps_unref (output_caps);
  }
  if (output != NULL) {
    gst_buffer_unref (output);
  }
  gst_buffer_unref (input);
  return flow;
}

static gboolean
gst_geo_raster_query_sink_event (
    GstPad *pad,
    GstObject *parent,
    GstEvent *event)
{
  GstGeoRasterQuery *self = GST_GEO_RASTER_QUERY (parent);

  (void) pad;

  switch (GST_EVENT_TYPE (event)) {
    case GST_EVENT_CAPS: {
      GstCaps *caps;
      gst_event_parse_caps (event, &caps);
      if (self->input_caps != NULL) {
        gst_caps_unref (self->input_caps);
      }
      self->input_caps = gst_caps_ref (caps);
      gst_event_unref (event);
      {
        GstCaps *output_caps = NULL;
        GstGeoQueryOutput output_type;
        gint width;
        gint height;
        gboolean negotiated = gst_geo_raster_query_prepare_output_caps (
            self, &output_caps, &output_type, &width, &height);
        if (output_caps != NULL) {
          gst_caps_unref (output_caps);
        }
        return negotiated;
      }
    }
    case GST_EVENT_STREAM_START:
    case GST_EVENT_SEGMENT:
    case GST_EVENT_EOS:
      return gst_pad_push_event (self->srcpad, event);
    default:
      gst_event_unref (event);
      return TRUE;
  }
}

static gboolean
gst_geo_raster_query_open (GstGeoRasterQuery *self)
{
  if (self->dataset_path == NULL || *self->dataset_path == '\0') {
    GST_ELEMENT_ERROR (self, RESOURCE, SETTINGS, ("No GDAL dataset was configured"), (NULL));
    return FALSE;
  }
  GDALAllRegister ();
  self->dataset = GDALOpenEx (
      self->dataset_path,
      GDAL_OF_RASTER | GDAL_OF_READONLY,
      NULL,
      NULL,
      NULL);
  if (self->dataset == NULL) {
    GST_ELEMENT_ERROR (
        self, RESOURCE, OPEN_READ,
        ("Could not open the GDAL raster dataset"),
        ("%s: %s", self->dataset_path, CPLGetLastErrorMsg ()));
    return FALSE;
  }
  if (self->band_index < 1
      || self->band_index > GDALGetRasterCount (self->dataset)) {
    GST_ELEMENT_ERROR (
        self, RESOURCE, SETTINGS,
        ("Selected raster band does not exist"),
        ("band=%d, count=%d", self->band_index, GDALGetRasterCount (self->dataset)));
    GDALClose (self->dataset);
    self->dataset = NULL;
    return FALSE;
  }
  return TRUE;
}

static GstStateChangeReturn
gst_geo_raster_query_change_state (
    GstElement *element,
    GstStateChange transition)
{
  GstGeoRasterQuery *self = GST_GEO_RASTER_QUERY (element);
  GstStateChangeReturn result;

  if (transition == GST_STATE_CHANGE_READY_TO_PAUSED
      && !gst_geo_raster_query_open (self)) {
    return GST_STATE_CHANGE_FAILURE;
  }

  result = GST_ELEMENT_CLASS (gst_geo_raster_query_parent_class)->change_state (
      element, transition);

  if (transition == GST_STATE_CHANGE_PAUSED_TO_READY && self->dataset != NULL) {
    GDALClose (self->dataset);
    self->dataset = NULL;
  }
  return result;
}

static void
gst_geo_raster_query_finalize (GObject *object)
{
  GstGeoRasterQuery *self = GST_GEO_RASTER_QUERY (object);

  if (self->dataset != NULL) {
    GDALClose (self->dataset);
  }
  g_free (self->dataset_path);
  if (self->input_caps != NULL) {
    gst_caps_unref (self->input_caps);
  }
  G_OBJECT_CLASS (gst_geo_raster_query_parent_class)->finalize (object);
}

static void
gst_geo_raster_query_set_property (
    GObject *object,
    guint property_id,
    const GValue *value,
    GParamSpec *pspec)
{
  GstGeoRasterQuery *self = GST_GEO_RASTER_QUERY (object);

  switch (property_id) {
    case PROP_DATASET:
      g_free (self->dataset_path);
      self->dataset_path = g_value_dup_string (value);
      break;
    case PROP_BAND:
      self->band_index = g_value_get_int (value);
      break;
    case PROP_FILL:
      self->fill = g_value_get_double (value);
      break;
    case PROP_POINT_RADIUS:
      self->point_radius = g_value_get_double (value);
      break;
    case PROP_MASK:
      self->mask = g_value_get_boolean (value);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, property_id, pspec);
      break;
  }
}

static void
gst_geo_raster_query_get_property (
    GObject *object,
    guint property_id,
    GValue *value,
    GParamSpec *pspec)
{
  GstGeoRasterQuery *self = GST_GEO_RASTER_QUERY (object);

  switch (property_id) {
    case PROP_DATASET:
      g_value_set_string (value, self->dataset_path);
      break;
    case PROP_BAND:
      g_value_set_int (value, self->band_index);
      break;
    case PROP_FILL:
      g_value_set_double (value, self->fill);
      break;
    case PROP_POINT_RADIUS:
      g_value_set_double (value, self->point_radius);
      break;
    case PROP_MASK:
      g_value_set_boolean (value, self->mask);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, property_id, pspec);
      break;
  }
}

static void
gst_geo_raster_query_class_init (GstGeoRasterQueryClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);

  object_class->finalize = gst_geo_raster_query_finalize;
  object_class->set_property = gst_geo_raster_query_set_property;
  object_class->get_property = gst_geo_raster_query_get_property;
  element_class->change_state = gst_geo_raster_query_change_state;

  g_object_class_install_property (
      object_class, PROP_DATASET,
      g_param_spec_string (
          "dataset", "Dataset", "Local GDAL raster path", NULL,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
  g_object_class_install_property (
      object_class, PROP_BAND,
      g_param_spec_int (
          "band", "Band", "1-based raster band to read", 1, G_MAXINT, 1,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
  g_object_class_install_property (
      object_class, PROP_FILL,
      g_param_spec_double (
          "fill", "Fill", "Outside value when the band has no nodata value",
          -G_MAXDOUBLE, G_MAXDOUBLE, 0.0,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
  g_object_class_install_property (
      object_class, PROP_MASK,
      g_param_spec_boolean (
          "mask", "Mask", "Set pixels outside polygon queries to nodata or fill",
          FALSE,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
  g_object_class_install_property (
      object_class, PROP_POINT_RADIUS,
      g_param_spec_double (
          "point-radius", "Point radius",
          "Half-width in metres for expanding point queries to a square",
          0.0, G_MAXDOUBLE, 0.0,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));

  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (
      element_class,
      "Raster query",
      "Filter/Geospatial",
      "Reads a dataset-CRS, axis-aligned raster window for each geometry",
      "GeoStream contributors");
}

static void
gst_geo_raster_query_init (GstGeoRasterQuery *self)
{
  self->band_index = 1;
  self->mask = FALSE;
  self->query_id = 0;
  self->sinkpad = gst_pad_new_from_static_template (&sink_template, "sink");
  self->srcpad = gst_pad_new_from_static_template (&src_template, "src");
  gst_pad_set_chain_function (self->sinkpad, GST_DEBUG_FUNCPTR (gst_geo_raster_query_chain));
  gst_pad_set_event_function (self->sinkpad, GST_DEBUG_FUNCPTR (gst_geo_raster_query_sink_event));
  gst_element_add_pad (GST_ELEMENT (self), self->sinkpad);
  gst_element_add_pad (GST_ELEMENT (self), self->srcpad);
}