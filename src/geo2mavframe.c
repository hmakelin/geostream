#include "geo2mavframe.h"

#include <gst/gst.h>
#include <math.h>
#include <string.h>

static guint16
crc_accumulate (guint16 crc, guint8 value)
{
  guint8 temp = value ^ (crc & 0xff);
  temp ^= temp << 4;
  return (crc >> 8) ^ ((guint16) temp << 8) ^ ((guint16) temp << 3)
      ^ ((guint16) temp >> 4);
}

static void
write_float (guint8 *dest, gfloat value)
{
  guint32 bits;
  memcpy (&bits, &value, sizeof (bits));
  GST_WRITE_UINT32_LE (dest, bits);
}

gboolean
geo2mav_external_position_frame (guint8 *frame, gsize *size,
    guint8 sequence, guint8 system_id, guint8 component_id,
    guint8 target_system, guint8 target_component,
    gdouble longitude, gdouble latitude, gfloat transmission_time)
{
  return geo2mav_external_position_frame_with_delay (frame, size, sequence,
      system_id, component_id, target_system, target_component, longitude,
      latitude, transmission_time, 0);
}

gboolean
geo2mav_external_position_frame_with_delay (guint8 *frame, gsize *size,
    guint8 sequence, guint8 system_id, guint8 component_id,
    guint8 target_system, guint8 target_component,
    gdouble longitude, gdouble latitude, gfloat transmission_time, gfloat processing_time)
{
  guint8 payload[35] = { 0 };
  guint payload_size = sizeof (payload);
  guint16 crc = 0xffff;
  guint index;

  if (!isfinite (longitude) || longitude < -180 || longitude > 180
      || !isfinite (latitude) || latitude < -90 || latitude > 90
      || !isfinite (transmission_time) || transmission_time < 0
      || !isfinite (processing_time) || processing_time < 0
      || system_id == 0 || component_id == 0 || target_system == 0) return FALSE;
  write_float (payload, transmission_time);
  write_float (payload + 4, processing_time);
  write_float (payload + 8, NAN);
  GST_WRITE_UINT32_LE (payload + 16, (guint32) (gint32) llround (latitude * 1e7));
  GST_WRITE_UINT32_LE (payload + 20, (guint32) (gint32) llround (longitude * 1e7));
  write_float (payload + 24, NAN);
  GST_WRITE_UINT16_LE (payload + 28, 43003);
  payload[30] = target_system;
  payload[31] = target_component;
  while (payload_size > 1 && payload[payload_size - 1] == 0) payload_size--;
  memset (frame, 0, 10);
  frame[0] = 0xfd;
  frame[1] = payload_size;
  frame[4] = sequence;
  frame[5] = system_id;
  frame[6] = component_id;
  frame[7] = 75;
  memcpy (frame + 10, payload, payload_size);
  for (index = 1; index < 10 + payload_size; index++) crc = crc_accumulate (crc, frame[index]);
  crc = crc_accumulate (crc, 158);
  GST_WRITE_UINT16_LE (frame + 10 + payload_size, crc);
  *size = 12 + payload_size;
  return TRUE;
}