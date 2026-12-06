#include <string.h>
#include <strings.h> // strcasecmp (graph backfill state parsing)
#include <stdlib.h>
#include <stdbool.h>
#include <time.h>
#include "esp_log.h"
#include "f-integrations.h"
#include "frixos.h"
#include "f-reboot.h"
#include "esp_timer.h"
#include "esp_http_client.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_tls.h"     // Added for TLS types
#include "mbedtls/ssl.h" // Added for mbedTLS configuration
#include "f-wifi.h"
#include "f-membuffer.h" // Added for shared buffer management
#include "f-json.h"
#include "f-display.h"
#include "f-dexcom.h"
#include "f-stocks.h"
#include "f-freestyle.h"
#include "f-nightscout.h"
#include "f-graph.h"
#include "f-wu.h"

static const char *TAG = "f-integrations";

// Token management functions
bool init_integration_token(integration_token_t *token, const char *name, const char *entity, const char *path)
{
    if (token == NULL || name == NULL || entity == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "init_token: token/name/entity required");
        return false;
    }

    // Initialize to zero
    memset(token, 0, sizeof(integration_token_t));

    // Allocate and copy name
    size_t name_len = strlen(name) + 1;
    token->name = (char *)malloc(name_len);
    if (token->name == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Token name alloc failed");
        return false;
    }
    strcpy(token->name, name);

    // Allocate and copy entity
    size_t entity_len = strlen(entity) + 1;
    token->entity = (char *)malloc(entity_len);
    if (token->entity == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Token entity alloc failed");
        free(token->name);
        token->name = NULL;
        return false;
    }
    strcpy(token->entity, entity);

    // Allocate and copy path (if provided, otherwise use "state" as default)
    const char *path_str = (path != NULL && path[0] != '\0') ? path : "state";
    size_t path_len = strlen(path_str) + 1;
    token->path = (char *)malloc(path_len);
    if (token->path == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Token path alloc failed");
        free(token->entity);
        free(token->name);
        token->entity = NULL;
        token->name = NULL;
        return false;
    }
    strcpy(token->path, path_str);

    // Initialize value to "-"
    strcpy(token->value, "-");
    token->decimals = -1;

    return true;
}

// Strips a trailing ".N" (N = 0..6) decimals suffix from an HA token part and returns N, or -1.
// Entity ids and JSON keys never end in ".<digit>", but an entity id keeps its own dot: a bare
// entity needs one more dot before the suffix (sensor.power.1, not sensor.1).
int take_decimals_suffix(char *s, bool keep_one_dot)
{
    size_t n = strlen(s);
    if (n < 3 || s[n - 2] != '.' || s[n - 1] < '0' || s[n - 1] > '6')
        return -1;
    if (keep_one_dot && memchr(s, '.', n - 2) == NULL)
        return -1;
    s[n - 2] = '\0';
    return s[n - 1] - '0';
}

// Rounds a numeric value to `decimals` places in place; text values are left as they are.
static void apply_token_decimals(char *value, size_t size, int decimals)
{
    if (decimals < 0)
        return;
    char *end = NULL;
    double v = strtod(value, &end);
    if (end == value)
        return;
    while (*end == ' ')
        end++;
    if (*end != '\0')
        return;
    char buf[32];
    snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    // -0.04 rounds to "-0" or "-0.0"; show it without the sign.
    const char *out = buf;
    if (buf[0] == '-' && strspn(buf + 1, "0.") == strlen(buf + 1))
        out = buf + 1;
    snprintf(value, size, "%s", out);
}

void free_integration_token(integration_token_t *token)
{
    if (token == NULL)
    {
        return;
    }

    if (token->name != NULL)
    {
        free(token->name);
        token->name = NULL;
    }

    if (token->entity != NULL)
    {
        free(token->entity);
        token->entity = NULL;
    }

    if (token->path != NULL)
    {
        free(token->path);
        token->path = NULL;
    }

    free(token);
}

void free_integration_tokens_array(integration_token_t *tokens, int count)
{
    if (tokens == NULL)
    {
        return;
    }

    // Free dynamic fields for each token
    for (int i = 0; i < count; i++)
    {
        if (tokens[i].name != NULL)
        {
            free(tokens[i].name);
            tokens[i].name = NULL;
        }
        if (tokens[i].entity != NULL)
        {
            free(tokens[i].entity);
            tokens[i].entity = NULL;
        }
        if (tokens[i].path != NULL)
        {
            free(tokens[i].path);
            tokens[i].path = NULL;
        }
    }

    // Free the array itself
    free(tokens);
}

// Global variables for integrations
integration_token_t *integration_active_tokens[AVAILABLE_INTEGRATIONS] = {NULL}; // Dynamic array of tokens for each integration
int integration_active_tokens_count[AVAILABLE_INTEGRATIONS] = {0};               // Number of active tokens for each integration
int integration_active[AVAILABLE_INTEGRATIONS] = {0};                            // Whether each integration is active
time_t integration_last_update[AVAILABLE_INTEGRATIONS] = {0};                    // Last update time for each integration
bool integration_tokens_updated = false;

// Timer for integration updates
#define INTEGRATION_UPDATE_INTERVAL_MS (30 * 1000) // 30 seconds
esp_timer_handle_t integration_timer = NULL;

// Dynamic response buffer
static char *ha_response_buffer = NULL;
static int ha_response_len = 0;

// Task handle for integration updates
static TaskHandle_t integration_update_task_handle = NULL;
const int32_t int_update_secs = 60; // update timer should tick every 60 seconds

/** After ESP_ERR_HTTP_CONNECT / CONNECTING, skip HA until this wall time (see fetch_ha_entity). */
static time_t ha_http_connect_backoff_until = 0;
/** Set by schedule_parse_integrations(); the integration task rebuilds the token lists. */
static volatile bool integrations_reparse_requested = false;
static void reparse_integration_tokens(void);
/** Set when a HA entity hit connect error; skip remaining entities this cycle. */
static bool ha_abort_remaining_tokens = false;
/** Freestyle backoff after failed fetches; cleared on success and on a settings change. */
static uint8_t freestyle_failures = 0;
static time_t freestyle_retry_after = 0;
/** Dexcom backoff, same rules: a failing fetch retried every minute fragmented the heap. */
static uint8_t dexcom_failures = 0;
static time_t dexcom_retry_after = 0;

// One TLS session at a time, device-wide. Recursive so nested helpers can re-take it.
static SemaphoreHandle_t ssl_connection_semaphore = NULL;
#define SSL_SEMAPHORE_TIMEOUT_MS (30 * 1000)    // 30 seconds timeout
// mbedtls allocates the input record buffer (IN_CONTENT_LEN 16384 + overhead) in one block.
#define TLS_MIN_FREE_BLOCK (17 * 1024)
static const char *ssl_semaphore_holder = NULL; // Track which function currently holds the semaphore
static int ssl_semaphore_depth = 0;             // Only touched by the holder

// Boot gate: a TLS session (36-49 KB) started while httpd/mDNS/LVGL are still
// allocating starved the WiFi driver and aborted the boot.
static EventGroupHandle_t ssl_startup_gate = NULL;
#define SSL_STARTUP_GATE_BIT BIT0
#define SSL_STARTUP_GATE_MAX_WAIT_MS (60 * 1000)
static volatile uint32_t ssl_low_memory_skips = 0;
// Restart when every TLS attempt has been skipped for low memory this long.
// Each tls_starved restart in a row doubles the wait (30 min ... 8 h), so a
// device whose heap keeps fragmenting stops restarting every hour.
#define TLS_STARVED_RESTART_US (30LL * 60 * 1000000)
#define TLS_STARVED_MAX_SHIFT 4
static int64_t tls_last_ok_us = 0; // boot counts as OK; written under the SSL lock

// The web server waits for the first fetch round (see f-provisioning.c).
static EventGroupHandle_t boot_round = NULL;

void boot_round_done(uint32_t bits)
{
    if (boot_round != NULL)
        xEventGroupSetBits(boot_round, bits);
}

bool boot_round_wait(uint32_t timeout_ms)
{
    const EventBits_t all = BOOT_ROUND_WEATHER | BOOT_ROUND_INTEGRATIONS;
    if (boot_round == NULL)
        return true;
    return (xEventGroupWaitBits(boot_round, all, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeout_ms)) & all) == all;
}

uint32_t ssl_low_memory_skip_count(void)
{
    return ssl_low_memory_skips;
}

void ssl_startup_gate_open(void)
{
    if (ssl_startup_gate != NULL)
    {
        xEventGroupSetBits(ssl_startup_gate, SSL_STARTUP_GATE_BIT);
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "TLS startup gate open");
    }
}

