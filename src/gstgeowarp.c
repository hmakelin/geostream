#include "gstgeowarp.h"
#include "gstgeorastermeta.h"

#include <gdal/cpl_conv.h>
#include <gdal/gdal.h>
#include <gdal/gdalwarper.h>
#include <gdal/ogr_srs_api.h>
#include <math.h>
#include <string.h>

struct _GstGeoWarp {
  GstElement parent;
  GstPad *sinkpad;
  GstPad *srcpad;
  GstCaps *caps;
  gchar *output_crs;
  gchar *output_wkt;
};

enum { PROP_0, PROP_OUTPUT_CRS };

G_DEFINE_TYPE (GstGeoWarp, gst_geo_warp, GST_TYPE_ELEMENT)
GST_ELEMENT_REGISTER_DEFINE (geowarp, "geowarp", GST_RANK_NONE, GST_TYPE_GEO_WARP)

#define RASTER_CAPS "application/x-georaster, " \
  "datatype=(string){f32,f64,i16,u16}, bands=(int)1, " \
  "width=(int)[1,MAX], height=(int)[1,MAX], " \
  "framerate=(fraction)[0/1,MAX], layout=(string)pixel-interleaved"

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE (
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS (RASTER_CAPS));
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE (
    "src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS (RASTER_CAPS));

static gboolean
parse_caps (GstCaps *caps, gint *width, gint *height, GDALDataType *type,
    gint *pixel_size)
{
  const GstStructure *structure = gst_caps_get_structure (caps, 0);
  const gchar *datatype = gst_structure_get_string (structure, "datatype");
  if (!gst_structure_get_int (structure, "width", width)
      || !gst_structure_get_int (structure, "height", height)
      || *width <= 0 || *height <= 0 || datatype == NULL) return FALSE;
  if (g_str_equal (datatype, "f32")) *type = GDT_Float32;
  else if (g_str_equal (datatype, "f64")) *type = GDT_Float64;
  else if (g_str_equal (datatype, "i16")) *type = GDT_Int16;
  else if (g_str_equal (datatype, "u16")) *type = GDT_UInt16;
  else return FALSE;
  *pixel_size = GDALGetDataTypeSizeBytes (*type);
  return (gsize) *width <= (gsize) G_MAXINT / *pixel_size
      && (gsize) *height <= G_MAXSIZE / ((gsize) *width * *pixel_size);
}

static GstFlowReturn
gst_geo_warp_chain (GstPad *pad, GstObject *parent, GstBuffer *input)
{
  GstGeoWarp *self = GST_GEO_WARP (parent);
  GstGeoRasterMeta *meta = gst_buffer_get_geo_raster_meta (input);
  GDALDriverH driver;
  GDALDatasetH source = NULL, suggested = NULL, destination = NULL;
  GDALWarpOptions *options = NULL;
  GstBuffer *output = NULL;
  GstMapInfo input_map = GST_MAP_INFO_INIT, output_map = GST_MAP_INFO_INIT;
  GDALDataType type;
  gint width, height, pixel_size, suggested_width, suggested_height;
  gdouble target_transform[6];
  gsize size;
  GstFlowReturn flow = GST_FLOW_ERROR;
  guint index;

  (void) pad;
  if (self->caps == NULL || !parse_caps (self->caps, &width, &height, &type, &pixel_size)) {
    flow = GST_FLOW_NOT_NEGOTIATED;
    goto done;
  }
  if (meta == NULL || meta->crs == NULL || *meta->crs == '\0' || !meta->has_nodata) {
    GST_ELEMENT_ERROR (self, STREAM, FORMAT,
        ("Input raster requires CRS, geotransform and nodata metadata"), (NULL));
    goto done;
  }
  for (index = 0; index < 6; index++) {
    if (!isfinite (meta->geotransform[index])) {
      GST_ELEMENT_ERROR (self, STREAM, FORMAT, ("Invalid input geotransform"), (NULL));
      goto done;
    }
  }
  size = (gsize) width * height * pixel_size;
  if (gst_buffer_get_size (input) != size || !gst_buffer_map (input, &input_map, GST_MAP_READ)) {
    GST_ELEMENT_ERROR (self, STREAM, FORMAT, ("Input raster size does not match caps"), (NULL));
    goto done;
  }
  driver = GDALGetDriverByName ("MEM");
  if (driver == NULL) goto warp_error;
  source = GDALCreate (driver, "", width, height, 1, type, NULL);
  if (source == NULL
      || GDALSetGeoTransform (source, meta->geotransform) != CE_None
      || GDALSetProjection (source, meta->crs) != CE_None
      || GDALSetRasterNoDataValue (GDALGetRasterBand (source, 1), meta->nodata) != CE_None
      || GDALRasterIO (GDALGetRasterBand (source, 1), GF_Write, 0, 0, width, height,
          input_map.data, width, height, type, pixel_size, width * pixel_size) != CE_None)
    goto warp_error;
  suggested = GDALAutoCreateWarpedVRT (source, meta->crs, self->output_wkt,
      GRA_NearestNeighbour, 0.0, NULL);
  if (suggested == NULL || GDALGetGeoTransform (suggested, target_transform) != CE_None)
    goto warp_error;
  suggested_width = GDALGetRasterXSize (suggested);
  suggested_height = GDALGetRasterYSize (suggested);
  if (suggested_width <= 0 || suggested_height <= 0) goto warp_error;
  target_transform[1] *= (gdouble) suggested_width / width;
  target_transform[4] *= (gdouble) suggested_width / width;
  target_transform[2] *= (gdouble) suggested_height / height;
  target_transform[5] *= (gdouble) suggested_height / height;
  destination = GDALCreate (driver, "", width, height, 1, type, NULL);
  if (destination == NULL
      || GDALSetGeoTransform (destination, target_transform) != CE_None
      || GDALSetProjection (destination, self->output_wkt) != CE_None
      || GDALSetRasterNoDataValue (GDALGetRasterBand (destination, 1), meta->nodata) != CE_None
      || GDALFillRaster (GDALGetRasterBand (destination, 1), meta->nodata, 0.0) != CE_None)
    goto warp_error;
  options = GDALCreateWarpOptions ();
  if (options == NULL) goto warp_error;
  GDALWarpInitDefaultBandMapping (options, 1);
  GDALWarpInitSrcNoDataReal (options, meta->nodata);
  GDALWarpInitDstNoDataReal (options, meta->nodata);
  if (GDALReprojectImage (source, meta->crs, destination, self->output_wkt,
          GRA_NearestNeighbour, 0.0, 0.0, NULL, NULL, options) != CE_None)
    goto warp_error;
  output = gst_buffer_new_allocate (NULL, size, NULL);
  if (output == NULL || !gst_buffer_map (output, &output_map, GST_MAP_WRITE)) goto warp_error;
  if (GDALRasterIO (GDALGetRasterBand (destination, 1), GF_Read, 0, 0, width, height,
          output_map.data, width, height, type, pixel_size, width * pixel_size) != CE_None)
    goto warp_error;
  gst_buffer_unmap (output, &output_map);
  output_map.data = NULL;
  if (gst_buffer_add_geo_raster_meta (output, self->output_wkt, target_transform,
          TRUE, meta->nodata, meta->query_id) == NULL) goto warp_error;
  gst_buffer_copy_into (output, input, GST_BUFFER_COPY_FLAGS | GST_BUFFER_COPY_TIMESTAMPS, 0, -1);
  flow = gst_pad_push (self->srcpad, output);
  output = NULL;
  goto done;

warp_error:
  GST_ELEMENT_ERROR (self, STREAM, FAILED, ("Could not reproject raster"),
      ("%s", CPLGetLastErrorMsg ()));
done:
  if (output_map.data != NULL) gst_buffer_unmap (output, &output_map);
  if (input_map.data != NULL) gst_buffer_unmap (input, &input_map);
  if (output != NULL) gst_buffer_unref (output);
  if (options != NULL) GDALDestroyWarpOptions (options);
  if (suggested != NULL) GDALClose (suggested);
  if (destination != NULL) GDALClose (destination);
  if (source != NULL) GDALClose (source);
  gst_buffer_unref (input);
  return flow;
}

static gboolean
gst_geo_warp_sink_event (GstPad *pad, GstObject *parent, GstEvent *event)
{
  GstGeoWarp *self = GST_GEO_WARP (parent);
  if (GST_EVENT_TYPE (event) == GST_EVENT_CAPS) {
    GstCaps *caps;
    gint width, height, pixel_size;
    GDALDataType type;
    gboolean accepted;
    gst_event_parse_caps (event, &caps);
    accepted = parse_caps (caps, &width, &height, &type, &pixel_size)
        && gst_pad_push_event (self->srcpad, gst_event_ref (event));
    if (accepted) gst_caps_replace (&self->caps, caps);
    gst_event_unref (event);
    return accepted;
  }
  return gst_pad_event_default (pad, parent, event);
}

static GstStateChangeReturn
gst_geo_warp_change_state (GstElement *element, GstStateChange transition)
{
  GstGeoWarp *self = GST_GEO_WARP (element);
  GstStateChangeReturn result;
  if (transition == GST_STATE_CHANGE_READY_TO_PAUSED) {
    OGRSpatialReferenceH srs = OSRNewSpatialReference (NULL);
    gboolean valid = self->output_crs != NULL && *self->output_crs != '\0'
        && srs != NULL && OSRSetFromUserInput (srs, self->output_crs) == OGRERR_NONE
        && OSRExportToWkt (srs, &self->output_wkt) == OGRERR_NONE;
    if (srs != NULL) OSRDestroySpatialReference (srs);
    if (!valid) {
      GST_ELEMENT_ERROR (self, RESOURCE, SETTINGS, ("A valid output-crs is required"), (NULL));
      return GST_STATE_CHANGE_FAILURE;
    }
    GDALAllRegister ();
  }
  result = GST_ELEMENT_CLASS (gst_geo_warp_parent_class)->change_state (element, transition);
  if (transition == GST_STATE_CHANGE_PAUSED_TO_READY
      || (transition == GST_STATE_CHANGE_READY_TO_PAUSED && result == GST_STATE_CHANGE_FAILURE)) {
    gst_caps_replace (&self->caps, NULL);
    CPLFree (self->output_wkt);
    self->output_wkt = NULL;
  }
  return result;
}

static void
gst_geo_warp_set_property (GObject *object, guint prop, const GValue *value, GParamSpec *spec)
{
  GstGeoWarp *self = GST_GEO_WARP (object);
  if (prop == PROP_OUTPUT_CRS) {
    g_free (self->output_crs);
    self->output_crs = g_value_dup_string (value);
  } else G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop, spec);
}

