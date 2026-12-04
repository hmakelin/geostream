#include "gstmav2geo.h"

#include <gdal/cpl_conv.h>
#include <gdal/ogr_api.h>
#include <gdal/ogr_srs_api.h>

#include <math.h>
#include <string.h>

struct _GstMav2Geo {
  GstElement parent;
  GstPad *sinkpad;
  GstPad *srcpad;
  GHashTable *origins;
};

typedef enum {
  MAV2GEO_MESSAGE_UNSUPPORTED,
  MAV2GEO_MESSAGE_POSITION,
  MAV2GEO_MESSAGE_ORIGIN,
  MAV2GEO_MESSAGE_LOCAL_POSITION,
} GstMav2GeoMessageType;

typedef enum {
  MAV2GEO_ORIGIN_HOME,
  MAV2GEO_ORIGIN_GPS,
} GstMav2GeoOriginType;

enum {
  MAV2GEO_MISSION_ITEM_INT = 73,
  MAV2GEO_NAV_WAYPOINT = 16,
  MAV2GEO_MISSION_TYPE_MISSION = 0,
  MAV2GEO_FRAME_GLOBAL = 0,
  MAV2GEO_FRAME_GLOBAL_RELATIVE_ALT = 3,
  MAV2GEO_FRAME_GLOBAL_INT = 5,
  MAV2GEO_FRAME_GLOBAL_RELATIVE_ALT_INT = 6,
  MAV2GEO_FRAME_GLOBAL_TERRAIN_ALT = 10,
  MAV2GEO_FRAME_GLOBAL_TERRAIN_ALT_INT = 11,
};

typedef struct {
  GstMav2GeoMessageType type;
  GstMav2GeoOriginType origin_type;
  guint8 system_id;
  gdouble longitude;
  gdouble latitude;
  gdouble north;
  gdouble east;
  gdouble altitude;
  gdouble down;
} GstMav2GeoMessage;

typedef struct {
  GstMav2GeoOriginType type;
  gdouble longitude;
  gdouble latitude;
  gdouble altitude;
} GstMav2GeoOrigin;

G_DEFINE_TYPE (GstMav2Geo, gst_mav2_geo, GST_TYPE_ELEMENT)

GST_ELEMENT_REGISTER_DEFINE (
    mav2geo,
    "mav2geo",
    GST_RANK_NONE,
    GST_TYPE_MAV2_GEO)

static GstStaticPadTemplate sink_template = GST_STATIC_PAD_TEMPLATE (
    "sink",
    GST_PAD_SINK,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS ("application/x-mavlink"));

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE (
    "src",
    GST_PAD_SRC,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS (
        "application/geo+json, crs=(string)OGC:CRS84, "
        "framerate=(fraction)[0/1,MAX]; "
        "application/x-wkb, crs=(string)EPSG:4326, "
        "framerate=(fraction)[0/1,MAX]; "
        "application/gml+xml, crs=(string)EPSG:4326, "
        "framerate=(fraction)[0/1,MAX]"));

static guint32
gst_mav2_geo_read_uint32 (const guint8 *payload, guint payload_length, guint offset)
{
  guint32 value = 0;
  guint index;
  for (index = 0; index < 4 && offset + index < payload_length; index++)
    value |= (guint32) payload[offset + index] << (8 * index);
  return value;
}

