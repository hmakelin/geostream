#include "gstgeoquerysrc.h"

#include <gdal/cpl_conv.h>
#include <gdal/ogr_api.h>
#include <gdal/ogr_core.h>

#include <string.h>

struct _GstGeoQuerySrc {
  GstBaseSrc parent;
  gchar *geometry_text;
  gchar *crs;
  gint framerate_num;
  gint framerate_den;
  gboolean is_live;
  guint64 frame_index;
  OGRGeometryH geometry;
};

G_DEFINE_TYPE (GstGeoQuerySrc, gst_geo_query_src, GST_TYPE_BASE_SRC)

GST_ELEMENT_REGISTER_DEFINE (
    geoquerysrc,
    "geoquerysrc",
    GST_RANK_NONE,
    GST_TYPE_GEO_QUERY_SRC)

enum {
  PROP_0,
  PROP_GEOMETRY,
  PROP_CRS,
  PROP_FRAMERATE,
  PROP_IS_LIVE,
};

static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE (
    "src",
    GST_PAD_SRC,
    GST_PAD_ALWAYS,
    GST_STATIC_CAPS (
    "application/geo+json; "
    "application/x-wkb; "
    "application/gml+xml"));

static GstCaps *
gst_geo_query_src_get_caps (GstBaseSrc *base_src, GstCaps *filter)
{
  GstGeoQuerySrc *self = GST_GEO_QUERY_SRC (base_src);
  GstCaps *caps = gst_static_pad_template_get_caps (&src_template);

  guint index;

  caps = gst_caps_make_writable (caps);
  for (index = 0; index < gst_caps_get_size (caps); index++) {
    gst_structure_set (
        gst_caps_get_structure (caps, index),
        "crs", G_TYPE_STRING, self->crs,
        "framerate", GST_TYPE_FRACTION,
        self->framerate_num, self->framerate_den,
        NULL);
  }
  if (filter != NULL) {
    GstCaps *intersection = gst_caps_intersect_full (
        filter, caps, GST_CAPS_INTERSECT_FIRST);
    gst_caps_unref (caps);
    caps = intersection;
  }

  return caps;
}

static gboolean
gst_geo_query_src_parse_geometry (GstGeoQuerySrc *self)
{
  gchar *text;

  if (self->geometry_text == NULL || *self->geometry_text == '\0') {
    GST_ELEMENT_ERROR (
        self, RESOURCE, SETTINGS,
        ("No query geometry was configured"), (NULL));
    return FALSE;
  }

  text = g_strdup (self->geometry_text);
  g_strstrip (text);

  if (text[0] == '{') {
    if (!g_str_equal (self->crs, "OGC:CRS84")) {
      g_free (text);
      GST_ELEMENT_ERROR (
          self, STREAM, FORMAT,
          ("GeoJSON geometries require CRS OGC:CRS84"),
          ("configured CRS is %s", self->crs));
      return FALSE;
    }
    self->geometry = OGR_G_CreateGeometryFromJson (text);
  } else if (text[0] == '<') {
    self->geometry = OGR_G_CreateFromGML (text);
  } else {
    gchar *cursor = text;
    if (OGR_G_CreateFromWkt (&cursor, NULL, &self->geometry) != OGRERR_NONE) {
      self->geometry = NULL;
    }
  }

  g_free (text);

  if (self->geometry == NULL) {
    GST_ELEMENT_ERROR (
        self, STREAM, FORMAT,
        ("The configured geometry is not valid WKT, GeoJSON, or GML"), (NULL));
    return FALSE;
  }

  return TRUE;
}

static gboolean
gst_geo_query_src_start (GstBaseSrc *base_src)
{
  GstGeoQuerySrc *self = GST_GEO_QUERY_SRC (base_src);

  self->frame_index = 0;
  if (self->geometry != NULL) {
    OGR_G_DestroyGeometry (self->geometry);
    self->geometry = NULL;
  }

  return gst_geo_query_src_parse_geometry (self);
}

static gboolean
gst_geo_query_src_stop (GstBaseSrc *base_src)
{
  GstGeoQuerySrc *self = GST_GEO_QUERY_SRC (base_src);

  if (self->geometry != NULL) {
    OGR_G_DestroyGeometry (self->geometry);
    self->geometry = NULL;
  }

  return TRUE;
}

