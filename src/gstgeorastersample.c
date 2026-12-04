#include "gstgeorastersample.h"
#include "georastersample.h"
#include <gdal/ogr_api.h>
#include <math.h>

struct _GstGeoRasterSample {
  GstElement parent;
  GstPad *sinkpad, *srcpad;
  gchar *dataset_path, *terrain_reference;
  gint band;
  GDALDatasetH dataset;
  gboolean input_valid;
  gboolean altitude_compatible;
  GstCaps *output_caps;
};

enum { PROP_0, PROP_DATASET, PROP_BAND, PROP_TERRAIN_REFERENCE };
G_DEFINE_TYPE (GstGeoRasterSample, gst_geo_raster_sample, GST_TYPE_ELEMENT)
GST_ELEMENT_REGISTER_DEFINE (georastersample, "georastersample", GST_RANK_NONE, GST_TYPE_GEO_RASTER_SAMPLE)

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE (
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS (
      "application/x-wkb, crs=(string)EPSG:4326"));
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE (
    "src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS (
      "application/x-wkb, crs=(string)EPSG:4326, vertical-unit=(string)m"));

static GstFlowReturn
gst_geo_raster_sample_chain (GstPad *pad, GstObject *parent, GstBuffer *input)
{
  GstGeoRasterSample *self = GST_GEO_RASTER_SAMPLE (parent);
  GstMapInfo map;
  OGRGeometryH point = NULL;
  GstBuffer *output = NULL;
  gdouble height, longitude, latitude;
  gboolean is_3d;
  const gchar *output_reference;
  GstFlowReturn flow = GST_FLOW_ERROR;
  (void) pad;
  if (!self->input_valid) {
    flow = GST_FLOW_NOT_NEGOTIATED;
    goto done;
  }
  if (!gst_buffer_map (input, &map, GST_MAP_READ)) goto done;
  if (map.size <= G_MAXINT && OGR_G_CreateFromWkb (map.data, NULL, &point, map.size) != OGRERR_NONE)
    point = NULL;
  gst_buffer_unmap (input, &map);
  if (point == NULL || OGR_G_IsEmpty (point) || OGR_G_IsMeasured (point)
      || wkbFlatten (OGR_G_GetGeometryType (point)) != wkbPoint) {
    GST_WARNING_OBJECT (self, "Skipping invalid point");
    flow = GST_FLOW_OK;
    goto done;
  }
  longitude = OGR_G_GetX (point, 0);
  latitude = OGR_G_GetY (point, 0);
  is_3d = OGR_G_Is3D (point);
  if (is_3d && !self->altitude_compatible) {
    GST_ELEMENT_ERROR (self, CORE, NEGOTIATION,
        ("3D points require a vertical reference matching the terrain and units in metres"), (NULL));
    flow = GST_FLOW_NOT_NEGOTIATED;
    goto done;
  }
  if (longitude < -180 || longitude > 180 || latitude < -90 || latitude > 90
      || !geo_raster_sample_height (self->dataset, self->band, "EPSG:4326",
          longitude, latitude, is_3d ? OGR_G_GetZ (point, 0) : 0.0, &height)) {
    GST_WARNING_OBJECT (self, "Skipping point with unavailable terrain sample");
    flow = GST_FLOW_OK;
    goto done;
  }
  if (!is_3d) height = -height;
  output_reference = is_3d ? "AGL" : self->terrain_reference;
  if (g_strcmp0 (gst_structure_get_string (gst_caps_get_structure (self->output_caps, 0),
          "vertical-reference"), output_reference) != 0) {
    GstCaps *caps = gst_caps_copy (self->output_caps);
    gst_caps_set_simple (caps, "vertical-reference", G_TYPE_STRING, output_reference, NULL);
    if (!gst_pad_peer_query_accept_caps (self->srcpad, caps) || !gst_pad_set_caps (self->srcpad, caps)) {
      gst_caps_unref (caps);
      flow = GST_FLOW_NOT_NEGOTIATED;
      goto done;
    }
    gst_caps_replace (&self->output_caps, caps);
    gst_caps_unref (caps);
  }
  OGR_G_SetPoint (point, 0, longitude, latitude, height);
  output = gst_buffer_new_allocate (NULL, OGR_G_WkbSizeEx (point), NULL);
  if (output == NULL || !gst_buffer_map (output, &map, GST_MAP_WRITE)) goto done;
  if (OGR_G_ExportToWkb (point, wkbNDR, map.data) != OGRERR_NONE) {
    gst_buffer_unmap (output, &map);
    goto done;
  }
  gst_buffer_unmap (output, &map);
  gst_buffer_copy_into (output, input, GST_BUFFER_COPY_FLAGS | GST_BUFFER_COPY_TIMESTAMPS, 0, -1);
  flow = gst_pad_push (self->srcpad, output);
  output = NULL;
done:
  if (point != NULL) OGR_G_DestroyGeometry (point);
  if (output != NULL) gst_buffer_unref (output);
  gst_buffer_unref (input);
  return flow;
}

