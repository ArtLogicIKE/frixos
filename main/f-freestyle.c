#include <stdio.h>
#include <string.h>
#include <time.h>
#include "mbedtls/md.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_tls.h"
#include "cJSON.h"
#include "frixos.h"
#include "f-freestyle.h"
#include "f-integrations.h"
#include "f-membuffer.h"
#include "f-time.h"
#include "f-graph.h" // shared CGM history for the graph widget backfill

static const char *TAG = "f-freestyle";
#define LIBRE_CLIENT_VERSION "4.20.0"
#define LIBRE_LOGIN_COOLDOWN_US (300LL * 1000000LL) // matches the 300 s account lockout

// Login is paused until this esp_timer time after an API-level rejection
static int64_t libre_login_block_until_us = 0;

// Guard to prevent recursive calls to login_freestyle
static bool login_freestyle_in_progress = false;

// Default base URL for LibreLinkUp
static const char *LIBRE_BASE_URL = "https://api.libreview.io";
static const char *LIBRE_US_BASE_URL = "https://api-us.libreview.io";
static const char *LIBRE_EU_BASE_URL = "https://api-eu.libreview.io";
static const char *LIBRE_DE_BASE_URL = "https://api-de.libreview.io";
static const char *LIBRE_FR_BASE_URL = "https://api-fr.libreview.io";
static const char *LIBRE_JP_BASE_URL = "https://api-jp.libreview.io";
static const char *LIBRE_AU_BASE_URL = "https://api-au.libreview.io";

// Use unified glucose_data instead of separate freestyle_data
extern glucose_data_t glucose_data;
bool freestyle_client_initialized = false;

// Buffer for Freestyle responses
static char *freestyle_response_buffer = NULL;
static int freestyle_response_len = 0;

// Persistent HTTP client for Freestyle
static esp_http_client_handle_t freestyle_client = NULL;

// Drop TLS/TCP state so next request starts clean after transport errors.
static void freestyle_reset_connection(void)
{
    if (freestyle_client)
        esp_http_client_close(freestyle_client);
}

// Chunk processing mode for glucose fetch
static bool is_glucose_chunk_mode = false;
static double latest_glucose_value = 0.0;
static int latest_trend_arrow = 0;
static time_t latest_timestamp = 0;
// Small sliding window buffer for handling objects that span chunks (max measurement object ~500 bytes)
#define GLUCOSE_CHUNK_BUFFER_SIZE 1024
static char *glucose_chunk_buffer = NULL;
static int glucose_chunk_buffer_len = 0;

static void freestyle_release_chunk_buffer(void)
{
    if (glucose_chunk_buffer != NULL)
    {
        release_shared_buffer(glucose_chunk_buffer);
        glucose_chunk_buffer = NULL;
    }
    glucose_chunk_buffer_len = 0;
}

static bool freestyle_acquire_chunk_buffer(void)
{
    freestyle_release_chunk_buffer();
    glucose_chunk_buffer = get_shared_buffer(GLUCOSE_CHUNK_BUFFER_SIZE, "FREESTYLE_CHUNK");
    if (glucose_chunk_buffer == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle chunk buffer unavailable");
        return false;
    }
    return true;
}

static time_t parse_freestyle_timestamp(const char *timestamp_str);

// Function to parse UTC timestamp in the same format as Freestyle timestamp but adjust for UTC
// FactoryTimestamp uses the same "M/D/YYYY H:MM:SS AM/PM" format but is in UTC
static time_t parse_utc_timestamp(const char *timestamp_str)
{
    if (!timestamp_str || timestamp_str[0] == '\0')
        return 0;
    
    // Parse using the same format as regular timestamp
    time_t result = parse_freestyle_timestamp(timestamp_str);
    if (result == 0)
        return 0;
    
    // Get timezone offset by comparing current time in local vs UTC
    time_t now = time(NULL);
    struct tm local_tm, utc_tm;
    localtime_r(&now, &local_tm);
    gmtime_r(&now, &utc_tm);
    
    // Calculate timezone offset: difference between local and UTC interpretation
    // Create a copy of UTC tm and convert it as if it were local time
    struct tm utc_as_local = utc_tm;
    utc_as_local.tm_isdst = -1; // Let system determine DST
    time_t utc_interpreted_as_local = mktime(&utc_as_local);
    
    // The offset is the difference (positive when local time is ahead of UTC)
    // For example, if we're in UTC+2, now (local) will be 2 hours ahead of utc_interpreted_as_local
    long tz_offset = (long)(now - utc_interpreted_as_local);
    
    // Adjust the parsed UTC timestamp by adding the timezone offset
    // parse_freestyle_timestamp() uses mktime() which interprets the timestamp as local time
    // But the timestamp string is actually in UTC, so we need to convert from UTC to local
    // Example: timestamp says "10:01" (UTC), we're in UTC+2, so local time is 12:01
    // mktime() interpreted "10:01" as 10:01 local (which is 08:01 UTC)
    // We need to add 2 hours to get 12:01 local (which is 10:01 UTC)
    result += tz_offset;
    
    return result;
}

