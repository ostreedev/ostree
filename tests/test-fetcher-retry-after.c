/* -*- c-file-style: "gnu" -*-
 * SPDX-License-Identifier: LGPL-2.0+
 */

#include "config.h"

#include <locale.h>
#include <stdint.h>

#include "ostree-fetcher-util.h"

typedef enum
{
  OK,
  UNAVAILABLE,
  OVERSIZED,
  TRUNCATED,
  REDIRECT,
} Response;

typedef struct
{
  const char *path;
  Response response;
  const char *retry_after;
  gboolean wait_for_release;
} Exchange;

typedef struct
{
  GSocketListener *listener;
  GCancellable *stop;
  GThread *thread;
  uint16_t port;
  OstreeFetcher *fetcher;
  const Exchange *next;
  GCancellable *cancel_before_response;
  GCancellable *cancel_after_response;
  GAsyncQueue *release;
} Fixture;

static void
write_response (GIOStream *connection, const Exchange *exchange)
{
  g_autoptr (GString) headers = g_string_new (NULL);
  const char *status = "503 Service Unavailable";
  const char *body = "";
  switch (exchange->response)
    {
    case OK:
      status = "200 OK";
      body = "ok";
      break;
    case REDIRECT:
      status = "302 Found";
      g_string_append (headers, "Location: /target\r\n");
      break;
    case TRUNCATED:
      body = "short";
      g_string_append (headers,
                       "ETag: \"unavailable\"\r\nLast-Modified: Sun, 06 Nov 1994 08:49:37 GMT\r\n");
      break;
    case UNAVAILABLE:
      break;
    case OVERSIZED:
      body = "service unavailable";
      break;
    }

  if (exchange->retry_after)
    {
      const char *value = exchange->retry_after;
      g_autofree char *date = NULL;
      if (*value == '%')
        {
          g_autoptr (GDateTime) now = g_date_time_new_now_utc ();
          g_autoptr (GDateTime) then = g_date_time_add_seconds (now, 2);
          date = g_date_time_format (then, value);
          value = date;
        }
      g_string_append_printf (headers, "rEtRy-AfTeR: %s\r\n", value);
    }

  size_t length = exchange->response == TRUNCATED ? 100 : strlen (body);
  g_autofree char *response
      = g_strdup_printf ("HTTP/1.1 %s\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
                         status, headers->str, length, body);
  g_autoptr (GError) error = NULL;
  gboolean success = g_output_stream_write_all (g_io_stream_get_output_stream (connection),
                                                response, strlen (response), NULL, NULL, &error);
  g_assert_no_error (error);
  g_assert_true (success);
  success = g_io_stream_close (connection, NULL, &error);
  g_assert_no_error (error);
  g_assert_true (success);
}

static gpointer
serve (gpointer user_data)
{
  Fixture *fixture = user_data;
  while (TRUE)
    {
      g_autoptr (GError) error = NULL;
      g_autoptr (GSocketConnection) connection
          = g_socket_listener_accept (fixture->listener, NULL, fixture->stop, &error);
      if (connection == NULL)
        {
          g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
          return NULL;
        }
      g_autoptr (GDataInputStream) input
          = g_data_input_stream_new (g_io_stream_get_input_stream (G_IO_STREAM (connection)));
      g_autofree char *request = g_data_input_stream_read_line (input, NULL, NULL, &error);
      g_assert_no_error (error);
      g_assert_nonnull (request);
      g_auto (GStrv) fields = g_strsplit (request, " ", 3);
      g_assert_cmpstr (fields[0], ==, "GET");
      g_assert_nonnull (fixture->next->path);
      g_assert_cmpstr (fields[1], ==, fixture->next->path);
      while (TRUE)
        {
          g_autofree char *line = g_data_input_stream_read_line (input, NULL, NULL, &error);
          g_assert_no_error (error);
          g_assert_nonnull (line);
          if (*g_strstrip (line) == '\0')
            break;
        }
      if (fixture->next->wait_for_release)
        {
          g_async_queue_pop (fixture->release);
          g_usleep (G_USEC_PER_SEC);
        }
      if (fixture->cancel_before_response)
        g_cancellable_cancel (fixture->cancel_before_response);
      write_response (G_IO_STREAM (connection), fixture->next++);
      if (fixture->cancel_after_response
          && !g_cancellable_is_cancelled (fixture->cancel_after_response))
        {
          g_usleep (500 * 1000);
          g_cancellable_cancel (fixture->cancel_after_response);
        }
    }
}