static gboolean
gst_mav2_geo_decode_message (
  const guint8 *data, gsize size, GstMav2GeoMessage *message)
{
  guint32 message_id;
  guint8 payload_length;
  gsize payload_offset;
  gsize expected_size;
  const guint8 *payload;
  guint system_id;
  guint latitude_offset;
  guint longitude_offset;
  guint minimum_payload_length;
  gint32 longitude_e7;
  gint32 latitude_e7;
  guint altitude_offset = 0;
  gboolean altitude_float = FALSE;

  memset (message, 0, sizeof (*message));
  if (size >= 8 && data[0] == 0xFE) {
    payload_length = data[1];
    payload_offset = 6;
    expected_size = payload_offset + payload_length + 2;
    message_id = data[5];
    system_id = data[3];
  } else if (size >= 12 && data[0] == 0xFD) {
    const gboolean signed_frame = (data[2] & 0x01) != 0;

    if ((data[2] & ~0x01) != 0) {
      return FALSE;
    }
    payload_length = data[1];
    payload_offset = 10;
    expected_size = payload_offset + payload_length + 2
        + (signed_frame ? 13 : 0);
    message_id = (guint32) data[7]
        | ((guint32) data[8] << 8)
        | ((guint32) data[9] << 16);
    system_id = data[4];
  } else {
    return FALSE;
  }

  if (size != expected_size) {
    return FALSE;
  }
  message->system_id = system_id;
  if (message_id == 33) {
    message->type = MAV2GEO_MESSAGE_POSITION;
    latitude_offset = 4;
    longitude_offset = 8;
    altitude_offset = 12;
    minimum_payload_length = data[0] == 0xFE ? 28 : 12;
  } else if (message_id == 49) {
    message->type = MAV2GEO_MESSAGE_ORIGIN;
    message->origin_type = MAV2GEO_ORIGIN_GPS;
    latitude_offset = 0;
    longitude_offset = 4;
    altitude_offset = 8;
    minimum_payload_length = data[0] == 0xFE ? 12 : 8;
  } else if (message_id == 242) {
    message->type = MAV2GEO_MESSAGE_ORIGIN;
    message->origin_type = MAV2GEO_ORIGIN_HOME;
    latitude_offset = 0;
    longitude_offset = 4;
    altitude_offset = 8;
    minimum_payload_length = data[0] == 0xFE ? 52 : 8;
  } else if (message_id == MAV2GEO_MISSION_ITEM_INT) {
    guint8 frame;
    guint16 command;

    if (payload_length < (data[0] == 0xFE ? 37 : 31)) {
      return FALSE;
    }
    payload = data + payload_offset;
    command = payload[30] | (payload_length > 31 ? payload[31] << 8 : 0);
    frame = payload_length > 34 ? payload[34] : MAV2GEO_FRAME_GLOBAL;
    if (command != MAV2GEO_NAV_WAYPOINT
      || (frame != MAV2GEO_FRAME_GLOBAL
        && frame != MAV2GEO_FRAME_GLOBAL_RELATIVE_ALT
        && frame != MAV2GEO_FRAME_GLOBAL_INT
        && frame != MAV2GEO_FRAME_GLOBAL_RELATIVE_ALT_INT
        && frame != MAV2GEO_FRAME_GLOBAL_TERRAIN_ALT
        && frame != MAV2GEO_FRAME_GLOBAL_TERRAIN_ALT_INT)
        || (payload_length > 37
            && payload[37] != MAV2GEO_MISSION_TYPE_MISSION)) {
      message->type = MAV2GEO_MESSAGE_UNSUPPORTED;
      return TRUE;
    }
    message->type = MAV2GEO_MESSAGE_POSITION;
    latitude_offset = 16;
    longitude_offset = 20;
    altitude_offset = 24;
    altitude_float = TRUE;
    minimum_payload_length = 24;
  } else if (message_id == 32) {
    message->type = MAV2GEO_MESSAGE_LOCAL_POSITION;
    minimum_payload_length = data[0] == 0xFE ? 28 : 12;
    if (payload_length < minimum_payload_length) {
      return FALSE;
    }
    payload = data + payload_offset;
    {
      const guint32 north_bits = GST_READ_UINT32_LE (payload + 4);
      const guint32 east_bits = GST_READ_UINT32_LE (payload + 8);
      const guint32 down_bits = gst_mav2_geo_read_uint32 (payload, payload_length, 12);
      gfloat north;
      gfloat east;
      gfloat down;
      memcpy (&north, &north_bits, sizeof (north));
      memcpy (&east, &east_bits, sizeof (east));
      memcpy (&down, &down_bits, sizeof (down));
      if (!isfinite (north) || !isfinite (east) || !isfinite (down)) {
        return FALSE;
      }
      message->north = north;
      message->east = east;
      message->down = down;
    }
    return TRUE;
  } else {
    message->type = MAV2GEO_MESSAGE_UNSUPPORTED;
    return TRUE;
  }
  if (payload_length < minimum_payload_length) {
    return FALSE;
  }

  payload = data + payload_offset;
  latitude_e7 = (gint32) GST_READ_UINT32_LE (payload + latitude_offset);
  longitude_e7 = (gint32) GST_READ_UINT32_LE (payload + longitude_offset);
  if (latitude_e7 < -900000000 || latitude_e7 > 900000000
      || longitude_e7 < -1800000000 || longitude_e7 > 1800000000) {
    return FALSE;
  }

  message->latitude = latitude_e7 / 10000000.0;
  message->longitude = longitude_e7 / 10000000.0;
  {
    const guint32 altitude_bits = gst_mav2_geo_read_uint32 (payload, payload_length, altitude_offset);
    if (altitude_float) {
      gfloat altitude;
      memcpy (&altitude, &altitude_bits, sizeof (altitude));
      if (!isfinite (altitude)) return FALSE;
      message->altitude = altitude;
    } else {
      message->altitude = (gint32) altitude_bits / 1000.0;
    }
  }
  return TRUE;
}