bool acquire_ssl_semaphore(const char *function_name)
{
    if (ssl_connection_semaphore == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "SSL semaphore not initialized");
        return false;
    }

    // Proceed anyway after the max wait so a stalled boot never blocks TLS forever.
    if (ssl_startup_gate != NULL &&
        !(xEventGroupWaitBits(ssl_startup_gate, SSL_STARTUP_GATE_BIT, pdFALSE, pdTRUE,
                              pdMS_TO_TICKS(SSL_STARTUP_GATE_MAX_WAIT_MS)) & SSL_STARTUP_GATE_BIT))
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "TLS startup gate still closed after %ds, proceeding (%s)",
                    SSL_STARTUP_GATE_MAX_WAIT_MS / 1000, function_name ? function_name : "?");
        xEventGroupSetBits(ssl_startup_gate, SSL_STARTUP_GATE_BIT);
    }

    if (xSemaphoreTakeRecursive(ssl_connection_semaphore, pdMS_TO_TICKS(SSL_SEMAPHORE_TIMEOUT_MS)) != pdTRUE)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "SSL lock timeout %ds (held by %s)",
                    SSL_SEMAPHORE_TIMEOUT_MS / 1000, ssl_semaphore_holder ? ssl_semaphore_holder : "unknown");
        return false;
    }

    if (ssl_semaphore_depth == 0)
    {
        size_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
        int64_t now_us = esp_timer_get_time();
        if (largest < TLS_MIN_FREE_BLOCK)
        {
            xSemaphoreGiveRecursive(ssl_connection_semaphore);
            ssl_low_memory_skips++;
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "SSL skip %s: largest block %u < %u",
                        function_name ? function_name : "?", (unsigned)largest, (unsigned)TLS_MIN_FREE_BLOCK);
            // Fragmentation never heals on its own; only a restart frees the heap.
            uint32_t streak = f_reboot_streak("tls_starved");
            int64_t starved_limit_us = TLS_STARVED_RESTART_US << (streak < TLS_STARVED_MAX_SHIFT ? streak : TLS_STARVED_MAX_SHIFT);
            if (!ota_update_in_progress && now_us - tls_last_ok_us > starved_limit_us)
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "No TLS for %d min (largest block %u), restarting",
                            (int)((now_us - tls_last_ok_us) / 60000000LL), (unsigned)largest);
                char detail[24];
                snprintf(detail, sizeof(detail), "largest %u streak %u", (unsigned)largest, (unsigned)streak);
                vTaskDelay(pdMS_TO_TICKS(100));
                f_reboot_restart("tls_starved", detail);
            }
            return false;
        }
        tls_last_ok_us = now_us;
        ssl_semaphore_holder = function_name;
    }
    ssl_semaphore_depth++;
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "SSL lock %s", function_name ? function_name : "?");
    return true;
}

void release_ssl_semaphore(void)
{
    if (ssl_connection_semaphore == NULL ||
        xSemaphoreGetMutexHolder(ssl_connection_semaphore) != xTaskGetCurrentTaskHandle())
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "SSL release by non-holder");
        return;
    }

    const char *holder = ssl_semaphore_holder;
    if (--ssl_semaphore_depth == 0)
        ssl_semaphore_holder = NULL;
    xSemaphoreGiveRecursive(ssl_connection_semaphore);
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "SSL semaphore released by %s", holder ? holder : "unknown");
}

// Called for every TLS handshake in the firmware, so it is the place to catch unlocked ones.
esp_err_t custom_crt_bundle_attach(void *conf)
{
    if (ssl_connection_semaphore != NULL &&
        xSemaphoreGetMutexHolder(ssl_connection_semaphore) != xTaskGetCurrentTaskHandle())
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "TLS handshake without SSL lock (task %s)", pcTaskGetName(NULL));
    }

    mbedtls_ssl_config *ssl_conf = (mbedtls_ssl_config *)conf;
    mbedtls_ssl_conf_authmode(ssl_conf, MBEDTLS_SSL_VERIFY_NONE); // No certificate verification

    // Attach certificate bundle even though we're not verifying
    // This is needed for SSL context setup - the bundle provides root CAs
    // but we set VERIFY_NONE so they won't actually be checked
    esp_err_t ret = esp_crt_bundle_attach(conf);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Cert bundle attach failed: %s", esp_err_to_name(ret));
        // Continue anyway since we're not verifying certificates
        return ESP_OK;
    }
    return ESP_OK;
}

// Function to check stack usage
static void check_stack_usage(void)
{
    size_t free_stack_bytes = uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
    size_t free_heap = heap_caps_get_free_size(MALLOC_CAP_8BIT);

    // Display the stack usage for the current task and task name
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Task %s FREE: Stack %u bytes, heap %u",
                pcTaskGetName(NULL),
                (unsigned)free_stack_bytes,
                (unsigned)free_heap);

    if (free_stack_bytes < STACK_WARNING_THRESHOLD)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Low stack: %u bytes", (unsigned)free_stack_bytes);
    }
}

// HTTP event handler for HA requests
static esp_err_t ha_http_event_handler(esp_http_client_event_t *evt)
{
    switch (evt->event_id)
    {
    case HTTP_EVENT_ERROR:
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HTTP error");
        ha_response_len = 0;
        break;
    case HTTP_EVENT_ON_DATA:
        // Ensure we have a valid buffer and the data will fit
        if (ha_response_buffer == NULL)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Response buffer null");
            return ESP_FAIL;
        }

        // Check if we have enough space
        if (evt->data_len <= 0 || ha_response_len < 0 ||
            (ha_response_len + evt->data_len) >= HTTP_BUFFER_SIZE)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Buffer overflow prevented: len=%d, data_len=%d, max=%d",
                        ha_response_len, evt->data_len, HTTP_BUFFER_SIZE);
            ha_response_len = 0;
            return ESP_FAIL;
        }

        // Safe to copy the data
        memcpy(ha_response_buffer + ha_response_len, evt->data, evt->data_len);
        ha_response_len += evt->data_len;
        ha_response_buffer[ha_response_len] = '\0';
        break;
    case HTTP_EVENT_ON_FINISH:
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "HA HTTP done");
        break;
    default:
        break;
    }
    return ESP_OK;
}

// One client for the whole HA token loop. Same idea as dexcom_client: do not
// init/cleanup per token. Connection: keep-alive (not close) so tokens that
// share eeprom_ha_url reuse the TLS session. Discarded at the end of the cycle
// so the TLS block is free before stocks, CGM, or weather.
//
// A single multi-entity body does not fit the 4 KB shared buffer. Each
// /api/states document includes attributes; one climate or media player is
// often already past 1 KB, and a dozen tokens overflow. Streaming every state
// in the HA instance would not finish inside the 5 s client timeout this
// backoff is built around. Each token stays one GET, scanned with
// get_value_from_JSON_string — not a cJSON parse of a multi-entity blob.
static esp_http_client_handle_t ha_client = NULL;
/** True while this task holds the SSL semaphore for ha_client. */
static bool ha_ssl_held = false;

static void ha_client_discard(void)
{
    if (ha_client)
    {
        esp_http_client_cleanup(ha_client);
        ha_client = NULL;
    }
    if (ha_ssl_held)
    {
        release_ssl_semaphore();
        ha_ssl_held = false;
    }
}

static bool ha_client_ensure(void)
{
    if (ha_client)
        return true;

    if (!ha_ssl_held)
    {
        if (!acquire_ssl_semaphore("fetch_ha_entity"))
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "SSL lock failed (HA fetch)");
            return false;
        }
        ha_ssl_held = true;
    }

    // Base URL only; each token replaces the path via esp_http_client_set_url.
    // Same host and port does not close the socket (IDF closes on host/port change).
    esp_http_client_config_t config = {
        .url = eeprom_ha_url,
        .event_handler = ha_http_event_handler,
        // Keep the per-attempt budget short so a stalled HA can't tie up the radio
        // and CPU for ages. We retry on the next 60s integration cycle anyway.
        .timeout_ms = 5000,
        // Match download_file() in f-ota.c. 4096/4096 RX/TX made
        // esp_http_client_init fail when free heap was low.
        .buffer_size = 2048,
        .buffer_size_tx = 512,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .crt_bundle_attach = custom_crt_bundle_attach,
        // Offer TLS 1.3, accept 1.2: HA's Modern SSL profile is 1.3 only (issue #235).
        .tls_version = ESP_TLS_VER_ANY,
        .method = HTTP_METHOD_GET,
    };

    ha_client = esp_http_client_init(&config);
    if (ha_client == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to initialize HTTP client");
        vTaskDelay(pdMS_TO_TICKS(100)); // Add a small delay before retry
        ha_client = esp_http_client_init(&config);
        if (ha_client == NULL)
        {
            // Init does no I/O; a NULL here is almost always an unparsable URL
            // (no http:// or https://, stray spaces), so show it in the log.
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HA client init failed, check URL [%s]", eeprom_ha_url);
            ha_client_discard();
            return false;
        }
    }

    return true;
}