static void
fixture_start (Fixture *fixture, const Exchange *script, gboolean retry_all)
{
  g_autoptr (GError) error = NULL;
  fixture->next = script;
  fixture->listener = g_socket_listener_new ();
  fixture->stop = g_cancellable_new ();
  fixture->port = g_socket_listener_add_any_inet_port (fixture->listener, NULL, &error);
  g_assert_no_error (error);
  fixture->fetcher = _ostree_fetcher_new (AT_FDCWD, NULL, OSTREE_FETCHER_FLAGS_DISABLE_HTTP2);
  _ostree_fetcher_set_retry_all (fixture->fetcher, retry_all);
  _ostree_fetcher_set_proxy (fixture->fetcher, "");
  _ostree_fetcher_set_force_anonymous_tmpfiles (fixture->fetcher);
  fixture->thread = g_thread_new ("retry-after-server", serve, fixture);
}

static void
fixture_stop (Fixture *fixture)
{
  g_cancellable_cancel (fixture->stop);
  g_thread_join (fixture->thread);
  g_assert_null (fixture->next->path);
  g_object_unref (fixture->stop);
  g_object_unref (fixture->listener);
  g_object_unref (fixture->fetcher);
}

static OstreeFetcherURI *
fixture_uri (Fixture *fixture, const char *path)
{
  g_autoptr (GError) error = NULL;
  g_autofree char *url = g_strdup_printf ("http://127.0.0.1:%hu%s", fixture->port, path);
  OstreeFetcherURI *uri = _ostree_fetcher_uri_parse (url, &error);
  g_assert_no_error (error);
  return uri;
}

static GPtrArray *
fixture_mirrors (Fixture *fixture)
{
  GPtrArray *mirrors = g_ptr_array_new_with_free_func ((GDestroyNotify)_ostree_fetcher_uri_free);
  g_ptr_array_add (mirrors, fixture_uri (fixture, "/slow"));
  g_ptr_array_add (mirrors, fixture_uri (fixture, "/fast"));
  return mirrors;
}

static void
assert_blocked (Fixture *fixture, OstreeFetcherURI *uri, unsigned retries)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GBytes) contents = NULL;
  gboolean success = _ostree_fetcher_request_uri_to_membuf (
      fixture->fetcher, uri, 0, NULL, 0, retries, &contents, NULL, NULL, NULL, 1024, NULL, &error);
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_FAILED);
  g_assert_false (success);
}

static void
assert_reusable_after_cancel (Fixture *fixture)
{
  g_autoptr (OstreeFetcherURI) uri = fixture_uri (fixture, "/fast");
  g_autoptr (GBytes) contents = NULL;
  g_autoptr (GError) error = NULL;
  gboolean success = _ostree_fetcher_request_uri_to_membuf (
      fixture->fetcher, uri, 0, NULL, 0, 0, &contents, NULL, NULL, NULL, 1024, NULL, &error);
  g_assert_no_error (error);
  g_assert_true (success);
}

typedef enum
{
  SUCCESS,
  BLOCKED,
  DISABLED,
  EXHAUSTED,
  CANCELLED,
} Outcome;

typedef struct
{
  const char *name;
  Exchange script[6];
  unsigned retries;
  Outcome outcome;
  unsigned min_seconds;
  unsigned max_seconds;
  gboolean mirrors;
} RetryCase;

#define SLOW(delay) \
  { \
    "/slow", UNAVAILABLE, delay \
  }
#define FAST(delay) \
  { \
    "/fast", UNAVAILABLE, delay \
  }
#define SLOW_OK \
  { \
    "/slow", OK \
  }
#define FAST_OK \
  { \
    "/fast", OK \
  }