static void
gst_mav2_geo_store_origin (GstMav2Geo *self, const GstMav2GeoMessage *message)
{
  gpointer key = GUINT_TO_POINTER ((guint) message->system_id + 1);
  GstMav2GeoOrigin *existing = g_hash_table_lookup (self->origins, key);
  GstMav2GeoOrigin *origin;

  if (message->origin_type == MAV2GEO_ORIGIN_HOME
      && existing != NULL && existing->type == MAV2GEO_ORIGIN_GPS) {
    return;
  }

  origin = g_new (GstMav2GeoOrigin, 1);
  origin->type = message->origin_type;
  origin->longitude = message->longitude;
  origin->latitude = message->latitude;
  origin->altitude = message->altitude;
  g_hash_table_replace (self->origins, key, origin);
}

static gboolean
gst_mav2_geo_get_origin (
    GstMav2Geo *self, guint8 system_id, GstMav2GeoOrigin *origin)
{
  const GstMav2GeoOrigin *stored = g_hash_table_lookup (
      self->origins, GUINT_TO_POINTER ((guint) system_id + 1));

  if (stored == NULL) {
    return FALSE;
  }
  *origin = *stored;
  return TRUE;
}

static gboolean
gst_mav2_geo_local_to_wgs84 (
    const GstMav2GeoOrigin *origin,
    gdouble north,
    gdouble east,
    gdouble *longitude,
    gdouble *latitude)
{
  OGRSpatialReferenceH geographic_srs = OSRNewSpatialReference (NULL);
  OGRSpatialReferenceH geocentric_srs = OSRNewSpatialReference (NULL);
  OGRCoordinateTransformationH to_geocentric = NULL;
  OGRCoordinateTransformationH to_geographic = NULL;
  const gdouble latitude_radians = origin->latitude * G_PI / 180.0;
  const gdouble longitude_radians = origin->longitude * G_PI / 180.0;
  gdouble x = origin->longitude;
  gdouble y = origin->latitude;
  gdouble z = 0.0;
  gboolean success = FALSE;

  if (geographic_srs == NULL || geocentric_srs == NULL
      || OSRSetFromUserInput (geographic_srs, "EPSG:4979") != OGRERR_NONE
      || OSRSetFromUserInput (geocentric_srs, "EPSG:4978") != OGRERR_NONE) {
    goto done;
  }
  OSRSetAxisMappingStrategy (geographic_srs, OAMS_TRADITIONAL_GIS_ORDER);
  OSRSetAxisMappingStrategy (geocentric_srs, OAMS_TRADITIONAL_GIS_ORDER);
  to_geocentric = OCTNewCoordinateTransformation (
      geographic_srs, geocentric_srs);
  to_geographic = OCTNewCoordinateTransformation (
      geocentric_srs, geographic_srs);
  if (to_geocentric == NULL || to_geographic == NULL
      || !OCTTransform (to_geocentric, 1, &x, &y, &z)
      || !isfinite (x) || !isfinite (y) || !isfinite (z)) {
    goto done;
  }

  x += -sin (latitude_radians) * cos (longitude_radians) * north
      - sin (longitude_radians) * east;
  y += -sin (latitude_radians) * sin (longitude_radians) * north
      + cos (longitude_radians) * east;
  z += cos (latitude_radians) * north;
  if (!OCTTransform (to_geographic, 1, &x, &y, &z)
      || !isfinite (x) || !isfinite (y)
      || y < -90.0 || y > 90.0 || x < -180.0 || x > 180.0) {
    goto done;
  }
  *longitude = x;
  *latitude = y;
  success = TRUE;

done:
  if (to_geocentric != NULL) {
    OCTDestroyCoordinateTransformation (to_geocentric);
  }
  if (to_geographic != NULL) {
    OCTDestroyCoordinateTransformation (to_geographic);
  }
  if (geographic_srs != NULL) {
    OSRDestroySpatialReference (geographic_srs);
  }
  if (geocentric_srs != NULL) {
    OSRDestroySpatialReference (geocentric_srs);
  }
  return success;
}