// Function to parse Freestyle timestamp format: "M/D/YYYY H:MM:SS AM/PM" (legacy, kept for backward compatibility)
static time_t parse_freestyle_timestamp(const char *timestamp_str)
{
    if (!timestamp_str || timestamp_str[0] == '\0')
        return 0;
    
    struct tm tm = {0};
    char ampm[3] = {0};
    int hour, minute, second, month, day, year;
    
    // Parse format: "1/11/2026 11:32:24 AM"
    // Try to parse with sscanf
    if (sscanf(timestamp_str, "%d/%d/%d %d:%d:%d %2s", 
               &month, &day, &year, &hour, &minute, &second, ampm) == 7)
    {
        // Convert 12-hour to 24-hour format
        if (ampm[0] == 'P' || ampm[0] == 'p')
        {
            if (hour != 12)
                hour += 12;
        }
        else if (ampm[0] == 'A' || ampm[0] == 'a')
        {
            if (hour == 12)
                hour = 0;
        }
        
        tm.tm_year = year - 1900;
        tm.tm_mon = month - 1;
        tm.tm_mday = day;
        tm.tm_hour = hour;
        tm.tm_min = minute;
        tm.tm_sec = second;
        tm.tm_isdst = -1; // Let system determine DST
        
        time_t result = mktime(&tm);
        if (result == (time_t)-1)
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Timestamp parse failed %s", timestamp_str);
            return 0;
        }
        return result;
    }
    
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid timestamp format: %s", timestamp_str);
    return 0;
}

void generateSHA256(const unsigned char* text, char* hash)
{  	
	mbedtls_md_context_t ctx;
	mbedtls_md_type_t md_type = MBEDTLS_MD_SHA256;
    char binhash[32];

	mbedtls_md_init(&ctx);
	mbedtls_md_setup(&ctx, mbedtls_md_info_from_type(md_type), 0);
	mbedtls_md_starts(&ctx);
	mbedtls_md_update(&ctx, (const unsigned char*)text, (size_t)strlen((const char*)text));
	mbedtls_md_finish(&ctx, (unsigned char*)binhash);
	mbedtls_md_free(&ctx);
    
    // now convert the hash to a hexadecimal string (3 = 2 hex digits + NUL each step)
    for (int i = 0; i < 32; i++)
    {
        snprintf(hash + i * 2, 3, "%02x", (unsigned char)binhash[i]);
    }
    hash[64] = '\0';
   // ESP_LOG_WEB(ESP_LOG_INFO, TAG, "SHA256 source: %.32s, hash: %.32s", text, hash);    

}

// Helper to handle redirect (placeholder if needed, but we rely on correct base URL)

// Helper function to find the matching closing brace for an opening brace
// Returns pointer to closing brace or NULL if not found
static char *find_matching_brace(char *start, char *end)
{
    if (!start || !end || start >= end || *start != '{')
        return NULL;
    
    int depth = 0;
    char *pos = start;
    while (pos < end)
    {
        if (*pos == '{')
            depth++;
        else if (*pos == '}')
        {
            depth--;
            if (depth == 0)
                return pos;
        }
        pos++;
    }
    return NULL;
}

// Helper function to extract a numeric value from a JSON field
static double extract_numeric_value(char *field_start, char *obj_end)
{
    if (!field_start || !obj_end || field_start >= obj_end)
        return 0.0;
    
    char *colon = strchr(field_start, ':');
    if (!colon || colon >= obj_end)
        return 0.0;
    
    char *value_start = colon + 1;
    // Skip whitespace
    while (value_start < obj_end && (*value_start == ' ' || *value_start == '\t'))
        value_start++;
    
    if (value_start >= obj_end)
        return 0.0;
    
    return strtod(value_start, NULL);
}

// Helper function to extract a string value from a JSON field
static bool extract_string_value(char *field_start, char *obj_end, char *buffer, int buffer_size)
{
    if (!field_start || !obj_end || field_start >= obj_end || !buffer || buffer_size <= 0)
        return false;
    
    char *colon = strchr(field_start, ':');
    if (!colon || colon >= obj_end)
        return false;
    
    char *value_start = colon + 1;
    // Skip whitespace
    while (value_start < obj_end && (*value_start == ' ' || *value_start == '\t'))
        value_start++;
    
    if (value_start >= obj_end)
        return false;
    
    // Skip opening quote if present
    if (*value_start == '"')
        value_start++;
    
    // Find end of string value (quote, comma, or brace)
    char *value_end = value_start;
    while (value_end < obj_end && *value_end != '"' && *value_end != ',' && *value_end != '}')
        value_end++;
    
    int len = value_end - value_start;
    if (len > 0 && len < buffer_size)
    {
        strncpy(buffer, value_start, len);
        buffer[len] = '\0';
        return true;
    }
    return false;
}