static const RetryCase retry_cases[] = {
  { "seconds", { SLOW ("1"), SLOW_OK }, 2, SUCCESS, 1 },
  { "date", { SLOW ("%a, %d %b %Y %H:%M:%S GMT"), SLOW_OK }, 2, SUCCESS, 1 },
  { "date-rfc850", { SLOW ("%A, %d-%b-%y %H:%M:%S GMT"), SLOW_OK }, 2, SUCCESS, 1 },
  { "date-asctime", { SLOW ("%a %b %d %H:%M:%S %Y"), SLOW_OK }, 2, SUCCESS, 1 },
  { "invalid", { SLOW ("invalid"), SLOW_OK }, 2 },
  { "non-http-date", { SLOW ("01 Jan 2099"), SLOW_OK }, 2 },
  { "past", { SLOW ("Sun, 06 Nov 1994 08:49:37 GMT"), SLOW_OK }, 2 },
  { "zero", { SLOW ("0"), SLOW_OK }, 2 },
  { "long", { SLOW ("61") }, 2, BLOCKED, .max_seconds = 10 },
  { "overflow", { SLOW ("99999999999999999999999999999999") }, 2, BLOCKED, .max_seconds = 10 },
  { "disabled", { SLOW ("30") }, 2, DISABLED, .max_seconds = 10 },
  { "exhausted", { SLOW ("30") }, 0, EXHAUSTED, .max_seconds = 10 },
  { "always", { SLOW ("1"), SLOW ("1"), SLOW ("1") }, 2, EXHAUSTED, 2 },
  { "cancel", { SLOW ("60"), FAST_OK }, 2, CANCELLED, .max_seconds = 10 },
  { "redirect",
    { { "/slow", REDIRECT, "60" },
      { "/target", UNAVAILABLE },
      { "/slow", REDIRECT, "60" },
      { "/target", OK } },
    2,
    SUCCESS,
    .max_seconds = 10 },
  { "redirect-target",
    { { "/slow", REDIRECT }, { "/target", UNAVAILABLE, "1" }, SLOW_OK },
    2,
    SUCCESS,
    1 },
  { "mirrors", { SLOW ("61"), FAST ("0"), FAST_OK }, 2, .mirrors = TRUE },
  { "truncated", { { "/slow", TRUNCATED, "1" }, SLOW_OK }, 2, SUCCESS, 1 },
  { "truncated-long", { { "/slow", TRUNCATED, "61" } }, 2, BLOCKED, .max_seconds = 10 },
  { "reverse-normal", { SLOW ("1"), FAST ("120"), SLOW_OK }, 2, SUCCESS, 1, .mirrors = TRUE },
  { "reverse-truncated",
    { SLOW ("1"), { "/fast", TRUNCATED, "61" }, SLOW_OK },
    2,
    SUCCESS,
    1,
    .mirrors = TRUE },
  { "reverse-cached",
    { SLOW ("1"), FAST ("120"), SLOW ("1"), SLOW_OK },
    2,
    SUCCESS,
    2,
    .mirrors = TRUE },
};

static void
test_retry_after (gconstpointer user_data)
{
  const RetryCase *test = user_data;
  g_autoptr (GCancellable) cancel = test->outcome == CANCELLED ? g_cancellable_new () : NULL;
  Fixture fixture = { .cancel_after_response = cancel };
  fixture_start (&fixture, test->script, test->outcome != DISABLED);
  g_autoptr (GPtrArray) mirrors = fixture_mirrors (&fixture);
  OstreeFetcherURI *uri = mirrors->pdata[0];
  g_autoptr (GBytes) contents = NULL;
  g_autoptr (GError) error = NULL;
  int64_t start = g_get_monotonic_time ();
  gboolean success;
  if (test->mirrors)
    success = _ostree_fetcher_mirrored_request_to_membuf (fixture.fetcher, mirrors, NULL, 0, NULL,
                                                          0, test->retries, &contents, NULL, NULL,
                                                          NULL, 1024, cancel, &error);
  else
    success
        = _ostree_fetcher_request_uri_to_membuf (fixture.fetcher, uri, 0, NULL, 0, test->retries,
                                                 &contents, NULL, NULL, NULL, 1024, cancel, &error);
  int64_t elapsed = g_get_monotonic_time () - start;

  switch (test->outcome)
    {
    case SUCCESS:
      g_assert_no_error (error);
      g_assert_cmpmem (g_bytes_get_data (contents, NULL), g_bytes_get_size (contents), "ok", 2);
      break;
    case BLOCKED:
      g_assert_error (error, G_IO_ERROR, G_IO_ERROR_FAILED);
      assert_blocked (&fixture, uri, 2);
      break;
    case DISABLED:
      g_assert_error (error, G_IO_ERROR, G_IO_ERROR_FAILED);
      break;
    case EXHAUSTED:
      g_assert_error (error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT);
      break;
    case CANCELLED:
      g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
      assert_reusable_after_cancel (&fixture);
      break;
    }
  g_assert_cmpint (success, ==, test->outcome == SUCCESS);
  g_assert_cmpint (elapsed, >=, test->min_seconds * G_USEC_PER_SEC);
  if (test->max_seconds)
    g_assert_cmpint (elapsed, <, test->max_seconds * G_USEC_PER_SEC);
  fixture_stop (&fixture);
}

typedef struct
{
  gboolean tmpfile;
  int64_t finished;
} Completion;

