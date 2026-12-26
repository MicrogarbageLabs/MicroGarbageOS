/* Tests for trashfs hierarchical directories: mkdir/rmdir, nested
 * paths, "." and "..", and path-aware open/unlink/opendir.
 * Public domain (CC0). No warranty. */

#define HXTESTS_IMPLEMENTATION
#define HXTESTS_SUITE "trashfs_dirs"
#include "hxtests.h"
#include "storage/trashfs.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint8_t g_region[64 * 1024];

static void fresh(TrashfsVolume *vol) {
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_format(g_region, sizeof(g_region), 0, 0));
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mount(vol, g_region, sizeof(g_region)));
}

/* create a file at `path` and write `s` into it */
static void make_file(TrashfsVolume *vol, const char *path, const char *s) {
    TrashfsFile f;
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_open(vol, path, TRASHFS_O_CREAT | TRASHFS_O_TRUNC, &f));
    uint32_t w = 0;
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_write(&f, s, (uint32_t)strlen(s), &w, 0));
    HXREQUIRE_EQ_INT((int)strlen(s), (int)w);
    trashfs_close(&f);
}

/* read a file at `path`, assert its contents == `s` */
static void check_file(TrashfsVolume *vol, const char *path, const char *s) {
    TrashfsFile f;
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_open(vol, path, TRASHFS_O_RDONLY, &f));
    char buf[128]; uint32_t got = 0;
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_read(&f, buf, sizeof buf, &got));
    HXREQUIRE_EQ_INT((int)strlen(s), (int)got);
    HXREQUIRE(memcmp(buf, s, got) == 0);
    trashfs_close(&f);
}

/* ============================================================
 *  mkdir + files in subdirs
 * ============================================================ */

HXTEST(mkdir_and_file_inside) {
    TrashfsVolume vol; fresh(&vol);

    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/sub", 0));
    /* a file created inside the new dir is readable back by its path */
    make_file(&vol, "/sub/hello.txt", "hi there");
    check_file(&vol, "/sub/hello.txt", "hi there");
    /* same name at root is a DIFFERENT file (namespacing works) */
    make_file(&vol, "/hello.txt", "root-level");
    check_file(&vol, "/sub/hello.txt", "hi there");
    check_file(&vol, "/hello.txt", "root-level");
}

HXTEST(nested_mkdir) {
    TrashfsVolume vol; fresh(&vol);
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/a", 0));
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/a/b", 0));
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/a/b/c", 0));
    make_file(&vol, "/a/b/c/deep.bin", "deep payload");
    check_file(&vol, "/a/b/c/deep.bin", "deep payload");
}

HXTEST(dot_and_dotdot) {
    TrashfsVolume vol; fresh(&vol);
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/a", 0));
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/a/b", 0));
    make_file(&vol, "/a/b/f", "data");

    check_file(&vol, "/a/./b/f", "data");        /* "." is a no-op */
    check_file(&vol, "/a/b/../b/f", "data");      /* ".." then back down */
    check_file(&vol, "/a/b/../../a/b/f", "data"); /* up to root, down again */
    /* ".." at root clamps to root */
    make_file(&vol, "/top", "T");
    check_file(&vol, "/../top", "T");
}

/* ============================================================
 *  mkdir error cases
 * ============================================================ */

HXTEST(mkdir_errors) {
    TrashfsVolume vol; fresh(&vol);
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/d", 0));
    /* already exists */
    HXREQUIRE_EQ_INT(TRASHFS_ERR_EXISTS, (int)trashfs_mkdir(&vol, "/d", 0));
    /* missing intermediate */
    HXREQUIRE_EQ_INT(TRASHFS_ERR_NOT_FOUND, (int)trashfs_mkdir(&vol, "/nope/x", 0));
    /* intermediate is a file, not a dir */
    make_file(&vol, "/afile", "x");
    HXREQUIRE_EQ_INT(TRASHFS_ERR_NOT_DIR, (int)trashfs_mkdir(&vol, "/afile/x", 0));
    /* root has no nameable leaf */
    HXREQUIRE_EQ_INT(TRASHFS_ERR_INVALID_ARG, (int)trashfs_mkdir(&vol, "/", 0));
}

/* ============================================================
 *  opendir / readdir on subdirectories
 * ============================================================ */

static int count_entries(TrashfsVolume *vol, const char *path) {
    TrashfsDir d;
    if (trashfs_opendir(vol, path, &d) != TRASHFS_OK) return -1;
    int n = 0; bool have = false; TrashfsDirent_Out e;
    while (trashfs_readdir(&d, &e, &have) == TRASHFS_OK && have) n++;
    trashfs_closedir(&d);
    return n;
}