// Scan the current sliding-window buffer for the latest glucoseMeasurement and
// for graphData history points. Called repeatedly over overlapping windows;
// re-scans are harmless (latest_timestamp compare / cgm_history_add dedup).
static void scan_glucose_window(void)
{
    // Search for "glucoseMeasurement" objects in the current buffer
    // Process all occurrences, keeping the latest one (by timestamp)
    // Handle objects that may span across chunks by using the sliding window buffer
    char *search_pos = glucose_chunk_buffer;
    char *buffer_end = glucose_chunk_buffer + glucose_chunk_buffer_len;
    
    while ((search_pos = strstr(search_pos, "\"glucoseMeasurement\"")) != NULL)
    {
        // Find the opening brace of the glucoseMeasurement object
        // In JSON: "glucoseMeasurement": { ... }
        // Look for ':' after "glucoseMeasurement", then '{' after that
        char *colon_pos = search_pos;
        while (colon_pos < buffer_end && *colon_pos != ':')
            colon_pos++;
        
        if (colon_pos >= buffer_end)
        {
            // Colon not found yet (might be in next chunk), skip for now
            search_pos++;
            continue;
        }
        
        // Look for '{' after the colon (skip whitespace)
        char *obj_start = colon_pos + 1;
        while (obj_start < buffer_end && (*obj_start == ' ' || *obj_start == '\t' || *obj_start == '\n' || *obj_start == '\r'))
            obj_start++;
        
        if (obj_start >= buffer_end || *obj_start != '{')
        {
            // Opening brace not found yet (might be in next chunk), skip for now
            search_pos++;
            continue;
        }
        
        // Find the matching closing brace
        char *obj_end = find_matching_brace(obj_start, buffer_end);
        if (!obj_end)
        {
            // Object spans beyond current buffer - it will be processed when more chunks arrive
            // Don't skip it completely, but we can't process it yet
            // The sliding window buffer will preserve it for the next chunk
            search_pos++;
            continue;
        }
        
        // We have a complete glucoseMeasurement object - extract values
        double glucose_value = 0.0;
        int trend_arrow = 0;
        time_t timestamp = 0;
        bool has_valid_value = false;
        
        // Try to extract ValueInMgPerDl
        char *value_field = strstr(obj_start, "\"ValueInMgPerDl\"");
        if (value_field && value_field < obj_end)
        {
            glucose_value = extract_numeric_value(value_field, obj_end);
            if (glucose_value > 0 && glucose_value < 1000) // Reasonable range check
            {
                has_valid_value = true;
            }
        }
        
        // If ValueInMgPerDl not found, try ValueInMmolPerl and convert to mg/dL
        if (!has_valid_value)
        {
            value_field = strstr(obj_start, "\"ValueInMmolPerl\"");
            if (value_field && value_field < obj_end)
            {
                double glucose_mmol = extract_numeric_value(value_field, obj_end);
                if (glucose_mmol > 0 && glucose_mmol < 100) // Reasonable range check for mmol/L
                {
                    // Convert mmol/L to mg/dL: mg/dL = mmol/L * 18.0182
                    glucose_value = glucose_mmol * 18.0182;
                    has_valid_value = true;
                }
            }
        }
        
        // Extract TrendArrow from the same glucoseMeasurement object
        if (has_valid_value)
        {
            char *trend_field = strstr(obj_start, "\"TrendArrow\"");
            if (trend_field && trend_field < obj_end)
            {
                double trend_val = extract_numeric_value(trend_field, obj_end);
                trend_arrow = (int)trend_val;
            }
            
            // Extract FactoryTimestamp (UTC) from the same glucoseMeasurement object
            char *timestamp_field = strstr(obj_start, "\"FactoryTimestamp\"");
            if (!timestamp_field || timestamp_field >= obj_end)
            {
                // Fallback to legacy Timestamp field
                timestamp_field = strstr(obj_start, "\"Timestamp\"");
            }
            
            if (timestamp_field && timestamp_field < obj_end)
            {
                char timestamp_str[64];
                if (extract_string_value(timestamp_field, obj_end, timestamp_str, sizeof(timestamp_str)))
                {
                    // Check if this is FactoryTimestamp (UTC) or legacy Timestamp
                    if (strstr(timestamp_field, "\"FactoryTimestamp\"") != NULL)
                    {
                        timestamp = parse_utc_timestamp(timestamp_str);
                    }
                    else
                    {
                        // Legacy Timestamp format
                        timestamp = parse_freestyle_timestamp(timestamp_str);
                    }
                }
            }
            
            // Update latest values if this measurement is newer (or if we don't have one yet)
            if (timestamp > latest_timestamp || latest_timestamp == 0)
            {
                latest_glucose_value = glucose_value;
                latest_trend_arrow = trend_arrow;
                latest_timestamp = timestamp;
            }
        }
        
        // Move search position past the end of this object to find next occurrence
        search_pos = obj_end + 1;
    }

    // Capture graphData history points for the graph widget. Each graphData
    // object (and the latest glucoseMeasurement) carries FactoryTimestamp +
    // ValueInMgPerDl; we publish each fully-bounded one (dedup by timestamp in
    // cgm_history_add). A point is "bounded" when a following FactoryTimestamp
    // exists in the window, so we never read a value truncated by the chunk
    // boundary; the very last point per window is captured on a later scan.
    char *gp = glucose_chunk_buffer;
    while ((gp = strstr(gp, "\"FactoryTimestamp\"")) != NULL)
    {
        char *next = strstr(gp + 1, "\"FactoryTimestamp\"");
        if (!next)
            break; // unbounded tail; capture on a later scan
        char ts_str[64];
        time_t ts = 0;
        if (extract_string_value(gp, next, ts_str, sizeof(ts_str)))
            ts = parse_utc_timestamp(ts_str);
        char *vfield = strstr(gp, "\"ValueInMgPerDl\"");
        if (ts > 0 && vfield && vfield < next)
        {
            double mgdl = extract_numeric_value(vfield, next);
            if (mgdl > 0 && mgdl < 1000)
                cgm_history_add((float)mgdl, ts);
        }
        gp = next;
    }
}