// Function to fetch a single HA entity value on the cycle's shared client.
// Does not close ha_client. The token loop calls ha_client_discard() when done.
static bool fetch_ha_entity(integration_token_t *token)
{
    if (!token || !token->entity || !token->entity[0])
    {
        return false;
    }

    // Check WiFi connection before proceeding
    if (!is_wifi_connected())
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "WiFi not connected, skipping HA entity fetch");
        return false;
    }

    if (!ha_client_ensure())
    {
        return false;
    }

    // Get shared buffer for HA response
    ha_response_buffer = get_shared_buffer(HTTP_BUFFER_SIZE, "HA_HTTP");
    if (ha_response_buffer == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HA response buffer failed");
        return false;
    }

    char urlstr[URL_BUFFER_SIZE];
    snprintf(urlstr, URL_BUFFER_SIZE, "%s/api/states/%s", eeprom_ha_url, token->entity);

    // Single attempt per token per cycle. The integration task wakes again
    // every int_update_secs (60s); piling on multiple SSL handshakes against
    // a sick HA inside one cycle hurts the radio/CPU more than it helps.
    bool success = false;

    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Fetching HA entity %s for path %s", token->entity, token->path);

    // Drop the previous token's body so a short or empty response cannot
    // reuse it. set_url on a host change deletes Authorization, so set headers
    // after the URL.
    ha_response_len = 0;
    ha_response_buffer[0] = '\0';
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "HA HTTP %s", urlstr);

    if (esp_http_client_set_url(ha_client, urlstr) != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HA URL failed");
        release_shared_buffer(ha_response_buffer);
        ha_response_buffer = NULL;
        return false;
    }

    char auth_header[AUTH_BUFFER_SIZE];
    snprintf(auth_header, AUTH_BUFFER_SIZE, "Bearer %.240s", eeprom_ha_token);
    esp_http_client_set_method(ha_client, HTTP_METHOD_GET);
    esp_http_client_set_header(ha_client, "Authorization", auth_header);
    esp_http_client_set_header(ha_client, "Content-Type", "application/json");
    // keep-alive: Connection: close would drop TLS after this GET.
    esp_http_client_set_header(ha_client, "Connection", "keep-alive");

    esp_err_t err = esp_http_client_perform(ha_client);
    if (err == ESP_OK)
    {
        int status_code = esp_http_client_get_status_code(ha_client);
        if (status_code == 200)
        {
            // Parse JSON response
            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "HA response: %s", ha_response_buffer);

            char value_buffer[64];
            char *value = get_value_from_JSON_string(ha_response_buffer, token->path, value_buffer, sizeof(value_buffer), NULL);

            if (strcmp(value, "-") != 0)
            {
                // Remove quotes from beginning/end if present
                char *start = value;
                size_t len = strlen(value);
                ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "HA value [%s] len %d", value, len);
                if (len > 0 && (value[0] == '"' || value[0] == '\''))
                {
                    start++;
                    len--;
                }
                if (len > 0 && (start[len - 1] == '"' || start[len - 1] == '\''))
                {
                    start[len - 1] = '\0'; // len-1 is already \0, len-2 should be "
                    len--;
                }
                // Ensure we have a valid length after quote removal
                if (len > 0)
                {
                    size_t copy_len = min(len, sizeof(token->value) - 1);
                    strncpy(token->value, start, copy_len);
                    token->value[copy_len] = '\0';
                    apply_token_decimals(token->value, sizeof(token->value), token->decimals);
                }
                else
                {
                    strcpy(token->value, "-");
                }
                success = true;
                ha_http_connect_backoff_until = 0;
                ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "HA %s %s=%s",
                            token->entity, token->path, token->value);
            }
            else
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HA invalid value path %s", token->path);
            }
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HA status %d", status_code);
        }
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HA request failed: %s", esp_err_to_name(err));

        // Any transport-level failure: don't keep hammering. Most likely HA is
        // down or the link is bad — and retrying repeatedly inside one cycle
        // is exactly what made the device unreachable to ping. Skip the rest
        // of this cycle and back off for at least 30s. The socket is dead, so
        // drop the shared client before the loop's inter-token delay.
        time_t now = time(NULL);
        ha_http_connect_backoff_until = now + 30;
        ha_abort_remaining_tokens = true;
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "HA transport error (%s); backing off 30s",
                    esp_err_to_name(err));
        release_shared_buffer(ha_response_buffer);
        ha_response_buffer = NULL;
        ha_client_discard();
        return false;
    }

    // Release the shared buffer before returning. Leave ha_client open.
    release_shared_buffer(ha_response_buffer);
    ha_response_buffer = NULL;

    return success;
}

// Task function for integration updates
/*
 * Generic graph backfill. When a graph element is first enabled with backfill
 * requested and an empty ring, seed history from Home Assistant's
 * /api/history/period endpoint (best-effort, one-shot). Tokens without a
 * history source (weather/stock/CGM in this build) just self-sample.
 */

// Days from civil date (Howard Hinnant's algorithm), then to Unix epoch (UTC).
static time_t graph_civil_to_epoch(int y, int m, int d, int hh, int mm, int ss)
{
    y -= (m <= 2);
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long days = (long)(era * 146097 + (int)doe - 719468);
    return (time_t)days * 86400 + hh * 3600 + mm * 60 + ss;
}

