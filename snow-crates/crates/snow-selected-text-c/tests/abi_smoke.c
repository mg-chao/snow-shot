#include "snow_selected_text.h"
#include <assert.h>

int main(void) {
    /* Exercise the real bundle without accessing the foreground application or clipboard. */
    const uint8_t byte = 0;
    SnowSelectedTextBytes bytes = {&byte, 1};
    assert(snow_selected_text_start(NULL) == SNOW_SELECTED_TEXT_FAILED);
    assert(snow_selected_text_request_poll(NULL, &bytes) == SNOW_SELECTED_TEXT_FAILED);
    assert(bytes.data == NULL && bytes.length == 0);
    assert(snow_selected_text_request_poll(NULL, NULL) == SNOW_SELECTED_TEXT_FAILED);
    snow_selected_text_request_destroy(NULL);
    assert(snow_selected_text_service_busy() == 0);
    return 0;
}