// Feed one HTTP data event into the sliding window. Events can be up to
// HTTP_BUFFER_SIZE (4 KB) but the window is 1 KB, so consume the event in
// slices — append what fits, scan, keep a 512-byte tail (any partial object
// is smaller than that), repeat — so no bytes are ever dropped.
static void process_glucose_chunk(const char *chunk, int len)
{
    if (len <= 0 || glucose_chunk_buffer == NULL)
        return;

    const int tail_keep = 512;
    while (len > 0)
    {
        // Make room when the remaining event doesn't fit: keep only the
        // window tail (already-scanned bytes before it are consumed).
        if (glucose_chunk_buffer_len + len + 1 > GLUCOSE_CHUNK_BUFFER_SIZE &&
            glucose_chunk_buffer_len > tail_keep)
        {
            memmove(glucose_chunk_buffer, glucose_chunk_buffer + glucose_chunk_buffer_len - tail_keep, tail_keep);
            glucose_chunk_buffer_len = tail_keep;
        }

        int available = GLUCOSE_CHUNK_BUFFER_SIZE - glucose_chunk_buffer_len - 1;
        int copy_len = (len < available) ? len : available;
        if (copy_len <= 0)
            return; // window can't make progress; drop rather than spin

        memcpy(glucose_chunk_buffer + glucose_chunk_buffer_len, chunk, copy_len);
        glucose_chunk_buffer_len += copy_len;
        glucose_chunk_buffer[glucose_chunk_buffer_len] = '\0';
        chunk += copy_len;
        len -= copy_len;

        scan_glucose_window();
    }
}

// String-scan lookup (no cJSON): value after the first "key":, or NULL.
static const char *freestyle_json_value(const char *buf, const char *key)
{
    char pattern[32];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *field = strstr(buf, pattern);
    if (!field)
        return NULL;
    const char *colon = strchr(field + strlen(pattern), ':');
    if (!colon)
        return NULL;
    colon++;
    while (*colon == ' ' || *colon == '\t')
        colon++;
    return colon;
}

static int freestyle_json_int(const char *buf, const char *key, int def)
{
    const char *value = freestyle_json_value(buf, key);
    return value ? (int)strtol(value, NULL, 10) : def;
}

static bool freestyle_json_string(const char *buf, const char *key, char *out, size_t out_size)
{
    const char *value = freestyle_json_value(buf, key);
    if (!value || *value != '"')
        return false;
    value++;
    const char *end = strchr(value, '"');
    size_t len = end ? (size_t)(end - value) : 0;
    if (len == 0 || len >= out_size)
        return false;
    memcpy(out, value, len);
    out[len] = '\0';
    return true;
}

// Region codes are 2-3 lowercase letters (e.g. "eu", "us"); anything else is rejected.
static bool freestyle_region_valid(const char *region)
{
    size_t len = strlen(region);
    if (len < 2 || len > 3)
        return false;
    for (size_t i = 0; i < len; i++)
        if (region[i] < 'a' || region[i] > 'z')
            return false;
    return true;
}

// Sets authorization and account-id; required on every call, including the graph request.
static void freestyle_set_auth_headers(void)
{
    static char auth_header[7 + sizeof(eeprom_libre_token)]; // "Bearer " + token + NUL; static: too big for the stack, calls are serialised by the SSL lock
    snprintf(auth_header, sizeof(auth_header), "Bearer %s", eeprom_libre_token);
    esp_http_client_set_header(freestyle_client, "authorization", auth_header);
    char id_hash[65];
    generateSHA256((const unsigned char *)libre_account_id, id_hash);
    esp_http_client_set_header(freestyle_client, "account-id", id_hash);
}

// Logs an API-level login rejection (body status) and pauses login to avoid lockout.
static void freestyle_login_rejected(const char *buf, int api_status)
{
    if (api_status == 2)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle login rejected: bad credentials (status 2)");
    }
    else if (api_status == 4)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle login: accept terms in the LibreLinkUp app (status 4)");
    }
    else if (api_status == 429 || freestyle_json_int(buf, "code", -1) == 60)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle login: account locked (status %d)", api_status);
    }
    else if (api_status == 920)
    {
        char min_version[16];
        if (freestyle_json_string(buf, "minimumVersion", min_version, sizeof(min_version)))
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle login: app version %s too old, need %s", LIBRE_CLIENT_VERSION, min_version);
        else
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle login: app version too old (status 920)");
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle login: API status %d", api_status);
    }
    libre_login_block_until_us = esp_timer_get_time() + LIBRE_LOGIN_COOLDOWN_US;
}

// Function to handle redirects or determine base URL based on region
static const char *get_freestyle_base_url()
{
    if (eeprom_libre_region_url[0] != '\0')
    {
        return eeprom_libre_region_url;
    }

    switch (eeprom_libre_region)
    {
    case 1:
        return LIBRE_US_BASE_URL;
    case 2:
        return LIBRE_EU_BASE_URL;
    case 3:
        return LIBRE_DE_BASE_URL;
    case 4:
        return LIBRE_FR_BASE_URL;
    case 5:
        return LIBRE_JP_BASE_URL;
    case 6:
        return LIBRE_AU_BASE_URL;
    case 7:
        return LIBRE_BASE_URL; // Global/RoW
    default:
        return LIBRE_BASE_URL;
    }
}

