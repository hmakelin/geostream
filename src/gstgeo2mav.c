#include "gstgeo2mav.h"
#include "geo2mavframe.h"

#include <gdal/cpl_minixml.h>
#include <gdal/ogr_api.h>
#include <gdal/ogr_srs_api.h>
#include <math.h>
#include <string.h>

struct _GstGeo2Mav {
  GstElement parent;
  GstPad *sinkpad;
  GstPad *srcpad;
  GstCaps *input_caps;
  guint message;
  guint target_system;
  guint target_component;
  guint system_id;
  guint component_id;
  guint8 sequence;
};

enum { PROP_0, PROP_MESSAGE, PROP_TARGET_SYSTEM, PROP_TARGET_COMPONENT,
  PROP_SYSTEM_ID, PROP_COMPONENT_ID };

G_DEFINE_TYPE (GstGeo2Mav, gst_geo2_mav, GST_TYPE_ELEMENT)
GST_ELEMENT_REGISTER_DEFINE (geo2mav, "geo2mav", GST_RANK_NONE, GST_TYPE_GEO2_MAV)

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE (
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS (
      "application/geo+json, crs=(string)OGC:CRS84; "
      "application/x-wkb, crs=(string)EPSG:4326; "
      "application/gml+xml, crs=(string)EPSG:4326"));
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE (
    "src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS ("application/x-mavlink"));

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
            || (OSRIsGeographic (actual) && OSRIsSameGeogCS (actual, expected));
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
parse_point (GstGeo2Mav *self, GstBuffer *buffer)
{
  const gchar *media = gst_structure_get_name (gst_caps_get_structure (self->input_caps, 0));
  GstMapInfo map;
  OGRGeometryH geometry = NULL;
  if (!gst_buffer_map (buffer, &map, GST_MAP_READ)) return NULL;
  if (g_str_equal (media, "application/x-wkb")) {
    if (map.size <= G_MAXINT && OGR_G_CreateFromWkb (map.data, NULL, &geometry, map.size) != OGRERR_NONE)
      geometry = NULL;
  } else {
    gchar *text = g_strndup ((const gchar *) map.data, map.size);
    if (memchr (map.data, '\0', map.size) == NULL) {
      if (g_str_equal (media, "application/geo+json")) {
        geometry = OGR_G_CreateGeometryFromJson (text);
      } else if (g_str_equal (media, "application/gml+xml")) {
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
    }
    g_free (text);
  }
  gst_buffer_unmap (buffer, &map);
  if (geometry != NULL && (OGR_G_IsEmpty (geometry)
      || OGR_G_GetGeometryType (geometry) != wkbPoint
      || OGR_G_GetCoordinateDimension (geometry) != 2)) {
    OGR_G_DestroyGeometry (geometry);
    geometry = NULL;
  }
  return geometry;
}

static GstFlowReturn
gst_geo2_mav_chain (GstPad *pad, GstObject *parent, GstBuffer *input)
{
  GstGeo2Mav *self = GST_GEO2_MAV (parent);
  OGRGeometryH point;
  guint8 frame[47];
  gsize size;
  GstBuffer *output;
  GstFlowReturn flow;
  gfloat processing_time = 0;
  GstCustomMeta *capture_meta;
  gfloat transmit_time = (gfloat) ((g_get_monotonic_time () % (240 * G_USEC_PER_SEC)) / 1e6);
  (void) pad;
  if (transmit_time >= 240.0f) transmit_time = nextafterf (240.0f, 0.0f);
  if (self->input_caps == NULL) {
    gst_buffer_unref (input);
    return GST_FLOW_NOT_NEGOTIATED;
  }
  if (self->message != 43003 || self->target_system == 0) {
    GST_ELEMENT_ERROR (self, RESOURCE, SETTINGS,
        ("Set message=43003 and a nonzero target-system"), (NULL));
    gst_buffer_unref (input);
    return GST_FLOW_ERROR;
  }
  point = parse_point (self, input);
  if (point == NULL) {
    GST_WARNING_OBJECT (self, "Skipping invalid or non-2D point");
    gst_buffer_unref (input);
    return GST_FLOW_OK;
  }
  capture_meta = gst_buffer_get_custom_meta (input, "GstGeoCaptureTimeMeta");
  if (capture_meta != NULL) {
    guint64 capture_time;
    GstClock *clock = gst_element_get_clock (GST_ELEMENT (self));
    if (!gst_structure_get_uint64 (gst_custom_meta_get_structure (capture_meta),
            "clock-time", &capture_time)) {
      if (clock != NULL) gst_object_unref (clock);
      OGR_G_DestroyGeometry (point);
      GST_ELEMENT_ERROR (self, STREAM, FAILED, ("Invalid capture time metadata"), (NULL));
      gst_buffer_unref (input);
      return GST_FLOW_ERROR;
    }
    if (clock != NULL) {
      GstClockTime now = gst_clock_get_time (clock);
      if (now >= capture_time)
        processing_time = (gfloat) ((now - capture_time) / (gdouble) GST_SECOND);
      else
        GST_WARNING_OBJECT (self, "Capture time is ahead of the pipeline clock");
      gst_object_unref (clock);
    } else {
      GST_WARNING_OBJECT (self, "No pipeline clock available for capture time");
    }
  }
  if (!geo2mav_external_position_frame_with_delay (frame, &size, self->sequence,
          self->system_id, self->component_id, self->target_system,
          self->target_component, OGR_G_GetX (point, 0), OGR_G_GetY (point, 0), transmit_time,
          processing_time)) {
    OGR_G_DestroyGeometry (point);
    GST_WARNING_OBJECT (self, "Skipping invalid position or sender configuration");
    gst_buffer_unref (input);
    return GST_FLOW_OK;
  }
  OGR_G_DestroyGeometry (point);
  output = gst_buffer_new_allocate (NULL, size, NULL);
  if (output == NULL) {
    gst_buffer_unref (input);
    return GST_FLOW_ERROR;
  }
  gst_buffer_fill (output, 0, frame, size);
  gst_buffer_copy_into (output, input, GST_BUFFER_COPY_FLAGS | GST_BUFFER_COPY_TIMESTAMPS, 0, -1);
  gst_buffer_unref (input);
  self->sequence++;
  flow = gst_pad_push (self->srcpad, output);
  return flow;
}

static gboolean
gst_geo2_mav_sink_event (GstPad *pad, GstObject *parent, GstEvent *event)
{
  GstGeo2Mav *self = GST_GEO2_MAV (parent);
  if (GST_EVENT_TYPE (event) == GST_EVENT_CAPS) {
    GstCaps *input_caps, *output_caps;
    GstCaps *supported;
    gboolean success;
    gst_event_parse_caps (event, &input_caps);
    supported = gst_static_pad_template_get_caps (&sink_template);
    success = gst_caps_is_fixed (input_caps) && gst_caps_is_subset (input_caps, supported);
    gst_caps_unref (supported);
    if (!success) {
      gst_event_unref (event);
      return FALSE;
    }
    gst_caps_replace (&self->input_caps, input_caps);
    gst_event_unref (event);
    output_caps = gst_caps_new_empty_simple ("application/x-mavlink");
    success = gst_pad_set_caps (self->srcpad, output_caps);
    gst_caps_unref (output_caps);
    return success;
  }
  return gst_pad_event_default (pad, parent, event);
}

static void
gst_geo2_mav_set_property (GObject *object, guint prop, const GValue *value, GParamSpec *spec)
{
  GstGeo2Mav *self = GST_GEO2_MAV (object);
  switch (prop) {
    case PROP_MESSAGE: self->message = g_value_get_uint (value); break;
    case PROP_TARGET_SYSTEM: self->target_system = g_value_get_uint (value); break;
    case PROP_TARGET_COMPONENT: self->target_component = g_value_get_uint (value); break;
    case PROP_SYSTEM_ID: self->system_id = g_value_get_uint (value); break;
    case PROP_COMPONENT_ID: self->component_id = g_value_get_uint (value); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop, spec); break;
  }
}

static void
gst_geo2_mav_get_property (GObject *object, guint prop, GValue *value, GParamSpec *spec)
{
  GstGeo2Mav *self = GST_GEO2_MAV (object);
  switch (prop) {
    case PROP_MESSAGE: g_value_set_uint (value, self->message); break;
    case PROP_TARGET_SYSTEM: g_value_set_uint (value, self->target_system); break;
    case PROP_TARGET_COMPONENT: g_value_set_uint (value, self->target_component); break;
    case PROP_SYSTEM_ID: g_value_set_uint (value, self->system_id); break;
    case PROP_COMPONENT_ID: g_value_set_uint (value, self->component_id); break;
    default: G_OBJECT_WARN_INVALID_PROPERTY_ID (object, prop, spec); break;
  }
}

static GstStateChangeReturn
gst_geo2_mav_change_state (GstElement *element, GstStateChange transition)
{
  GstGeo2Mav *self = GST_GEO2_MAV (element);
  GstStateChangeReturn result;
  if (transition == GST_STATE_CHANGE_READY_TO_PAUSED
      && (self->message != 43003 || self->target_system == 0)) {
    GST_ELEMENT_ERROR (self, RESOURCE, SETTINGS,
        ("Set message=43003 and a nonzero target-system"), (NULL));
    return GST_STATE_CHANGE_FAILURE;
  }
  if (transition == GST_STATE_CHANGE_READY_TO_PAUSED) self->sequence = 0;
  result = GST_ELEMENT_CLASS (gst_geo2_mav_parent_class)->change_state (element, transition);
  if (transition == GST_STATE_CHANGE_PAUSED_TO_READY) gst_caps_replace (&self->input_caps, NULL);
  return result;
}

static void
gst_geo2_mav_finalize (GObject *object)
{
  GstGeo2Mav *self = GST_GEO2_MAV (object);
  gst_caps_replace (&self->input_caps, NULL);
  G_OBJECT_CLASS (gst_geo2_mav_parent_class)->finalize (object);
}

static void
gst_geo2_mav_init (GstGeo2Mav *self)
{
  self->system_id = 255;
  self->component_id = 190;
  self->target_component = 1;
  self->sinkpad = gst_pad_new_from_static_template (&sink_template, "sink");
  self->srcpad = gst_pad_new_from_static_template (&src_template, "src");
  gst_pad_set_chain_function (self->sinkpad, gst_geo2_mav_chain);
  gst_pad_set_event_function (self->sinkpad, gst_geo2_mav_sink_event);
  gst_element_add_pad (GST_ELEMENT (self), self->sinkpad);
  gst_element_add_pad (GST_ELEMENT (self), self->srcpad);
}

static void
gst_geo2_mav_class_init (GstGeo2MavClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GParamFlags flags = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY;
  object_class->set_property = gst_geo2_mav_set_property;
  object_class->get_property = gst_geo2_mav_get_property;
  object_class->finalize = gst_geo2_mav_finalize;
  element_class->change_state = gst_geo2_mav_change_state;
  g_object_class_install_property (object_class, PROP_MESSAGE,
      g_param_spec_uint ("message", "Message", "MAVLink command or message selector (43003)", 0, G_MAXUINT, 0, flags));
  g_object_class_install_property (object_class, PROP_TARGET_SYSTEM,
      g_param_spec_uint ("target-system", "Target system", "Destination system ID (required)", 0, 255, 0, flags));
  g_object_class_install_property (object_class, PROP_TARGET_COMPONENT,
      g_param_spec_uint ("target-component", "Target component", "Destination component ID", 0, 255, 1, flags));
  g_object_class_install_property (object_class, PROP_SYSTEM_ID,
      g_param_spec_uint ("system-id", "System ID", "Sender system ID", 1, 255, 255, flags));
  g_object_class_install_property (object_class, PROP_COMPONENT_ID,
      g_param_spec_uint ("component-id", "Component ID", "Sender component ID", 1, 255, 190, flags));
  gst_element_class_add_static_pad_template (element_class, &sink_template);
  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (element_class, "Geometry to MAVLink",
      "Filter/Converter/Geo", "Encodes explicit MAVLink commands from geometries", "GeoStream contributors");
}