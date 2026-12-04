#include "gstgeocamerafootprint.h"
#include "geocamerafootprint.h"

#include <gdal/cpl_conv.h>
#include <gdal/cpl_minixml.h>
#include <gdal/ogr_srs_api.h>
#include <math.h>
#include <string.h>

struct _GstGeoCameraFootprint {
  GstElement parent;
  GstPad *sinkpad;
  GstPad *srcpad;
  GstCaps *input_caps;
  gdouble hfov;
  gdouble vfov;
  gdouble aspect_ratio;
};

enum {
  PROP_0,
  PROP_HFOV,
  PROP_VFOV,
  PROP_ASPECT_RATIO,
};

G_DEFINE_TYPE (GstGeoCameraFootprint, gst_geo_camera_footprint, GST_TYPE_ELEMENT)
GST_ELEMENT_REGISTER_DEFINE (geocamerafootprint, "geocamerafootprint",
    GST_RANK_NONE, GST_TYPE_GEO_CAMERA_FOOTPRINT)

#define GEOMETRY_CAPS \
  "application/geo+json, crs=(string)OGC:CRS84, framerate=(fraction)[0/1,MAX]; " \
  "application/x-wkb, crs=(string)EPSG:4326, framerate=(fraction)[0/1,MAX]; " \
  "application/gml+xml, crs=(string)EPSG:4326, framerate=(fraction)[0/1,MAX]"

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE (
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS (GEOMETRY_CAPS));
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE (
    "src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS (GEOMETRY_CAPS));

static gboolean
valid_settings (GstGeoCameraFootprint *self, gdouble *hfov, gdouble *vfov)
{
  gdouble aspect;

  GST_OBJECT_LOCK (self);
  *hfov = self->hfov;
  *vfov = self->vfov;
  aspect = self->aspect_ratio;
  GST_OBJECT_UNLOCK (self);
  if (!isfinite (*hfov)
      || *hfov <= 0.0 || *hfov >= G_PI || !isfinite (*vfov)
      || !isfinite (aspect) || *vfov < 0.0 || aspect < 0.0
      || (*vfov > 0.0 && aspect > 0.0)
      || (*vfov == 0.0 && aspect == 0.0)) {
    return FALSE;
  }
  if (*vfov == 0.0) {
    *vfov = 2.0 * atan (tan (*hfov / 2.0) / aspect);
  }
  return isfinite (*vfov) && *vfov > 0.0 && *vfov < G_PI;
}

static GstCaps *
negotiate_output (GstGeoCameraFootprint *self)
{
  GstCaps *allowed = gst_pad_peer_query_caps (self->srcpad, NULL);
  GstCaps *possible = gst_static_pad_template_get_caps (&src_template);
  GstCaps *result;
  gint numerator, denominator;
  guint index;

  if (self->input_caps == NULL) {
    gst_caps_unref (possible);
    if (allowed != NULL) gst_caps_unref (allowed);
    return NULL;
  }
  if (gst_structure_get_fraction (gst_caps_get_structure (self->input_caps, 0),
          "framerate", &numerator, &denominator)) {
    possible = gst_caps_make_writable (possible);
    for (index = 0; index < gst_caps_get_size (possible); index++) {
      gst_structure_set (gst_caps_get_structure (possible, index),
          "framerate", GST_TYPE_FRACTION, numerator, denominator, NULL);
    }
  }
  if (allowed == NULL) allowed = gst_caps_ref (possible);
  result = gst_caps_intersect_full (possible, allowed, GST_CAPS_INTERSECT_FIRST);
  gst_caps_unref (possible);
  gst_caps_unref (allowed);
  if (gst_caps_is_empty (result)) {
    gst_caps_unref (result);
    return NULL;
  }
  result = gst_caps_fixate (result);
  if (!gst_pad_set_caps (self->srcpad, result)) {
    gst_caps_unref (result);
    return NULL;
  }
  return result;
}

static gboolean
gml_crs_matches (CPLXMLNode *node, OGRSpatialReferenceH expected)
{
  for (; node != NULL; node = node->psNext) {
    if (node->eType == CXT_Attribute && g_str_equal (node->pszValue, "srsName")) {
      OGRSpatialReferenceH actual = OSRNewSpatialReference (NULL);
      gboolean matches = actual != NULL && node->psChild != NULL
          && OSRSetFromUserInput (actual, node->psChild->pszValue) == OGRERR_NONE;
      if (matches) {
        OSRSetAxisMappingStrategy (actual, OAMS_TRADITIONAL_GIS_ORDER);
        matches = OSRIsSame (actual, expected)
            || (OSRIsGeographic (actual) && OSRIsGeographic (expected)
                && OSRIsSameGeogCS (actual, expected));
      }
      if (actual != NULL) OSRDestroySpatialReference (actual);
      if (!matches) return FALSE;
    } else if (node->psChild != NULL && !gml_crs_matches (node->psChild, expected)) {
      return FALSE;
    }
  }
  return TRUE;
}

static OGRGeometryH
parse_point (GstGeoCameraFootprint *self, GstBuffer *input)
{
  const GstStructure *structure = gst_caps_get_structure (self->input_caps, 0);
  const gchar *media_type = gst_structure_get_name (structure);
  GstMapInfo map;
  OGRGeometryH geometry = NULL;

  if (!gst_buffer_map (input, &map, GST_MAP_READ)) return NULL;
  if (g_str_equal (media_type, "application/x-wkb")) {
    if (OGR_G_CreateFromWkb (map.data, NULL, &geometry, map.size) != OGRERR_NONE)
      geometry = NULL;
  } else {
    gchar *text = g_strndup ((const gchar *) map.data, map.size);
    if (g_str_equal (media_type, "application/geo+json"))
      geometry = OGR_G_CreateGeometryFromJson (text);
    else if (g_str_equal (media_type, "application/gml+xml")) {
      CPLXMLNode *xml = CPLParseXMLString (text);
      OGRSpatialReferenceH expected = OSRNewSpatialReference (NULL);
      if (xml != NULL && expected != NULL
          && OSRSetFromUserInput (expected, "EPSG:4326") == OGRERR_NONE) {
        OSRSetAxisMappingStrategy (expected, OAMS_TRADITIONAL_GIS_ORDER);
        if (gml_crs_matches (xml, expected)) geometry = OGR_G_CreateFromGML (text);
      }
      if (expected != NULL) OSRDestroySpatialReference (expected);
      if (xml != NULL) CPLDestroyXMLNode (xml);
    }
    g_free (text);
  }
  gst_buffer_unmap (input, &map);
  if (geometry != NULL && (OGR_G_IsEmpty (geometry)
          || wkbFlatten (OGR_G_GetGeometryType (geometry)) != wkbPoint
          || OGR_G_IsMeasured (geometry))) {
    OGR_G_DestroyGeometry (geometry);
    geometry = NULL;
  }
  return geometry;
}

static GstBuffer *
serialize_polygon (OGRGeometryH polygon, const gchar *media_type)
{
  GstBuffer *buffer = NULL;
  GstMapInfo map;
  gchar *text = NULL;
  gsize size;

  if (g_str_equal (media_type, "application/x-wkb")) {
    size = OGR_G_WkbSizeEx (polygon);
    buffer = gst_buffer_new_allocate (NULL, size, NULL);
    if (buffer == NULL) return NULL;
    if (!gst_buffer_map (buffer, &map, GST_MAP_WRITE)) {
      gst_buffer_unref (buffer);
      return NULL;
    }
    if (OGR_G_ExportToWkb (polygon, wkbNDR, map.data) != OGRERR_NONE) {
      gst_buffer_unmap (buffer, &map);
      gst_buffer_unref (buffer);
      return NULL;
    }
    gst_buffer_unmap (buffer, &map);
    return buffer;
  }
  if (g_str_equal (media_type, "application/geo+json"))
    text = OGR_G_ExportToJson (polygon);
  else if (g_str_equal (media_type, "application/gml+xml"))
    text = OGR_G_ExportToGML (polygon);
  if (text == NULL) return NULL;
  size = strlen (text);
  buffer = gst_buffer_new_allocate (NULL, size, NULL);
  if (buffer != NULL) gst_buffer_fill (buffer, 0, text, size);
  CPLFree (text);
  return buffer;
}

static GstFlowReturn
gst_geo_camera_footprint_chain (GstPad *pad, GstObject *parent, GstBuffer *input)
{
  GstGeoCameraFootprint *self = GST_GEO_CAMERA_FOOTPRINT (parent);
  OGRGeometryH point, polygon;
  GstCaps *caps;
  GstBuffer *output;
  GstFlowReturn flow;
  gdouble height, hfov, vfov;

  (void) pad;
  if (self->input_caps == NULL) {
    gst_buffer_unref (input);
    return GST_FLOW_NOT_NEGOTIATED;
  }
  if (!valid_settings (self, &hfov, &vfov)) {
    GST_ELEMENT_ERROR (self, RESOURCE, SETTINGS,
        ("Invalid camera field of view settings"), (NULL));
    gst_buffer_unref (input);
    return GST_FLOW_ERROR;
  }
  point = parse_point (self, input);
  if (point == NULL) {
    GST_WARNING_OBJECT (self, "Skipping invalid point geometry");
    gst_buffer_unref (input);
    return GST_FLOW_OK;
  }
  if (!OGR_G_Is3D (point)) {
    GST_WARNING_OBJECT (self, "Skipping point without height above ground");
    OGR_G_DestroyGeometry (point);
    gst_buffer_unref (input);
    return GST_FLOW_OK;
  }
  height = OGR_G_GetZ (point, 0);
  polygon = geo_camera_footprint_create (OGR_G_GetX (point, 0),
      OGR_G_GetY (point, 0), height, hfov, vfov);
  OGR_G_DestroyGeometry (point);
  if (polygon == NULL) {
    GST_WARNING_OBJECT (self, "Skipping point with unsupported footprint");
    gst_buffer_unref (input);
    return GST_FLOW_OK;
  }
  caps = negotiate_output (self);
  if (caps == NULL) {
    OGR_G_DestroyGeometry (polygon);
    gst_buffer_unref (input);
    return GST_FLOW_NOT_NEGOTIATED;
  }
  output = serialize_polygon (polygon,
      gst_structure_get_name (gst_caps_get_structure (caps, 0)));
  gst_caps_unref (caps);
  OGR_G_DestroyGeometry (polygon);
  if (output == NULL) {
    gst_buffer_unref (input);
    return GST_FLOW_ERROR;
  }
  gst_buffer_copy_into (output, input, GST_BUFFER_COPY_FLAGS | GST_BUFFER_COPY_TIMESTAMPS, 0, -1);
  gst_buffer_unref (input);
  flow = gst_pad_push (self->srcpad, output);
  return flow;
}

static gboolean
gst_geo_camera_footprint_sink_event (GstPad *pad, GstObject *parent, GstEvent *event)
{
  GstGeoCameraFootprint *self = GST_GEO_CAMERA_FOOTPRINT (parent);

  if (GST_EVENT_TYPE (event) == GST_EVENT_CAPS) {
    GstCaps *caps;
    GstCaps *output_caps;
    const GstStructure *structure;
    const gchar *reference;
    const gchar *unit;
    gst_event_parse_caps (event, &caps);
    structure = gst_caps_get_structure (caps, 0);
    reference = gst_structure_get_string (structure, "vertical-reference");
    unit = gst_structure_get_string (structure, "vertical-unit");
    if ((reference != NULL && !g_str_equal (reference, "AGL"))
        || (unit != NULL && !g_str_equal (unit, "m"))) {
      GST_ELEMENT_ERROR (self, CORE, NEGOTIATION,
          ("Footprint height must be AGL in metres"), (NULL));
      gst_event_unref (event);
      return FALSE;
    }
    gst_caps_replace (&self->input_caps, caps);
    gst_event_unref (event);
    output_caps = negotiate_output (self);
    if (output_caps == NULL) return FALSE;
    gst_caps_unref (output_caps);
    return TRUE;
  }
  return gst_pad_event_default (pad, parent, event);
}

static void
gst_geo_camera_footprint_set_property (GObject *object, guint prop,
    const GValue *value, GParamSpec *spec)
{
  GstGeoCameraFootprint *self = GST_GEO_CAMERA_FOOTPRINT (object);
  GST_OBJECT_LOCK (self);
  switch (prop) {
    case PROP_HFOV: self->hfov = g_value_get_double (value); break;
    case PROP_VFOV: self->vfov = g_value_get_double (value); break;
    case PROP_ASPECT_RATIO: self->aspect_ratio = g_value_get_double (value); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop, spec); break;
  }
  GST_OBJECT_UNLOCK (self);
}