// HTTP event handler for Freestyle requests
static esp_err_t freestyle_http_event_handler(esp_http_client_event_t *evt)
{
    switch (evt->event_id)
    {
    case HTTP_EVENT_ERROR:
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle HTTP error (errno %d)", esp_http_client_get_errno(evt->client));
        freestyle_response_len = 0;
        if (is_glucose_chunk_mode)
        {
            glucose_chunk_buffer_len = 0;
            latest_glucose_value = 0.0;
            latest_trend_arrow = 0;
        }
        break;
    case HTTP_EVENT_ON_DATA:
        if (is_glucose_chunk_mode)
        {
            // Process chunks incrementally for glucose fetch
            if (evt->data_len > 0)
            {
                process_glucose_chunk(evt->data, evt->data_len);                
            }
        }
        else
        {
            // Original buffer-based processing for other requests
            // Ensure we have a valid buffer and the data will fit
            if (freestyle_response_buffer == NULL)
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Response buffer is NULL");
                return ESP_FAIL;
            }

            // Check if we have enough space
            if (evt->data_len <= 0 || freestyle_response_len < 0 ||
                (freestyle_response_len + evt->data_len) >= HTTP_BUFFER_SIZE)
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Buffer overflow len=%d data=%d max=%d",
                            freestyle_response_len, evt->data_len, HTTP_BUFFER_SIZE);
                freestyle_response_len = 0;
                return ESP_FAIL;
            }

            // Safe to copy the data
            memcpy(freestyle_response_buffer + freestyle_response_len, evt->data, evt->data_len);
            freestyle_response_len += evt->data_len;
            freestyle_response_buffer[freestyle_response_len] = '\0';
        }
        break;
    case HTTP_EVENT_ON_FINISH:
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Freestyle HTTP done");
        break;
    default:
        break;
    }
    return ESP_OK;
}

bool init_freestyle_client(void)
{
    if (freestyle_client_initialized)
        return true;

    glucose_data.trend_arrow = -1;


    const char *base_url = get_freestyle_base_url();
    if (!base_url || base_url[0] == '\0')
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle invalid base URL");
        return false;
    }

    // Initialize the client with base configuration
    esp_http_client_config_t config = {
        .url = base_url, // Just use the base URL initially
        .method = HTTP_METHOD_POST,
        .timeout_ms = 10000,
        .is_async = false,
        .buffer_size = 2048,
        // TX must hold one header. "authorization: Bearer " plus
        // eeprom_libre_token[1024] is ~1050 bytes, so 1024 would drop the Bearer line.
        .buffer_size_tx = 2048,
        .crt_bundle_attach = custom_crt_bundle_attach,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .tls_version = ESP_TLS_VER_TLS_1_2,        
        .user_agent = "Frixos HTTP Client",
        .event_handler = freestyle_http_event_handler,
    };

    freestyle_client = esp_http_client_init(&config);
    if (!freestyle_client)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to initialize Freestyle client");
        return false;
    }

    // Set common headers
    esp_http_client_set_header(freestyle_client, "Content-Type", "application/json");
    esp_http_client_set_header(freestyle_client, "Accept", "application/json");
    // Don't request gzip compression - let ESP-IDF handle it automatically if needed
    esp_http_client_set_header(freestyle_client, "cache-control", "no-cache");
    // Use "close" instead of "Keep-Alive" to free resources after each request
    esp_http_client_set_header(freestyle_client, "connection", "close");
    esp_http_client_set_header(freestyle_client, "product", "llu.android");
    esp_http_client_set_header(freestyle_client, "version", LIBRE_CLIENT_VERSION);

    freestyle_client_initialized = true;
    return true;
}

void cleanup_freestyle_client(void)
{
    if (freestyle_client)
    {
        esp_http_client_cleanup(freestyle_client);
        freestyle_client = NULL;
    }
    freestyle_client_initialized = false;
}

