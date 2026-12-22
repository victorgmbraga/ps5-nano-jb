#include <assert.h>
#include <stddef.h>
#include "http_policy.h"
#include "wkali_port.h"

#define STR_HELPER(x) #x
#define STR(x) STR_HELPER(x)

#define EXPECTED_ORIGIN "http://127.0.0.1:" STR(WKALI_PORT)
#define EVIL_ORIGIN "http://127.0.0.1:" STR(WKALI_PORT) ".evil"

int main(void) {
    /* Same-origin / non-browser requests do not send Origin. */
    assert(wkal_origin_allowed(NULL));
    assert(wkal_origin_allowed(""));
    assert(wkal_origin_allowed(EXPECTED_ORIGIN));
    assert(!wkal_origin_allowed("https://manuals.playstation.net"));
    assert(!wkal_origin_allowed("https://example.com"));
    assert(!wkal_origin_allowed(EVIL_ORIGIN));

    /* Another shortcut's loopback port must be rejected. */
#if WKALI_PORT != 18181
    assert(!wkal_origin_allowed("http://127.0.0.1:18181"));
#endif
#if WKALI_PORT != 18182
    assert(!wkal_origin_allowed("http://127.0.0.1:18182"));
#endif

    /* Actions require POST, an allowed origin, and the request marker. */
    assert(wkal_action_allowed("POST", NULL, "1"));
    assert(wkal_action_allowed("POST", EXPECTED_ORIGIN, "1"));
    assert(!wkal_action_allowed("GET", NULL, "1"));
    assert(!wkal_action_allowed("PUT", NULL, "1"));
    assert(!wkal_action_allowed("POST", "https://example.com", "1"));
    assert(!wkal_action_allowed("POST", NULL, NULL));
    assert(!wkal_action_allowed("POST", NULL, "0"));

    return 0;
}