static void
gst_geo_warp_get_property (GObject *object, guint prop, GValue *value, GParamSpec *spec)
{
  GstGeoWarp *self = GST_GEO_WARP (object);
  if (prop == PROP_OUTPUT_CRS) g_value_set_string (value, self->output_crs);
  else G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop, spec);
}

static void
gst_geo_warp_finalize (GObject *object)
{
  GstGeoWarp *self = GST_GEO_WARP (object);
  gst_caps_replace (&self->caps, NULL);
  g_free (self->output_crs);
  CPLFree (self->output_wkt);
  G_OBJECT_CLASS (gst_geo_warp_parent_class)->finalize (object);
}

static void
gst_geo_warp_init (GstGeoWarp *self)
{
  self->sinkpad = gst_pad_new_from_static_template (&sink_template, "sink");
  self->srcpad = gst_pad_new_from_static_template (&src_template, "src");
  gst_pad_set_chain_function (self->sinkpad, gst_geo_warp_chain);
  gst_pad_set_event_function (self->sinkpad, gst_geo_warp_sink_event);
  GST_PAD_SET_PROXY_CAPS (self->sinkpad);
  GST_PAD_SET_PROXY_CAPS (self->srcpad);
  gst_element_add_pad (GST_ELEMENT (self), self->sinkpad);
  gst_element_add_pad (GST_ELEMENT (self), self->srcpad);
}

static void
gst_geo_warp_class_init (GstGeoWarpClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  object_class->set_property = gst_geo_warp_set_property;
  object_class->get_property = gst_geo_warp_get_property;
  object_class->finalize = gst_geo_warp_finalize;
  element_class->change_state = gst_geo_warp_change_state;
  g_object_class_install_property (object_class, PROP_OUTPUT_CRS,
      g_param_spec_string ("output-crs", "Output CRS", "Required output CRS", NULL,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class, "Raster reprojection",
      "Filter/Geospatial", "Reprojects georeferenced analytic raster buffers",
      "GeoStream contributors");
}