// Parse an HA ISO8601 timestamp ("2026-06-21T12:34:56.789+00:00" / "...Z").
// Returns UTC epoch, or 0 on parse failure.
static time_t graph_parse_iso8601(const char *s)
{
    int y, mo, d, hh, mi, ss;
    if (sscanf(s, "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &hh, &mi, &ss) != 6)
        return 0;
    time_t t = graph_civil_to_epoch(y, mo, d, hh, mi, ss);
    // Apply the timezone offset if present (so the result is true UTC).
    const char *p = strchr(s, 'T');
    if (p)
    {
        const char *z = strpbrk(p, "+-");
        if (z)
        {
            int oh = 0, om = 0;
            if (sscanf(z + 1, "%d:%d", &oh, &om) >= 1)
            {
                long off = (long)oh * 3600 + (long)om * 60;
                t += (*z == '+') ? -off : off;
            }
        }
    }
    return t;
}

// Convert an HA state string to a number for plotting. Booleans -> 1/0.
// Returns false for unavailable/unknown/non-numeric (treated as a gap).
static bool graph_parse_state(const char *s, float *out)
{
    if (!s || !s[0] || !strcmp(s, "-") || !strcasecmp(s, "unavailable") || !strcasecmp(s, "unknown"))
        return false;
    if (!strcasecmp(s, "on") || !strcasecmp(s, "true") || !strcasecmp(s, "open") || !strcasecmp(s, "home"))
    {
        *out = 1.0f;
        return true;
    }
    if (!strcasecmp(s, "off") || !strcasecmp(s, "false") || !strcasecmp(s, "closed") || !strcasecmp(s, "away"))
    {
        *out = 0.0f;
        return true;
    }
    char *end = NULL;
    float v = strtof(s, &end);
    if (end == s)
        return false;
    *out = v;
    return true;
}

// Keep-tail HTTP event handler: when the response exceeds the buffer, drop the
// OLDEST bytes so the most recent history survives (graph_backfill bins by
// timestamp, so the newest window is what we want to keep).
static esp_err_t graph_hist_event_handler(esp_http_client_event_t *evt)
{
    if (evt->event_id != HTTP_EVENT_ON_DATA || ha_response_buffer == NULL)
        return ESP_OK;
    int cap = HTTP_BUFFER_SIZE - 1;
    const char *src = (const char *)evt->data;
    int n = evt->data_len;
    if (n <= 0)
        return ESP_OK;
    if (n >= cap)
    {
        src += (n - cap);
        n = cap;
    }
    if (ha_response_len + n > cap)
    {
        int overflow = ha_response_len + n - cap;
        memmove(ha_response_buffer, ha_response_buffer + overflow, ha_response_len - overflow);
        ha_response_len -= overflow;
    }
    memcpy(ha_response_buffer + ha_response_len, src, n);
    ha_response_len += n;
    ha_response_buffer[ha_response_len] = '\0';
    return ESP_OK;
}

// Fetch HA history for `entity` over the window and feed it to graph_backfill().
static void graph_backfill_from_ha(const char *entity, const char *path, uint16_t interval_min, uint8_t points, time_t now)
{
    // "state" lives at the top level -> minimal_response is enough and compact.
    // Any other path is an attribute (e.g. current_temperature) which only
    // appears in the FULL response, so omit minimal_response in that case.
    bool want_state = (!path || !path[0] || strcmp(path, "state") == 0);
    const char *value_key = want_state ? "state" : path;
    static float bf_vals[GRAPH_MAX_POINTS];
    static time_t bf_times[GRAPH_MAX_POINTS];

    if (!eeprom_ha_url[0] || !eeprom_ha_token[0])
        return;

    long window = (long)points * (long)interval_min * 60;
    time_t start = now - window;
    char start_iso[24], end_iso[24];
    struct tm tmv;
    gmtime_r(&start, &tmv);
    strftime(start_iso, sizeof(start_iso), "%Y-%m-%dT%H:%M:%SZ", &tmv);
    gmtime_r(&now, &tmv);
    strftime(end_iso, sizeof(end_iso), "%Y-%m-%dT%H:%M:%SZ", &tmv);

    if (!acquire_ssl_semaphore("graph_backfill"))
        return;
    ha_response_buffer = get_shared_buffer(HTTP_BUFFER_SIZE, "GRAPH_HIST");
    if (ha_response_buffer == NULL)
    {
        release_ssl_semaphore();
        return;
    }
    ha_response_len = 0;
    ha_response_buffer[0] = '\0';

    // For an attribute path (e.g. current_temperature) HA only returns it on
    // every state row, so request the full response (no minimal_response) AND
    // significant_changes_only=0 — otherwise HA collapses to just the current
    // state-change (the climate mode), giving a single point.
    char url[URL_BUFFER_SIZE];
    snprintf(url, sizeof(url),
             "%s/api/history/period/%s?filter_entity_id=%s%s&end_time=%s",
             eeprom_ha_url, start_iso, entity,
             want_state ? "&minimal_response" : "&significant_changes_only=0", end_iso);

    esp_http_client_config_t config = {
        .url = url,
        .event_handler = graph_hist_event_handler,
        .timeout_ms = 8000,
        .buffer_size = 2048,
        .buffer_size_tx = 512,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .crt_bundle_attach = custom_crt_bundle_attach,
        .tls_version = ESP_TLS_VER_ANY, // TLS 1.3 or 1.2, as for the HA value fetch
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client)
    {
        char auth[AUTH_BUFFER_SIZE];
        snprintf(auth, sizeof(auth), "Bearer %.240s", eeprom_ha_token);
        esp_http_client_set_header(client, "Authorization", auth);
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_header(client, "Connection", "close");

        esp_err_t err = esp_http_client_perform(client);
        int status = err == ESP_OK ? esp_http_client_get_status_code(client) : -1;
        if (status == 200 && ha_response_len > 0)
        {
            // Walk complete {...} state objects; pull state + last_changed.
            int n = 0;
            char *p = ha_response_buffer;
            while (n < GRAPH_MAX_POINTS && (p = strchr(p, '{')) != NULL)
            {
                int depth = 0;
                char *q = p;
                while (*q)
                {
                    if (*q == '{') depth++;
                    else if (*q == '}') { depth--; if (depth == 0) { q++; break; } }
                    q++;
                }
                if (depth != 0)
                    break; // incomplete trailing object
                char saved = *q;
                *q = '\0';
                char sval[40], tval[40];
                get_value_from_JSON_string(p, value_key, sval, sizeof(sval), NULL);
                get_value_from_JSON_string(p, "last_changed", tval, sizeof(tval), NULL);
                *q = saved;
                float v;
                time_t ts = graph_parse_iso8601(tval);
                if (ts > 0 && graph_parse_state(sval, &v))
                {
                    bf_vals[n] = v;
                    bf_times[n] = ts;
                    n++;
                }
                p = q;
            }
            if (n > 0)
            {
                graph_backfill(bf_vals, bf_times, n, now);
                ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Graph backfilled %d points from HA %s", n, entity);
            }
            else
            {
                ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Graph backfill: no usable points for %s", entity);
            }
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Graph backfill HTTP %d for %s", status, entity);
        }
        esp_http_client_cleanup(client);
    }

    release_shared_buffer(ha_response_buffer);
    ha_response_buffer = NULL;
    ha_response_len = 0;
    release_ssl_semaphore();
}

static void graph_service_backfill(void)
{
    char token[GRAPH_TOKEN_LEN];
    uint16_t interval_min = 5;
    uint8_t points = 60;
    if (!graph_take_backfill_request(token, sizeof(token), &interval_min, &points))
        return;

    // CGM tokens ([CGM:...]): seed from the shared history the vendor fetchers
    // publish. If it isn't populated yet (no CGM fetch since enable), re-arm so
    // we retry on the next cycle once a fetch has run.
    if (strncmp(token, "[CGM", 4) == 0)
    {
        static float cv[GRAPH_MAX_POINTS];
        static time_t ct[GRAPH_MAX_POINTS];
        int n = cgm_history_get(cv, ct, GRAPH_MAX_POINTS);
        if (n > 0)
        {
            graph_backfill(cv, ct, n, time(NULL));
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Graph backfilled %d points from CGM", n);
        }
        else
        {
            graph_request_backfill(); // CGM history not captured yet; retry next cycle
        }
        return;
    }

    // Only HA tokens ([HA:entity:path]) have a remote history endpoint here.
    if (strncmp(token, "[HA:", 4) != 0)
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Graph backfill: %s self-samples (no history source)", token);
        return;
    }
    // Parse [HA:entity:path] -> entity, path.
    char entity[96], path[48];
    const char *s = token + 4;
    const char *e = s;
    while (*e && *e != ':' && *e != ']')
        e++;
    size_t len = (size_t)(e - s);
    if (len == 0 || len >= sizeof(entity))
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Graph backfill: bad HA token %s", token);
        return;
    }
    memcpy(entity, s, len);
    entity[len] = '\0';

    path[0] = '\0';
    if (*e == ':')
    {
        const char *ps = e + 1, *pe = ps;
        while (*pe && *pe != ']')
            pe++;
        size_t plen = (size_t)(pe - ps);
        if (plen > 0 && plen < sizeof(path))
        {
            memcpy(path, ps, plen);
            path[plen] = '\0';
        }
    }
    // A ".N" decimals suffix only formats the shown value; history uses the plain entity/key.
    if (path[0] != '\0')
        take_decimals_suffix(path, false);
    else
        take_decimals_suffix(entity, true);

    if (!is_wifi_connected())
        return;
    graph_backfill_from_ha(entity, path, interval_min, points, time(NULL));
}

