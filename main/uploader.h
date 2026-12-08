// Uploads to the AWEKAS-format receiver and to Weather Underground.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { SVC_AWEKAS = 0, SVC_WU = 1, SVC_COUNT } upload_service_t;

typedef struct {
    bool     enabled;
    int      last_code;        // HTTP status, or negative esp_err on transport failure
    int64_t  last_attempt_us;  // esp_timer time, 0 = never
    int64_t  last_ok_us;
    uint32_t ok;
    uint32_t fail;
    uint32_t consecutive_fail;
    char     msg[64];          // response body or error text
} upload_status_t;

void uploader_start(void);
void uploader_get_status(upload_service_t svc, upload_status_t *out);
// True when every enabled service is succeeding (or has not been tried yet).
bool uploader_healthy(void);
