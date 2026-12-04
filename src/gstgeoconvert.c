#include "gstgeoconvert.h"
#include "geoconvert.h"

#include <gdal/cpl_conv.h>
#include <gdal/cpl_minixml.h>
#include <gdal/ogr_srs_api.h>
#include <math.h>
#include <string.h>

struct _GstGeoConvert {
  GstElement parent;
  GstPad *sinkpad, *srcpad;
  GstCaps *input_caps, *output_caps;
  gchar *output_crs, *output_vertical;
};

enum { PROP_0, PROP_OUTPUT_CRS, PROP_OUTPUT_VERTICAL };
G_DEFINE_TYPE (GstGeoConvert, gst_geo_convert, GST_TYPE_ELEMENT)
GST_ELEMENT_REGISTER_DEFINE (geoconvert, "geoconvert", GST_RANK_NONE, GST_TYPE_GEO_CONVERT)

#define GEOMETRY_CAPS "application/geo+json; application/x-wkb; application/gml+xml"
static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE (
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS (GEOMETRY_CAPS));
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE (
    "src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS (GEOMETRY_CAPS));

static gboolean
gml_reference_matches (CPLXMLNode *node, OGRSpatialReferenceH expected)
{
  for (; node != NULL; node = node->psNext) {
    if (node->eType == CXT_Attribute && g_str_equal (node->pszValue, "srsName")) {
      OGRSpatialReferenceH actual = OSRNewSpatialReference (NULL);
      gboolean matches = actual != NULL && node->psChild != NULL
          && OSRSetFromUserInput (actual, node->psChild->pszValue) == OGRERR_NONE;
      if (matches) {
        OSRSetAxisMappingStrategy (actual, OAMS_TRADITIONAL_GIS_ORDER);
        matches = OSRIsSame (actual, expected);
      }
      if (actual != NULL) OSRDestroySpatialReference (actual);
      if (!matches) return FALSE;
    } else if (node->psChild != NULL && !gml_reference_matches (node->psChild, expected)) {
      return FALSE;
    }
  }
  return TRUE;
}

static OGRGeometryH
parse_geometry (GstGeoConvert *self, GstBuffer *buffer)
{
  const GstStructure *structure = gst_caps_get_structure (self->input_caps, 0);
  const gchar *media = gst_structure_get_name (structure);
  GstMapInfo map;
  OGRGeometryH geometry = NULL;
  if (!gst_buffer_map (buffer, &map, GST_MAP_READ)) return NULL;
  if (g_str_equal (media, "application/x-wkb")) {
    if (map.size <= G_MAXINT && OGR_G_CreateFromWkb (map.data, NULL, &geometry, map.size) != OGRERR_NONE)
      geometry = NULL;
  } else if (memchr (map.data, '\0', map.size) == NULL) {
    gchar *text = g_strndup ((const gchar *) map.data, map.size);
    if (g_str_equal (media, "application/geo+json")) {
      geometry = OGR_G_CreateGeometryFromJson (text);
    } else {
      CPLXMLNode *xml = CPLParseXMLString (text);
      OGRSpatialReferenceH expected = OSRNewSpatialReference (NULL);
      const gchar *crs = gst_structure_get_string (structure, "crs");
      if (xml != NULL && expected != NULL && OSRSetFromUserInput (expected, crs) == OGRERR_NONE) {
        OSRSetAxisMappingStrategy (expected, OAMS_TRADITIONAL_GIS_ORDER);
        if (gml_reference_matches (xml, expected)) geometry = OGR_G_CreateFromGML (text);
      }
      if (expected != NULL) OSRDestroySpatialReference (expected);
      if (xml != NULL) CPLDestroyXMLNode (xml);
    }
    g_free (text);
  }
  gst_buffer_unmap (buffer, &map);
  return geometry;
}

static GstBuffer *
serialize_geometry (OGRGeometryH geometry, const gchar *media)
{
  GstBuffer *buffer;
  GstMapInfo map;
  gchar *text;
  if (g_str_equal (media, "application/x-wkb")) {
    buffer = gst_buffer_new_allocate (NULL, OGR_G_WkbSizeEx (geometry), NULL);
    if (buffer == NULL) return NULL;
    if (!gst_buffer_map (buffer, &map, GST_MAP_WRITE)) { gst_buffer_unref (buffer); return NULL; }
    if (OGR_G_ExportToWkb (geometry, wkbNDR, map.data) != OGRERR_NONE) {
      gst_buffer_unmap (buffer, &map);
      gst_buffer_unref (buffer);
      return NULL;
    }
    gst_buffer_unmap (buffer, &map);
    return buffer;
  }
  text = g_str_equal (media, "application/geo+json")
      ? OGR_G_ExportToJson (geometry) : OGR_G_ExportToGML (geometry);
  if (text == NULL) return NULL;
  buffer = gst_buffer_new_allocate (NULL, strlen (text), NULL);
  if (buffer != NULL) gst_buffer_fill (buffer, 0, text, strlen (text));
  CPLFree (text);
  return buffer;
}

static GstFlowReturn
gst_geo_convert_chain (GstPad *pad, GstObject *parent, GstBuffer *input)
{
  GstGeoConvert *self = GST_GEO_CONVERT (parent);
  const GstStructure *source, *target;
  OGRGeometryH geometry;
  GstBuffer *output;
  GstFlowReturn flow;
  (void) pad;
  if (self->input_caps == NULL || self->output_caps == NULL) {
    gst_buffer_unref (input);
    return GST_FLOW_NOT_NEGOTIATED;
  }
  source = gst_caps_get_structure (self->input_caps, 0);
  target = gst_caps_get_structure (self->output_caps, 0);
  geometry = parse_geometry (self, input);
  if (geometry == NULL || OGR_G_IsEmpty (geometry)) {
    if (geometry != NULL) OGR_G_DestroyGeometry (geometry);
    GST_WARNING_OBJECT (self, "Skipping invalid or empty geometry");
    gst_buffer_unref (input);
    return GST_FLOW_OK;
  }
  if (!geo_convert_geometry (geometry, gst_structure_get_string (source, "crs"),
          gst_structure_get_string (target, "crs"),
          gst_structure_get_string (source, "vertical-reference"),
          gst_structure_get_string (target, "vertical-reference"))) {
    OGR_G_DestroyGeometry (geometry);
    GST_ELEMENT_ERROR (self, STREAM, FORMAT,
        ("Cannot convert geometry between the requested coordinate references"), (NULL));
    gst_buffer_unref (input);
    return GST_FLOW_ERROR;
  }
  output = serialize_geometry (geometry, gst_structure_get_name (target));
  OGR_G_DestroyGeometry (geometry);
  if (output == NULL) { gst_buffer_unref (input); return GST_FLOW_ERROR; }
  gst_buffer_copy_into (output, input, GST_BUFFER_COPY_FLAGS | GST_BUFFER_COPY_TIMESTAMPS, 0, -1);
  gst_buffer_unref (input);
  flow = gst_pad_push (self->srcpad, output);
  return flow;
}

static gchar *
vertical_unit (const gchar *reference)
{
  OGRSpatialReferenceH srs = OSRNewSpatialReference (NULL);
  double factor;
  char *name = NULL;
  gchar *unit = NULL;
  gboolean valid = srs != NULL && OSRSetFromUserInput (srs, reference) == OGRERR_NONE
      && OSRIsVertical (srs);
  if (valid) {
    factor = OSRGetLinearUnits (srs, &name);
    if (fabs (factor - 1.0) < 1e-12) unit = g_strdup ("m");
    else if (fabs (factor - 0.3048) < 1e-12) unit = g_strdup ("ft");
    else if (fabs (factor - 1200.0 / 3937.0) < 1e-12) unit = g_strdup ("us-ft");
    else if (isfinite (factor) && factor > 0 && name != NULL && *name != '\0') unit = g_strdup (name);
  }
  if (srs != NULL) OSRDestroySpatialReference (srs);
  return unit;
}

static gboolean
gst_geo_convert_negotiate (GstGeoConvert *self, GstCaps *input)
{
  const GstStructure *in = gst_caps_get_structure (input, 0);
  const gchar *source_media = gst_structure_get_name (in);
  const gchar *source_crs = gst_structure_get_string (in, "crs");
  const gchar *source_vertical = gst_structure_get_string (in, "vertical-reference");
  const gchar *target_crs = self->output_crs != NULL && *self->output_crs ? self->output_crs : source_crs;
  const gchar *target_vertical = self->output_vertical != NULL && *self->output_vertical
      ? self->output_vertical : source_vertical;
  GstCaps *templ = gst_static_pad_template_get_caps (&src_template);
  GstCaps *allowed = gst_pad_peer_query_caps (self->srcpad, NULL);
  GstCaps *candidate, *selected;
  const gchar *input_unit = gst_structure_get_string (in, "vertical-unit");
  gchar *source_unit = NULL, *target_unit = NULL;
  guint index;
  if (source_crs == NULL || *source_crs == '\0' || target_crs == NULL
      || (g_str_equal (source_media, "application/geo+json") && !g_str_equal (source_crs, "OGC:CRS84"))) {
    gst_caps_unref (templ);
    if (allowed != NULL) gst_caps_unref (allowed);
    return FALSE;
  }
  candidate = gst_caps_copy (templ);
  gst_caps_unref (templ);
  if (!g_str_equal (target_crs, "OGC:CRS84"))
    gst_caps_remove_structure (candidate, 0);
  if (g_strcmp0 (source_vertical, target_vertical) != 0) {
    if (source_vertical != NULL) source_unit = vertical_unit (source_vertical);
    if (target_vertical != NULL) target_unit = vertical_unit (target_vertical);
    if (source_unit == NULL || target_unit == NULL
        || (input_unit != NULL && !g_str_equal (input_unit, source_unit))) {
      gst_caps_unref (candidate);
      if (allowed != NULL) gst_caps_unref (allowed);
      g_free (source_unit);
      g_free (target_unit);
      return FALSE;
    }
  }
  for (index = 0; index < gst_caps_get_size (candidate); index++) {
    GstStructure *structure = gst_caps_get_structure (candidate, index);
    gint numerator, denominator;
    gst_structure_set (structure, "crs", G_TYPE_STRING, target_crs, NULL);
    if (target_vertical != NULL)
      gst_structure_set (structure, "vertical-reference", G_TYPE_STRING, target_vertical, NULL);
    if (g_strcmp0 (source_vertical, target_vertical) == 0) {
      if (input_unit != NULL) gst_structure_set (structure, "vertical-unit", G_TYPE_STRING, input_unit, NULL);
    } else {
      gst_structure_set (structure, "vertical-unit", G_TYPE_STRING, target_unit, NULL);
    }
    if (gst_structure_get_fraction (in, "framerate", &numerator, &denominator))
      gst_structure_set (structure, "framerate", GST_TYPE_FRACTION, numerator, denominator, NULL);
  }
  g_free (source_unit);
  g_free (target_unit);
  if (allowed == NULL) allowed = gst_caps_new_any ();
  selected = gst_caps_intersect_full (candidate, allowed, GST_CAPS_INTERSECT_FIRST);
  gst_caps_unref (candidate);
  gst_caps_unref (allowed);
  if (gst_caps_is_empty (selected)) { gst_caps_unref (selected); return FALSE; }
  selected = gst_caps_fixate (selected);
  if (g_strcmp0 (gst_structure_get_string (gst_caps_get_structure (selected, 0), "vertical-reference"), target_vertical) != 0
      || (g_strcmp0 (source_vertical, target_vertical) == 0
          && g_strcmp0 (gst_structure_get_string (gst_caps_get_structure (selected, 0), "vertical-unit"), input_unit) != 0)) {
    gst_caps_unref (selected);
    return FALSE;
  }
  if (g_str_equal (gst_structure_get_name (gst_caps_get_structure (selected, 0)), "application/geo+json")
      && !g_str_equal (target_crs, "OGC:CRS84")) {
    gst_caps_unref (selected);
    return FALSE;
  }
  if (!gst_pad_set_caps (self->srcpad, selected)) { gst_caps_unref (selected); return FALSE; }
  gst_caps_replace (&self->input_caps, input);
  gst_caps_replace (&self->output_caps, selected);
  gst_caps_unref (selected);
  return TRUE;
}

static gboolean
gst_geo_convert_event (GstPad *pad, GstObject *parent, GstEvent *event)
{
  GstGeoConvert *self = GST_GEO_CONVERT (parent);
  if (GST_EVENT_TYPE (event) == GST_EVENT_CAPS) {
    GstCaps *caps;
    gboolean success;
    gst_event_parse_caps (event, &caps);
    success = gst_geo_convert_negotiate (self, caps);
    gst_event_unref (event);
    return success;
  }
  return gst_pad_event_default (pad, parent, event);
}

static void
gst_geo_convert_set_property (GObject *object, guint prop, const GValue *value, GParamSpec *spec)
{
  GstGeoConvert *self = GST_GEO_CONVERT (object);
  switch (prop) {
    case PROP_OUTPUT_CRS: g_free (self->output_crs); self->output_crs = g_value_dup_string (value); break;
    case PROP_OUTPUT_VERTICAL: g_free (self->output_vertical); self->output_vertical = g_value_dup_string (value); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop, spec); break;
  }
}