static void
gst_geo_camera_footprint_get_property (GObject *object, guint prop,
    GValue *value, GParamSpec *spec)
{
  GstGeoCameraFootprint *self = GST_GEO_CAMERA_FOOTPRINT (object);
  GST_OBJECT_LOCK (self);
  switch (prop) {
    case PROP_HFOV: g_value_set_double (value, self->hfov); break;
    case PROP_VFOV: g_value_set_double (value, self->vfov); break;
    case PROP_ASPECT_RATIO: g_value_set_double (value, self->aspect_ratio); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop, spec); break;
  }
  GST_OBJECT_UNLOCK (self);
}

static GstStateChangeReturn
gst_geo_camera_footprint_change_state (GstElement *element, GstStateChange transition)
{
  GstGeoCameraFootprint *self = GST_GEO_CAMERA_FOOTPRINT (element);
  GstStateChangeReturn result;
  gdouble hfov, vfov;
  if (transition == GST_STATE_CHANGE_READY_TO_PAUSED
      && !valid_settings (self, &hfov, &vfov)) {
    GST_ELEMENT_ERROR (self, RESOURCE, SETTINGS,
        ("Set a valid hfov and exactly one of vfov or aspect-ratio"), (NULL));
    return GST_STATE_CHANGE_FAILURE;
  }
  result = GST_ELEMENT_CLASS (gst_geo_camera_footprint_parent_class)->change_state (
      element, transition);
  if (transition == GST_STATE_CHANGE_PAUSED_TO_READY)
    gst_caps_replace (&self->input_caps, NULL);
  return result;
}