static bool login_request(bool *redirected)
{  
    
    // Guard against recursive calls
    if (login_freestyle_in_progress)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Freestyle login already in progress");
        return false;
    }
    login_freestyle_in_progress = true;
    
    if (eeprom_glucose_username[0] == '\0' || eeprom_glucose_password[0] == '\0')
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Libre credentials not set");
        login_freestyle_in_progress = false;
        return false;
    }

    // Initialize client if not already done
    if (!freestyle_client_initialized)
        if (!init_freestyle_client())
        {
            login_freestyle_in_progress = false;
            return false;
        }

    char login_url[128];
    snprintf(login_url, sizeof(login_url), "%s/llu/auth/login", get_freestyle_base_url());

    // Check heap memory before attempting SSL connection
    size_t free_heap = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    if (free_heap < 20000) // Less than 20KB free - SSL needs significant memory
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Low heap %d (need ~20K)", free_heap);
        login_freestyle_in_progress = false;
        return false;
    }

    // Acquire SSL connection semaphore before making SSL connection
    if (!acquire_ssl_semaphore("login_freestyle"))
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "SSL lock failed (Freestyle login)");
        login_freestyle_in_progress = false;
        return false;
    }

    freestyle_response_buffer = get_shared_buffer(HTTP_BUFFER_SIZE, "FREESTYLE_HTTP");
    if (!freestyle_response_buffer)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to allocate response buffer (heap: %d bytes free)", heap_caps_get_free_size(MALLOC_CAP_8BIT));
        release_ssl_semaphore();
        login_freestyle_in_progress = false;
        return false;
    }
    freestyle_response_len = 0;

    // Update URL and method for this request
    esp_http_client_set_url(freestyle_client, login_url);
    esp_http_client_set_method(freestyle_client, HTTP_METHOD_POST);

    cJSON *login_json = cJSON_CreateObject();
    cJSON_AddStringToObject(login_json, "email", eeprom_glucose_username);
    cJSON_AddStringToObject(login_json, "password", eeprom_glucose_password);
    char *post_data = cJSON_PrintUnformatted(login_json);
    cJSON_Delete(login_json);

    if (!post_data)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "cJSON_PrintUnformatted failed (login body)");
        release_shared_buffer(freestyle_response_buffer);
        freestyle_response_buffer = NULL;
        release_ssl_semaphore();
        login_freestyle_in_progress = false;
        return false;
    }

    esp_http_client_set_post_field(freestyle_client, post_data, strlen(post_data));

    bool success = false;
    esp_err_t http_err = esp_http_client_perform(freestyle_client);
    
    if (http_err == ESP_OK)
    {
        int status_code = esp_http_client_get_status_code(freestyle_client);
        if (status_code == 200 && freestyle_response_len > 0)
        {

            int api_status = freestyle_json_int(freestyle_response_buffer, "status", -1);
            const char *redirect_value = freestyle_json_value(freestyle_response_buffer, "redirect");
            if (api_status == 0 && redirect_value && strncmp(redirect_value, "true", 4) == 0)
            {
                char region[8];
                if (freestyle_json_string(freestyle_response_buffer, "region", region, sizeof(region)) &&
                    freestyle_region_valid(region))
                {
                    snprintf(eeprom_libre_region_url, sizeof(eeprom_libre_region_url), "https://api-%s.libreview.io", region);
                    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Freestyle redirected to region %s", region);
                    freestyle_reset_connection();
                    *redirected = true;
                }
                else
                {
                    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle redirect: invalid region");
                }
            }
            else if (api_status != 0)
            {
                freestyle_login_rejected(freestyle_response_buffer, api_status);
            }

            // Extract token and account ID directly from JSON string without full parsing
            // Look for "authTicket" then find "token" within it
            char *auth_ticket = strstr(freestyle_response_buffer, "\"authTicket\"");
            if (auth_ticket)
            {
                char *token_field = strstr(auth_ticket, "\"token\"");
                if (token_field)
                {
                    char *colon = strchr(token_field, ':');
                    if (colon)
                    {
                        char *value_start = colon + 1;
                        // Skip whitespace
                        while (*value_start == ' ' || *value_start == '\t')
                            value_start++;
                        // Skip opening quote if present
                        if (*value_start == '"')
                            value_start++;
                        char *value_end = value_start;
                        // Find end of value (quote, comma, or brace)
                        while (*value_end && *value_end != '"' && *value_end != ',' && *value_end != '}')
                            value_end++;
                        int token_len = value_end - value_start;
                        if (token_len > 0 && token_len < sizeof(eeprom_libre_token))
                        {
                            strncpy(eeprom_libre_token, value_start, token_len);
                            eeprom_libre_token[token_len] = '\0';
                        }
                    }
                }
            }

            // Look for "user" then find "id" within it
            char *user_obj = strstr(freestyle_response_buffer, "\"user\"");
            if (user_obj)
            {
                char *id_field = strstr(user_obj, "\"id\"");
                if (id_field)
                {
                    char *colon = strchr(id_field, ':');
                    if (colon)
                    {
                        char *value_start = colon + 1;
                        // Skip whitespace
                        while (*value_start == ' ' || *value_start == '\t')
                            value_start++;
                        // Skip opening quote if present
                        if (*value_start == '"')
                            value_start++;
                        char *value_end = value_start;
                        // Find end of value (quote, comma, or brace)
                        while (*value_end && *value_end != '"' && *value_end != ',' && *value_end != '}')
                            value_end++;
                        int id_len = value_end - value_start;
                        if (id_len > 0 && id_len < sizeof(libre_account_id))
                        {
                            strncpy(libre_account_id, value_start, id_len);
                            libre_account_id[id_len] = '\0';
                        }
                    }
                }
            }

            if (api_status == 0 && !*redirected && eeprom_libre_token[0] != '\0' && libre_account_id[0] != '\0')
            {
                success = true;
           }
            else
            {
                if (api_status == 0 && !*redirected)
                    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle login: no token/account ID");
            }
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "login_freestyle: Login failed, status: %d", status_code);
        }
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle login HTTP %s (errno %d)", esp_err_to_name(http_err), esp_http_client_get_errno(freestyle_client));
        
        // If SSL handshake failed, the client might be in a bad state - recreate it
        // Check for connection failures (ESP_FAIL is returned for SSL handshake failures)
        if (http_err == ESP_FAIL)
        {
            esp_http_client_cleanup(freestyle_client);
            freestyle_client = NULL;
            freestyle_client_initialized = false;
            
            // Try to reinitialize the client for next time
            if (!init_freestyle_client())
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "login_freestyle: Failed to recreate client after SSL failure");
            }
        }
        else
        {
            // A read timeout (EAGAIN) leaves the client mid-request; the next perform
            // would only wait for headers again. Close so the next request starts clean.
            freestyle_reset_connection();
        }
    }

    free(post_data);
    release_shared_buffer(freestyle_response_buffer);
    freestyle_response_buffer = NULL;
    
    // Always release SSL semaphore before returning
    release_ssl_semaphore();
    
    // Clear the in-progress flag
    login_freestyle_in_progress = false;
    return success;
}

bool login_freestyle(void)
{
    if (esp_timer_get_time() < libre_login_block_until_us)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Freestyle login paused after API rejection");
        return false;
    }

    // Start from the configured region; a redirect sets it for this session only
    eeprom_libre_region_url[0] = '\0';
    bool redirected = false;
    if (login_request(&redirected))
        return true;
    if (!redirected)
        return false;

    redirected = false;
    return login_request(&redirected);
}