static void
gst_geo_convert_get_property (GObject *object, guint prop, GValue *value, GParamSpec *spec)
{
  GstGeoConvert *self = GST_GEO_CONVERT (object);
  switch (prop) {
    case PROP_OUTPUT_CRS: g_value_set_string (value, self->output_crs); break;
    case PROP_OUTPUT_VERTICAL: g_value_set_string (value, self->output_vertical); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop, spec); break;
  }
}

static void
gst_geo_convert_finalize (GObject *object)
{
  GstGeoConvert *self = GST_GEO_CONVERT (object);
  gst_caps_replace (&self->input_caps, NULL);
  gst_caps_replace (&self->output_caps, NULL);
  g_free (self->output_crs);
  g_free (self->output_vertical);
  G_OBJECT_CLASS (gst_geo_convert_parent_class)->finalize (object);
}

static void
gst_geo_convert_init (GstGeoConvert *self)
{
  self->sinkpad = gst_pad_new_from_static_template (&sink_template, "sink");
  self->srcpad = gst_pad_new_from_static_template (&src_template, "src");
  gst_pad_set_chain_function (self->sinkpad, gst_geo_convert_chain);
  gst_pad_set_event_function (self->sinkpad, gst_geo_convert_event);
  gst_element_add_pad (GST_ELEMENT (self), self->sinkpad);
  gst_element_add_pad (GST_ELEMENT (self), self->srcpad);
}

static void
gst_geo_convert_class_init (GstGeoConvertClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GParamFlags flags = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY;
  object_class->set_property = gst_geo_convert_set_property;
  object_class->get_property = gst_geo_convert_get_property;
  object_class->finalize = gst_geo_convert_finalize;
  g_object_class_install_property (object_class, PROP_OUTPUT_CRS,
      g_param_spec_string ("output-crs", "Output CRS", "Output horizontal CRS, or input CRS if unset", NULL, flags));
  g_object_class_install_property (object_class, PROP_OUTPUT_VERTICAL,
      g_param_spec_string ("output-vertical-reference", "Output vertical reference", "Output vertical CRS or unchanged custom reference", NULL, flags));
  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class, "Geometry converter", "Filter/Converter/Geo",
      "Converts geometry encodings and coordinate references", "GeoStream contributors");
}