#pragma once

/*
 * Check whether the PS5 WebKit content process (SceNKWebProcess) is currently
 * running. Returns 1 if running, 0 if confirmed absent, or -1 on sysctl/memory
 * error (so callers never mistake a transient error for browser exit).
 */
int wkal_browser_is_running(void);

/*
 * Close the PS5 WebKit browser cleanly if SceNKWebProcess is running by
 * navigating back to the home screen via libSceShellUIUtil.sprx
 * ("pshomeui:navigateToHome?bootCondition=psButton").
 *
 * Returns 0 if the browser was not running or navigation succeeded, -1 on error.
 */
int wkal_close_browser(void);

/*
 * Poll until SceNKWebProcess is no longer running, up to timeout_ms
 * milliseconds (100 ms intervals).
 *
 * Returns 1 if the browser is confirmed closed, 0 if it is still running when
 * the timeout expires.
 */
int wkal_wait_browser_closed(unsigned int timeout_ms);