static gboolean
gst_geo_query_src_serialize_geometry (
    GstGeoQuerySrc *self,
    GstBuffer *buffer,
    const gchar *media_type)
{
  GstMapInfo map;

  if (g_str_equal (media_type, "application/x-wkb")) {
    const gsize size = OGR_G_WkbSizeEx (self->geometry);
    gboolean success;

    if (!gst_buffer_map (buffer, &map, GST_MAP_WRITE)) {
      return FALSE;
    }
    success = OGR_G_ExportToWkb (self->geometry, wkbNDR, map.data)
        == OGRERR_NONE;
    gst_buffer_unmap (buffer, &map);
    return success && gst_buffer_get_size (buffer) == size;
  }

  if (g_str_equal (media_type, "application/geo+json")
      || g_str_equal (media_type, "application/gml+xml")) {
    gchar *serialized = g_str_equal (media_type, "application/geo+json")
        ? OGR_G_ExportToJson (self->geometry)
        : OGR_G_ExportToGML (self->geometry);
    gsize length;

    if (serialized == NULL) {
      return FALSE;
    }
    length = strlen (serialized);
    if (gst_buffer_get_size (buffer) != length
        || !gst_buffer_map (buffer, &map, GST_MAP_WRITE)) {
      CPLFree (serialized);
      return FALSE;
    }
    memcpy (map.data, serialized, length);
    gst_buffer_unmap (buffer, &map);
    CPLFree (serialized);
    return TRUE;
  }

  return FALSE;
}

static GstFlowReturn
gst_geo_query_src_create (
    GstBaseSrc *base_src,
    guint64 offset,
    guint size,
    GstBuffer **buffer)
{
  GstGeoQuerySrc *self = GST_GEO_QUERY_SRC (base_src);
  GstCaps *caps;
  const GstStructure *structure;
  const gchar *media_type;
  GstBuffer *out_buffer;
  gsize payload_size;
  GstClockTime duration = GST_CLOCK_TIME_NONE;

  (void) offset;
  (void) size;

  if (self->framerate_num == 0 && self->frame_index > 0) {
    return GST_FLOW_EOS;
  }

  caps = gst_pad_get_current_caps (GST_BASE_SRC_PAD (self));
  if (caps == NULL || gst_caps_is_empty (caps)) {
    if (caps != NULL) {
      gst_caps_unref (caps);
    }
    GST_ELEMENT_ERROR (self, CORE, NEGOTIATION, ("No geometry output caps"), (NULL));
    return GST_FLOW_NOT_NEGOTIATED;
  }

  structure = gst_caps_get_structure (caps, 0);
  media_type = gst_structure_get_name (structure);
  if (g_str_equal (media_type, "application/geo+json")
      && !g_str_equal (self->crs, "OGC:CRS84")) {
    gst_caps_unref (caps);
    GST_ELEMENT_ERROR (
        self, CORE, NEGOTIATION,
        ("GeoJSON output requires CRS OGC:CRS84"),
        ("configured CRS is %s", self->crs));
    return GST_FLOW_NOT_NEGOTIATED;
  }

  if (g_str_equal (media_type, "application/x-wkb")) {
    payload_size = OGR_G_WkbSizeEx (self->geometry);
  } else if (g_str_equal (media_type, "application/geo+json")) {
    gchar *serialized = OGR_G_ExportToJson (self->geometry);
    if (serialized == NULL) {
      gst_caps_unref (caps);
      return GST_FLOW_ERROR;
    }
    payload_size = strlen (serialized);
    CPLFree (serialized);
  } else if (g_str_equal (media_type, "application/gml+xml")) {
    gchar *serialized = OGR_G_ExportToGML (self->geometry);
    if (serialized == NULL) {
      gst_caps_unref (caps);
      return GST_FLOW_ERROR;
    }
    payload_size = strlen (serialized);
    CPLFree (serialized);
  } else {
    gst_caps_unref (caps);
    return GST_FLOW_NOT_NEGOTIATED;
  }
  gst_caps_unref (caps);

  out_buffer = gst_buffer_new_allocate (NULL, payload_size, NULL);
  if (out_buffer == NULL
      || !gst_geo_query_src_serialize_geometry (self, out_buffer, media_type)) {
    if (out_buffer != NULL) {
      gst_buffer_unref (out_buffer);
    }
    GST_ELEMENT_ERROR (
        self, RESOURCE, WRITE,
      ("Failed to serialize the query geometry"),
      ("media-type=%s", media_type));
    return GST_FLOW_ERROR;
  }

  if (self->framerate_num > 0) {
    duration = gst_util_uint64_scale (
        GST_SECOND, self->framerate_den, self->framerate_num);
    GST_BUFFER_PTS (out_buffer) = self->frame_index * duration;
    GST_BUFFER_DURATION (out_buffer) = duration;
  }

  self->frame_index++;
  *buffer = out_buffer;
  return GST_FLOW_OK;
}

