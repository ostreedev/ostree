/*
 * Copyright © 2020 Endless OS Foundation LLC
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
 *
 * Authors:
 *  - Philip Withnall <pwithnall@endlessos.org>
 */

#include "config.h"

#include <glib.h>
#include <string.h>

#include "ostree-date-utils-private.h"

/* @buf must already be known to be long enough */
static gboolean
parse_uint (const char *buf, guint n_digits, guint min, guint max, guint *out)
{
  guint number = 0;
  for (size_t i = 0; i < n_digits; i++)
    {
      if (!g_ascii_isdigit (buf[i]))
        return FALSE;
      number = 10 * number + (buf[i] - '0');
    }
  if (number < min || number > max)
    return FALSE;
  *out = number;
  return TRUE;
}

/* Locale-independent parsing for RFC 2616 date/times.
 *
 * Reference: https://tools.ietf.org/html/rfc2616#section-3.3.1
 *
 * Syntax:
 *    <day-name>, <day> <month> <year> <hour>:<minute>:<second> GMT
 *
 * Note that this only accepts the full-year and GMT formats specified by
 * RFC 1123. It doesn’t accept RFC 850 or asctime formats.
 *
 * Example:
 *    Wed, 21 Oct 2015 07:28:00 GMT
 */
static GDateTime *
parse_imf_fixdate (const char *buf, size_t len, gboolean *leap_second)
{
  guint day_int, year_int, hour_int, minute_int, second_int;
  const char *day_names[] = {
    "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun",
  };
  size_t day_name_index;
  const char *month_names[] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
  };
  size_t month_name_index;

  if (len != 29)
    return NULL;

  const char *day_name = buf;
  const char *day = buf + 5;
  const char *month_name = day + 3;
  const char *year = month_name + 4;
  const char *hour = year + 5;
  const char *minute = hour + 3;
  const char *second = minute + 3;
  const char *tz = second + 3;

  for (day_name_index = 0; day_name_index < G_N_ELEMENTS (day_names); day_name_index++)
    {
      if (strncmp (day_names[day_name_index], day_name, 3) == 0)
        break;
    }
  if (day_name_index >= G_N_ELEMENTS (day_names))
    return NULL;
  /* don’t validate whether the day_name matches the rest of the date */
  if (*(day_name + 3) != ',' || *(day_name + 4) != ' ')
    return NULL;
  if (!parse_uint (day, 2, 1, 31, &day_int))
    return NULL;
  if (*(day + 2) != ' ')
    return NULL;
  for (month_name_index = 0; month_name_index < G_N_ELEMENTS (month_names); month_name_index++)
    {
      if (strncmp (month_names[month_name_index], month_name, 3) == 0)
        break;
    }
  if (month_name_index >= G_N_ELEMENTS (month_names))
    return NULL;
  if (*(month_name + 3) != ' ')
    return NULL;
  if (!parse_uint (year, 4, 0, 9999, &year_int))
    return NULL;
  if (*(year + 4) != ' ')
    return NULL;
  if (!parse_uint (hour, 2, 0, 23, &hour_int))
    return NULL;
  if (*(hour + 2) != ':')
    return NULL;
  if (!parse_uint (minute, 2, 0, 59, &minute_int))
    return NULL;
  if (*(minute + 2) != ':')
    return NULL;
  if (!parse_uint (second, 2, 0, 60, &second_int)) /* allow leap seconds */
    return NULL;
  if (*(second + 2) != ' ')
    return NULL;
  if (strncmp (tz, "GMT", 3) != 0)
    return NULL;

  /* GDateTime cannot represent a positive leap second. */
  if (leap_second != NULL)
    {
      *leap_second = second_int == 60;
      second_int = MIN (second_int, 59);
    }
  return g_date_time_new_utc (year_int, month_name_index + 1, day_int, hour_int, minute_int,
                              second_int);
}

GDateTime *
_ostree_parse_rfc2616_date_time (const char *buf, size_t len)
{
  return parse_imf_fixdate (buf, len, NULL);
}

/* RFC 9110 section 5.6.7: IMF-fixdate, rfc850-date and asctime-date. */
static GDateTime *
parse_http_date (const char *buf, size_t len, gboolean *leap_second)
{
  if (len > 3 && buf[3] == ',')
    return parse_imf_fixdate (buf, len, leap_second);

  char normalized[sizeof "Sun, 06 Nov 1994 08:49:37 GMT"];
  if (len == 24) /* Sun Nov  6 08:49:37 1994 */
    {
      if (buf[3] != ' ' || buf[7] != ' ' || buf[10] != ' ' || buf[19] != ' ')
        return NULL;
      if (g_snprintf (normalized, sizeof normalized, "%.3s, %c%c %.3s %.4s %.8s GMT", buf,
                      buf[8] == ' ' ? '0' : buf[8], buf[9], buf + 4, buf + 20, buf + 11)
          != sizeof normalized - 1)
        return NULL;
      return parse_imf_fixdate (normalized, sizeof normalized - 1, leap_second);
    }

  /* Sunday, 06-Nov-94 08:49:37 GMT */
  static const char *const weekdays[] = {
    "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday",
  };
  if (len <= 24)
    return NULL;
  size_t weekday_len = len - 24;
  size_t i;
  for (i = 0; i < G_N_ELEMENTS (weekdays); i++)
    if (strlen (weekdays[i]) == weekday_len && memcmp (buf, weekdays[i], weekday_len) == 0)
      break;
  const char *sep = buf + weekday_len;
  if (i == G_N_ELEMENTS (weekdays) || memcmp (sep, ", ", 2) != 0 || sep[4] != '-' || sep[8] != '-'
      || sep[11] != ' ' || memcmp (sep + 20, " GMT", 4) != 0)
    return NULL;
  guint year;
  if (!parse_uint (sep + 9, 2, 0, 99, &year))
    return NULL;

  /* Interpret dates more than 50 years in the future as past dates. */
  g_autoptr (GDateTime) now = g_date_time_new_now_utc ();
  g_autoptr (GDateTime) cutoff = g_date_time_add_years (now, 50);
  guint cutoff_year = g_date_time_get_year (cutoff);
  year += cutoff_year / 100 * 100;
  if (year > cutoff_year)
    year -= 100;
  if (g_snprintf (normalized, sizeof normalized, "%.3s, %.2s %.3s %04u %.8s GMT", buf, sep + 2,
                  sep + 5, year, sep + 12)
      != sizeof normalized - 1)
    return NULL;
  g_autoptr (GDateTime) date = parse_imf_fixdate (normalized, sizeof normalized - 1, leap_second);
  if (date != NULL && g_date_time_to_unix (date) + *leap_second > g_date_time_to_unix (cutoff))
    return g_date_time_new_utc (year - 100, g_date_time_get_month (date),
                                g_date_time_get_day_of_month (date), g_date_time_get_hour (date),
                                g_date_time_get_minute (date), g_date_time_get_second (date));
  return g_steal_pointer (&date);
}

gboolean
_ostree_parse_http_date (const char *buf, size_t len, gint64 *unix_seconds)
{
  gboolean leap_second = FALSE;
  g_autoptr (GDateTime) date = parse_http_date (buf, len, &leap_second);
  if (date == NULL)
    return FALSE;
  *unix_seconds = g_date_time_to_unix (date) + leap_second;
  return TRUE;
}
