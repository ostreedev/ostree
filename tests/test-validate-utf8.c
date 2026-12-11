/*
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

#include <gio/gio.h>
#include <glib.h>
#include <string.h>

#include "libglnx.h"
#include "ostree.h"

/* Test that valid UTF-8 refs are accepted */
static void
test_valid_utf8_refs (void)
{
  g_autoptr (GError) error = NULL;

  /* Valid ASCII ref */
  g_assert_true (ostree_validate_rev ("my-branch", &error));
  g_assert_no_error (error);

  /* Valid ref with numbers */
  g_assert_true (ostree_validate_rev ("branch-123", &error));
  g_assert_no_error (error);

  /* Valid ref with dots and underscores */
  g_assert_true (ostree_validate_rev ("my.branch_name", &error));
  g_assert_no_error (error);

  /* Valid refspec with remote: "remote:branch" is a refspec, not a bare ref.
   * ostree_validate_rev() only validates bare ref names; use
   * ostree_parse_refspec() for the "remote:ref" form. */
  {
    g_autofree char *remote = NULL;
    g_autofree char *ref = NULL;
    g_assert_true (ostree_parse_refspec ("remote:branch", &remote, &ref, &error));
    g_assert_no_error (error);
    g_assert_cmpstr (remote, ==, "remote");
    g_assert_cmpstr (ref, ==, "branch");
  }

  /* Valid ref with slashes */
  g_assert_true (ostree_validate_rev ("path/to/branch", &error));
  g_assert_no_error (error);
}

/* Test that invalid UTF-8 refs are rejected */
static void
test_invalid_utf8_refs (void)
{
  g_autoptr (GError) error = NULL;

  /* Invalid UTF-8: 0xFF is never valid in UTF-8 */
  const char invalid_ff[] = { 'b', 'r', 'a', 'n', 'c', 'h', '\xff', '\0' };
  g_assert_false (ostree_validate_rev (invalid_ff, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  /* Invalid UTF-8: 0xFE is never valid in UTF-8 */
  const char invalid_fe[] = { 'b', 'r', 'a', 'n', 'c', 'h', '\xfe', '\0' };
  g_assert_false (ostree_validate_rev (invalid_fe, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  /* Invalid UTF-8: 0x80 without leading byte */
  const char invalid_80[] = { 'b', 'r', 'a', 'n', 'c', 'h', '\x80', '\0' };
  g_assert_false (ostree_validate_rev (invalid_80, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  /* Invalid UTF-8: truncated multi-byte sequence */
  const char invalid_trunc[] = { 'b', 'r', 'a', 'n', 'c', 'h', '\xc3', '\0' };
  g_assert_false (ostree_validate_rev (invalid_trunc, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  /* Invalid UTF-8: 0x333 as mentioned in issue #2959 */
  const char invalid_333[]
      = { 's', 'o', 'm', 'e', '-', 'b', 'r', 'a', 'n', 'c', 'h', '-',    'n', 'a', 'm',
          'e', '-', 'w', 'i', 't', 'h', '-', 'i', 'n', 'v', 'a', 'l',    'i', 'd', '-',
          'u', 't', 'f', '-', 's', 'y', 'm', 'b', 'o', 'l', '-', '\xdb', '\0' };
  g_assert_false (ostree_validate_rev (invalid_333, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);
}

/* Test that an over-long ref name is rejected.  Refs are stored as file paths
 * and ostree assembles those paths on the stack, so the length has to be bounded
 * before the name is used.
 */
static void
test_ref_length_limit (void)
{
  g_autoptr (GError) error = NULL;

  /* Single-character fragments, so this matches the ref regexp at any length and
   * only the length check can reject it. */
  g_autoptr (GString) long_ref = g_string_new ("a");
  while (long_ref->len < 64 * 1024)
    g_string_append (long_ref, "/a");

  g_assert_false (ostree_validate_rev (long_ref->str, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  g_autofree char *long_refspec = g_strconcat ("remote:", long_ref->str, NULL);
  g_assert_false (ostree_parse_refspec (long_refspec, NULL, NULL, &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  /* A ref of ordinary length is unaffected */
  g_autoptr (GString) short_ref = g_string_new ("a");
  while (short_ref->len < 200)
    g_string_append (short_ref, "/a");

  g_assert_true (ostree_validate_rev (short_ref->str, &error));
  g_assert_no_error (error);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/validate/valid-utf8-refs", test_valid_utf8_refs);
  g_test_add_func ("/validate/invalid-utf8-refs", test_invalid_utf8_refs);
  g_test_add_func ("/validate/ref-length-limit", test_ref_length_limit);
  return g_test_run ();
}