static void
on_complete (GObject *object, GAsyncResult *result, gpointer user_data)
{
  Completion *completion = user_data;
  g_autoptr (GError) error = NULL;
  g_autofree char *etag = NULL;
  guint64 last_modified = 0;
  if (completion->tmpfile)
    {
      g_auto (GLnxTmpfile) tmpfile = { 0 };
      gboolean success = _ostree_fetcher_request_to_tmpfile_finish (
          OSTREE_FETCHER (object), result, &tmpfile, NULL, &etag, &last_modified, &error);
      g_assert_no_error (error);
      g_assert_true (success);
      char buf[2];
      g_assert_cmpint (read (tmpfile.fd, buf, sizeof (buf)), ==, sizeof (buf));
      g_assert_cmpmem (buf, sizeof (buf), "ok", 2);
    }
  else
    {
      g_autoptr (GBytes) bytes = NULL;
      gboolean success = _ostree_fetcher_request_to_membuf_finish (
          OSTREE_FETCHER (object), result, &bytes, NULL, &etag, &last_modified, &error);
      g_assert_no_error (error);
      g_assert_true (success);
      g_assert_cmpmem (g_bytes_get_data (bytes, NULL), g_bytes_get_size (bytes), "ok", 2);
    }
  g_assert_null (etag);
  g_assert_cmpuint (last_modified, ==, 0);
  completion->finished = g_get_monotonic_time ();
}

static void
start_request (Fixture *fixture, GPtrArray *mirrors, const char *filename, guint64 max_size,
               Completion *completion)
{
  if (completion->tmpfile)
    _ostree_fetcher_request_to_tmpfile (fixture->fetcher, mirrors, filename, 0, NULL, 0, max_size,
                                        G_PRIORITY_DEFAULT, NULL, on_complete, completion);
  else
    _ostree_fetcher_request_to_membuf (fixture->fetcher, mirrors, filename, 0, NULL, 0, max_size,
                                       G_PRIORITY_DEFAULT, NULL, on_complete, completion);
}

typedef struct
{
  const char *name;
  const char *delay;
  Response response;
  gboolean blocked;
  gboolean tmpfile;
} MirrorCase;

static const MirrorCase mirror_cases[] = {
  { "truncated-mirrors-membuf", "61", TRUNCATED, .blocked = TRUE },
  { "truncated-mirrors-tmpfile", "61", TRUNCATED, .blocked = TRUE, .tmpfile = TRUE },
  { "truncated-mirrors-short-membuf", "1", TRUNCATED },
  { "truncated-mirrors-short-tmpfile", "1", TRUNCATED, .tmpfile = TRUE },
  { "oversized-mirrors-membuf", "61", OVERSIZED, .blocked = TRUE },
  { "oversized-mirrors-tmpfile", "61", OVERSIZED, .blocked = TRUE, .tmpfile = TRUE },
};

static void
test_error_body_mirrors (gconstpointer user_data)
{
  const MirrorCase *test = user_data;
  const Exchange script[] = { { "/slow", test->response, test->delay }, FAST_OK, { 0 } };
  Fixture fixture = { 0 };
  fixture_start (&fixture, script, TRUE);
  g_autoptr (GPtrArray) mirrors = fixture_mirrors (&fixture);
  Completion completion = { .tmpfile = test->tmpfile };
  start_request (&fixture, mirrors, NULL, test->response == OVERSIZED ? 2 : 1024, &completion);
  while (!completion.finished)
    g_main_context_iteration (NULL, TRUE);
  if (test->blocked)
    assert_blocked (&fixture, mirrors->pdata[0], 0);
  fixture_stop (&fixture);
}

static void
test_concurrent (gconstpointer user_data)
{
  const Exchange script[] = { SLOW ("1"), FAST_OK, SLOW_OK, { 0 } };
  Fixture fixture = { 0 };
  fixture_start (&fixture, script, TRUE);
  g_autoptr (GPtrArray) mirrors
      = g_ptr_array_new_with_free_func ((GDestroyNotify)_ostree_fetcher_uri_free);
  g_ptr_array_add (mirrors, fixture_uri (&fixture, "/"));
  g_autoptr (GError) error = NULL;
  g_autoptr (GBytes) contents = NULL;
  int64_t start = g_get_monotonic_time ();
  gboolean success = _ostree_fetcher_mirrored_request_to_membuf (fixture.fetcher, mirrors, "slow",
                                                                 0, NULL, 0, 0, &contents, NULL,
                                                                 NULL, NULL, 1024, NULL, &error);
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT);
  g_assert_false (success);

  Completion slow = { .tmpfile = GPOINTER_TO_INT (user_data) };
  Completion fast = { 0 };
  start_request (&fixture, mirrors, "slow", 1024, &slow);
  start_request (&fixture, mirrors, "fast", 1024, &fast);
  while (!slow.finished || !fast.finished)
    g_main_context_iteration (NULL, TRUE);
  g_assert_cmpint (fast.finished, <, slow.finished);
  g_assert_cmpint (slow.finished - start, >=, G_USEC_PER_SEC);
  fixture_stop (&fixture);
}