static GstCaps *
gst_mav2_geo_negotiate_caps (GstMav2Geo *self)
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
  if (caps == NULL || gst_caps_is_empty (caps)) {
    if (caps != NULL) {
      gst_caps_unref (caps);
    }
    return NULL;
  }

  caps = gst_caps_make_writable (caps);
  caps = gst_caps_fixate (caps);
  if (!gst_pad_set_caps (self->srcpad, caps)) {
    gst_caps_unref (caps);
    return NULL;
  }
  return caps;
}

static GstBuffer *
gst_mav2_geo_serialize_point (
    OGRGeometryH point, const gchar *media_type)
{
  GstBuffer *buffer;
  GstMapInfo map;
  gchar *text = NULL;
  gsize size;
  gboolean success;

  if (g_str_equal (media_type, "application/x-wkb")) {
    size = OGR_G_WkbSizeEx (point);
    buffer = gst_buffer_new_allocate (NULL, size, NULL);
    if (buffer == NULL || !gst_buffer_map (buffer, &map, GST_MAP_WRITE)) {
      if (buffer != NULL) {
        gst_buffer_unref (buffer);
      }
      return NULL;
    }
    success = OGR_G_ExportToWkb (point, wkbNDR, map.data) == OGRERR_NONE;
    gst_buffer_unmap (buffer, &map);
    if (!success) {
      gst_buffer_unref (buffer);
      return NULL;
    }
    return buffer;
  }

  if (g_str_equal (media_type, "application/geo+json")) {
    text = OGR_G_ExportToJson (point);
  } else if (g_str_equal (media_type, "application/gml+xml")) {
    text = OGR_G_ExportToGML (point);
  }
  if (text == NULL) {
    return NULL;
  }

  size = strlen (text);
  buffer = gst_buffer_new_allocate (NULL, size, NULL);
  if (buffer == NULL || !gst_buffer_map (buffer, &map, GST_MAP_WRITE)) {
    if (buffer != NULL) {
      gst_buffer_unref (buffer);
    }
    CPLFree (text);
    return NULL;
  }
  memcpy (map.data, text, size);
  gst_buffer_unmap (buffer, &map);
  CPLFree (text);
  return buffer;
}

static GstFlowReturn
gst_mav2_geo_chain (GstPad *pad, GstObject *parent, GstBuffer *input)
{
  GstMav2Geo *self = GST_MAV2_GEO (parent);
  GstMapInfo map;
  GstCaps *caps;
  gchar *media_type;
  GstMav2GeoMessage message;
  GstMav2GeoOrigin origin;
  gdouble longitude;
  gdouble latitude;
  gdouble altitude;
  OGRGeometryH point;
  GstBuffer *output;
  GstFlowReturn flow;

  (void) pad;

  if (!gst_buffer_map (input, &map, GST_MAP_READ)) {
    gst_buffer_unref (input);
    return GST_FLOW_ERROR;
  }
  if (!gst_mav2_geo_decode_message (map.data, map.size, &message)) {
    gst_buffer_unmap (input, &map);
    GST_WARNING_OBJECT (self, "Dropping malformed or invalid MAVLink frame");
    gst_buffer_unref (input);
    return GST_FLOW_OK;
  }
  gst_buffer_unmap (input, &map);
  if (message.type == MAV2GEO_MESSAGE_UNSUPPORTED) {
    GST_LOG_OBJECT (self, "Ignoring unsupported MAVLink message");
    gst_buffer_unref (input);
    return GST_FLOW_OK;
  }
  if (message.type == MAV2GEO_MESSAGE_ORIGIN) {
    gst_mav2_geo_store_origin (self, &message);
    longitude = message.longitude;
    latitude = message.latitude;
    altitude = message.altitude;
  } else if (message.type == MAV2GEO_MESSAGE_LOCAL_POSITION) {
    if (!gst_mav2_geo_get_origin (self, message.system_id, &origin)) {
      GST_LOG_OBJECT (self,
          "Ignoring LOCAL_POSITION_NED for system %u without an origin",
          message.system_id);
      gst_buffer_unref (input);
      return GST_FLOW_OK;
    }
    if (!gst_mav2_geo_local_to_wgs84 (
            &origin, message.north, message.east, &longitude, &latitude)) {
      GST_WARNING_OBJECT (self,
          "Could not convert LOCAL_POSITION_NED for system %u",
          message.system_id);
      gst_buffer_unref (input);
      return GST_FLOW_OK;
    }
    altitude = origin.altitude - message.down;
  } else {
    longitude = message.longitude;
    latitude = message.latitude;
    altitude = message.altitude;
  }

  caps = gst_mav2_geo_negotiate_caps (self);
  if (caps == NULL) {
    GST_ELEMENT_ERROR (self, CORE, NEGOTIATION,
        ("Downstream did not select a supported geometry encoding"), (NULL));
    gst_buffer_unref (input);
    return GST_FLOW_NOT_NEGOTIATED;
  }
  media_type = g_strdup (
      gst_structure_get_name (gst_caps_get_structure (caps, 0)));

  point = OGR_G_CreateGeometry (wkbPoint);
  if (point == NULL) {
    gst_caps_unref (caps);
    g_free (media_type);
    gst_buffer_unref (input);
    return GST_FLOW_ERROR;
  }
  OGR_G_SetPoint (point, 0, longitude, latitude, altitude);
  output = gst_mav2_geo_serialize_point (point, media_type);
  OGR_G_DestroyGeometry (point);
  gst_caps_unref (caps);
  if (output == NULL) {
    GST_ELEMENT_ERROR (self, RESOURCE, WRITE,
        ("Could not serialize the position geometry"),
        ("encoding=%s", media_type));
    g_free (media_type);
    gst_buffer_unref (input);
    return GST_FLOW_ERROR;
  }
  g_free (media_type);

  GST_BUFFER_PTS (output) = GST_BUFFER_PTS (input);
  GST_BUFFER_DTS (output) = GST_BUFFER_DTS (input);
  GST_BUFFER_DURATION (output) = GST_BUFFER_DURATION (input);
  GST_BUFFER_OFFSET (output) = GST_BUFFER_OFFSET (input);
  GST_BUFFER_OFFSET_END (output) = GST_BUFFER_OFFSET_END (input);
  flow = gst_pad_push (self->srcpad, output);
  gst_buffer_unref (input);
  return flow == GST_FLOW_NOT_LINKED ? GST_FLOW_OK : flow;
}