static void integration_update_task(void *pvParameters)
{
    bool update_ok[AVAILABLE_INTEGRATIONS] = {false, false};

    while (1)
    {
        if (!ota_update_in_progress)
        {
            // Token lists are rebuilt here, between fetch cycles, never while a fetch below
            // is writing into them. A rebuild in another task freed the list under a running
            // HA fetch, and that cycle's success stamp then cancelled the forced refetch, so
            // the values stayed "-" for a whole refresh interval.
            if (integrations_reparse_requested)
            {
                integrations_reparse_requested = false;
                reparse_integration_tokens();
            }

            check_stack_usage(); // Monitor stack usage

            // Check heap memory and log warning if low
            size_t free_heap = heap_caps_get_free_size(MALLOC_CAP_8BIT);
            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Integration cycle heap %d", free_heap);
            if (free_heap < 5000) // Less than 5KB free
            {
                ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Low heap: %d", free_heap);
            }

            // Monitor buffer pool usage
            size_t total_buffers, used_buffers, total_memory;
            get_buffer_pool_stats(&total_buffers, &used_buffers, &total_memory);
            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Buffer pool: %d/%d buffers used (%d KB)", used_buffers, total_buffers, total_memory / 1024);
            if (used_buffers >= total_buffers)
            {
                ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Buffer pool exhausted %d", total_buffers);
            }

            update_ok[INTEGRATION_HA] = false;
            update_ok[INTEGRATION_STOCK] = false;
            update_ok[INTEGRATION_DEXCOM] = false;
            update_ok[INTEGRATION_FREESTYLE] = false;
            update_ok[INTEGRATION_NIGHTSCOUT] = false;
            update_ok[INTEGRATION_WU] = false;

            // Check WiFi connection before attempting updates
            if (is_wifi_connected())
            {

                // Check Home Assistant integration
                if (integration_active[INTEGRATION_HA] && integration_active_tokens_count[INTEGRATION_HA] > 0)
                {
                    // has it been long enough?
                    if (integration_last_update[INTEGRATION_HA] + (eeprom_ha_refresh_mins * 60) < time(NULL))
                    {
                        time_t now_wall = time(NULL);
                        if (now_wall < ha_http_connect_backoff_until)
                        {
                            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "HA in post-connect-error backoff (%lds left)",
                                        (long)(ha_http_connect_backoff_until - now_wall));
                        }
                        // Check memory before attempting SSL connection (HA needs ~15KB for SSL)
                        else
                        {
                            size_t ha_heap = heap_caps_get_free_size(MALLOC_CAP_8BIT);
                            if (ha_heap < 15000)
                            {
                                ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Skip HA: low mem %d (need ~15K)", ha_heap);
                            }
                            else
                            {
                                // Take http_mutex per token (not for the whole loop) so the web
                                // server can serve requests between HA fetches — otherwise a slow
                                // or timing-out HA endpoint blocks the UI for tens of seconds.
                                ha_abort_remaining_tokens = false;
                                bool ha_mutex_failed = false;
                                for (int i = 0; i < integration_active_tokens_count[INTEGRATION_HA]; i++)
                                {
                                    if (ha_abort_remaining_tokens)
                                        break;

                                    // SSL before http_mutex. The HA client stays open across
                                    // tokens, so later iterations already hold the SSL lock.
                                    if (!ha_ssl_held)
                                    {
                                        if (!acquire_ssl_semaphore("fetch_ha_entity"))
                                        {
                                            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "SSL lock failed (HA fetch)");
                                            break;
                                        }
                                        ha_ssl_held = true;
                                    }

                                    if (xSemaphoreTake(http_mutex, pdMS_TO_TICKS(5000)) != pdTRUE)
                                    {
                                        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "http_mutex timeout (HA token %d)", i);
                                        ha_mutex_failed = true;
                                        break;
                                    }

                                    bool ok = fetch_ha_entity(&integration_active_tokens[INTEGRATION_HA][i]);
                                    xSemaphoreGive(http_mutex);

                                    if (ok)
                                    {
                                        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "HA token %d %s=%s",
                                                    i, integration_active_tokens[INTEGRATION_HA][i].name ? integration_active_tokens[INTEGRATION_HA][i].name : "(null)",
                                                    integration_active_tokens[INTEGRATION_HA][i].value);
                                        update_ok[INTEGRATION_HA] = true;
                                    }
                                    else
                                    {
                                        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HA token %d failed %s",
                                                    i, integration_active_tokens[INTEGRATION_HA][i].entity ? integration_active_tokens[INTEGRATION_HA][i].entity : "(null)");
                                    }

                                    // Yield between tokens so httpd / lwIP / WiFi tasks on PRO_CPU
                                    // get CPU and radio time. The HA client stays open across this
                                    // gap (keep-alive); it is not a new handshake.
                                    vTaskDelay(pdMS_TO_TICKS(250));
                                }
                                // End of the HA cycle: close the shared client before stocks/CGM
                                // so only one TLS context is live. Idempotent if a transport
                                // error already discarded it.
                                ha_client_discard();
                                if (!ha_mutex_failed && !update_ok[INTEGRATION_HA])
                                    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "HA update failed");
                                // Small delay to allow memory cleanup before next integration
                                vTaskDelay(pdMS_TO_TICKS(100));
                            }
                        }
                    }
                }

                // Check Stock integration
                if (integration_active[INTEGRATION_STOCK] && integration_active_tokens_count[INTEGRATION_STOCK] > 0)
                {
                    // has it been long enough?
                    if (integration_last_update[INTEGRATION_STOCK] + (eeprom_stock_refresh_mins * 60) < time(NULL))
                    {
                        // Check memory before attempting SSL connection (Stocks needs ~15KB for SSL)
                        size_t free_heap = heap_caps_get_free_size(MALLOC_CAP_8BIT);
                        if (free_heap < 15000)
                        {
                            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Skipping Stock update - insufficient memory: %d bytes free (need ~15KB)", free_heap);
                        }
                        else
                        {
                            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Stock update %d",
                                        integration_active_tokens_count[INTEGRATION_STOCK]);
                            // Take http_mutex per token (not for the whole loop) so the web UI
                            // stays responsive while we poll quotes one by one.
                            bool stock_mutex_failed = false;
                            for (int i = 0; i < integration_active_tokens_count[INTEGRATION_STOCK]; i++)
                            {
                                if (!acquire_ssl_semaphore("fetch_stock_quote"))
                                {
                                    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "SSL lock failed (Stock token %d)", i);
                                    stock_mutex_failed = true;
                                    break;
                                }
                                if (xSemaphoreTake(http_mutex, pdMS_TO_TICKS(5000)) != pdTRUE)
                                {
                                    release_ssl_semaphore();
                                    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "http_mutex timeout (Stock token %d)", i);
                                    stock_mutex_failed = true;
                                    break;
                                }

                                bool ok = fetch_stock_quote(&integration_active_tokens[INTEGRATION_STOCK][i]);
                                xSemaphoreGive(http_mutex);
                                release_ssl_semaphore();

                                if (ok)
                                {
                                    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Stock token %d %s=%s",
                                                i, integration_active_tokens[INTEGRATION_STOCK][i].entity ? integration_active_tokens[INTEGRATION_STOCK][i].entity : "(null)",
                                                integration_active_tokens[INTEGRATION_STOCK][i].value);
                                    update_ok[INTEGRATION_STOCK] = true;
                                }
                                else
                                {
                                    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Stock token %d failed %s",
                                                i, integration_active_tokens[INTEGRATION_STOCK][i].entity);
                                }

                                // Yield between tokens so httpd can serve UI requests.
                                vTaskDelay(pdMS_TO_TICKS(250));
                            }
                            if (!stock_mutex_failed && !update_ok[INTEGRATION_STOCK])
                                ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Stock update failed");
                            // Small delay to allow memory cleanup before next integration
                            vTaskDelay(pdMS_TO_TICKS(100));
                        }
                    }
                }

                if (integration_active[INTEGRATION_WU])
                {
                    uint16_t wu_mins = eeprom_wu_refresh_mins;
                    if (wu_mins < 5 || wu_mins > 180)
                        wu_mins = 15;
                    if (integration_last_update[INTEGRATION_WU] + (wu_mins * 60) < time(NULL))
                    {
                        size_t wu_heap = heap_caps_get_free_size(MALLOC_CAP_8BIT);
                        if (wu_heap < 15000)
                        {
                            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Skipping WU update - low heap: %u", (unsigned)wu_heap);
                        }
                        else if (!acquire_ssl_semaphore("fetch_wu_observation"))
                        {
                            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "SSL lock failed (WU)");
                        }
                        else if (xSemaphoreTake(http_mutex, pdMS_TO_TICKS(5000)) != pdTRUE)
                        {
                            release_ssl_semaphore();
                            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "http_mutex timeout (WU)");
                        }
                        else
                        {
                            bool ok = fetch_wu_observation();
                            xSemaphoreGive(http_mutex);
                            release_ssl_semaphore();
                            if (ok)
                                update_ok[INTEGRATION_WU] = true;
                            else
                                ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WU update failed");
                            vTaskDelay(pdMS_TO_TICKS(100));
                        }
                    }
                }

                // Dexcom integration, always update if active
                if (integration_active[INTEGRATION_DEXCOM])
                { // If not disabled
                  // has it been long enough?
                    time_t now_dx = time(NULL);
                    if (now_dx - integration_last_update[INTEGRATION_DEXCOM] >= (eeprom_glucose_refresh * 60) &&
                        now_dx >= dexcom_retry_after)
                    {
                        if (!dexcom_client_initialized)
                        {
                            if (!init_dexcom_client())
                                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Dexcom client init failed");
                            else if (!authenticate_dexcom_account())
                                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Dexcom auth failed");
                        }

                        if (fetch_dexcom_glucose())
                        {
                            update_ok[INTEGRATION_DEXCOM] = true;
                            dexcom_failures = 0;
                            dexcom_retry_after = 0;
                        }
                        else
                        {
                            // 30 s, 60 s, 120 s ... capped at the refresh interval
                            if (dexcom_failures < 6)
                                dexcom_failures++;
                            time_t backoff = (time_t)30 << (dexcom_failures - 1);
                            time_t cap = (time_t)eeprom_glucose_refresh * 60;
                            if (cap > 0 && backoff > cap)
                                backoff = cap;
                            dexcom_retry_after = now_dx + backoff;
                            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Dexcom failed %u time(s), next try in %lds",
                                        dexcom_failures, (long)backoff);
                        }
                    }
                }

                // Freestyle Libre integration, always update if active 
                if (integration_active[INTEGRATION_FREESTYLE])
                {
                    time_t now_fs = time(NULL);
                    if (now_fs - integration_last_update[INTEGRATION_FREESTYLE] >= (eeprom_glucose_refresh * 60) &&
                        now_fs >= freestyle_retry_after)
                    {
                        if (!freestyle_client_initialized)
                            init_freestyle_client();

                        if (fetch_freestyle_glucose())
                        {
                            update_ok[INTEGRATION_FREESTYLE] = true;
                            freestyle_failures = 0;
                            freestyle_retry_after = 0;
                        }
                        else
                        {
                            // 30 s, 60 s, 120 s ... capped at the refresh interval
                            if (freestyle_failures < 6)
                                freestyle_failures++;
                            time_t backoff = (time_t)30 << (freestyle_failures - 1);
                            time_t cap = (time_t)eeprom_glucose_refresh * 60;
                            if (cap > 0 && backoff > cap)
                                backoff = cap;
                            freestyle_retry_after = now_fs + backoff;
                            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Freestyle failed %u time(s), next try in %lds",
                                        freestyle_failures, (long)backoff);
                        }
                    }
                }

                // Nightscout integration
                if (integration_active[INTEGRATION_NIGHTSCOUT])
                {
                    if (time(NULL) - integration_last_update[INTEGRATION_NIGHTSCOUT] >= (eeprom_glucose_refresh * 60))
                    {
                        if (!nightscout_client_initialized)
                            init_nightscout_client();

                        if (fetch_nightscout_glucose())
                            update_ok[INTEGRATION_NIGHTSCOUT] = true;
                    }
                }

                // check if any updates were successful
                bool update_ok_any = false;
                for (int i = 0; i < AVAILABLE_INTEGRATIONS; i++)
                {
                    if (update_ok[i])
                        time(&integration_last_update[i]); // store UTC time
                    update_ok_any |= update_ok[i];
                }
                // set the updated flag if any updates were successful
                integration_tokens_updated = integration_tokens_updated || update_ok_any;
                boot_round_done(BOOT_ROUND_INTEGRATIONS);
            }
            else
            {
                ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "WiFi not connected, skipping integration update");
            }

            // Generic graph widget: backfill history on first enable (before
            // sampling, so the one-shot request isn't pre-empted by a sample),
            // then sample the selected token on its configured interval.
            graph_service_backfill();
            graph_sampler_tick(time(NULL));
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "OTA in progress, skip integration");
        }
        // Wait for the next timer trigger
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}

