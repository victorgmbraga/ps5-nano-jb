/*
 * Hardened WebKit data cleaner.
 *
 * The shared installer helper in ps5-webkit-remote-loader follows symlinks
 * and truncates paths while recursively deleting the browser's WebKit shell.
 * This product-specific implementation keeps the same entry point but uses
 * lstat(), refuses to traverse links, and rejects over-long paths. The shared
 * helper should receive the same treatment upstream.
 */

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "installer_support.h"
#include "installer_config.h"
#include "webkit_cleaner.h"

#define WKAL_USER_HOME_BASE "/user/home"
#define WKAL_CLEANER_MAX_PATH 1024
#define WKAL_CLEANER_MAX_DEPTH 32

static int child_path(char *out, size_t out_size, const char *dir,
                      const char *name) {
    int len = snprintf(out, out_size, "%s/%s", dir, name);
    if (len < 0 || (size_t)len >= out_size) {
        installer_log(INSTALLER_LOG_PREFIX " Path too long: %s/%s\n", dir, name);
        return -1;
    }
    return 0;
}

static int rm_rf_contents(const char *dir_path, int depth) {
    if (depth >= WKAL_CLEANER_MAX_DEPTH) {
        installer_log(INSTALLER_LOG_PREFIX " Directory nesting too deep: %s\n", dir_path);
        return -1;
    }

    DIR *dir = opendir(dir_path);
    if (!dir)
        return -1;

    int ret = 0;
    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 ||
            strcmp(entry->d_name, "..") == 0)
            continue;

        char path[WKAL_CLEANER_MAX_PATH];
        if (child_path(path, sizeof(path), dir_path, entry->d_name) != 0) {
            ret = -1;
            continue;
        }

        struct stat st;
        if (lstat(path, &st) != 0) {
            ret = -1;
            continue;
        }

        if (S_ISLNK(st.st_mode)) {
            /* Delete the link itself; never walk into its target. */
            if (unlink(path) != 0)
                ret = -1;
        } else if (S_ISDIR(st.st_mode)) {
            if (rm_rf_contents(path, depth + 1) != 0)
                ret = -1;
            if (rmdir(path) != 0)
                ret = -1;
        } else if (unlink(path) != 0) {
            ret = -1;
        }
    }

    closedir(dir);
    return ret;
}

int installer_clear_webkit_data(void) {
    /* Only the foreground (signed-in) user's data is cleared. */
    extern int sceUserServiceGetForegroundUser(int *);
    int user_id = -1;
    if (sceUserServiceGetForegroundUser(&user_id) != 0 || user_id <= 0) {
        installer_log(INSTALLER_LOG_PREFIX " Cannot determine current user\n");
        return -1;
    }

    char shell_path[WKAL_CLEANER_MAX_PATH];
    int len = snprintf(shell_path, sizeof(shell_path),
                       "%s/%08x/webkit/shell", WKAL_USER_HOME_BASE,
                       (unsigned int)user_id);
    if (len < 0 || (size_t)len >= sizeof(shell_path)) {
        installer_log(INSTALLER_LOG_PREFIX " WebKit shell path too long\n");
        return -1;
    }

    struct stat st;
    if (lstat(shell_path, &st) != 0) {
        if (errno == ENOENT) {
            installer_log(INSTALLER_LOG_PREFIX
                          " No webkit/shell for current user %08x, nothing to clear\n",
                          (unsigned int)user_id);
            return 0;
        }
        installer_log(INSTALLER_LOG_PREFIX
                      " Cannot inspect %s (errno=%d)\n",
                      shell_path, errno);
        return -1;
    }

    if (!S_ISDIR(st.st_mode)) {
        installer_log(INSTALLER_LOG_PREFIX
                      " webkit/shell for user %08x is not a directory; refusing to follow it\n",
                      (unsigned int)user_id);
        return -1;
    }

    installer_log(INSTALLER_LOG_PREFIX " Clearing %s ...\n", shell_path);
    if (rm_rf_contents(shell_path, 0) == 0) {
        installer_log(INSTALLER_LOG_PREFIX
                      " Cleared webkit/shell for current user %08x\n",
                      (unsigned int)user_id);
        return 0;
    }

    installer_log(INSTALLER_LOG_PREFIX " Errors clearing %s\n", shell_path);
    return -1;
}
