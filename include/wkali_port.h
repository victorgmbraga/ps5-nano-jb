#pragma once

#if defined(__has_include)
#  if __has_include("wkali_profile.h")
#    include "wkali_profile.h"
#  endif
#endif

/* Arbitrary loopback port chosen to avoid colliding with other homebrew HTTP
 * servers (must match the deeplink in assets/param.json). */
#ifndef WKALI_PORT
#define WKALI_PORT 18182
#endif
