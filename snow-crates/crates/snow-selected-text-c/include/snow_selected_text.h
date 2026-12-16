#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SnowSelectedTextRequest SnowSelectedTextRequest;

enum {
    SNOW_SELECTED_TEXT_PENDING = 0,
    SNOW_SELECTED_TEXT_SELECTED = 1,
    SNOW_SELECTED_TEXT_NO_SELECTION = 2,
    SNOW_SELECTED_TEXT_UNSUPPORTED = 3,
    SNOW_SELECTED_TEXT_FAILED = 4,
    SNOW_SELECTED_TEXT_BUSY = 5,
    SNOW_SELECTED_TEXT_TIMED_OUT = 6
};

typedef struct SnowSelectedTextBytes {
    const uint8_t* data;
    size_t length;
} SnowSelectedTextBytes;

/* Submit before activating the translation popup. Only PENDING creates a request.
 * The caller owns the handle and serializes polling and destruction. */
uint32_t snow_selected_text_start(SnowSelectedTextRequest** output);
/* SELECTED borrows UTF-8 bytes until request destruction. Copy by length,
 * including any embedded NUL. Other statuses clear the view. */
uint32_t snow_selected_text_request_poll(SnowSelectedTextRequest* request,
                                         SnowSelectedTextBytes* text);
/* Cancels a pending request without waiting for the worker. NULL is harmless. */
void snow_selected_text_request_destroy(SnowSelectedTextRequest* request);
/* Includes clipboard restoration after cancellation or timeout. */
uint8_t snow_selected_text_service_busy(void);

#ifdef __cplusplus
}
#endif
