/*
 * Copyright (C) 2015 Red Hat, Inc.
 *
 * SPDX-License-Identifier: LGPL-2.0+
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library. If not, see <https://www.gnu.org/licenses/>.
 */

#include "config.h"
#include "libglnx.h"
#include "ostree-mutable-tree.h"
#include "ot-tool-util.h"
#include <gio/gio.h>
#include <glib.h>
#include <stdlib.h>
#include <string.h>

/*


gboolean
ot_parse_boolean (const char  *value,
                  gboolean    *out_parsed,
                  GError     **error);
gboolean
ot_parse_keyvalue (const char  *keyvalue,
                   char       **out_key,
                   char       **out_value,
                   GError     **error);
*/
static void
test_ot_parse_boolean (void)
{
  g_autoptr (GError) error = NULL;
  gboolean out = FALSE;
  g_assert_true (ot_parse_boolean ("yes", &out, &error));
  g_assert_true (out);

  out = FALSE;
  g_assert_true (ot_parse_boolean ("1", &out, &error));
  g_assert_true (out);

  out = FALSE;
  g_assert_true (ot_parse_boolean ("true", &out, &error));
  g_assert_true (out);

  g_assert_true (ot_parse_boolean ("false", &out, &error));
  g_assert_false (out);

  out = TRUE;
  g_assert_true (ot_parse_boolean ("no", &out, &error));
  g_assert_false (out);

  out = TRUE;
  g_assert_true (ot_parse_boolean ("0", &out, &error));
  g_assert_false (out);

  out = TRUE;
  g_assert_true (ot_parse_boolean ("none", &out, &error));
  g_assert_false (out);
  g_clear_error (&error);

  g_assert_false (ot_parse_boolean ("FOO", &out, &error));
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_FAILED);
  g_clear_error (&error);
}

static void
test_ot_parse_keyvalue (void)
{
  g_autoptr (GError) error = NULL;
  char *keyvalue[] = { "foo=bar", "a=", "b=1231231" };
  char *key[] = { "foo", "a", "b" };
  char *value[] = { "bar", "", "1231231" };
  guint i;

  for (i = 0; i < G_N_ELEMENTS (keyvalue); i++)
    {
      g_autofree char *out_key = NULL;
      g_autofree char *out_value = NULL;
      g_assert_true (ot_parse_keyvalue (keyvalue[i], &out_key, &out_value, &error));
      g_assert_cmpstr (out_key, ==, key[i]);
      g_assert_cmpstr (out_value, ==, value[i]);
    }

  {
    g_autofree char *out_key = NULL;
    g_autofree char *out_value = NULL;
    g_assert_false (ot_parse_keyvalue ("blabla", &out_key, &out_value, &error));
    g_assert_error (error, G_IO_ERROR, G_IO_ERROR_FAILED);
    g_clear_error (&error);
  }
}

static void
test_ot_escape_control (void)
{
  const struct
  {
    const char *str;
    const char *exceptions;
    const char *expected;
  } tests[] = {
    { NULL, NULL, NULL },
    { "", NULL, "" },
    { "a \\x1b \"b\" 'c' %s", NULL, "a \\x1b \"b\" 'c' %s" },
    { "\xc3\xa9 \xe4\xb8\xad \xd8\xb9 \xf0\x9f\x98\x80", NULL,
      "\xc3\xa9 \xe4\xb8\xad \xd8\xb9 \xf0\x9f\x98\x80" },
    { "\x01\x1b[2K\x1f ~\x7f", NULL, "\\x01\\x1b[2K\\x1f ~\\x7f" },
    { "a\tb\r\n", NULL, "a\\x09b\\x0d\\x0a" },
    { "a\tb\r\n", "\t", "a\tb\\x0d\\x0a" },
    /* C1 control characters: U+0080, U+009B (CSI), U+009F; U+00A0 isn't one */
    { "\xc2\x80\xc2\x9b\xc2\x9f\xc2\xa0", "\t", "\\xc2\\x80\\xc2\\x9b\\xc2\\x9f\xc2\xa0" },
    /* Invalid, then truncated UTF-8 */
    { "\x9b"
      "2K\xe4\xb8",
      "\t", "\\x9b2K\\xe4\\xb8" },
  };

  for (guint i = 0; i < G_N_ELEMENTS (tests); i++)
    {
      g_autofree char *escaped = ot_escape_control (tests[i].str, tests[i].exceptions);
      g_assert_cmpstr (escaped, ==, tests[i].expected);
    }
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/ot-tool-util/parse-boolean", test_ot_parse_boolean);
  g_test_add_func ("/ot-tool-util/parse-keyvalue", test_ot_parse_keyvalue);
  g_test_add_func ("/ot-tool-util/escape-control", test_ot_escape_control);
  return g_test_run ();
}