HXTEST(opendir_subdir) {
    TrashfsVolume vol; fresh(&vol);
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/dir", 0));
    make_file(&vol, "/dir/a", "1");
    make_file(&vol, "/dir/b", "2");
    make_file(&vol, "/dir/c", "3");
    HXREQUIRE_EQ_INT(3, count_entries(&vol, "/dir"));
    /* root holds just the one subdir */
    HXREQUIRE_EQ_INT(1, count_entries(&vol, "/"));

    /* root entry reports DIR type */
    TrashfsDir d; HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_opendir(&vol, "/", &d));
    TrashfsDirent_Out e; bool have = false;
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_readdir(&d, &e, &have));
    HXREQUIRE(have);
    HXREQUIRE_EQ_INT(TRASHFS_TYPE_DIR, (int)e.type);
    HXREQUIRE(strcmp(e.name, "dir") == 0);
    trashfs_closedir(&d);

    /* opendir on a file / missing path */
    HXREQUIRE_EQ_INT(TRASHFS_ERR_NOT_DIR, (int)trashfs_opendir(&vol, "/dir/a", &d));
    HXREQUIRE_EQ_INT(TRASHFS_ERR_NOT_FOUND, (int)trashfs_opendir(&vol, "/dir/zzz", &d));
}

/* ============================================================
 *  rmdir + unlink semantics
 * ============================================================ */

HXTEST(rmdir) {
    TrashfsVolume vol; fresh(&vol);
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/d", 0));
    make_file(&vol, "/d/f", "x");

    /* non-empty dir can't be removed */
    HXREQUIRE_EQ_INT(TRASHFS_ERR_NOT_EMPTY, (int)trashfs_rmdir(&vol, "/d"));
    /* unlink refuses a directory; rmdir refuses a file */
    HXREQUIRE_EQ_INT(TRASHFS_ERR_NOT_DIR, (int)trashfs_unlink(&vol, "/d"));
    HXREQUIRE_EQ_INT(TRASHFS_ERR_NOT_DIR, (int)trashfs_rmdir(&vol, "/d/f"));
    /* root can't be removed */
    HXREQUIRE_EQ_INT(TRASHFS_ERR_INVALID_ARG, (int)trashfs_rmdir(&vol, "/"));

    /* empty it, then rmdir works; afterwards it's gone */
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_unlink(&vol, "/d/f"));
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_rmdir(&vol, "/d"));
    TrashfsDir d;
    HXREQUIRE_EQ_INT(TRASHFS_ERR_NOT_FOUND, (int)trashfs_opendir(&vol, "/d", &d));
    HXREQUIRE_EQ_INT(TRASHFS_ERR_NOT_FOUND, (int)trashfs_rmdir(&vol, "/d"));
}

/* Reclamation: mkdir/rmdir churn must return inodes so we don't leak. */
HXTEST(rmdir_reclaims) {
    TrashfsVolume vol; fresh(&vol);
    uint32_t free_inodes0 = trashfs_free_inodes(&vol);
    for (int i = 0; i < 50; i++) {
        HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/scratch", 0));
        HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_rmdir(&vol, "/scratch"));
    }
    HXREQUIRE_EQ_INT((int)free_inodes0, (int)trashfs_free_inodes(&vol));
}

/* ============================================================
 *  rename
 * ============================================================ */

HXTEST(rename_file_same_dir) {
    TrashfsVolume vol; fresh(&vol);
    make_file(&vol, "/a.txt", "alpha");
    uint32_t fi = trashfs_free_inodes(&vol), fb = trashfs_free_blocks(&vol);
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_rename(&vol, "/a.txt", "/b.txt"));
    check_file(&vol, "/b.txt", "alpha");
    TrashfsFile f;
    HXCHECK_EQ_INT(TRASHFS_ERR_NOT_FOUND, (int)trashfs_open(&vol, "/a.txt", TRASHFS_O_RDONLY, &f));
    HXCHECK_EQ_INT(1, count_entries(&vol, "/"));
    HXCHECK_EQ_INT((int)fi, (int)trashfs_free_inodes(&vol));
    HXCHECK_EQ_INT((int)fb, (int)trashfs_free_blocks(&vol));
    /* onto itself: nothing happens */
    HXCHECK_EQ_INT(TRASHFS_OK, (int)trashfs_rename(&vol, "/b.txt", "/b.txt"));
    check_file(&vol, "/b.txt", "alpha");
    /* a 32-character name, the most a slot holds */
    HXCHECK_EQ_INT(TRASHFS_OK, (int)trashfs_rename(&vol, "/b.txt", "/0123456789abcdef0123456789abcdef"));
    check_file(&vol, "/0123456789abcdef0123456789abcdef", "alpha");
    HXCHECK_EQ_INT(TRASHFS_ERR_INVALID_ARG,
                   (int)trashfs_rename(&vol, "/0123456789abcdef0123456789abcdef", "/0123456789abcdef0123456789abcdefX"));
}

HXTEST(rename_moves_between_dirs) {
    TrashfsVolume vol; fresh(&vol);
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/x", 0));
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/y", 0));
    make_file(&vol, "/x/f", "data");
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_rename(&vol, "/x/f", "/y/g"));
    check_file(&vol, "/y/g", "data");
    HXCHECK_EQ_INT(0, count_entries(&vol, "/x"));
    HXCHECK_EQ_INT(TRASHFS_OK, (int)trashfs_rmdir(&vol, "/x"));
    /* ".." in either path */
    HXCHECK_EQ_INT(TRASHFS_OK, (int)trashfs_rename(&vol, "/y/../y/g", "/y/../h"));
    check_file(&vol, "/h", "data");
}

