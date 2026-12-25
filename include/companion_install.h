#pragma once

/* Optional bundled companion shortcut installer (e.g. PS5 Nano Store).
 *
 * When a profile configures `companion_installer`, installer.elf embeds a
 * pinned, SHA-256-verified copy of that companion installer ELF and executes
 * it after installing the primary shortcut whenever the companion is missing,
 * legacy, from a different repository, or older than the bundled release.
 */

enum {
    WKAL_COMPANION_SKIPPED = 0,
    WKAL_COMPANION_INSTALLED = 1,
    WKAL_COMPANION_FAILED = -1,
};

/* Parse a leading positive decimal integer from a tag or version string
 * (e.g. "v2" -> 2, "12" -> 12, "3-dev-abc" -> 3). Returns 0 if invalid. */
unsigned long wkal_companion_parse_version_num(const char *str);

/* Inspect <apps_root>/<title_id>/sce_sys/{param.json,nano_meta.txt} and return:
 *   1 if the companion shortcut should be installed/upgraded (not installed,
 *     missing/legacy metadata, mismatched profile_id or repo, or installed
 *     numeric version < bundled_tag numeric version),
 *   0 if already installed from expected_repo/expected_profile at the same or
 *     newer version (never downgrades a newer installed companion).
 */
int wkal_companion_should_install(const char *apps_root,
                                  const char *title_id,
                                  const char *expected_profile,
                                  const char *expected_repo,
                                  const char *bundled_tag);

/* Verify that <apps_root>/<title_id> is genuinely installed and up to date
 * (non-empty param.json AND nano_meta.txt matching profile/repo/version).
 * Returns 1 if verified, 0 otherwise. */
int wkal_companion_verify_installed(const char *apps_root,
                                    const char *title_id,
                                    const char *expected_profile,
                                    const char *expected_repo,
                                    const char *bundled_tag);

#ifndef WKAL_COMPANION_HOST_TEST
/* Run the embedded companion installer ELF on PS5 if needed.
 * Returns WKAL_COMPANION_INSTALLED, WKAL_COMPANION_SKIPPED, or WKAL_COMPANION_FAILED. */
int wkal_companion_install_if_needed(void);
#endif
