#pragma once

/*
 * Close the PS5 WebKit browser cleanly if SceNKWebProcess is running by
 * navigating back to the home screen via libSceShellUIUtil.sprx
 * ("pshomeui:navigateToHome?bootCondition=psButton").
 *
 * Returns 0 if the browser was not running or navigation succeeded, -1 on error.
 */
int wkal_close_browser(void);