HXTEST(rename_directory_with_contents) {
    TrashfsVolume vol; fresh(&vol);
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/d", 0));
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/d/e", 0));
    make_file(&vol, "/d/e/deep.txt", "deep");
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/p", 0));
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_rename(&vol, "/d", "/p/moved"));
    check_file(&vol, "/p/moved/e/deep.txt", "deep");
    HXCHECK_EQ_INT(1, count_entries(&vol, "/"));
}

HXTEST(rename_refuses_cycles_and_root) {
    TrashfsVolume vol; fresh(&vol);
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/a", 0));
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/a/b", 0));
    HXCHECK_EQ_INT(TRASHFS_ERR_INVALID_ARG, (int)trashfs_rename(&vol, "/a", "/a/c"));
    HXCHECK_EQ_INT(TRASHFS_ERR_INVALID_ARG, (int)trashfs_rename(&vol, "/a", "/a/b/c"));
    /* ".." that climbs back out is fine */
    HXCHECK_EQ_INT(TRASHFS_OK, (int)trashfs_rename(&vol, "/a/b", "/a/b/../../b"));
    HXCHECK_EQ_INT(TRASHFS_ERR_INVALID_ARG, (int)trashfs_rename(&vol, "/", "/z"));
    HXCHECK_EQ_INT(TRASHFS_ERR_INVALID_ARG, (int)trashfs_rename(&vol, "/a", "/"));
    HXCHECK_EQ_INT(TRASHFS_ERR_NOT_FOUND, (int)trashfs_rename(&vol, "/nope", "/z"));
    HXCHECK_EQ_INT(TRASHFS_ERR_NOT_FOUND, (int)trashfs_rename(&vol, "/a", "/nope/z"));
    HXCHECK_EQ_INT(2, count_entries(&vol, "/"));
}

HXTEST(rename_replaces) {
    TrashfsVolume vol; fresh(&vol);
    make_file(&vol, "/new", "new contents");
    make_file(&vol, "/old", "old contents that use more than one block "
                            "of a hundred and twenty-eight bytes, so that "
                            "freeing them shows up in the free count......");
    uint32_t fi = trashfs_free_inodes(&vol), fb = trashfs_free_blocks(&vol);
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_rename(&vol, "/new", "/old"));
    check_file(&vol, "/old", "new contents");
    HXCHECK_EQ_INT(1, count_entries(&vol, "/"));
    HXCHECK_EQ_INT((int)fi + 1, (int)trashfs_free_inodes(&vol));
    HXCHECK(trashfs_free_blocks(&vol) > fb);

    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/full", 0));
    make_file(&vol, "/full/x", "x");
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/empty", 0));
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/src", 0));
    HXCHECK_EQ_INT(TRASHFS_ERR_IS_DIR, (int)trashfs_rename(&vol, "/old", "/empty"));
    HXCHECK_EQ_INT(TRASHFS_ERR_NOT_DIR, (int)trashfs_rename(&vol, "/src", "/old"));
    HXCHECK_EQ_INT(TRASHFS_ERR_NOT_EMPTY, (int)trashfs_rename(&vol, "/src", "/full"));
    HXCHECK_EQ_INT(TRASHFS_OK, (int)trashfs_rename(&vol, "/src", "/empty"));
    HXCHECK_EQ_INT(3, count_entries(&vol, "/"));   /* old, full, empty */
}

/* An open handle follows its file to the new name. */
HXTEST(rename_keeps_open_handle) {
    TrashfsVolume vol; fresh(&vol);
    TrashfsFile f;
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_open(&vol, "/a", TRASHFS_O_CREAT, &f));
    uint32_t w = 0;
    trashfs_write(&f, "one", 3, &w, 0);
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_rename(&vol, "/a", "/b"));
    trashfs_write(&f, "two", 3, &w, 0);
    trashfs_close(&f);
    check_file(&vol, "/b", "onetwo");
}

/* Churn: renaming back and forth across directories leaks nothing. */
HXTEST(rename_churn_reclaims) {
    TrashfsVolume vol; fresh(&vol);
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/l", 0));
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_mkdir(&vol, "/r", 0));
    make_file(&vol, "/l/f", "f");
    make_file(&vol, "/r/f", "g");   /* the slot it will land on exists once */
    HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_unlink(&vol, "/r/f"));
    uint32_t fi = trashfs_free_inodes(&vol), fb = trashfs_free_blocks(&vol);
    for (int i = 0; i < 100; i++) {
        HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_rename(&vol, "/l/f", "/r/f"));
        HXREQUIRE_EQ_INT(TRASHFS_OK, (int)trashfs_rename(&vol, "/r/f", "/l/f"));
    }
    check_file(&vol, "/l/f", "f");
    HXCHECK_EQ_INT((int)fi, (int)trashfs_free_inodes(&vol));
    HXCHECK_EQ_INT((int)fb, (int)trashfs_free_blocks(&vol));
}

HXTESTS_MAIN()