static void
gst_geo_camera_footprint_finalize (GObject *object)
{
  GstGeoCameraFootprint *self = GST_GEO_CAMERA_FOOTPRINT (object);
  gst_caps_replace (&self->input_caps, NULL);
  G_OBJECT_CLASS (gst_geo_camera_footprint_parent_class)->finalize (object);
}

static void
gst_geo_camera_footprint_init (GstGeoCameraFootprint *self)
{
  self->sinkpad = gst_pad_new_from_static_template (&sink_template, "sink");
  gst_pad_set_chain_function (self->sinkpad, gst_geo_camera_footprint_chain);
  gst_pad_set_event_function (self->sinkpad, gst_geo_camera_footprint_sink_event);
  gst_element_add_pad (GST_ELEMENT (self), self->sinkpad);
  self->srcpad = gst_pad_new_from_static_template (&src_template, "src");
  gst_element_add_pad (GST_ELEMENT (self), self->srcpad);
}

static void
gst_geo_camera_footprint_class_init (GstGeoCameraFootprintClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GParamFlags flags = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY;

  object_class->set_property = gst_geo_camera_footprint_set_property;
  object_class->get_property = gst_geo_camera_footprint_get_property;
  object_class->finalize = gst_geo_camera_footprint_finalize;
  element_class->change_state = gst_geo_camera_footprint_change_state;
  g_object_class_install_property (object_class, PROP_HFOV,
      g_param_spec_double ("hfov", "Horizontal FOV", "Horizontal field of view in radians",
          -G_MAXDOUBLE, G_MAXDOUBLE, 0.0, flags));
  g_object_class_install_property (object_class, PROP_VFOV,
      g_param_spec_double ("vfov", "Vertical FOV", "Vertical field of view in radians",
          -G_MAXDOUBLE, G_MAXDOUBLE, 0.0, flags));
  g_object_class_install_property (object_class, PROP_ASPECT_RATIO,
      g_param_spec_double ("aspect-ratio", "Aspect ratio", "Image width divided by height",
          -G_MAXDOUBLE, G_MAXDOUBLE, 0.0, flags));
  gst_element_class_set_static_metadata (element_class, "Camera footprint",
      "Filter/Converter/Geo", "Creates a nadir camera footprint from a 3D point",
      "geostream contributors");
  gst_element_class_add_pad_template (element_class, gst_static_pad_template_get (&sink_template));
  gst_element_class_add_pad_template (element_class, gst_static_pad_template_get (&src_template));
}