// Timer callback function - now just notifies the task
static void integration_timer_callback(void *arg)
{
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Integration timer");

    if (integration_update_task_handle != NULL)
    {
        xTaskNotifyGive(integration_update_task_handle);
    }
}

static bool integration_token_name_exists(const integration_token_t *tokens, int count, const char *name)
{
    if (!tokens || !name)
        return false;

    for (int i = 0; i < count; i++)
    {
        if (tokens[i].name && strcmp(tokens[i].name, name) == 0)
            return true;
    }
    return false;
}

// A rebuilt token list (after a layout or message save) keeps the last fetched value of every
// token it still has, instead of showing "-" until the next fetch.
void integration_carry_token_values(integration_token_t *tokens, int count,
                                    const integration_token_t *old, int old_count)
{
    for (int i = 0; tokens && i < count; i++)
        for (int j = 0; old && j < old_count; j++)
            if (tokens[i].name && old[j].name && strcmp(tokens[i].name, old[j].name) == 0)
            {
                memcpy(tokens[i].value, old[j].value, sizeof(tokens[i].value));
                break;
            }
}

// The list before the previous one. Switching between two layouts then keeps the values
// of both, so a rotation does not need a fetch on every switch.
static integration_token_t *retired_tokens[AVAILABLE_INTEGRATIONS];
static int retired_tokens_count[AVAILABLE_INTEGRATIONS];

// Set when a rebuild produced a token neither of the last two lists had: it needs a fetch.
// (A token whose fetch failed keeps "-" but is not new, so it doesn't force one.)
static bool tokens_new[AVAILABLE_INTEGRATIONS];

static bool token_listed(const char *name, const integration_token_t *list, int count)
{
    for (int j = 0; name && list && j < count; j++)
        if (list[j].name && strcmp(name, list[j].name) == 0)
            return true;
    return false;
}

// Fills tokens from index `from` that are still at "-" from the retired list.
static void carry_missing_from_retired(int integration, int from)
{
    integration_token_t *t = integration_active_tokens[integration];
    for (int i = from; t && i < integration_active_tokens_count[integration]; i++)
    {
        if (!token_listed(t[i].name, retired_tokens[integration], retired_tokens_count[integration]))
            tokens_new[integration] = true;
        else if (strcmp(t[i].value, "-") == 0)
            integration_carry_token_values(&t[i], 1, retired_tokens[integration], retired_tokens_count[integration]);
    }
}

void integration_carry_and_retire(int integration, integration_token_t *old, int old_count)
{
    integration_token_t *t = integration_active_tokens[integration];
    tokens_new[integration] = false;
    for (int i = 0; t && i < integration_active_tokens_count[integration]; i++)
        if (!token_listed(t[i].name, old, old_count) &&
            !token_listed(t[i].name, retired_tokens[integration], retired_tokens_count[integration]))
            tokens_new[integration] = true;
    integration_carry_token_values(t, integration_active_tokens_count[integration], old, old_count);
    for (int i = 0; t && i < integration_active_tokens_count[integration]; i++)
        if (strcmp(t[i].value, "-") == 0)
            integration_carry_token_values(&t[i], 1, retired_tokens[integration], retired_tokens_count[integration]);
    free_integration_tokens_array(retired_tokens[integration], retired_tokens_count[integration]);
    retired_tokens[integration] = old;
    retired_tokens_count[integration] = old_count;
}

static void build_HA_tokens(const char *input);

void parse_HA_entities(const char *input)
{
    // Keep the old list until the new one exists, so its values carry over.
    integration_token_t *old = integration_active_tokens[INTEGRATION_HA];
    const int old_count = integration_active_tokens_count[INTEGRATION_HA];
    integration_active_tokens[INTEGRATION_HA] = NULL;
    integration_active_tokens_count[INTEGRATION_HA] = 0;

    build_HA_tokens(input);
    integration_carry_and_retire(INTEGRATION_HA, old, old_count);
}

