#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "installer_support.h"

static const char *test_root;

static const char *mapped(const char *path, char *buf, size_t size) {
    if (strcmp(path, "/user") != 0 && strncmp(path, "/user/", 6) != 0)
        return path;
    int len = snprintf(buf, size, "%s%s", test_root, path);
    assert(len > 0 && (size_t)len < size);
    return buf;
}

int __real_lstat(const char *, struct stat *);
DIR *__real_opendir(const char *);
int __real_unlink(const char *);
int __real_rmdir(const char *);

int __wrap_lstat(const char *path, struct stat *st) {
    char buf[2048];
    return __real_lstat(mapped(path, buf, sizeof(buf)), st);
}

DIR *__wrap_opendir(const char *path) {
    char buf[2048];
    return __real_opendir(mapped(path, buf, sizeof(buf)));
}

int __wrap_unlink(const char *path) {
    char buf[2048];
    return __real_unlink(mapped(path, buf, sizeof(buf)));
}

int __wrap_rmdir(const char *path) {
    char buf[2048];
    return __real_rmdir(mapped(path, buf, sizeof(buf)));
}

/* Native helpers called by webkit_cleaner.c. */
void installer_log(const char *fmt, ...) {
    (void)fmt;
}

int sceUserServiceGetForegroundUser(int *uid) {
    *uid = 42; /* 0x2a */
    return 0;
}

static void mkpath(char *out, size_t size, const char *relative) {
    int len = snprintf(out, size, "%s%s", test_root, relative);
    assert(len > 0 && (size_t)len < size);
}

static void make_dir(const char *relative) {
    char path[2048];
    mkpath(path, sizeof(path), relative);
    assert(mkdir(path, 0755) == 0);
}

static void make_file(const char *relative, const char *content) {
    char path[2048];
    mkpath(path, sizeof(path), relative);
    FILE *file = fopen(path, "wb");
    assert(file != NULL);
    assert(fwrite(content, 1, strlen(content), file) == strlen(content));
    assert(fclose(file) == 0);
}

static int exists(const char *relative) {
    struct stat st;
    return lstat(relative, &st) == 0;
}

static int is_symlink(const char *relative) {
    struct stat st;
    return lstat(relative, &st) == 0 && S_ISLNK(st.st_mode);
}

static void assert_content(const char *relative, const char *expected) {
    char path[2048];
    mkpath(path, sizeof(path), relative);
    char buf[128];
    FILE *file = fopen(path, "rb");
    assert(file != NULL);
    size_t len = fread(buf, 1, sizeof(buf), file);
    assert(fclose(file) == 0);
    assert(len == strlen(expected));
    assert(memcmp(buf, expected, len) == 0);
}

static void make_deep_tree(void) {
    char path[2048] = "/user/home/0000002a/webkit/shell";
    char component[200];
    memset(component, 'd', sizeof(component) - 1);
    component[sizeof(component) - 1] = '\0';

    for (int i = 0; i < 3; i++) {
        size_t used = strlen(path);
        int len = snprintf(path + used, sizeof(path) - used, "/%s", component);
        assert(len > 0 && (size_t)len < sizeof(path) - used);
        make_dir(path);
    }

    size_t used = strlen(path);
    int len = snprintf(path + used, sizeof(path) - used, "/cache");
    assert(len > 0 && (size_t)len < sizeof(path) - used);
    make_file(path, "deep");
    assert(strlen(path) > 512); /* The old 512-byte helper truncated this. */
}

int main(int argc, char **argv) {
    assert(argc == 2);
    test_root = argv[1];

    make_dir("/user");
    make_dir("/user/home");
    make_dir("/user/home/0000002a");
    make_dir("/user/home/0000002a/webkit");
    make_dir("/user/home/0000002a/webkit/shell");
    make_dir("/user/home/0000002a/webkit/shell/nested");
    make_file("/user/home/0000002a/webkit/shell/nested/cache", "cached");
    make_dir("/user/home/0000002b");
    make_file("/user/home/0000002b/keep", "other user");
    make_deep_tree();

    /* A symlink inside the shell must be removed, not followed. */
    char link_path[2048];
    mkpath(link_path, sizeof(link_path),
           "/user/home/0000002a/webkit/shell/outside");
    assert(symlink("/user/home/0000002b", link_path) == 0);

    assert(installer_clear_webkit_data() == 0);
    assert(exists("/user/home/0000002a/webkit/shell"));
    assert(!exists("/user/home/0000002a/webkit/shell/nested"));
    assert(!exists("/user/home/0000002a/webkit/shell/outside"));
    assert(!is_symlink("/user/home/0000002a/webkit/shell/outside"));
    assert(exists("/user/home/0000002b/keep"));
    assert_content("/user/home/0000002b/keep", "other user");

    /* An over-long path (>= 1024 bytes) must be rejected without truncation. */
    {
        char levels[5][2048];
        char path[2048] = "/user/home/0000002a/webkit/shell";
        char component[200];
        memset(component, 'x', sizeof(component) - 1);
        component[sizeof(component) - 1] = '\0';

        for (int i = 0; i < 5; i++) {
            size_t used = strlen(path);
            int len = snprintf(path + used, sizeof(path) - used, "/%s", component);
            assert(len > 0 && (size_t)len < sizeof(path) - used);
            make_dir(path);
            strcpy(levels[i], path);
        }
        assert(strlen(path) >= 1024);
        make_file("/user/home/0000002a/webkit/shell/sibling", "clean me");

        assert(installer_clear_webkit_data() == -1);
        assert(!exists("/user/home/0000002a/webkit/shell/sibling"));
        assert(exists(levels[4]));

        for (int i = 4; i >= 0; i--) {
            char real_dir[2048];
            mkpath(real_dir, sizeof(real_dir), levels[i]);
            assert(__real_rmdir(real_dir) == 0);
        }
    }

    /* If webkit/shell itself is a symlink, refuse to traverse it and fail. */
    char shell_path[2048];
    mkpath(shell_path, sizeof(shell_path),
           "/user/home/0000002a/webkit/shell");
    assert(rmdir(shell_path) == 0);
    assert(symlink("/user/home/0000002b", shell_path) == 0);
    assert(installer_clear_webkit_data() == -1);
    assert(is_symlink("/user/home/0000002a/webkit/shell"));
    assert(exists("/user/home/0000002b/keep"));
    assert_content("/user/home/0000002b/keep", "other user");

    /* A missing shell is harmless. */
    assert(unlink(shell_path) == 0);
    assert(installer_clear_webkit_data() == 0);
    assert(exists("/user/home/0000002b/keep"));

    puts("webkit cleaner hardening passed: symlinks are not followed and long paths are rejected");
    return 0;
}