static bool fetch_patient_id(void)
{    
    if (eeprom_libre_token[0] == '\0')
        return false;

    if (!freestyle_client_initialized)
        if (!init_freestyle_client())
            return false;
    
    char connections_url[128];
    snprintf(connections_url, sizeof(connections_url), "%s/llu/connections", get_freestyle_base_url());

    // Acquire SSL connection semaphore before making SSL connection
    if (!acquire_ssl_semaphore("fetch_patient_id"))
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "SSL lock failed (patient ID)");
        return false;
    }

    freestyle_response_buffer = get_shared_buffer(HTTP_BUFFER_SIZE, "FREESTYLE_HTTP");
    if (!freestyle_response_buffer)
    {
        release_ssl_semaphore();
        return false;
    }
    freestyle_response_len = 0;

    // Update URL and method for this request
    esp_http_client_set_url(freestyle_client, connections_url);
    esp_http_client_set_method(freestyle_client, HTTP_METHOD_GET);

    // "Bearer " + token + NUL; static: too big for the stack, calls are serialised by the SSL lock
    static char auth_header[7 + sizeof(eeprom_libre_token)];
    snprintf(auth_header, sizeof(auth_header), "Bearer %s", eeprom_libre_token);
    esp_http_client_set_header(freestyle_client, "authorization", auth_header);
    char id_hash[65];
    generateSHA256((const unsigned char*)libre_account_id, id_hash);    
    esp_http_client_set_header(freestyle_client, "account-id", id_hash);
    

    bool success = false;
    esp_err_t patient_err = esp_http_client_perform(freestyle_client);
    if (patient_err != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle connections HTTP %s (errno %d)", esp_err_to_name(patient_err), esp_http_client_get_errno(freestyle_client));
        // A read timeout (EAGAIN) leaves the client mid-request and every later
        // perform only waits for headers again; close so the retry sends a new request.
        freestyle_reset_connection();
    }
    if (patient_err == ESP_OK)
    {
        int status_code = esp_http_client_get_status_code(freestyle_client);
        if (status_code == 200 && freestyle_response_len > 0)
        {
            // Extract patientId from first element in data array without JSON parsing
            // Look for "patientId" field (should be in first array element)
            char *patient_id_field = strstr(freestyle_response_buffer, "\"patientId\"");
            if (patient_id_field)
            {
                char *colon = strchr(patient_id_field, ':');                
                if (colon)
                {
                    char *value_start = colon + 1;
                    // Skip whitespace
                    while (*value_start == ' ' || *value_start == '\t')
                        value_start++;
                    // Skip opening quote if present
                    if (*value_start == '"')
                        value_start++;
                    char *value_end = value_start;
                    // Find end of value (quote, comma, or brace)
                    while (*value_end && *value_end != '"' && *value_end != ',' && *value_end != '}')
                        value_end++;
                    int id_len = value_end - value_start;
                    if (id_len > 0 && id_len < sizeof(eeprom_libre_patient_id))
                    {
                        strncpy(eeprom_libre_patient_id, value_start, id_len);
                        eeprom_libre_patient_id[id_len] = '\0';
                        success = true;                        
                    }
                }
            }
        }
    }

    release_shared_buffer(freestyle_response_buffer);
    freestyle_response_buffer = NULL;
    
    // Always release SSL semaphore before returning
    release_ssl_semaphore();
    return success;
}