static void build_HA_tokens(const char *input)
{
    // First pass: count tokens
    const char *p = input;
    while ((p = strstr(p, "[HA:")) != NULL)
    {
        integration_active_tokens_count[INTEGRATION_HA]++;
        p += 4; // Skip "[HA:"
    }

    if (integration_active_tokens_count[INTEGRATION_HA] == 0)
    {
        return; // No tokens found
    }

    // Allocate memory for token pointers
    integration_active_tokens[INTEGRATION_HA] = (integration_token_t *)calloc(integration_active_tokens_count[INTEGRATION_HA], sizeof(integration_token_t));
    if (integration_active_tokens[INTEGRATION_HA] == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HA tokens alloc failed");
        integration_active_tokens_count[INTEGRATION_HA] = 0;
        return;
    }

    // Initialize array to zero
    memset(integration_active_tokens[INTEGRATION_HA], 0, integration_active_tokens_count[INTEGRATION_HA] * sizeof(integration_token_t));

    // Second pass: parse tokens
    int token_index = 0;
    p = input;
    while ((p = strstr(p, "[HA:")) != NULL)
    {
        const char *token_start = p; // Save start of token for name
        p += 4;                      // Skip "[HA:"

        // Find the end of the token
        const char *end = strchr(p, ']');
        if (end == NULL)
        {
            break; // Malformed token
        }

        // Find the path separator, skipping the [HA: prefix
        const char *path_start = strchr(p, ':');

        // Calculate entity and path strings
        char *entity_str = NULL;
        char *path_str = NULL;
        bool path_allocated = false;

        if (path_start == NULL || path_start >= end)
        {
            // No path specified, use "state"
            size_t entity_len = end - p;
            entity_str = (char *)malloc(entity_len + 1);
            if (entity_str == NULL)
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Entity alloc failed");
                break;
            }
            strncpy(entity_str, p, entity_len);
            entity_str[entity_len] = '\0';
            path_str = NULL; // Will use "state" default in init_integration_token
            path_allocated = false;
        }
        else
        {
            size_t entity_len = path_start - p;
            entity_str = (char *)malloc(entity_len + 1);
            if (entity_str == NULL)
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Entity alloc failed");
                break;
            }
            strncpy(entity_str, p, entity_len);
            entity_str[entity_len] = '\0';

            size_t path_len = end - (path_start + 1);
            path_str = (char *)malloc(path_len + 1);
            if (path_str == NULL)
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to allocate memory for path");
                free(entity_str);
                break;
            }
            strncpy(path_str, path_start + 1, path_len);
            path_str[path_len] = '\0';
            path_allocated = true;
        }

        // [HA:sensor.power.1] / [HA:sensor.power:state.1]: show the value with 1 decimal.
        // The token name keeps the suffix, so the message text still matches it.
        const int decimals = path_allocated ? take_decimals_suffix(path_str, false)
                                            : take_decimals_suffix(entity_str, true);

        // Store the complete token name
        size_t name_len = end - token_start + 1;
        char *name_str = (char *)malloc(name_len + 1);
        if (name_str == NULL)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Token name alloc failed");
            free(entity_str);
            if (path_allocated)
            {
                free(path_str);
            }
            break;
        }
        strncpy(name_str, token_start, name_len);
        name_str[name_len] = '\0';

        if (integration_token_name_exists(integration_active_tokens[INTEGRATION_HA], token_index, name_str))
        {
            free(name_str);
            free(entity_str);
            if (path_allocated)
                free(path_str);
            p = end + 1;
            continue;
        }

        // Initialize token in array using helper function
        if (!init_integration_token(&integration_active_tokens[INTEGRATION_HA][token_index], name_str, entity_str, path_str))
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Integration token init failed");
            free(name_str);
            free(entity_str);
            if (path_allocated)
            {
                free(path_str);
            }
            break;
        }
        integration_active_tokens[INTEGRATION_HA][token_index].decimals = (int8_t)decimals;

        // Free temporary strings (they've been copied into the token)
        free(name_str);
        free(entity_str);
        if (path_allocated)
        {
            free(path_str);
        }

        token_index++;
        p = end + 1; // Move past the token
    }

    // Update actual number of tokens parsed
    integration_active_tokens_count[INTEGRATION_HA] = token_index;

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Found %d HA tokens",
                integration_active_tokens_count[INTEGRATION_HA]);
}

/* Append any display-schedule HA entities that aren't already in the token list. */
void add_display_schedule_ha_entities(void)
{
    for (int sched = 0; sched < 2; sched++)
    {
        const display_slot_t *slots = sched == 0 ? display_schedule : display_schedule_aux;
        const int slot_count = sched == 0 ? display_schedule_count : display_schedule_aux_count;

    for (int i = 0; i < slot_count; i++)
    {
        if (slots[i].type != SLOT_TYPE_HA) continue;
        /* A ".N" suffix on the slot entity only sets the digits' decimals; fetch the bare entity. */
        char entity[SLOT_ENTITY_LEN];
        snprintf(entity, sizeof(entity), "%s", slots[i].entity);
        take_decimals_suffix(entity, true);
        if (entity[0] == '\0') continue;

        /* Check if already present */
        bool found = false;
        for (int j = 0; j < integration_active_tokens_count[INTEGRATION_HA]; j++)
        {
            if (integration_active_tokens[INTEGRATION_HA][j].entity &&
                strcmp(integration_active_tokens[INTEGRATION_HA][j].entity, entity) == 0)
            {
                found = true;
                break;
            }
        }
        if (found) continue;

        /* Grow the token array by one */
        int old_count = integration_active_tokens_count[INTEGRATION_HA];
        integration_token_t *new_arr = realloc(
            integration_active_tokens[INTEGRATION_HA],
            (old_count + 1) * sizeof(integration_token_t));
        if (!new_arr)
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "add_display_schedule_ha_entities: realloc failed");
            continue;
        }
        integration_active_tokens[INTEGRATION_HA] = new_arr;
        memset(&new_arr[old_count], 0, sizeof(integration_token_t));
        if (!init_integration_token(&new_arr[old_count], entity, entity, "state"))
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "add_display_schedule_ha_entities: init failed for %s", entity);
            continue;
        }
        integration_active_tokens_count[INTEGRATION_HA]++;
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Registered display-schedule HA entity: %s", entity);
    }
    }
}

void build_integration_message_corpus(char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return;

    out[0] = '\0';
    size_t used = 0;

    for (int profile = 0; profile < FRIXOS_SCREEN_LAYOUT_PROFILES; profile++)
    {
        const screen_layout_profile_t *p = &eeprom_screen_layout.profile[profile];
        const size_t chunk_len = strnlen(p->scroll_text, SCROLL_MSG_LENGTH);
        if (chunk_len > 0 && used + chunk_len + 2 < out_size)
        {
            memcpy(out + used, p->scroll_text, chunk_len);
            used += chunk_len;
            out[used++] = '\n';
            out[used] = '\0';
        }

        for (int i = 0; i < SCREEN_STATIC_TEXT_COUNT; i++)
        {
            const size_t text_len = strnlen(p->static_text[i], SCREEN_STATIC_TEXT_LENGTH);
            if (text_len > 0 && used + text_len + 2 < out_size)
            {
                memcpy(out + used, p->static_text[i], text_len);
                used += text_len;
                out[used++] = '\n';
                out[used] = '\0';
            }
        }

        // Include the graph widget's token so its HA/stock entity is registered
        // for fetching (it isn't part of any message/text).
        const size_t gtok_len = strnlen(p->graph.token, GRAPH_TOKEN_LEN);
        if (gtok_len > 0 && used + gtok_len + 2 < out_size)
        {
            memcpy(out + used, p->graph.token, gtok_len);
            used += gtok_len;
            out[used++] = '\n';
            out[used] = '\0';
        }
    }

    if (used == 0 && eeprom_message[0] != '\0')
    {
        strncpy(out, eeprom_message, out_size - 1);
        out[out_size - 1] = '\0';
    }
}

#define INTEGRATION_MESSAGE_CORPUS_SIZE \
    (SCROLL_MSG_LENGTH * FRIXOS_SCREEN_LAYOUT_PROFILES + \
     SCREEN_STATIC_TEXT_COUNT * SCREEN_STATIC_TEXT_LENGTH * FRIXOS_SCREEN_LAYOUT_PROFILES + \
     GRAPH_TOKEN_LEN * FRIXOS_SCREEN_LAYOUT_PROFILES + 32)

// Hash of the text the token lists were last built from; equal text means equal tokens.
static uint32_t token_corpus_hash = 0;

static uint32_t corpus_hash(const char *s)
{
    uint32_t h = 2166136261u; // FNV-1a
    while (*s)
        h = (h ^ (uint8_t)*s++) * 16777619u;
    return h;
}

static void rebuild_token_lists(const char *corpus)
{
    if (integration_active[INTEGRATION_HA])
    {
        parse_HA_entities(corpus);
        const int parsed = integration_active_tokens_count[INTEGRATION_HA];
        add_display_schedule_ha_entities();
        carry_missing_from_retired(INTEGRATION_HA, parsed); // the schedule tokens just added
    }
    if (integration_active[INTEGRATION_STOCK])
        parse_stock_entities(corpus);
    token_corpus_hash = corpus_hash(corpus);
}

// After a layout or message change: rebuild only the token lists, and fetch only when a
// token has no value yet. Other integrations keep their timers and backoffs, so rotating
// layouts does not refetch glucose or weather on every switch.
static void reparse_integration_tokens(void)
{
    char *corpus = get_shared_buffer(INTEGRATION_MESSAGE_CORPUS_SIZE, "int_corpus");
    if (corpus == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Integration corpus buffer unavailable");
        return;
    }
    build_integration_message_corpus(corpus, INTEGRATION_MESSAGE_CORPUS_SIZE);
    if (corpus_hash(corpus) == token_corpus_hash)
    {
        release_shared_buffer(corpus);
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Tokens unchanged, no reparse");
        return;
    }
    rebuild_token_lists(corpus);
    release_shared_buffer(corpus);

    if (tokens_new[INTEGRATION_HA])
    {
        ha_abort_remaining_tokens = false;
        integration_last_update[INTEGRATION_HA] = 0;
    }
    if (tokens_new[INTEGRATION_STOCK])
        integration_last_update[INTEGRATION_STOCK] = 0;
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Tokens rebuilt: HA %d%s, stocks %d%s",
                integration_active_tokens_count[INTEGRATION_HA], tokens_new[INTEGRATION_HA] ? " (new, fetching)" : "",
                integration_active_tokens_count[INTEGRATION_STOCK], tokens_new[INTEGRATION_STOCK] ? " (new, fetching)" : "");

    prepare_tokens();
    integration_tokens_updated = true;
}