static gboolean
gst_mav2_geo_sink_event (GstPad *pad, GstObject *parent, GstEvent *event)
{
  GstMav2Geo *self = GST_MAV2_GEO (parent);

  if (GST_EVENT_TYPE (event) == GST_EVENT_CAPS) {
    GstCaps *caps = gst_mav2_geo_negotiate_caps (self);

    gst_event_unref (event);
    if (caps == NULL) {
      return FALSE;
    }
    gst_caps_unref (caps);
    return TRUE;
  }
  if (GST_EVENT_TYPE (event) == GST_EVENT_SEGMENT) {
    GstCaps *caps = gst_pad_get_current_caps (self->srcpad);
    if (caps == NULL) caps = gst_mav2_geo_negotiate_caps (self);
    if (caps == NULL) {
      gst_event_unref (event);
      return FALSE;
    }
    gst_caps_unref (caps);
  }
  if (GST_EVENT_TYPE (event) == GST_EVENT_STREAM_START
      || GST_EVENT_TYPE (event) == GST_EVENT_FLUSH_STOP) {
    g_hash_table_remove_all (self->origins);
  }
  return gst_pad_event_default (pad, parent, event);
}

static void
gst_mav2_geo_init (GstMav2Geo *self)
{
  self->sinkpad = gst_pad_new_from_static_template (&sink_template, "sink");
  self->origins = g_hash_table_new_full (
      g_direct_hash, g_direct_equal, NULL, g_free);
  gst_pad_set_chain_function (self->sinkpad, gst_mav2_geo_chain);
  gst_pad_set_event_function (self->sinkpad, gst_mav2_geo_sink_event);
  gst_element_add_pad (GST_ELEMENT (self), self->sinkpad);

  self->srcpad = gst_pad_new_from_static_template (&src_template, "src");
  gst_element_add_pad (GST_ELEMENT (self), self->srcpad);
}

static void
gst_mav2_geo_finalize (GObject *object)
{
  GstMav2Geo *self = GST_MAV2_GEO (object);

  g_clear_pointer (&self->origins, g_hash_table_unref);
  G_OBJECT_CLASS (gst_mav2_geo_parent_class)->finalize (object);
}

static void
gst_mav2_geo_class_init (GstMav2GeoClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);

  object_class->finalize = gst_mav2_geo_finalize;
  gst_element_class_set_static_metadata (
      element_class,
      "MAVLink to geometry",
      "Filter/Converter/Geo",
      "Converts supported MAVLink position messages to geometry buffers",
      "geostream contributors");
  gst_element_class_add_pad_template (
      element_class, gst_static_pad_template_get (&sink_template));
  gst_element_class_add_pad_template (
      element_class, gst_static_pad_template_get (&src_template));
}