bool fetch_freestyle_glucose(void)
{
    for (int attempt = 0; attempt < 2; attempt++)
    {
        if (!freestyle_client_initialized)
        {
            if (!init_freestyle_client())
                return false;
        }

        if (eeprom_libre_token[0] == '\0' || libre_account_id[0] == '\0')
        {
            if (!login_freestyle())
                return false;
        }

        if (eeprom_libre_patient_id[0] == '\0')
        {
            if (!fetch_patient_id())
                return false;
        }

        char graph_url[256];
        snprintf(graph_url, sizeof(graph_url), "%s/llu/connections/%s/graph", get_freestyle_base_url(), eeprom_libre_patient_id);

        if (!freestyle_acquire_chunk_buffer())
            return false;

        // Enable chunk processing mode for glucose fetch
        is_glucose_chunk_mode = true;
        latest_glucose_value = 0.0;
        latest_trend_arrow = 0;
        latest_timestamp = 0;
        cgm_history_begin(); // collect graphData history for the graph widget

        // Update URL and method for this request
        esp_http_client_set_url(freestyle_client, graph_url);
        freestyle_set_auth_headers();
        esp_http_client_set_method(freestyle_client, HTTP_METHOD_GET);

        if (!acquire_ssl_semaphore("fetch_freestyle_glucose"))
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to acquire SSL semaphore for fetch_freestyle_glucose");
            is_glucose_chunk_mode = false;
            freestyle_release_chunk_buffer();
            return false;
        }

        bool success = false;
        esp_err_t http_err = esp_http_client_perform(freestyle_client);
        if (http_err == ESP_OK)
        {
            int status_code = esp_http_client_get_status_code(freestyle_client);
            if (status_code == 200)
            {
                success = true; // HTTP request succeeded
                if (latest_timestamp == 0 || latest_glucose_value <= 0)
                    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Freestyle: no glucoseMeasurement parsed (val %.0f ts %ld)",
                                latest_glucose_value, (long)latest_timestamp);
                // Ensure the newest reading is in the graph history (it may be
                // the unbounded last point the streaming capture skipped).
                if (latest_glucose_value > 0 && latest_timestamp > 0)
                    cgm_history_add((float)latest_glucose_value, latest_timestamp);
                // Use the latest glucose value extracted from chunks
                if (latest_timestamp > glucose_data.timestamp)
                {
                    glucose_data.previous_gl_mgdl = glucose_data.current_gl_mgdl;
                    glucose_data.current_gl_mgdl = latest_glucose_value;
                    if (glucose_data.previous_gl_mgdl > 0)
                        glucose_data.gl_diff = glucose_data.current_gl_mgdl - glucose_data.previous_gl_mgdl;
                    else
                        glucose_data.gl_diff = 0;
                    // Map Freestyle trend_arrow (1-5) to standard values (0-4)
                    // Freestyle: 1=down fast, 2=down, 3=stable, 4=up, 5=up fast
                    // Standard:  0=down fast, 1=down, 2=stable, 3=up, 4=up fast
                    if (latest_trend_arrow >= 1 && latest_trend_arrow <= 5)
                        glucose_data.trend_arrow = latest_trend_arrow - 1; // Map 1-5 to 0-4
                    else
                        glucose_data.trend_arrow = -1; // no arrow if invalid or 0
                    // Use timestamp from CGM data if available, otherwise use current time
                    if (latest_timestamp > 0)
                    {
                        glucose_data.timestamp = latest_timestamp;
                    }
                    else
                    {
                        time(&glucose_data.timestamp); // Fallback to current time if parsing failed
                    }
                    success = true; // Data was updated
                    if (eeprom_glucose_unit == 1)
                    {
                        float glucose_mmol = glucose_data.current_gl_mgdl / 18.0182f;
                        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Freestyle ok %.1f mmol/L trend %i", glucose_mmol, glucose_data.trend_arrow);
                    }
                    else
                    {
                        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Freestyle ok %.0f mg/dL trend %i", glucose_data.current_gl_mgdl, glucose_data.trend_arrow);
                    }
                }
                else
                {
                    // Data not newer, but HTTP request was successful
                    // Return true so timestamp gets updated to respect refresh interval
                    if (glucose_data.timestamp != latest_timestamp)
                    {
                        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Freestyle not newer %.0f ts %ld", glucose_data.current_gl_mgdl, (long)glucose_data.timestamp);
                        success = true; // Data was updated
                    }
                }
            }
            else if (status_code == 401 || status_code == 400)
            {
                ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Freestyle graph HTTP %d, clearing session and re-login", status_code);
                eeprom_libre_token[0] = '\0';
                eeprom_libre_patient_id[0] = '\0';
            }
            else
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle glucose fetch returned http error: %d", status_code);
                freestyle_reset_connection();
            }
        }
        else
        {
            // Transport failure (often a TLS handshake that ran out of heap): the
            // token is still valid, and re-login is the costliest request (~45 KB).
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle fetch failed: %s (errno %d)", esp_err_to_name(http_err), esp_http_client_get_errno(freestyle_client));
            freestyle_reset_connection();
        }

        // Disable chunk processing mode and release SSL semaphore before any retry/return.
        is_glucose_chunk_mode = false;
        freestyle_release_chunk_buffer();
        release_ssl_semaphore();

        if (success)
            return true;

        // A transfer cut mid-stream leaves only the oldest graphData points; a
        // graph backfill seeded from that would keep a gap until the ring rolls over.
        cgm_history_begin();
    }

    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Freestyle fetch failed (retry)");
    cleanup_freestyle_client();
    return false;
}

void format_glucose_time_token(char *buffer, size_t buffer_size)
{
    if (glucose_data.current_gl_mgdl <= 0)
    {
        buffer[0] = '\0';
        return;
    }

    struct tm timeinfo;
    localtime_r(&glucose_data.timestamp, &timeinfo);
    format_local_time(buffer, buffer_size, &timeinfo);
}

void format_glucose_token(char *buffer, size_t buffer_size)
{
    if (glucose_data.current_gl_mgdl <= 0)
    {
        snprintf(buffer, buffer_size, "Glucose: N/A");
        return;
    }

    struct tm timeinfo;
    localtime_r(&glucose_data.timestamp, &timeinfo);
    char time_str[32];
    format_local_time(time_str, sizeof(time_str), &timeinfo);

    if (eeprom_glucose_unit == 1)
    {
        // Display in mmol/L with 1 decimal place
        float glucose_mmol = glucose_data.current_gl_mgdl / 18.0182f;
        float diff_mmol = glucose_data.gl_diff / 18.0182f;
        // Format with arrow (Freestyle style) in mmol/L
        snprintf(buffer, buffer_size, "%.1f mmol/l %+.2f@%s",
                 glucose_mmol,
                 diff_mmol,
                 time_str);
    }
    else
    {
        // Format with arrow (Freestyle style) in mg/dL
        snprintf(buffer, buffer_size, "%.0f mg/dl %+.0f@%s",
                 glucose_data.current_gl_mgdl,
                 glucose_data.gl_diff,
                 time_str);
    }
}

// Get plain glucose reading (just the number, no formatting)
void get_glucose_reading_plain(char *buffer, size_t buffer_size)
{
    if (glucose_data.current_gl_mgdl <= 0)
    {
        snprintf(buffer, buffer_size, "-");
        return;
    }

    if (eeprom_glucose_unit == 1)
    {
        // Display in mmol/L with 1 decimal place
        float glucose_mmol = glucose_data.current_gl_mgdl / 18.0182f;
        snprintf(buffer, buffer_size, "%.1f", glucose_mmol);
    }
    else
    {
        // Display in mg/dL as integer
        snprintf(buffer, buffer_size, "%.0f", glucose_data.current_gl_mgdl);
    }
}