void parse_integrations(void)
{
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Parse integrations");

    char *message_corpus = get_shared_buffer(INTEGRATION_MESSAGE_CORPUS_SIZE, "int_corpus");
    if (message_corpus == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Integration corpus buffer unavailable");
        return;
    }
    build_integration_message_corpus(message_corpus, INTEGRATION_MESSAGE_CORPUS_SIZE);

    // determine active integrations
    integration_active[INTEGRATION_HA] = (eeprom_ha_url[0] != '\0' && eeprom_ha_token[0] != '\0');
    integration_active[INTEGRATION_STOCK] = (eeprom_stock_key[0] != '\0');
    integration_active[INTEGRATION_WU] = (eeprom_wu_station[0] != '\0' && eeprom_wu_key[0] != '\0');

    // Enforce mutual exclusivity: the last integration takes precedence if configured
    integration_active[INTEGRATION_DEXCOM] = 0;
    integration_active[INTEGRATION_FREESTYLE] = 0;
    integration_active[INTEGRATION_NIGHTSCOUT] = 0;

    if (eeprom_ns_url[0] != '\0' && eeprom_glucose_password[0] != '\0')
    {
        integration_active[INTEGRATION_NIGHTSCOUT] = 1;
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Nightscout active");
    }
    if (eeprom_dexcom_region > 0 && eeprom_glucose_username[0] != '\0' && eeprom_glucose_password[0] != '\0')
    {
        integration_active[INTEGRATION_NIGHTSCOUT] = 0;
        integration_active[INTEGRATION_DEXCOM] = 1;
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Dexcom on");
    }
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Libre region %d", eeprom_libre_region);
    if (eeprom_libre_region > 0 && eeprom_glucose_username[0] != '\0' && eeprom_glucose_password[0] != '\0')
    {
        integration_active[INTEGRATION_NIGHTSCOUT] = 0;
        integration_active[INTEGRATION_DEXCOM] = 0;
        integration_active[INTEGRATION_FREESTYLE] = 1;
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Libre on, Dexcom/NS disabled");
    }

    rebuild_token_lists(message_corpus);

    if (integration_active[INTEGRATION_DEXCOM] || integration_active[INTEGRATION_FREESTYLE] || integration_active[INTEGRATION_NIGHTSCOUT])
    {
        // fake three tokens for each CGM integration: [CGM:glucose], [CGM:reading], [CGM:time]
        integration_active_tokens_count[INTEGRATION_DEXCOM] = 3;
        integration_active_tokens_count[INTEGRATION_FREESTYLE] = 3;
        integration_active_tokens_count[INTEGRATION_NIGHTSCOUT] = 3;
    }

    // force updating of the integrations
    freestyle_failures = 0;
    freestyle_retry_after = 0;
    dexcom_failures = 0;
    dexcom_retry_after = 0;
    integration_last_update[INTEGRATION_HA] = 0;
    integration_last_update[INTEGRATION_STOCK] = 0;
    integration_last_update[INTEGRATION_DEXCOM] = 0;
    integration_last_update[INTEGRATION_FREESTYLE] = 0;
    integration_last_update[INTEGRATION_NIGHTSCOUT] = 0;
    integration_last_update[INTEGRATION_WU] = 0;

    // prepare the tokens for display
    prepare_tokens();

    // Mark that tokens have been updated
    integration_tokens_updated = true;

    release_shared_buffer(message_corpus);
}

static TaskHandle_t integrations_reparse_task = NULL;
static volatile bool integrations_reparse_pending = false;

static void deferred_parse_integrations_task(void *arg)
{
    (void)arg;
    do
    {
        integrations_reparse_pending = false;
        parse_integrations();
        force_integration_update();
    } while (integrations_reparse_pending);

    integrations_reparse_task = NULL;
    vTaskDelete(NULL);
}

void schedule_parse_integrations(void)
{
    // Once the integration task runs, it does the rebuild itself (see integration_update_task).
    if (integration_update_task_handle != NULL)
    {
        integrations_reparse_requested = true;
        xTaskNotifyGive(integration_update_task_handle);
        return;
    }

    if (integrations_reparse_task != NULL)
    {
        integrations_reparse_pending = true;
        return;
    }

    BaseType_t created = xTaskCreatePinnedToCore(
        deferred_parse_integrations_task,
        "int_reparse",
        6144,
        NULL,
        3,
        &integrations_reparse_task,
        1);
    if (created != pdPASS)
    {
        integrations_reparse_task = NULL;
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Deferred integration parse task create failed, parsing inline");
        parse_integrations();
        force_integration_update();
    }
}

void startup_integrations(void)
{
    ssl_connection_semaphore = xSemaphoreCreateRecursiveMutex();
    if (ssl_connection_semaphore == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "SSL semaphore create failed");
        return;
    }
    ssl_startup_gate = xEventGroupCreate();
    boot_round = xEventGroupCreate();
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "SSL semaphore ready");

    // parse for any active integrations
    parse_integrations();

    // Create the integration update task with reduced stack size
    // Sized to keep SSL/integration headroom while reclaiming heap for runtime TLS.
    // Pin to APP_CPU (core 1). WiFi/lwIP/httpd run on PRO_CPU (core 0) and
    // heavy mbedtls handshakes here would otherwise starve them — observable
    // as multi-second ping latency or "destination host unreachable" while a
    // failing HA endpoint is being retried.
    BaseType_t task_created = xTaskCreatePinnedToCore(
        integration_update_task,         // Task function
        "integration_update_task",       // Task name
        8448,                            // 5736 B peak measured on fw 72 (HA + LibreView) + 25% + 1 KB
        NULL,                            // Task parameters
        3,                               // Task priority (reduced from 5 to 3)
        &integration_update_task_handle, // Task handle
        1                                // APP_CPU (NOT 0 / PRO_CPU)
    );

    if (task_created != pdPASS)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Integration task create failed");
        return;
    }

    // Create and start the integration update timer
    esp_timer_create_args_t timer_args = {
        .callback = &integration_timer_callback,
        .name = "integration_timer"};

    esp_err_t err = esp_timer_create(&timer_args, &integration_timer);
    if (err != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Integration timer create: %s", esp_err_to_name(err));
        vTaskDelete(integration_update_task_handle);
        integration_update_task_handle = NULL;
        return;
    }

    err = esp_timer_start_periodic(integration_timer, int_update_secs * 1000 * 1000); // Convert to microseconds
    if (err != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Integration timer start: %s", esp_err_to_name(err));
        esp_timer_delete(integration_timer);
        integration_timer = NULL;
        vTaskDelete(integration_update_task_handle);
        integration_update_task_handle = NULL;
        return;
    }

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Integration update timer started with %d second interval", eeprom_ha_refresh_mins);
}

// Cleanup function to free resources
void force_integration_update(void)
{
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Force integration update");

    ha_http_connect_backoff_until = 0;
    ha_abort_remaining_tokens = false;
    freestyle_failures = 0;
    freestyle_retry_after = 0;
    dexcom_failures = 0;
    dexcom_retry_after = 0;

    // Reset last update times to force immediate update
    integration_last_update[INTEGRATION_HA] = 0;
    integration_last_update[INTEGRATION_STOCK] = 0;
    integration_last_update[INTEGRATION_DEXCOM] = 0;
    integration_last_update[INTEGRATION_FREESTYLE] = 0;
    integration_last_update[INTEGRATION_NIGHTSCOUT] = 0;
    integration_last_update[INTEGRATION_WU] = 0;

    // Signal the integration task to run immediately
    if (integration_update_task_handle != NULL)
    {
        xTaskNotifyGive(integration_update_task_handle);
    }

    // Mark tokens as updated to trigger display refresh
    integration_tokens_updated = true;

    // Also trigger the timer to ensure the task runs
    if (integration_timer != NULL)
    {
        esp_timer_stop(integration_timer);
        esp_timer_start_periodic(integration_timer, int_update_secs * 1000 * 1000);
    }
}

void cleanup_integrations(void)
{
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Integration cleanup");
    cleanup_dexcom_client();
    cleanup_freestyle_client();
    cleanup_nightscout_client();
    if (integration_timer)
    {
        esp_timer_stop(integration_timer);
        esp_timer_delete(integration_timer);
        integration_timer = NULL;
    }
    if (integration_update_task_handle)
    {
        vTaskDelete(integration_update_task_handle);
        integration_update_task_handle = NULL;
    }
    if (ssl_connection_semaphore)
    {
        vSemaphoreDelete(ssl_connection_semaphore);
        ssl_connection_semaphore = NULL;
    }
}