static gboolean
gst_geo_raster_sample_event (GstPad *pad, GstObject *parent, GstEvent *event)
{
  GstGeoRasterSample *self = GST_GEO_RASTER_SAMPLE (parent);
  if (GST_EVENT_TYPE (event) == GST_EVENT_CAPS) {
    GstCaps *caps, *output;
    const GstStructure *structure;
    const gchar *reference, *unit, *crs;
    gint numerator, denominator;
    gboolean success;
    gst_event_parse_caps (event, &caps);
    structure = gst_caps_get_structure (caps, 0);
    reference = gst_structure_get_string (structure, "vertical-reference");
    unit = gst_structure_get_string (structure, "vertical-unit");
    crs = gst_structure_get_string (structure, "crs");
    self->input_valid = gst_caps_is_fixed (caps)
        && g_strcmp0 (gst_structure_get_name (structure), "application/x-wkb") == 0
      && g_strcmp0 (crs, "EPSG:4326") == 0
      && (unit == NULL || g_strcmp0 (unit, "m") == 0)
      && (reference == NULL || g_strcmp0 (reference, self->terrain_reference) == 0);
    self->altitude_compatible = g_strcmp0 (unit, "m") == 0
      && reference != NULL && g_strcmp0 (reference, self->terrain_reference) == 0;
    if (!self->input_valid) {
      GST_ELEMENT_ERROR (self, CORE, NEGOTIATION,
          ("Point and terrain require matching explicit vertical references in metres"), (NULL));
      gst_event_unref (event);
      return FALSE;
    }
    output = gst_caps_new_simple ("application/x-wkb", "crs", G_TYPE_STRING, "EPSG:4326",
      "vertical-reference", G_TYPE_STRING, self->altitude_compatible ? "AGL" : self->terrain_reference,
      "vertical-unit", G_TYPE_STRING, "m", NULL);
    if (gst_structure_get_fraction (structure, "framerate", &numerator, &denominator))
      gst_caps_set_simple (output, "framerate", GST_TYPE_FRACTION, numerator, denominator, NULL);
    gst_event_unref (event);
    success = gst_pad_set_caps (self->srcpad, output);
    if (success) gst_caps_replace (&self->output_caps, output);
    gst_caps_unref (output);
    self->input_valid = success;
    return success;
  }
  return gst_pad_event_default (pad, parent, event);
}

static GstStateChangeReturn
gst_geo_raster_sample_change_state (GstElement *element, GstStateChange transition)
{
  GstGeoRasterSample *self = GST_GEO_RASTER_SAMPLE (element);
  GstStateChangeReturn result;
  if (transition == GST_STATE_CHANGE_READY_TO_PAUSED) {
    if (self->dataset_path == NULL || !*self->dataset_path || self->terrain_reference == NULL
      || !*self->terrain_reference || g_ascii_strcasecmp (self->terrain_reference, "AGL") == 0
      || g_ascii_strcasecmp (self->terrain_reference, "unknown") == 0
      || g_ascii_strcasecmp (self->terrain_reference, "unspecified") == 0) {
      GST_ELEMENT_ERROR (self, RESOURCE, SETTINGS,
          ("Set dataset and terrain-reference (the DEM datum in metres)"), (NULL));
      return GST_STATE_CHANGE_FAILURE;
    }
    GDALAllRegister ();
    self->dataset = GDALOpenEx (self->dataset_path, GDAL_OF_RASTER | GDAL_OF_READONLY, NULL, NULL, NULL);
    if (self->dataset == NULL || GDALGetRasterBand (self->dataset, self->band) == NULL) {
      GST_ELEMENT_ERROR (self, RESOURCE, OPEN_READ, ("Cannot open dataset or selected band"), (NULL));
      if (self->dataset != NULL) GDALClose (self->dataset);
      self->dataset = NULL;
      return GST_STATE_CHANGE_FAILURE;
    }
  }
  result = GST_ELEMENT_CLASS (gst_geo_raster_sample_parent_class)->change_state (element, transition);
  if (transition == GST_STATE_CHANGE_PAUSED_TO_READY
      || (transition == GST_STATE_CHANGE_READY_TO_PAUSED && result == GST_STATE_CHANGE_FAILURE)) {
    if (self->dataset != NULL) GDALClose (self->dataset);
    self->dataset = NULL;
    self->input_valid = FALSE;
    self->altitude_compatible = FALSE;
    gst_caps_replace (&self->output_caps, NULL);
  }
  return result;
}

