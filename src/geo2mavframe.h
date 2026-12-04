#pragma once

#include <glib.h>

G_BEGIN_DECLS

gboolean geo2mav_external_position_frame (guint8 *frame, gsize *size,
    guint8 sequence, guint8 system_id, guint8 component_id,
    guint8 target_system, guint8 target_component,
    gdouble longitude, gdouble latitude, gfloat transmission_time);

gboolean geo2mav_external_position_frame_with_delay (guint8 *frame, gsize *size,
    guint8 sequence, guint8 system_id, guint8 component_id,
    guint8 target_system, guint8 target_component,
    gdouble longitude, gdouble latitude, gfloat transmission_time, gfloat processing_time);

G_END_DECLS