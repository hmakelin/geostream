#include "geo2mavframe.h"
#include <gst/gst.h>
#include <math.h>
#include <string.h>

static void
test_frame (void)
{
  guint8 frame[47];
  gsize size;
  guint32 bits;
  gfloat value;
  g_assert_true (geo2mav_external_position_frame (frame, &size, 17, 255, 190,
      42, 1, 24.5, -60.25, 123.5f));
  g_assert_cmpuint (size, ==, 44);
  g_assert_cmpuint (frame[0], ==, 0xfd);
  g_assert_cmpuint (frame[1], ==, 32);
  g_assert_cmpuint (frame[4], ==, 17);
  g_assert_cmpuint (frame[7], ==, 75);
  g_assert_cmpint ((gint32) GST_READ_UINT32_LE (frame + 26), ==, -602500000);
  g_assert_cmpint ((gint32) GST_READ_UINT32_LE (frame + 30), ==, 245000000);
  g_assert_cmpuint (GST_READ_UINT16_LE (frame + 38), ==, 43003);
  g_assert_cmpuint (frame[40], ==, 42);
  g_assert_cmpuint (frame[41], ==, 1);
  bits = GST_READ_UINT32_LE (frame + 18);
  memcpy (&value, &bits, sizeof (value));
  g_assert_true (isnan (value));
  bits = GST_READ_UINT32_LE (frame + 34);
  memcpy (&value, &bits, sizeof (value));
  g_assert_true (isnan (value));
  g_assert_false (geo2mav_external_position_frame (frame, &size, 0, 255, 190,
      0, 1, 24, 60, 0));
  g_assert_false (geo2mav_external_position_frame (frame, &size, 0, 255, 190,
      1, 1, 181, 60, 0));
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/geo2mav/frame", test_frame);
  return g_test_run ();
}