static void
gst_geo_query_src_finalize (GObject *object)
{
  GstGeoQuerySrc *self = GST_GEO_QUERY_SRC (object);

  g_free (self->geometry_text);
  g_free (self->crs);
  G_OBJECT_CLASS (gst_geo_query_src_parent_class)->finalize (object);
}

static void
gst_geo_query_src_set_property (
    GObject *object,
    guint property_id,
    const GValue *value,
    GParamSpec *pspec)
{
  GstGeoQuerySrc *self = GST_GEO_QUERY_SRC (object);

  switch (property_id) {
    case PROP_GEOMETRY:
      g_free (self->geometry_text);
      self->geometry_text = g_value_dup_string (value);
      break;
    case PROP_CRS:
      g_free (self->crs);
      self->crs = g_value_dup_string (value);
      break;
    case PROP_FRAMERATE: {
      const gint numerator = gst_value_get_fraction_numerator (value);
      const gint denominator = gst_value_get_fraction_denominator (value);
      if (numerator < 0 || denominator <= 0) {
        GST_WARNING_OBJECT (self, "Ignoring invalid framerate fraction");
        break;
      }
      self->framerate_num = numerator;
      self->framerate_den = denominator;
      break;
    }
    case PROP_IS_LIVE:
      self->is_live = g_value_get_boolean (value);
      gst_base_src_set_live (GST_BASE_SRC (self), self->is_live);
      gst_base_src_set_do_timestamp (GST_BASE_SRC (self), self->is_live);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, property_id, pspec);
      break;
  }
}

static void
gst_geo_query_src_get_property (
    GObject *object,
    guint property_id,
    GValue *value,
    GParamSpec *pspec)
{
  GstGeoQuerySrc *self = GST_GEO_QUERY_SRC (object);

  switch (property_id) {
    case PROP_GEOMETRY:
      g_value_set_string (value, self->geometry_text);
      break;
    case PROP_CRS:
      g_value_set_string (value, self->crs);
      break;
    case PROP_FRAMERATE:
      gst_value_set_fraction (value, self->framerate_num, self->framerate_den);
      break;
    case PROP_IS_LIVE:
      g_value_set_boolean (value, self->is_live);
      break;
    default:
      G_OBJECT_WARN_INVALID_PROPERTY_ID (object, property_id, pspec);
      break;
  }
}

static void
gst_geo_query_src_class_init (GstGeoQuerySrcClass *klass)
{
  GObjectClass *object_class = G_OBJECT_CLASS (klass);
  GstElementClass *element_class = GST_ELEMENT_CLASS (klass);
  GstBaseSrcClass *base_src_class = GST_BASE_SRC_CLASS (klass);

  object_class->finalize = gst_geo_query_src_finalize;
  object_class->set_property = gst_geo_query_src_set_property;
  object_class->get_property = gst_geo_query_src_get_property;

  g_object_class_install_property (
      object_class,
      PROP_GEOMETRY,
      g_param_spec_string (
          "geometry",
          "Geometry",
          "Query geometry as WKT, GeoJSON Geometry, or GML",
          NULL,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
  g_object_class_install_property (
      object_class,
      PROP_CRS,
      g_param_spec_string (
          "crs",
          "CRS",
          "Coordinate reference system attached to the geometry caps",
          "EPSG:4326",
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
  g_object_class_install_property (
      object_class,
      PROP_FRAMERATE,
      gst_param_spec_fraction (
          "framerate",
          "Framerate",
          "0/1 emits once and then EOS; a positive rate repeats the geometry",
          0, 1, 120, 1, 0, 1,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));
  g_object_class_install_property (
      object_class,
      PROP_IS_LIVE,
      g_param_spec_boolean (
          "is-live",
          "Is live",
          "Timestamp buffers against the pipeline clock",
          FALSE,
          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY));

  gst_element_class_add_static_pad_template (element_class, &src_template);
  gst_element_class_set_static_metadata (
      element_class,
      "Geometry query source",
      "Source/Geospatial",
      "Emits a constant geometry as WKB, GeoJSON, or GML",
      "GeoStream contributors");

  base_src_class->get_caps = gst_geo_query_src_get_caps;
  base_src_class->start = gst_geo_query_src_start;
  base_src_class->stop = gst_geo_query_src_stop;
  base_src_class->create = gst_geo_query_src_create;
}

static void
gst_geo_query_src_init (GstGeoQuerySrc *self)
{
  self->crs = g_strdup ("EPSG:4326");
  self->framerate_num = 0;
  self->framerate_den = 1;
  self->is_live = FALSE;
  gst_base_src_set_format (GST_BASE_SRC (self), GST_FORMAT_TIME);
}