static void
on_unavailable (GObject *object, GAsyncResult *result, gpointer user_data)
{
  unsigned *responses = user_data;
  g_autoptr (GBytes) bytes = NULL;
  g_autoptr (GError) error = NULL;
  gboolean success = _ostree_fetcher_request_to_membuf_finish (OSTREE_FETCHER (object), result,
                                                               &bytes, NULL, NULL, NULL, &error);
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT);
  g_assert_false (success);
  (*responses)++;
}

static void
test_cancel_in_flight (void)
{
  const Exchange script[] = { SLOW ("120"), { 0 } };
  g_autoptr (GCancellable) cancel = g_cancellable_new ();
  Fixture fixture = { .cancel_before_response = cancel };
  fixture_start (&fixture, script, TRUE);
  g_autoptr (OstreeFetcherURI) uri = fixture_uri (&fixture, "/slow");
  g_autoptr (GBytes) bytes = NULL;
  g_autoptr (GError) error = NULL;
  gboolean success = _ostree_fetcher_request_uri_to_membuf (
      fixture.fetcher, uri, 0, NULL, 0, 0, &bytes, NULL, NULL, NULL, 1024, cancel, &error);
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
  g_assert_false (success);
  assert_blocked (&fixture, uri, 0);
  fixture_stop (&fixture);
}

static void
test_extended_deadline (void)
{
  if (!g_test_subprocess ())
    {
      g_test_trap_subprocess (NULL, 10 * G_USEC_PER_SEC, 0);
      g_test_trap_assert_passed ();
      return;
    }

  const Exchange script[] = { SLOW ("2"), { "/slow", UNAVAILABLE, "60", TRUE }, FAST_OK, { 0 } };
  g_autoptr (GAsyncQueue) release = g_async_queue_new ();
  Fixture fixture = { .release = release };
  fixture_start (&fixture, script, TRUE);
  g_autoptr (GPtrArray) mirrors = fixture_mirrors (&fixture);
  g_autoptr (GPtrArray) slow = g_ptr_array_new ();
  g_ptr_array_add (slow, mirrors->pdata[0]);
  unsigned responses = 0;
  int64_t start = g_get_monotonic_time ();
  for (size_t i = 0; i < 2; i++)
    _ostree_fetcher_request_to_membuf (fixture.fetcher, slow, NULL, 0, NULL, 0, 1024,
                                       G_PRIORITY_DEFAULT, NULL, on_unavailable, &responses);
  while (responses == 0)
    g_main_context_iteration (NULL, TRUE);

  Completion waiting = { 0 };
  start_request (&fixture, mirrors, NULL, 1024, &waiting);
  g_async_queue_push (release, &fixture);
  while (responses < 2 || !waiting.finished)
    g_main_context_iteration (NULL, TRUE);
  g_assert_cmpint (waiting.finished - start, >=, 2 * G_USEC_PER_SEC);
  fixture_stop (&fixture);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  setlocale (LC_TIME, "C");
  for (size_t i = 0; i < G_N_ELEMENTS (retry_cases); i++)
    {
      g_autofree char *name = g_strdup_printf ("/fetcher/retry-after/%s", retry_cases[i].name);
      g_test_add_data_func (name, &retry_cases[i], test_retry_after);
    }
  for (size_t i = 0; i < G_N_ELEMENTS (mirror_cases); i++)
    {
      g_autofree char *name = g_strdup_printf ("/fetcher/retry-after/%s", mirror_cases[i].name);
      g_test_add_data_func (name, &mirror_cases[i], test_error_body_mirrors);
    }
  g_test_add_data_func ("/fetcher/retry-after/concurrent-membuf", GINT_TO_POINTER (FALSE),
                        test_concurrent);
  g_test_add_data_func ("/fetcher/retry-after/concurrent-tmpfile", GINT_TO_POINTER (TRUE),
                        test_concurrent);
  g_test_add_func ("/fetcher/retry-after/extended-deadline", test_extended_deadline);
  g_test_add_func ("/fetcher/retry-after/cancel-in-flight", test_cancel_in_flight);
  return g_test_run ();
}
