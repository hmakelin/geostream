#include "gstgeoquerysrc.h"
#include "gstgeorasterquery.h"
#include "gstmav2geo.h"
#include "gstgeocamerafootprint.h"
#include "gstgeowarp.h"
#include "gstgeo2mav.h"
#include "gstgeorastersample.h"
#include "gstgeoconvert.h"
#include "gstgeoreference.h"

#ifndef PACKAGE
#define PACKAGE "geostream"
#endif

static gboolean
plugin_init (GstPlugin *plugin)
{
  return GST_ELEMENT_REGISTER (geoquerysrc, plugin)
      && GST_ELEMENT_REGISTER (georasterquery, plugin)
      && GST_ELEMENT_REGISTER (mav2geo, plugin)
      && GST_ELEMENT_REGISTER (geocamerafootprint, plugin)
      && GST_ELEMENT_REGISTER (geowarp, plugin)
      && GST_ELEMENT_REGISTER (geo2mav, plugin)
      && GST_ELEMENT_REGISTER (georastersample, plugin)
      && GST_ELEMENT_REGISTER (geoconvert, plugin)
      && gst_georeference_register (plugin);
}

GST_PLUGIN_DEFINE (
    GST_VERSION_MAJOR,
    GST_VERSION_MINOR,
    geostream,
    "geostream plugin collection",
    plugin_init,
    GEOSTREAM_VERSION,
    "MIT",
    "gstreamer1.0-geostream",
    "https://example.com/geostream")