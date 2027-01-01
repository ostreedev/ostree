/*
 * Copyright © 2017 Endless Mobile, Inc.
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
 *  - Philip Withnall <withnall@endlessm.com>
 */

#include "config.h"

#include <gio/gio.h>
#include <glib-object.h>
#include <glib.h>
#include <libglnx.h>
#include <linux/fs.h>
#include <locale.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/statvfs.h>

#include "ostree-autocleanups.h"
#include "ostree-repo-private.h"
#include "ostree-repo-static-delta-private.h"
#include "ostree-types.h"

/* Test fixture. Creates a temporary directory. */
typedef struct
{
  GLnxTmpDir tmpdir; /* (owned) */
} Fixture;

static void
setup (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GError) error = NULL;

  (void)glnx_mkdtemp ("test-repo-XXXXXX", 0700, &fixture->tmpdir, &error);
  g_assert_no_error (error);

  g_test_message ("Using temporary directory: %s", fixture->tmpdir.path);
}

/* Common setup for locking tests. Create an archive repo in the tmpdir and
 * set the locking timeout to 0 so lock failures don't block.
 */
static void
lock_setup (Fixture *fixture, gconstpointer test_data)
{
  setup (fixture, test_data);

  g_autoptr (GError) error = NULL;
  g_autoptr (OstreeRepo) repo = ostree_repo_create_at (
      fixture->tmpdir.fd, ".", OSTREE_REPO_MODE_ARCHIVE, NULL, NULL, &error);
  g_assert_no_error (error);

  /* Set the lock timeout to 0 so failures don't block the test */
  g_autoptr (GKeyFile) config = ostree_repo_copy_config (repo);
  g_key_file_set_integer (config, "core", "lock-timeout-secs", 0);
  ostree_repo_write_config (repo, config, &error);
  g_assert_no_error (error);
}

static void
teardown (Fixture *fixture, gconstpointer test_data)
{
  /* Recursively remove the temporary directory. */
  (void)glnx_tmpdir_delete (&fixture->tmpdir, NULL, NULL);
}

/* Test that the hash values for two #OstreeRepo instances pointing at the same
 * repository are equal. We can’t test anything else, since hash collisions are
 * always a possibility. */
static void
test_repo_hash (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (OstreeRepo) repo1 = ostree_repo_create_at (
      fixture->tmpdir.fd, ".", OSTREE_REPO_MODE_ARCHIVE, NULL, NULL, &error);
  g_assert_no_error (error);

  g_autoptr (OstreeRepo) repo2 = ostree_repo_open_at (fixture->tmpdir.fd, ".", NULL, &error);
  g_assert_no_error (error);

  g_assert_cmpuint (ostree_repo_hash (repo1), ==, ostree_repo_hash (repo2));
}

/* Test that trying to hash a closed repo results in an assertion failure. */
static void
test_repo_hash_closed (Fixture *fixture, gconstpointer test_data)
{
  if (g_test_subprocess ())
    {
      g_autoptr (GFile) repo_path = g_file_new_for_path (fixture->tmpdir.path);
      g_autoptr (OstreeRepo) repo = ostree_repo_new (repo_path);

      ostree_repo_hash (repo);

      return;
    }

  g_test_trap_subprocess (NULL, 0, 0);
  g_test_trap_assert_failed ();
  g_test_trap_assert_stderr ("*ERROR*ostree_repo_hash: assertion failed:*");
}

/* Test that various repositories test equal (or not) with each other. */
static void
test_repo_equal (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GError) error = NULL;

  /* Create a few separate repos and some #OstreeRepo objects for them. */
  glnx_ensure_dir (fixture->tmpdir.fd, "repo1", 0755, &error);
  g_assert_no_error (error);
  glnx_ensure_dir (fixture->tmpdir.fd, "repo2", 0755, &error);
  g_assert_no_error (error);

  g_autoptr (OstreeRepo) repo1 = ostree_repo_create_at (
      fixture->tmpdir.fd, "repo1", OSTREE_REPO_MODE_ARCHIVE, NULL, NULL, &error);
  g_assert_no_error (error);

  g_autoptr (OstreeRepo) repo1_alias
      = ostree_repo_open_at (fixture->tmpdir.fd, "repo1", NULL, &error);
  g_assert_no_error (error);

  g_autoptr (OstreeRepo) repo2 = ostree_repo_create_at (
      fixture->tmpdir.fd, "repo2", OSTREE_REPO_MODE_ARCHIVE, NULL, NULL, &error);
  g_assert_no_error (error);

  g_autoptr (GFile) closed_repo_path = g_file_new_for_path (fixture->tmpdir.path);
  g_autoptr (OstreeRepo) closed_repo = ostree_repo_new (closed_repo_path);

  /* Test various equalities. */
  g_assert_true (ostree_repo_equal (repo1, repo1));
  g_assert_true (ostree_repo_equal (repo1_alias, repo1_alias));
  g_assert_true (ostree_repo_equal (repo1, repo1_alias));
  g_assert_true (ostree_repo_equal (repo1_alias, repo1));
  g_assert_true (ostree_repo_equal (repo2, repo2));
  g_assert_false (ostree_repo_equal (repo1, repo2));
  g_assert_false (ostree_repo_equal (repo1_alias, repo2));
  g_assert_false (ostree_repo_equal (repo2, repo1));
  g_assert_false (ostree_repo_equal (repo2, repo1_alias));
  g_assert_false (ostree_repo_equal (repo1, closed_repo));
  g_assert_false (ostree_repo_equal (repo1_alias, closed_repo));
  g_assert_false (ostree_repo_equal (closed_repo, repo1));
  g_assert_false (ostree_repo_equal (closed_repo, repo1_alias));
  g_assert_false (ostree_repo_equal (repo2, closed_repo));
  g_assert_false (ostree_repo_equal (closed_repo, repo2));
  g_assert_false (ostree_repo_equal (closed_repo, closed_repo));
}

static void
test_repo_get_min_free_space (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GKeyFile) config = NULL;
  g_autoptr (GError) error = NULL;
  guint64 bytes = 0;
  typedef struct
  {
    const char *val;
    gboolean should_succeed;
  } min_free_space_value;

  g_autoptr (OstreeRepo) repo = ostree_repo_create_at (
      fixture->tmpdir.fd, ".", OSTREE_REPO_MODE_ARCHIVE, NULL, NULL, &error);
  g_assert_no_error (error);

  min_free_space_value values_to_test[]
      = { { "500MB", TRUE },
          { "0MB", TRUE },
          { "17179869185GB", FALSE }, /* Overflow parameter: bytes > G_MAXUINT64 */
          { NULL, FALSE } };

  config = ostree_repo_copy_config (repo);

  for (guint i = 0; values_to_test[i].val != NULL; i++)
    {
      g_key_file_remove_key (config, "core", "min-free-space-size", NULL);
      g_key_file_set_string (config, "core", "min-free-space-size", values_to_test[i].val);

      ostree_repo_write_config (repo, config, &error);
      g_assert_no_error (error);
      ostree_repo_reload_config (repo, NULL, &error);
      g_assert_no_error (error);

      ostree_repo_get_min_free_space_bytes (repo, &bytes, &error);
      if (values_to_test[i].should_succeed)
        g_assert_no_error (error);
      else
        continue;
    }
}