static void
gst_geo_raster_sample_set_property (GObject *object, guint prop, const GValue *value, GParamSpec *spec)
{
  GstGeoRasterSample *self = GST_GEO_RASTER_SAMPLE (object);
  switch (prop) {
    case PROP_DATASET: g_free (self->dataset_path); self->dataset_path = g_value_dup_string (value); break;
    case PROP_TERRAIN_REFERENCE: g_free (self->terrain_reference); self->terrain_reference = g_value_dup_string (value); break;
    case PROP_BAND: self->band = g_value_get_int (value); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop, spec); break;
  }
}

static void
gst_geo_raster_sample_get_property (GObject *object, guint prop, GValue *value, GParamSpec *spec)
{
  GstGeoRasterSample *self = GST_GEO_RASTER_SAMPLE (object);
  switch (prop) {
    case PROP_DATASET: g_value_set_string (value, self->dataset_path); break;
    case PROP_TERRAIN_REFERENCE: g_value_set_string (value, self->terrain_reference); break;
    case PROP_BAND: g_value_set_int (value, self->band); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop, spec); break;
  }
}

static void
gst_geo_raster_sample_finalize (GObject *object)
{
  GstGeoRasterSample *self = GST_GEO_RASTER_SAMPLE (object);
  if (self->dataset != NULL) GDALClose (self->dataset);
  gst_caps_replace (&self->output_caps, NULL);
  g_free (self->dataset_path);
  g_free (self->terrain_reference);
  G_OBJECT_CLASS (gst_geo_raster_sample_parent_class)->finalize (object);
}

static void
gst_geo_raster_sample_init (GstGeoRasterSample *self)
{
  self->band = 1;
  self->sinkpad = gst_pad_new_from_static_template (&sink_template, "sink");
  self->srcpad = gst_pad_new_from_static_template (&src_template, "src");
  gst_pad_set_chain_function (self->sinkpad, gst_geo_raster_sample_chain);
  gst_pad_set_event_function (self->sinkpad, gst_geo_raster_sample_event);
  gst_element_add_pad (GST_ELEMENT (self), self->sinkpad);
  gst_element_add_pad (GST_ELEMENT (self), self->srcpad);
}

static void
gst_geo_raster_sample_class_init (GstGeoRasterSampleClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GParamFlags flags = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY;
  object_class->set_property = gst_geo_raster_sample_set_property;
  object_class->get_property = gst_geo_raster_sample_get_property;
  object_class->finalize = gst_geo_raster_sample_finalize;
  element_class->change_state = gst_geo_raster_sample_change_state;
  g_object_class_install_property (object_class, PROP_DATASET,
      g_param_spec_string ("dataset", "Dataset", "Local terrain raster", NULL, flags));
  g_object_class_install_property (object_class, PROP_BAND,
      g_param_spec_int ("band", "Band", "1-based terrain elevation band", 1, G_MAXINT, 1, flags));
  g_object_class_install_property (object_class, PROP_TERRAIN_REFERENCE,
      g_param_spec_string ("terrain-reference", "Terrain reference", "Declared DEM vertical datum; values must be metres", NULL, flags));
  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class, "Raster terrain sample", "Filter/Geospatial",
      "Samples a raster into 2D points or subtracts it from 3D points", "GeoStream contributors");
}