static void
test_write_regfile_api (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GKeyFile) config = NULL;
  g_autoptr (GError) error = NULL;

  g_autoptr (OstreeRepo) repo = ostree_repo_create_at (
      fixture->tmpdir.fd, ".", OSTREE_REPO_MODE_ARCHIVE, NULL, NULL, &error);
  g_assert_no_error (error);

  g_auto (GVariantBuilder) xattrs_builder;
  g_variant_builder_init (&xattrs_builder, (GVariantType *)"a(ayay)");
  g_variant_builder_add (&xattrs_builder, "(^ay^ay)", "security.selinux",
                         "system_u:object_r:etc_t:s0");
  g_autoptr (GVariant) xattrs = g_variant_ref_sink (g_variant_builder_end (&xattrs_builder));

  // Current contents of /etc/networks in Fedora
  static const char contents[] = "default 0.0.0.0\nloopback 127.0.0.0\nlink-local 169.254.0.0\n";
  // First with no xattrs
  g_autofree char *checksum = ostree_repo_write_regfile_inline (
      repo, NULL, 0, 0, S_IFREG | 0644, NULL, (const guint8 *)contents, sizeof (contents) - 1, NULL,
      &error);
  g_assert_no_error (error);
  g_assert_cmpstr (checksum, ==,
                   "8aaa9dc13a0c5839fe4a277756798c609c53fac6fa2290314ecfef9041065873");
  g_clear_pointer (&checksum, g_free);

  // Invalid checksum
  checksum = ostree_repo_write_regfile_inline (
      repo, "3272139f889f6a7007b3d64adc74be9e2979bf6bbe663d1512e5bd43f4de24a1", 0, 0,
      S_IFREG | 0644, NULL, (const guint8 *)contents, sizeof (contents) - 1, NULL, &error);
  g_assert (checksum == NULL);
  g_assert (error != NULL);
  g_clear_error (&error);

  // Now with xattrs
  g_clear_pointer (&checksum, g_free);
  checksum = ostree_repo_write_regfile_inline (repo, NULL, 0, 0, S_IFREG | 0644, xattrs,
                                               (const guint8 *)contents, sizeof (contents) - 1,
                                               NULL, &error);
  g_assert_no_error (error);
  g_assert_cmpstr (checksum, ==,
                   "4f600d252338f93279c51c964915cb2c26f0d09082164c54890d1a3c78cdeb1e");
  g_clear_pointer (&checksum, g_free);

  // Test symlinks
  g_clear_pointer (&xattrs, g_variant_unref);
  g_variant_builder_init (&xattrs_builder, (GVariantType *)"a(ayay)");
  g_variant_builder_add (&xattrs_builder, "(^ay^ay)", "security.selinux",
                         "system_u:object_r:bin_t:s0");
  xattrs = g_variant_ref_sink (g_variant_builder_end (&xattrs_builder));

  g_clear_pointer (&checksum, g_free);
  checksum = ostree_repo_write_symlink (repo, NULL, 0, 0, xattrs, "bash", NULL, &error);
  g_assert_no_error (error);
  g_assert_cmpstr (checksum, ==,
                   "23a2e97d21d960ac7a4e39a8721b1baff7b213e00e5e5641334f50506012fcff");
}

/* Just a sanity check of the C autolocking API */
static void
test_repo_autolock (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (OstreeRepo) repo = ostree_repo_create_at (
      fixture->tmpdir.fd, ".", OSTREE_REPO_MODE_ARCHIVE, NULL, NULL, &error);
  g_assert_no_error (error);

  {
    g_autoptr (OstreeRepoAutoLock) lock
        = ostree_repo_auto_lock_push (repo, OSTREE_REPO_LOCK_EXCLUSIVE, NULL, &error);
    g_assert_no_error (error);
  }

  g_autoptr (OstreeRepoAutoLock) lock1
      = ostree_repo_auto_lock_push (repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);

  g_autoptr (OstreeRepoAutoLock) lock2
      = ostree_repo_auto_lock_push (repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
}

/* Locking from single thread with a single OstreeRepo */
static void
test_repo_lock_single (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (OstreeRepo) repo = ostree_repo_open_at (fixture->tmpdir.fd, ".", NULL, &error);
  g_assert_no_error (error);

  /* Single thread on a single repo can freely recurse in any state  */
  ostree_repo_lock_push (repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  ostree_repo_lock_push (repo, OSTREE_REPO_LOCK_EXCLUSIVE, NULL, &error);
  g_assert_no_error (error);
  ostree_repo_lock_push (repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  ostree_repo_lock_pop (repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  ostree_repo_lock_pop (repo, OSTREE_REPO_LOCK_EXCLUSIVE, NULL, &error);
  g_assert_no_error (error);
  ostree_repo_lock_pop (repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
}

/* Unlocking without having ever locked */
static void
test_repo_lock_unlock_never_locked (Fixture *fixture, gconstpointer test_data)
{
  if (g_test_subprocess ())
    {
      g_autoptr (GError) error = NULL;
      g_autoptr (OstreeRepo) repo = ostree_repo_open_at (fixture->tmpdir.fd, ".", NULL, &error);
      g_assert_no_error (error);

      ostree_repo_lock_pop (repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);

      return;
    }

  g_test_trap_subprocess (NULL, 0, 0);
  g_test_trap_assert_failed ();
  g_test_trap_assert_stderr ("*ERROR*Cannot pop repo never locked repo lock\n");
}

/* Unlocking after already unlocked */
static void
test_repo_lock_double_unlock (Fixture *fixture, gconstpointer test_data)
{
  if (g_test_subprocess ())
    {
      g_autoptr (GError) error = NULL;
      g_autoptr (OstreeRepo) repo = ostree_repo_open_at (fixture->tmpdir.fd, ".", NULL, &error);
      g_assert_no_error (error);

      ostree_repo_lock_push (repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);
      g_assert_no_error (error);
      ostree_repo_lock_pop (repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);
      g_assert_no_error (error);
      ostree_repo_lock_pop (repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);

      return;
    }

  g_test_trap_subprocess (NULL, 0, 0);
  g_test_trap_assert_failed ();
  g_test_trap_assert_stderr ("*ERROR*Cannot pop already unlocked repo lock\n");
}

/* Unlocking the wrong type */
static void
test_repo_lock_unlock_wrong_type (Fixture *fixture, gconstpointer test_data)
{
  if (g_test_subprocess ())
    {
      g_autoptr (GError) error = NULL;
      g_autoptr (OstreeRepo) repo = ostree_repo_open_at (fixture->tmpdir.fd, ".", NULL, &error);
      g_assert_no_error (error);

      ostree_repo_lock_push (repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);
      g_assert_no_error (error);
      ostree_repo_lock_pop (repo, OSTREE_REPO_LOCK_EXCLUSIVE, NULL, &error);

      return;
    }

  g_test_trap_subprocess (NULL, 0, 0);
  g_test_trap_assert_failed ();
  g_test_trap_assert_stderr (
      "*ERROR*Repo exclusive lock pop requested, but none have been taken\n");
}

/* Locking with single thread and multiple OstreeRepos */
static void
test_repo_lock_multi_repo (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GError) error = NULL;

  /* Open two OstreeRepo instances */
  g_autoptr (OstreeRepo) repo1 = ostree_repo_open_at (fixture->tmpdir.fd, ".", NULL, &error);
  g_assert_no_error (error);
  g_autoptr (OstreeRepo) repo2 = ostree_repo_open_at (fixture->tmpdir.fd, ".", NULL, &error);
  g_assert_no_error (error);

  /* Single thread with multiple OstreeRepo's conflict */
  ostree_repo_lock_push (repo1, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  ostree_repo_lock_push (repo2, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  ostree_repo_lock_push (repo1, OSTREE_REPO_LOCK_EXCLUSIVE, NULL, &error);
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
  g_clear_error (&error);
  ostree_repo_lock_pop (repo1, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  ostree_repo_lock_pop (repo2, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);

  /* Recursive lock should stay exclusive once acquired */
  ostree_repo_lock_push (repo1, OSTREE_REPO_LOCK_EXCLUSIVE, NULL, &error);
  g_assert_no_error (error);
  ostree_repo_lock_push (repo1, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  ostree_repo_lock_push (repo2, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
  g_clear_error (&error);
  ostree_repo_lock_push (repo2, OSTREE_REPO_LOCK_EXCLUSIVE, NULL, &error);
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
  g_clear_error (&error);
  ostree_repo_lock_pop (repo1, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  ostree_repo_lock_pop (repo1, OSTREE_REPO_LOCK_EXCLUSIVE, NULL, &error);
  g_assert_no_error (error);
}

/* Locking from multiple threads with a single OstreeRepo */
typedef struct
{
  OstreeRepo *repo;
  guint step;
} LockThreadData;

static gpointer
lock_thread1 (gpointer thread_data)
{
  LockThreadData *data = thread_data;
  g_autoptr (GError) error = NULL;

  /* Step 0: Take an exclusive lock */
  g_assert_cmpuint (data->step, ==, 0);
  g_test_message ("Thread 1: Push exclusive lock");
  ostree_repo_lock_push (data->repo, OSTREE_REPO_LOCK_EXCLUSIVE, NULL, &error);
  g_assert_no_error (error);
  data->step++;

  /* Step 2: Take a shared lock */
  while (data->step != 2)
    g_thread_yield ();
  g_test_message ("Thread 1: Push shared lock");
  ostree_repo_lock_push (data->repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  data->step++;

  /* Step 4: Pop both locks */
  while (data->step != 4)
    g_thread_yield ();
  g_test_message ("Thread 1: Pop shared lock");
  ostree_repo_lock_pop (data->repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  g_test_message ("Thread 1: Pop exclusive lock");
  ostree_repo_lock_pop (data->repo, OSTREE_REPO_LOCK_EXCLUSIVE, NULL, &error);
  g_assert_no_error (error);
  data->step++;

  return NULL;
}

static gpointer
lock_thread2 (gpointer thread_data)
{
  LockThreadData *data = thread_data;
  g_autoptr (GError) error = NULL;

  /* Step 1: Wait for the other thread to acquire a lock and then take a
   * shared lock.
   */
  while (data->step != 1)
    g_thread_yield ();
  g_test_message ("Thread 2: Push shared lock");
  ostree_repo_lock_push (data->repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  data->step++;

  /* Step 6: Pop lock */
  while (data->step != 6)
    g_thread_yield ();
  g_test_message ("Thread 2: Pop shared lock");
  ostree_repo_lock_pop (data->repo, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  data->step++;

  return NULL;
}

static void
test_repo_lock_multi_thread (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (OstreeRepo) repo1 = ostree_repo_open_at (fixture->tmpdir.fd, ".", NULL, &error);
  g_assert_no_error (error);
  g_autoptr (OstreeRepo) repo2 = ostree_repo_open_at (fixture->tmpdir.fd, ".", NULL, &error);
  g_assert_no_error (error);

  LockThreadData thread_data = { repo1, 0 };
  GThread *thread1 = g_thread_new ("lock-thread-1", lock_thread1, &thread_data);
  GThread *thread2 = g_thread_new ("lock-thread-2", lock_thread2, &thread_data);

  /* Step 3: Try to take a shared lock on repo2. This should fail since
   * thread1 still has an exclusive lock.
   */
  while (thread_data.step != 3)
    g_thread_yield ();
  g_test_message ("Repo 2: Push failing shared lock");
  ostree_repo_lock_push (repo2, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
  g_clear_error (&error);
  thread_data.step++;

  /* Step 5: Try to a lock on repo2. A shared lock should succeed since
   * thread1 has dropped its exclusive lock.
   */
  while (thread_data.step != 5)
    g_thread_yield ();
  g_test_message ("Repo 2: Push shared lock");
  ostree_repo_lock_push (repo2, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  g_test_message ("Repo 2: Push failing exclusive lock");
  ostree_repo_lock_push (repo2, OSTREE_REPO_LOCK_EXCLUSIVE, NULL, &error);
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
  g_clear_error (&error);
  thread_data.step++;

  /* Step 7: Now both threads have dropped their locks and taking an exclusive
   * lock should succeed.
   */
  while (thread_data.step != 7)
    g_thread_yield ();
  g_test_message ("Repo 2: Push exclusive lock");
  ostree_repo_lock_push (repo2, OSTREE_REPO_LOCK_EXCLUSIVE, NULL, &error);
  g_assert_no_error (error);
  g_test_message ("Repo 2: Pop exclusive lock");
  ostree_repo_lock_pop (repo2, OSTREE_REPO_LOCK_EXCLUSIVE, NULL, &error);
  g_assert_no_error (error);
  g_test_message ("Repo 2: Pop shared lock");
  ostree_repo_lock_pop (repo2, OSTREE_REPO_LOCK_SHARED, NULL, &error);
  g_assert_no_error (error);
  thread_data.step++;

  g_thread_join (thread1);
  g_thread_join (thread2);
}

/* Helper: commit a single file under @branch and return its commit checksum. */
static char *
commit_test_file (OstreeRepo *repo, const char *branch, const char *parent, const char *contents)
{
  g_autoptr (GError) error = NULL;
  g_auto (GLnxTmpDir) tmp = { 0 };
  g_assert_true (glnx_mkdtemp ("test-commit-XXXXXX", 0700, &tmp, &error));
  g_assert_no_error (error);
  g_assert_true (glnx_file_replace_contents_at (tmp.fd, "file", (const guint8 *)contents,
                                                strlen (contents), 0, NULL, &error));
  g_assert_no_error (error);

  g_assert_true (ostree_repo_prepare_transaction (repo, NULL, NULL, &error));
  g_assert_no_error (error);

  g_autoptr (OstreeMutableTree) mtree = ostree_mutable_tree_new ();
  g_assert_true (ostree_repo_write_dfd_to_mtree (repo, tmp.fd, ".", mtree, NULL, NULL, &error));
  g_assert_no_error (error);

  g_autoptr (GFile) root = NULL;
  g_assert_true (ostree_repo_write_mtree (repo, mtree, &root, NULL, &error));
  g_assert_no_error (error);

  g_autofree char *commit = NULL;
  g_assert_true (ostree_repo_write_commit (repo, parent, NULL, NULL, NULL, OSTREE_REPO_FILE (root),
                                           &commit, NULL, &error));
  g_assert_no_error (error);

  if (branch != NULL)
    ostree_repo_transaction_set_ref (repo, NULL, branch, commit);

  g_assert_true (ostree_repo_commit_transaction (repo, NULL, NULL, &error));
  g_assert_no_error (error);

  return g_steal_pointer (&commit);
}

typedef struct
{
  int lock_fd;
} DelayedUnlockArgs;

static gpointer
delayed_unlock_worker (gpointer user_data)
{
  DelayedUnlockArgs *args = user_data;
  g_usleep (50 * 1000);
  glnx_close_fd (&args->lock_fd);
  return NULL;
}

static void
test_repo_lock_summary_basic (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (OstreeRepo) repo = ostree_repo_create_at (
      fixture->tmpdir.fd, "repo", OSTREE_REPO_MODE_ARCHIVE, NULL, NULL, &error);
  g_assert_no_error (error);

  g_autofree char *csum = commit_test_file (repo, "main", NULL, "summary-basic\n");
  g_assert_nonnull (csum);

  /* Already-cancelled blocking acquisition must fail immediately. */
  g_autoptr (GCancellable) cancelled = g_cancellable_new ();
  g_cancellable_cancel (cancelled);
  int cancelled_fd = -1;
  g_assert_false (
      ot_lock_file_at (repo->repo_dir_fd, ".summary.lock", -1, &cancelled_fd, cancelled, &error));
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
  g_assert_cmpint (cancelled_fd, ==, -1);
  g_clear_error (&error);

  /* Invalid lock timeout must set error rather than silently returning FALSE. */
  g_assert_false (ot_lock_file_at (repo->repo_dir_fd, ".summary.lock", -5, &cancelled_fd, NULL,
                                   &error));
  g_assert_nonnull (error);
  g_clear_error (&error);

  /* Summary regeneration must succeed while another handle holds SHARED lock. */
  g_autoptr (OstreeRepo) shared_holder
      = ostree_repo_open_at (fixture->tmpdir.fd, "repo", NULL, &error);
  g_assert_no_error (error);
  g_assert_true (ostree_repo_lock_push (shared_holder, OSTREE_REPO_LOCK_SHARED, NULL, &error));
  g_assert_no_error (error);
  g_assert_true (ostree_repo_regenerate_summary (repo, NULL, NULL, &error));
  g_assert_no_error (error);
  g_assert_true (ostree_repo_lock_pop (shared_holder, OSTREE_REPO_LOCK_SHARED, NULL, &error));
  g_assert_no_error (error);

  /* Holding .summary.lock must block regenerate_summary() when timeout == 0. */
  g_autoptr (OstreeRepo) nb_repo = ostree_repo_open_at (fixture->tmpdir.fd, "repo", NULL, &error);
  g_assert_no_error (error);
  g_autoptr (GKeyFile) nb_cfg = ostree_repo_copy_config (nb_repo);
  g_key_file_set_integer (nb_cfg, "core", "lock-timeout-secs", 0);
  g_assert_true (ostree_repo_write_config_and_reload (nb_repo, nb_cfg, &error));
  g_assert_no_error (error);

  glnx_autofd int sum_lock_fd = -1;
  g_assert_true (ot_lock_file_at (repo->repo_dir_fd, ".summary.lock", 0, &sum_lock_fd, NULL,
                                  &error));
  g_assert_no_error (error);
  g_assert_false (ostree_repo_regenerate_summary (nb_repo, NULL, NULL, &error));
  g_assert_error (error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
  g_clear_error (&error);

  /* With timeout > 0, short backoff must acquire promptly after unlock. */
  g_autoptr (OstreeRepo) timed_repo
      = ostree_repo_open_at (fixture->tmpdir.fd, "repo", NULL, &error);
  g_assert_no_error (error);
  g_autoptr (GKeyFile) timed_cfg = ostree_repo_copy_config (timed_repo);
  g_key_file_set_integer (timed_cfg, "core", "lock-timeout-secs", 2);
  g_assert_true (ostree_repo_write_config_and_reload (timed_repo, timed_cfg, &error));
  g_assert_no_error (error);

  DelayedUnlockArgs uargs = { .lock_fd = g_steal_fd (&sum_lock_fd) };
  GThread *unlocker = g_thread_new ("delayed-unlock", delayed_unlock_worker, &uargs);
  gint64 t0 = g_get_monotonic_time ();
  g_assert_true (ostree_repo_regenerate_summary (timed_repo, NULL, NULL, &error));
  gint64 elapsed_ms = (g_get_monotonic_time () - t0) / 1000;
  g_thread_join (unlocker);
  g_assert_no_error (error);
  g_assert_cmpint (elapsed_ms, <, 1000);
}

#ifndef OSTREE_DISABLE_GPGME
/* Copy tests/gpghome fixtures into a private 0700 dir alongside repo/. */
static char *
copy_test_gpghome (Fixture *fixture)
{
  const char *srcdir = g_getenv ("G_TEST_SRCDIR");
  g_autofree char *src = NULL;
  if (srcdir != NULL)
    {
      src = g_build_filename (srcdir, "tests", "gpghome", NULL);
      if (!g_file_test (src, G_FILE_TEST_IS_DIR))
        {
          g_free (src);
          src = g_build_filename (srcdir, "gpghome", NULL);
        }
    }
  else
    {
      src = g_build_filename ("tests", "gpghome", NULL);
    }

  if (!g_file_test (src, G_FILE_TEST_IS_DIR))
    return NULL;

  g_autofree char *dst = g_build_filename (fixture->tmpdir.path, "gpghome", NULL);
  g_assert_cmpint (g_mkdir_with_parents (dst, 0700), ==, 0);

  const char *files[] = { "secring.gpg", "trustdb.gpg", NULL };
  for (guint i = 0; files[i] != NULL; i++)
    {
      g_autofree char *from = g_build_filename (src, files[i], NULL);
      g_autofree char *to = g_build_filename (dst, files[i], NULL);
      g_autofree char *data = NULL;
      gsize len = 0;
      g_autoptr (GError) error = NULL;
      g_assert_true (g_file_get_contents (from, &data, &len, &error));
      g_assert_no_error (error);
      g_assert_true (g_file_set_contents (to, data, len, &error));
      g_assert_no_error (error);
    }

  g_autofree char *pub_from = g_build_filename (src, "trusted", "pubring.gpg", NULL);
  g_autofree char *pub_to = g_build_filename (dst, "pubring.gpg", NULL);
  g_autofree char *data = NULL;
  gsize len = 0;
  g_autoptr (GError) error = NULL;
  g_assert_true (g_file_get_contents (pub_from, &data, &len, &error));
  g_assert_no_error (error);
  g_assert_true (g_file_set_contents (pub_to, data, len, &error));
  g_assert_no_error (error);

  return g_steal_pointer (&dst);
}

static void
kill_test_gpg_agent (const char *gpghome)
{
  char *argv[] = { "gpgconf", "--homedir", (char *)gpghome, "--kill", "gpg-agent", NULL };
  (void)g_spawn_sync (NULL, argv, NULL,
                      G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, NULL, NULL, NULL, NULL);
}

typedef struct
{
  int repo_dfd;
  const char *gpghome;
  gboolean sign;
  const char *tag;
  guint max_iters;
  GError *error;
} SummaryRaceArgs;

static gpointer
summary_race_worker (gpointer user_data)
{
  SummaryRaceArgs *args = user_data;
  g_autoptr (OstreeRepo) repo = ostree_repo_open_at (args->repo_dfd, "repo", NULL, &args->error);
  if (repo == NULL)
    return NULL;

  const char *key1[] = { "7FCA23D8472CDAFA", NULL };
  const char *key2[] = { "D8228CFECA950D41", NULL };
  const char **keys = args->sign ? key1 : key2;
  for (guint i = 0; args->error == NULL; i++)
    {
      if (args->max_iters > 0 && i >= args->max_iters)
        break;

      g_autofree char *iter_tag = g_strdup_printf ("%s-%u", args->tag, i);
      g_autoptr (GVariant) meta
          = g_variant_ref_sink (g_variant_new_parsed ("{'test.tag': <%s>}", iter_tag));
      g_autoptr (GVariant) opts = g_variant_ref_sink (g_variant_new_parsed (
          "{'gpg-key-ids': <%^as>, 'gpg-homedir': <%s>}", keys, args->gpghome));
      ostree_repo_regenerate_metadata (repo, meta, opts, NULL, &args->error);
    }

  return NULL;
}

static void
test_repo_lock_summary_concurrent (Fixture *fixture, gconstpointer test_data)
{
  g_autofree char *gpghome = copy_test_gpghome (fixture);
  if (gpghome == NULL)
    {
      g_test_skip ("tests/gpghome fixtures not available");
      return;
    }

  g_autoptr (GError) error = NULL;
  g_autoptr (OstreeRepo) repo = ostree_repo_create_at (
      fixture->tmpdir.fd, "repo", OSTREE_REPO_MODE_ARCHIVE, NULL, NULL, &error);
  g_assert_no_error (error);

  g_autofree char *csum = commit_test_file (repo, "main", NULL, "summary-race\n");
  g_assert_nonnull (csum);
  g_autoptr (GFile) keyring_dir = g_file_new_for_path (gpghome);

  gboolean found_mismatch = FALSE;
  for (guint round = 0; round < 30; round++)
    {
      SummaryRaceArgs a = { fixture->tmpdir.fd, gpghome, TRUE, "a", 1, NULL };
      SummaryRaceArgs b = { fixture->tmpdir.fd, gpghome, FALSE, "b", 1, NULL };

      GThread *ta = g_thread_new ("summary-a", summary_race_worker, &a);
      GThread *tb = g_thread_new ("summary-b", summary_race_worker, &b);
      g_thread_join (ta);
      g_thread_join (tb);

      g_assert_no_error (a.error);
      g_assert_no_error (b.error);

      glnx_autofd int sig_fd = -1;
      g_assert_true (glnx_openat_rdonly (repo->repo_dir_fd, "summary.sig", TRUE, &sig_fd, &error));
      g_assert_no_error (error);
      g_autoptr (GBytes) sig_bytes = glnx_fd_readall_bytes (sig_fd, NULL, &error);
      g_assert_no_error (error);
      glnx_autofd int sum_fd = -1;
      g_assert_true (glnx_openat_rdonly (repo->repo_dir_fd, "summary", TRUE, &sum_fd, &error));
      g_assert_no_error (error);
      g_autoptr (GBytes) sum_bytes = glnx_fd_readall_bytes (sum_fd, NULL, &error);
      g_assert_no_error (error);

      g_autoptr (GVariant) sig_variant = g_variant_ref_sink (
          g_variant_new_from_bytes (OSTREE_SUMMARY_SIG_GVARIANT_FORMAT, sig_bytes, FALSE));
      g_autoptr (GVariant) gpgsigs
          = g_variant_lookup_value (sig_variant, "ostree.gpgsigs", G_VARIANT_TYPE ("aay"));
      g_assert_nonnull (gpgsigs);
      g_assert_cmpuint (g_variant_n_children (gpgsigs), >, 0);
      g_autoptr (GVariant) first_sig = g_variant_get_child_value (gpgsigs, 0);
      g_autoptr (GBytes) raw_sig = g_variant_get_data_as_bytes (first_sig);
      g_autoptr (GError) verify_error = NULL;
      g_autoptr (OstreeGpgVerifyResult) res = ostree_repo_gpg_verify_data (
          repo, NULL, sum_bytes, raw_sig, keyring_dir, NULL, NULL, &verify_error);
      if (res == NULL || ostree_gpg_verify_result_count_valid (res) == 0)
        {
          found_mismatch = TRUE;
          g_test_message ("Round %u: summary/summary.sig mismatch: %s", round,
                          verify_error ? verify_error->message : "0 valid signatures");
          break;
        }
    }

  kill_test_gpg_agent (gpghome);
  g_assert_false (found_mismatch);
}
#endif

typedef struct
{
  int repo_dfd;
  guint thread_id;
  GError *error;
} ConfigRaceArgs;

static gpointer
config_race_worker (gpointer user_data)
{
  ConfigRaceArgs *args = user_data;
  g_autoptr (OstreeRepo) repo = ostree_repo_open_at (args->repo_dfd, "repo", NULL, &args->error);
  if (repo == NULL)
    return NULL;

  for (guint i = 0; i < 5; i++)
    {
      g_autofree char *name = g_strdup_printf ("remote-%u-%u", args->thread_id, i);
      g_autofree char *url = g_strdup_printf ("https://example.com/%u/%u", args->thread_id, i);
      if (!ostree_repo_remote_add (repo, name, url, NULL, NULL, &args->error))
        return NULL;
    }

  return NULL;
}

static void
test_repo_lock_config_concurrent (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (OstreeRepo) repo = ostree_repo_create_at (
      fixture->tmpdir.fd, "repo", OSTREE_REPO_MODE_ARCHIVE, NULL, NULL, &error);
  g_assert_no_error (error);

  /* Exercise concurrent remote additions under default lock-timeout-secs. */
  const guint n_threads = 8;
  ConfigRaceArgs args[8] = { 0 };
  GThread *threads[8];

  for (guint t = 0; t < n_threads; t++)
    {
      args[t].repo_dfd = fixture->tmpdir.fd;
      args[t].thread_id = t;
      threads[t] = g_thread_new ("config-race", config_race_worker, &args[t]);
    }
  for (guint t = 0; t < n_threads; t++)
    {
      g_thread_join (threads[t]);
      g_assert_no_error (args[t].error);
    }

  g_autoptr (OstreeRepo) check = ostree_repo_open_at (fixture->tmpdir.fd, "repo", NULL, &error);
  g_assert_no_error (error);
  guint n_remotes = 0;
  g_auto (GStrv) remotes = ostree_repo_remote_list (check, &n_remotes);
  g_assert_cmpuint (n_remotes, ==, n_threads * 5);

  /* Also verify toggling core.locking on disk while a repo lock is held does
   * not corrupt lock_timeout_seconds on reload. */
  g_assert_true (ostree_repo_lock_push (check, OSTREE_REPO_LOCK_SHARED, NULL, &error));
  g_assert_no_error (error);
  gint saved_timeout = check->lock_timeout_seconds;
  g_autoptr (GKeyFile) toggled = ostree_repo_copy_config (check);
  g_key_file_set_boolean (toggled, "core", "locking", FALSE);
  g_assert_true (ostree_repo_write_config_and_reload (check, toggled, &error));
  g_assert_no_error (error);
  g_assert_cmpint (check->lock_timeout_seconds, ==, saved_timeout);
  g_assert_true (ostree_repo_lock_pop (check, OSTREE_REPO_LOCK_SHARED, NULL, &error));
  g_assert_no_error (error);
}

#ifndef OSTREE_DISABLE_GPGME
typedef struct
{
  int repo_dfd;
  const char *commit;
  const char *key_id;
  const char *gpghome;
  GError *error;
} GpgSignRaceArgs;

static gpointer
gpg_sign_race_worker (gpointer user_data)
{
  GpgSignRaceArgs *args = user_data;
  g_autoptr (OstreeRepo) repo = ostree_repo_open_at (args->repo_dfd, "repo", NULL, &args->error);
  if (repo == NULL)
    return NULL;

  ostree_repo_sign_commit (repo, args->commit, args->key_id, args->gpghome, NULL, &args->error);
  return NULL;
}

static void
test_repo_lock_gpg_sign_commit_concurrent (Fixture *fixture, gconstpointer test_data)
{
  g_autofree char *gpghome = copy_test_gpghome (fixture);
  if (gpghome == NULL)
    {
      g_test_skip ("tests/gpghome fixtures not available");
      return;
    }

  g_autoptr (GError) error = NULL;
  g_autoptr (OstreeRepo) repo = ostree_repo_create_at (
      fixture->tmpdir.fd, "repo", OSTREE_REPO_MODE_ARCHIVE, NULL, NULL, &error);
  g_assert_no_error (error);

  g_autofree char *csum = commit_test_file (repo, "main", NULL, "gpg-sign-race\n");

  const char *keys[3] = { "7FCA23D8472CDAFA", "D8228CFECA950D41", "0D15FAE7DF444D67" };
  GpgSignRaceArgs args[3] = { 0 };
  GThread *threads[3];

  for (guint i = 0; i < G_N_ELEMENTS (keys); i++)
    {
      args[i].repo_dfd = fixture->tmpdir.fd;
      args[i].commit = csum;
      args[i].key_id = keys[i];
      args[i].gpghome = gpghome;
      threads[i] = g_thread_new ("gpg-sign-race", gpg_sign_race_worker, &args[i]);
    }
  for (guint i = 0; i < G_N_ELEMENTS (keys); i++)
    {
      g_thread_join (threads[i]);
      g_assert_no_error (args[i].error);
    }

  g_autoptr (GFile) keyring_dir = g_file_new_for_path (gpghome);
  g_autoptr (OstreeGpgVerifyResult) res
      = ostree_repo_verify_commit_ext (repo, csum, keyring_dir, NULL, NULL, &error);
  g_assert_no_error (error);
  g_assert_nonnull (res);
  g_assert_cmpuint (ostree_gpg_verify_result_count_valid (res), ==, G_N_ELEMENTS (keys));
  for (guint i = 0; i < G_N_ELEMENTS (keys); i++)
    g_assert_true (ostree_gpg_verify_result_lookup (res, keys[i], NULL));
  kill_test_gpg_agent (gpghome);
}
#endif

/* Test that writing duplicate content objects within a single transaction does
 * not spuriously trigger the min-free-space check.
 */
static guint64
expected_min_free_space_bytes (OstreeRepo *repo)
{
  struct statvfs stvfsbuf;
  if (TEMP_FAILURE_RETRY (fstatvfs (repo->repo_dir_fd, &stvfsbuf)) < 0)
    g_assert_not_reached ();

  /* Mirrors min_free_space_calculate_reserved_bytes(): the smaller of the two
   * configured limits is enforced. */
  guint64 total_bytes = (guint64)stvfsbuf.f_frsize * stvfsbuf.f_blocks;
  guint64 from_mb = repo->min_free_space_mb > 0 ? (guint64)repo->min_free_space_mb << 20 : 0;
  guint64 from_pct = repo->min_free_space_percent > 0
                         ? (guint64)((double)total_bytes * (repo->min_free_space_percent / 100.0))
                         : 0;

  if (from_mb > 0 && from_pct > 0)
    return MIN (from_mb, from_pct);
  else if (from_mb > 0)
    return from_mb;
  else
    return from_pct;
}

static void
reload_config_with (OstreeRepo *repo, GKeyFile *config, const char *size, const char *percent)
{
  g_autoptr (GError) error = NULL;
  g_key_file_remove_key (config, "core", "min-free-space-size", NULL);
  g_key_file_remove_key (config, "core", "min-free-space-percent", NULL);
  if (size != NULL)
    g_key_file_set_string (config, "core", "min-free-space-size", size);
  if (percent != NULL)
    g_key_file_set_string (config, "core", "min-free-space-percent", percent);
  g_assert_true (ostree_repo_write_config_and_reload (repo, config, &error));
  g_assert_no_error (error);
}

static void
test_repo_get_min_free_space_limits (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (OstreeRepo) repo = ostree_repo_create_at (
      fixture->tmpdir.fd, ".", OSTREE_REPO_MODE_ARCHIVE, NULL, NULL, &error);
  g_assert_no_error (error);
  g_autoptr (GKeyFile) config = ostree_repo_copy_config (repo);
  guint64 bytes = 0;

  /* Only min-free-space-size is set; the reserved bytes are exact. */
  reload_config_with (repo, config, "500MB", NULL);
  g_assert_cmpuint (repo->min_free_space_percent, ==, 0);
  g_assert_cmpuint (repo->min_free_space_mb, ==, 500);
  g_assert_true (ostree_repo_get_min_free_space_bytes (repo, &bytes, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (bytes, ==, (guint64)500 << 20);

  /* Only min-free-space-percent is set; match the percentage. */
  reload_config_with (repo, config, NULL, "97");
  g_assert_cmpuint (repo->min_free_space_percent, ==, 97);
  g_assert_cmpuint (repo->min_free_space_mb, ==, 0);
  g_assert_true (ostree_repo_get_min_free_space_bytes (repo, &bytes, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (bytes, ==, expected_min_free_space_bytes (repo));

  /* Both are set; the smaller of the two limits is enforced. */
  reload_config_with (repo, config, "500MB", "97");
  g_assert_cmpuint (repo->min_free_space_percent, ==, 97);
  g_assert_cmpuint (repo->min_free_space_mb, ==, 500);
  g_assert_true (ostree_repo_get_min_free_space_bytes (repo, &bytes, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (bytes, ==, expected_min_free_space_bytes (repo));

  /* Neither is set; the default of min(3%, 1GB) applies. */
  reload_config_with (repo, config, NULL, NULL);
  g_assert_cmpuint (repo->min_free_space_percent, ==, 3);
  g_assert_cmpuint (repo->min_free_space_mb, ==, 1024);
  g_assert_true (ostree_repo_get_min_free_space_bytes (repo, &bytes, &error));
  g_assert_no_error (error);
  g_assert_cmpuint (bytes, ==, expected_min_free_space_bytes (repo));

  /* Reloading only a size after the default must clear the stale percent value,
   * and setting the size to zero disables the check entirely. */
  reload_config_with (repo, config, "1MB", NULL);
  g_assert_cmpuint (repo->min_free_space_percent, ==, 0);
  g_assert_cmpuint (repo->min_free_space_mb, ==, 1);
  reload_config_with (repo, config, "0MB", NULL);
  g_assert_cmpuint (repo->min_free_space_percent, ==, 0);
  g_assert_cmpuint (repo->min_free_space_mb, ==, 0);
}

static void
test_min_free_space_dup_content (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GError) error = NULL;

  g_autoptr (OstreeRepo) repo = ostree_repo_create_at (
      fixture->tmpdir.fd, ".", OSTREE_REPO_MODE_BARE_USER_ONLY, NULL, NULL, &error);
  g_assert_no_error (error);

  const guint n_files = 64;
  const guint file_size = 4096;
  const guint dup_rounds = 10;

  ostree_repo_prepare_transaction (repo, NULL, NULL, &error);
  g_assert_no_error (error);

  /* Directly set the free-space budget via the private txn.max_blocks field. Budget for 2x the
   * blocks that one round of unique writes will reserve. With the bug, 11 rounds would be charged
   * (1 unique + 10 duplicate), easily exceeding 2x.  With the fix, only the unique round is
   * charged.
   */
  fsblkcnt_t blocks_per_file = (file_size / repo->txn.blocksize) + 1;
  repo->txn.max_blocks = n_files * blocks_per_file * 2;
  /* Enable space check by setting a nonzero min_free_space_percent. */
  repo->min_free_space_percent = 1;

  g_autofree guint8 *buf = g_malloc0 (file_size);

  /* Round 1: write unique objects.  Track checksums to verify each file
   * produces a distinct content object.
   */
  g_autoptr (GHashTable) seen = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  for (guint i = 0; i < n_files; i++)
    {
      memcpy (buf, &i, sizeof (i));
      g_autofree char *checksum = ostree_repo_write_regfile_inline (
          repo, NULL, 0, 0, S_IFREG | 0644, NULL, buf, file_size, NULL, &error);
      g_assert_no_error (error);
      g_assert_nonnull (checksum);
      g_assert_false (g_hash_table_contains (seen, checksum));
      g_hash_table_add (seen, g_steal_pointer (&checksum));
    }
  g_assert_cmpuint (g_hash_table_size (seen), ==, n_files);

  /* Duplicate rounds: rewrite the exact same objects many times. */
  for (guint round = 0; round < dup_rounds; round++)
    {
      for (guint i = 0; i < n_files; i++)
        {
          memcpy (buf, &i, sizeof (i));
          g_autofree char *checksum = ostree_repo_write_regfile_inline (
              repo, NULL, 0, 0, S_IFREG | 0644, NULL, buf, file_size, NULL, &error);
          g_assert_no_error (error);
          g_assert_nonnull (checksum);
        }
    }

  ostree_repo_commit_transaction (repo, NULL, NULL, &error);
  g_assert_no_error (error);
}

static GVariant *
test_xattr_cb (OstreeRepo *repo, const char *path, GFileInfo *file_info, gpointer data)
{
  return g_variant_ref ((GVariant *)data);
}

/* Test that writing content objects that get reflinked does not spuriously trigger the
 * min-free-space check. This simulates the bootc install-to-filesystem flow where a merged commit
 * re-writes content with SELinux labels applied.
 */
static void
test_min_free_space_reflinked_content (Fixture *fixture, gconstpointer test_data)
{
  g_autoptr (GError) error = NULL;

  /* Check if the filesystem supports reflinks; skip if not. */
  {
    g_auto (GLnxTmpfile) tmpf1 = {
      0,
    };
    g_auto (GLnxTmpfile) tmpf2 = {
      0,
    };
    if (!glnx_open_tmpfile_linkable_at (fixture->tmpdir.fd, ".", O_RDWR | O_CLOEXEC, &tmpf1,
                                        &error))
      g_assert_no_error (error);
    (void)glnx_loop_write (tmpf1.fd, "x", 1);
    if (!glnx_open_tmpfile_linkable_at (fixture->tmpdir.fd, ".", O_RDWR | O_CLOEXEC, &tmpf2,
                                        &error))
      g_assert_no_error (error);
    if (ioctl (tmpf2.fd, FICLONE, tmpf1.fd) < 0)
      {
        g_test_skip ("filesystem does not support reflinks");
        return;
      }
  }

  /* Use BARE_USER_ONLY so checkout produces hardlinks to repo objects,
   * which is what triggers FICLONE in write_content_object. */
  g_assert_cmpint (mkdirat (fixture->tmpdir.fd, "repo", 0755), ==, 0);
  glnx_autofd int repo_dfd = -1;
  if (!glnx_opendirat (fixture->tmpdir.fd, "repo", TRUE, &repo_dfd, &error))
    g_assert_no_error (error);
  g_autoptr (OstreeRepo) repo
      = ostree_repo_create_at (repo_dfd, ".", OSTREE_REPO_MODE_BARE_USER_ONLY, NULL, NULL, &error);
  g_assert_no_error (error);

  const guint n_files = 64;
  const guint file_size = 4096;

  /* Round 1: create files on disk and commit them into the repo. */
  g_assert_cmpint (mkdirat (fixture->tmpdir.fd, "content", 0755), ==, 0);
  g_autofree guint8 *buf = g_malloc0 (file_size);
  for (guint i = 0; i < n_files; i++)
    {
      memcpy (buf, &i, sizeof (i));
      g_autofree char *name = g_strdup_printf ("content/file%u", i);
      glnx_file_replace_contents_at (fixture->tmpdir.fd, name, buf, file_size, 0, NULL, &error);
      g_assert_no_error (error);
    }

  ostree_repo_prepare_transaction (repo, NULL, NULL, &error);
  g_assert_no_error (error);
  g_autoptr (OstreeMutableTree) mtree = ostree_mutable_tree_new ();
  ostree_repo_write_dfd_to_mtree (repo, fixture->tmpdir.fd, "content", mtree, NULL, NULL, &error);
  g_assert_no_error (error);
  g_autoptr (GFile) root = NULL;
  ostree_repo_write_mtree (repo, mtree, &root, NULL, &error);
  g_assert_no_error (error);
  g_autofree char *commit = NULL;
  ostree_repo_write_commit (repo, NULL, NULL, NULL, NULL, OSTREE_REPO_FILE (root), &commit, NULL,
                            &error);
  g_assert_no_error (error);
  ostree_repo_transaction_set_ref (repo, NULL, "testref", commit);
  ostree_repo_commit_transaction (repo, NULL, NULL, &error);
  g_assert_no_error (error);

  /* Checkout the commit. */
  OstreeRepoCheckoutAtOptions co_opts = {
    0,
  };
  co_opts.mode = OSTREE_REPO_CHECKOUT_MODE_USER;
  ostree_repo_checkout_at (repo, &co_opts, fixture->tmpdir.fd, "checkout", commit, NULL, &error);
  g_assert_no_error (error);

  /* Round 2: re-import the checkout with a modifier that adds an xattr, simulating SELinux
   * relabeling. The content is identical so FICLONE will share data blocks, but the xattr change
   * produces new checksums. */
  ostree_repo_prepare_transaction (repo, NULL, NULL, &error);
  g_assert_no_error (error);

  /* Set max_blocks budget to half what one round of writes would charge. Without the reflink
   * credit-back, this would exhaust the budget halfway through. */
  fsblkcnt_t blocks_per_file = (file_size / repo->txn.blocksize) + 1;
  repo->txn.max_blocks = n_files * blocks_per_file / 2;
  repo->min_free_space_percent = 1;

  g_autoptr (OstreeRepoCommitModifier) modifier
      = ostree_repo_commit_modifier_new (0, NULL, NULL, NULL);
  GVariantBuilder xattr_builder;
  g_variant_builder_init (&xattr_builder, G_VARIANT_TYPE ("a(ayay)"));
  /* Add a fake security.selinux xattr */
  const char *label = "system_u:object_r:usr_t:s0";
  g_variant_builder_add (
      &xattr_builder, "(@ay@ay)", g_variant_new_bytestring ("security.selinux"),
      g_variant_new_fixed_array (G_VARIANT_TYPE_BYTE, label, strlen (label) + 1, 1));
  g_autoptr (GVariant) xattrs = g_variant_ref_sink (g_variant_builder_end (&xattr_builder));
  ostree_repo_commit_modifier_set_xattr_callback (modifier, test_xattr_cb, NULL, xattrs);

  g_autoptr (OstreeMutableTree) mtree2 = ostree_mutable_tree_new ();
  ostree_repo_write_dfd_to_mtree (repo, fixture->tmpdir.fd, "checkout", mtree2, modifier, NULL,
                                  &error);
  g_assert_no_error (error);

  ostree_repo_commit_transaction (repo, NULL, NULL, &error);
  g_assert_no_error (error);
}

static GVariant *
delta_bytes (const void *data, size_t len)
{
  return g_variant_new_fixed_array (G_VARIANT_TYPE_BYTE, data, len, 1);
}

static void
delta_varuint (GByteArray *ops, uint64_t value)
{
  do
    {
      uint8_t byte = value & 0x7f;
      value >>= 7;
      if (value)
        byte |= 0x80;
      g_byte_array_append (ops, &byte, 1);
    }
  while (value);
}

typedef struct
{
  const char *path;
  size_t len;
  gboolean write_first;
  gboolean repeat_patch;
} DeltaPatchTest;

static const DeltaPatchTest delta_patch_tests[] = {
  { "/repo/delta/bspatch-write-empty", 0, FALSE, FALSE },
  { "/repo/delta/bspatch-write", 3, FALSE, FALSE },
  { "/repo/delta/bspatch-write-multi-chunk", 65537, FALSE, FALSE },
  { "/repo/delta/bspatch-write-checksum-chunks", 1024 * 1024 + 1, FALSE, FALSE },
  { "/repo/delta/write-bspatch", 3, TRUE, FALSE },
  { "/repo/delta/repeated-bspatch", 3, FALSE, TRUE },
  { "/repo/delta/write-bspatch-multi-chunk", 65537, TRUE, FALSE },
  { "/repo/delta/repeated-bspatch-multi-chunk", 65537, FALSE, TRUE },
};

/* Exercise the real opcode executor and commit path, including a WRITE after
 * BSPATCH. Checking the stored bytes independently of the accumulated checksum
 * catches an incorrect file offset after mapped output.
 */
static void
test_delta_bspatch_write (Fixture *fixture, gconstpointer test_data)
{
  const DeltaPatchTest *test = test_data;
  const size_t len = test->len;
  const size_t expected_len = len * (test->repeat_patch ? 2 : 1) + 1;
  g_autoptr (GError) error = NULL;
  g_autoptr (OstreeRepo) repo = ostree_repo_create_at (
      fixture->tmpdir.fd, "repo", OSTREE_REPO_MODE_BARE_USER_ONLY, NULL, NULL, &error);
  g_assert_no_error (error);
  if (g_strcmp0 (g_getenv ("OSTREE_REPO_TEST_ERROR"), "disable-mmap") == 0)
    g_assert_true ((repo->test_error_flags & OSTREE_REPO_TEST_ERROR_DISABLE_MMAP) != 0);
  g_autoptr (OstreeRepo) reference = ostree_repo_create_at (
      fixture->tmpdir.fd, "reference", OSTREE_REPO_MODE_BARE_USER_ONLY, NULL, NULL, &error);
  g_assert_no_error (error);
  g_autofree uint8_t *expected = g_malloc (expected_len);
  memset (expected, 'A', expected_len);
  expected[test->write_first ? 0 : expected_len - 1] = 'D';
  static const uint8_t source[] = "Dld";
  g_autofree char *expected_checksum = ostree_repo_write_regfile_inline (
      reference, NULL, 0, 0, S_IFREG | 0644, NULL, expected, expected_len, NULL, &error);
  g_assert_no_error (error);
  g_autofree char *source_checksum = ostree_repo_write_regfile_inline (
      repo, NULL, 0, 0, S_IFREG | 0644, NULL, source, sizeof (source) - 1, NULL, &error);
  g_assert_no_error (error);

  uint8_t source_bytes[OSTREE_SHA256_DIGEST_LEN];
  ostree_checksum_inplace_to_bytes (source_checksum, source_bytes);
  g_autoptr (GByteArray) payload = g_byte_array_new ();
  g_byte_array_append (payload, source_bytes, sizeof (source_bytes));
  if (len > 0)
    {
      /* The diff block uses old bytes; the remaining bytes are literals. Keep
       * the source small so fallocate fault injection still targets the output.
       */
      const size_t diff_len = MIN (len, sizeof (source) - 1);
      uint64_t control[] = { GUINT64_TO_LE (diff_len), GUINT64_TO_LE (len - diff_len), 0 };
      g_byte_array_append (payload, (const uint8_t *)control, sizeof (control));
      for (size_t i = 0; i < diff_len; i++)
        {
          const uint8_t diff = 'A' - source[i];
          g_byte_array_append (payload, &diff, 1);
        }
      g_byte_array_append (payload, expected + (test->write_first ? 1 : 0) + diff_len,
                           len - diff_len);
    }
  const size_t patch_len = payload->len - sizeof (source_bytes);
  const size_t write_offset = payload->len;
  g_byte_array_append (payload, (const uint8_t *)"D", 1);

  g_autoptr (GByteArray) ops = g_byte_array_new ();
  g_byte_array_append (ops, (const uint8_t *)"r", 1);
  delta_varuint (ops, 0);
  g_byte_array_append (ops, (const uint8_t *)"o", 1);
  delta_varuint (ops, 0);
  delta_varuint (ops, 0);
  delta_varuint (ops, len);
  if (test->write_first)
    {
      /* Read the prefix D from the source object before patching. */
      g_byte_array_append (ops, (const uint8_t *)"w", 1);
      delta_varuint (ops, 1);
      delta_varuint (ops, 0);
    }
  for (size_t i = 0; i < (test->repeat_patch ? 2 : 1); i++)
    {
      g_byte_array_append (ops, (const uint8_t *)"B", 1);
      delta_varuint (ops, sizeof (source_bytes));
      delta_varuint (ops, patch_len);
    }
  if (!test->write_first)
    {
      g_byte_array_append (ops, (const uint8_t *)"Rw", 2);
      delta_varuint (ops, 1);
      delta_varuint (ops, write_offset);
    }
  g_byte_array_append (ops, (const uint8_t *)"c", 1);

  GVariant *mode = g_variant_new ("(uuu)", 0, 0, GUINT32_TO_BE (S_IFREG | 0644));
  GVariant *xattrs = g_variant_new_array (G_VARIANT_TYPE ("(ayay)"), NULL, 0);
  g_autoptr (GVariant) part = g_variant_ref_sink (g_variant_new (
      "(@a(uuu)@aa(ayay)@ay@ay)", g_variant_new_array (G_VARIANT_TYPE ("(uuu)"), &mode, 1),
      g_variant_new_array (G_VARIANT_TYPE ("a(ayay)"), &xattrs, 1),
      delta_bytes (payload->data, payload->len), delta_bytes (ops->data, ops->len)));
  uint8_t objects[1 + OSTREE_SHA256_DIGEST_LEN] = { OSTREE_OBJECT_TYPE_FILE };
  ostree_checksum_inplace_to_bytes (expected_checksum, objects + 1);

  /* The commit is just a container for this object-only delta; no refs are set. */
  uint8_t zero_checksum[OSTREE_SHA256_DIGEST_LEN] = { 0 };
  g_autoptr (GVariant) commit = g_variant_ref_sink (g_variant_new (
      "(@a{sv}@ay@a(say)sst@ay@ay)", g_variant_new_array (G_VARIANT_TYPE ("{sv}"), NULL, 0),
      delta_bytes (NULL, 0), g_variant_new_array (G_VARIANT_TYPE ("(say)"), NULL, 0), "", "",
      (guint64)0, delta_bytes (zero_checksum, sizeof (zero_checksum)),
      delta_bytes (zero_checksum, sizeof (zero_checksum))));
  g_autofree char *commit_checksum = g_compute_checksum_for_data (
      G_CHECKSUM_SHA256, g_variant_get_data (commit), g_variant_get_size (commit));
  uint8_t commit_bytes[OSTREE_SHA256_DIGEST_LEN];
  ostree_checksum_inplace_to_bytes (commit_checksum, commit_bytes);
  char commit_b64[44];
  ostree_checksum_b64_inplace_from_bytes (commit_bytes, commit_b64);
  g_autofree char *inline_path = g_strdup_printf ("deltas/%.2s/%s/0", commit_b64, commit_b64 + 2);
  GVariantBuilder metadata;
  g_variant_builder_init (&metadata, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add (
      &metadata, "{sv}", inline_path,
      g_variant_new ("(y@ay)", 0,
                     delta_bytes (g_variant_get_data (part), g_variant_get_size (part))));
  /* Inline parts are covered by the superblock, so their part checksum is unused. */
  GVariant *header
      = g_variant_new ("(u@aytt@ay)", 0, delta_bytes (zero_checksum, sizeof (zero_checksum)),
                       (guint64)(1 + g_variant_get_size (part)), (guint64)expected_len,
                       delta_bytes (objects, sizeof (objects)));
  GVariant *children[] = {
    g_variant_builder_end (&metadata),
    g_variant_new_uint64 (0),
    delta_bytes (NULL, 0),
    delta_bytes (commit_bytes, sizeof (commit_bytes)),
    commit,
    delta_bytes (NULL, 0),
    g_variant_new_array (G_VARIANT_TYPE ("(uayttay)"), &header, 1),
    g_variant_new_array (G_VARIANT_TYPE ("(yaytt)"), NULL, 0),
  };
  g_autoptr (GVariant) superblock
      = g_variant_ref_sink (g_variant_new_tuple (children, G_N_ELEMENTS (children)));
  g_assert_true (
      g_variant_is_of_type (superblock, G_VARIANT_TYPE (OSTREE_STATIC_DELTA_SUPERBLOCK_FORMAT)));
  g_autofree char *superblock_path = g_build_filename (fixture->tmpdir.path, "superblock", NULL);
  g_assert_true (g_file_set_contents (superblock_path, g_variant_get_data (superblock),
                                      g_variant_get_size (superblock), &error));
  g_assert_no_error (error);
  g_autoptr (GFile) delta_dir = g_file_new_for_path (fixture->tmpdir.path);
  gboolean applied
      = ostree_repo_static_delta_execute_offline (repo, delta_dir, FALSE, NULL, &error);
  const char *fault = g_getenv ("OSTREE_TEST_FALLOCATE_ERROR");
  if (fault && *fault)
    {
      int expected_errno = g_str_equal (fault, "enosys")   ? ENOSYS
                           : g_str_equal (fault, "enospc") ? ENOSPC
                                                           : EIO;
      g_assert_false (applied);
      g_assert_error (error, G_IO_ERROR, g_io_error_from_errno (expected_errno));
      g_clear_error (&error);
      gboolean have_object;
      g_assert_true (ostree_repo_has_object (repo, OSTREE_OBJECT_TYPE_FILE, expected_checksum,
                                             &have_object, NULL, &error));
      g_assert_no_error (error);
      g_assert_false (have_object);
      g_autofree char *tmp_path = g_build_filename (fixture->tmpdir.path, "repo", "tmp", NULL);
      g_autoptr (GDir) tmp = g_dir_open (tmp_path, 0, &error);
      g_assert_no_error (error);
      const char *name;
      while ((name = g_dir_read_name (tmp)))
        g_assert_cmpstr (name, ==, "cache");
      return;
    }
  g_assert_no_error (error);
  g_assert_true (applied);
  g_autoptr (GInputStream) input = NULL;
  g_assert_true (ostree_repo_load_file (repo, expected_checksum, &input, NULL, NULL, NULL, &error));
  g_assert_no_error (error);
  g_autofree uint8_t *actual = g_malloc (expected_len + 1);
  size_t bytes_read;
  g_assert_true (
      g_input_stream_read_all (input, actual, expected_len + 1, &bytes_read, NULL, &error));
  g_assert_no_error (error);
  g_assert_cmpmem (actual, bytes_read, expected, expected_len);
}

/* Run the same opcode fixtures in a fresh process so OSTREE_REPO_TEST_ERROR is
 * set before any repositories (or their worker threads) are created. */
static void
test_delta_disable_mmap (void)
{
  g_autoptr (GError) error = NULL;
  g_autofree char *self = g_file_read_link ("/proc/self/exe", &error);
  g_assert_no_error (error);
  g_auto (GStrv) disable_mmap_env
      = g_environ_setenv (g_get_environ (), "OSTREE_REPO_TEST_ERROR", "disable-mmap", TRUE);

  for (guint i = 0; i < G_N_ELEMENTS (delta_patch_tests); i++)
    {
      char *argv[] = { self, "-p", (char *)delta_patch_tests[i].path, NULL };
      int status;
      g_autofree char *stdout = NULL;
      g_autofree char *stderr = NULL;
      g_assert_true (g_spawn_sync (NULL, argv, disable_mmap_env, G_SPAWN_DEFAULT, NULL, NULL,
                                   &stdout, &stderr, &status, &error));
      g_assert_no_error (error);
      if (!g_spawn_check_exit_status (status, &error))
        g_error ("%s failed: %s\n%s", delta_patch_tests[i].path, error->message, stderr);
    }
}

int
main (int argc, char **argv)
{
  setlocale (LC_ALL, "");
  g_test_init (&argc, &argv, NULL);

  g_test_add ("/repo/hash", Fixture, NULL, setup, test_repo_hash, teardown);
  for (guint i = 0; i < G_N_ELEMENTS (delta_patch_tests); i++)
    g_test_add (delta_patch_tests[i].path, Fixture, &delta_patch_tests[i], setup,
                test_delta_bspatch_write, teardown);
  g_test_add_func ("/repo/delta/disable-mmap", test_delta_disable_mmap);
  g_test_add ("/repo/hash/closed", Fixture, NULL, setup, test_repo_hash_closed, teardown);
  g_test_add ("/repo/equal", Fixture, NULL, setup, test_repo_equal, teardown);
  g_test_add ("/repo/get_min_free_space", Fixture, NULL, setup, test_repo_get_min_free_space,
              teardown);
  g_test_add ("/repo/get_min_free_space_limits", Fixture, NULL, setup,
              test_repo_get_min_free_space_limits, teardown);
  g_test_add ("/repo/write_regfile_api", Fixture, NULL, setup, test_write_regfile_api, teardown);
  g_test_add ("/repo/min_free_space_dup_content", Fixture, NULL, setup,
              test_min_free_space_dup_content, teardown);
  g_test_add ("/repo/min_free_space_reflinked_content", Fixture, NULL, setup,
              test_min_free_space_reflinked_content, teardown);
  g_test_add ("/repo/autolock", Fixture, NULL, setup, test_repo_autolock, teardown);
  g_test_add ("/repo/lock/single", Fixture, NULL, lock_setup, test_repo_lock_single, teardown);
  g_test_add ("/repo/lock/unlock-never-locked", Fixture, NULL, lock_setup,
              test_repo_lock_unlock_never_locked, teardown);
  g_test_add ("/repo/lock/double-unlock", Fixture, NULL, lock_setup, test_repo_lock_double_unlock,
              teardown);
  g_test_add ("/repo/lock/unlock-wrong-type", Fixture, NULL, lock_setup,
              test_repo_lock_unlock_wrong_type, teardown);
  g_test_add ("/repo/lock/multi-repo", Fixture, NULL, lock_setup, test_repo_lock_multi_repo,
              teardown);
  g_test_add ("/repo/lock/multi-thread", Fixture, NULL, lock_setup, test_repo_lock_multi_thread,
              teardown);
  g_test_add ("/repo/lock/summary-basic", Fixture, NULL, setup, test_repo_lock_summary_basic,
              teardown);
#ifndef OSTREE_DISABLE_GPGME
  g_test_add ("/repo/lock/summary-concurrent", Fixture, NULL, setup,
              test_repo_lock_summary_concurrent, teardown);
#endif
  g_test_add ("/repo/lock/config-concurrent", Fixture, NULL, setup,
              test_repo_lock_config_concurrent, teardown);
#ifndef OSTREE_DISABLE_GPGME
  g_test_add ("/repo/lock/gpg-sign-commit-concurrent", Fixture, NULL, setup,
              test_repo_lock_gpg_sign_commit_concurrent, teardown);
#endif

  return g_test_run ();
}
