/**
 * ESP-IDF Web Configuration Interface
 * Implementation file for settings management
 */

#include "f-settings.h"
#include "f-integrations.h"
#include "f-provisioning.h"
#include "f-membuffer.h"
#include "frixos.h"
#include "f-reboot.h"
#include "f-display.h"
#include "f-screen-layout-bin.h"
#include "f-pwm.h"
#include "f-wifi.h"
#include "f-ota.h"
#include "f-wu.h"
#include "f-auth.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <math.h>
#include <dirent.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <errno.h>
#include "esp_err.h"
#include "esp_vfs.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include "build_time.h" // BUILD_TIMESTAMP — regenerated on every build by CMake
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_system.h"
#include "esp_clk_tree.h"
#include "esp_timer.h"
#include "f-luxlog.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "unistd.h"
#include "lwip/ip_addr.h"

/*
 * Field Name Mappings (pXX format to reduce HTTP header size):
 *
 * Basic Settings:
 * - p00 = hostname (Device hostname)
 * - p34 = wifi_ssid (WiFi SSID)
 * - p35 = wifi_pass (WiFi password)
 * - p36 = fahrenheit (Temperature unit)
 * - p37 = hour12 (12-hour format)
 * - p39 = update_firmware (Auto firmware update)
 * - p38 = scroll_speed (Scroll speed)
 * - p40 = dark_theme (Dark theme)
 * - p41 = language (Language index: 0=en, 1=de, 2=fr, 3=it, 4=pt, 5=sv, 6=da)
 *
 * Advanced Settings:
 * - p01 = ofs_x (X offset)
 * - p02 = ofs_y (Y offset)
 * - p03 = rotation (Display rotation)
 * - p04 = dayfont (Day font)
 * - p05 = nightfont (Night font)
 * - p06 = quiet_scroll (Show scrolling message)
 * - p07 = quiet_weather (Show weather forecast)
 * - p08 = show_grid (Show grid)
 * - p09 = mirroring (Mirror display)
 * - p10 = color_filter (Day color filter)
 * - p11 = night_color_filter (Night color filter)
 * - p12 = msg_color (Message color)
 * - p13 = msg_font (Message font)
 * - p14 = scroll_delay (Scroll delay)
 * - p67 = scroll_engine (0 = LVGL animation, 1 = Frixos belt)
 * - p15 = night_msg_color (Night message color)
 * - p16 = message (Scrolling message)
 * - p17 = lat (Latitude)
 * - p18 = lon (Longitude)
 * - p19 = timezone (Timezone)
 * - p20 = lux_sensitivity (Light sensitivity)
 * - p21 = lux_threshold (Light threshold)
 * - p22 = dim_mode (0=brightness, 1=full, 2=time-of-day)
 * - p55 = dim_start (Time-of-day dimming start, minutes from midnight)
 * - p56 = dim_end (Time-of-day dimming end, minutes from midnight)
 * - p23 = brightness_LED (LED brightness array)
 * - p24 = show_leading_zero (Show leading zero)
 * - p50 = dots_breathe (Disable breathing time dots)
 * - p42 = pwm_frequency (PWM frequency in Hz, range 60-50000)
 * - p43 = max_power (Max power, range 1-1023)
 *
 * Integration Settings (shortened):
 * - p25 = eeprom_ha_url (Home Assistant URL)
 * - p26 = eeprom_ha_token (Home Assistant token)
 * - p27 = eeprom_ha_refresh_mins (HA refresh interval)
 * - p28 = eeprom_stock_key (Stock API key)
 * - p29 = eeprom_stock_refresh_mins (Stock refresh interval)
 * - p64 = eeprom_wu_station (Weather Underground station ID)
 * - p65 = eeprom_wu_key (Weather Underground API key)
 * - p66 = eeprom_wu_refresh_mins (Weather Underground refresh interval)
 * - p30 = eeprom_dexcom_region (Dexcom region)
 * - p31 = eeprom_glucose_username (Shared glucose username)
 * - p32 = eeprom_glucose_password (Shared glucose password)
 * - p33 = eeprom_glucose_refresh (Shared glucose refresh interval)
 * - p45 = glucose_validity_duration (Glucose data validity duration in minutes)
 * - p48 = eeprom_sec_time (Alternate time display duration in seconds)
 * - p49 = eeprom_sec_cgm (Alternate CGM display duration in seconds)
 * - p57 = eeprom_sec_weather (Alternate weather temperature display duration in seconds)
 * - p58 = eeprom_disp_sched (Display schedule JSON)
 * - p59 = eeprom_disp_sched_aux (Aux digit display schedule JSON)
 * - p44 = eeprom_libre_region (Libre region)
 * - p54 = eeprom_ns_url (Nightscout URL, max 100 chars)
 *
 * Network / Static IP Settings:
 * - p60 = static_ip (Static IP address, empty = DHCP)
 * - p61 = static_gw (Default gateway)
 * - p62 = static_nm (Subnet mask, default 255.255.255.0)
 * - p63 = static_dns (DNS servers, comma-separated e.g. "8.8.8.8,8.8.4.4")
 */

// Tag for logging
static const char *TAG = "f-settings";

#define SCREEN_LAYOUT_MIME "application/vnd.frixos.screen-layout+1"

/* ---- Display schedule helpers ---- */

static void parse_display_schedule_into(display_slot_t *out_slots, int *out_count,
                                        const char *json, const char *log_label)
{
    *out_count = 0;
    if (!json || json[0] == '\0') return;

    cJSON *arr = cJSON_Parse(json);
    if (!arr || !cJSON_IsArray(arr)) { cJSON_Delete(arr); return; }

    int count = cJSON_GetArraySize(arr);
    if (count > MAX_DISPLAY_SLOTS) count = MAX_DISPLAY_SLOTS;

    for (int i = 0; i < count; i++)
    {
        cJSON *slot = cJSON_GetArrayItem(arr, i);
        if (!slot) continue;
        cJSON *t = cJSON_GetObjectItem(slot, "t");
        cJSON *d = cJSON_GetObjectItem(slot, "d");
        if (!cJSON_IsNumber(t) || !cJSON_IsNumber(d)) continue;

        int type = t->valueint;
        if (type < SLOT_TYPE_TIME || type > SLOT_TYPE_HA) continue;
        int dur = d->valueint;
        if (dur <= 0 || dur > 3600) continue;

        display_slot_t *s = &out_slots[*out_count];
        s->type      = (slot_type_t)type;
        s->duration  = (uint16_t)dur;
        s->entity[0] = '\0';
        s->label[0]  = '\0';
        s->name[0]   = '\0';

        if (type == SLOT_TYPE_HA)
        {
            cJSON *e = cJSON_GetObjectItem(slot, "e");
            if (cJSON_IsString(e) && e->valuestring[0] != '\0')
            {
                /* Accept the message-token form too: [HA:sensor.temp.1] -> sensor.temp.1 */
                const char *ev = e->valuestring;
                size_t len = strlen(ev);
                if (strncmp(ev, "[HA:", 4) == 0 && len > 5 && ev[len - 1] == ']')
                {
                    ev += 4;
                    len -= 5;
                }
                if (len > SLOT_ENTITY_LEN - 1) len = SLOT_ENTITY_LEN - 1;
                memcpy(s->entity, ev, len);
                s->entity[len] = '\0';
            }
            else continue; /* HA slot with no entity is useless */
        }

        cJSON *l = cJSON_GetObjectItem(slot, "l");
        if (cJSON_IsString(l) && l->valuestring[0] != '\0')
        {
            strncpy(s->label, l->valuestring, sizeof(s->label) - 1);
            s->label[sizeof(s->label) - 1] = '\0';
        }
        cJSON *n = cJSON_GetObjectItem(slot, "n");
        if (cJSON_IsString(n) && n->valuestring[0] != '\0')
        {
            strncpy(s->name, n->valuestring, sizeof(s->name) - 1);
            s->name[sizeof(s->name) - 1] = '\0';
        }
        (*out_count)++;
    }
    cJSON_Delete(arr);
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "%s: %d slots", log_label, *out_count);
}

void parse_display_schedule(const char *json)
{
    parse_display_schedule_into(display_schedule, &display_schedule_count, json, "Display schedule");
}

void parse_display_schedule_aux(const char *json)
{
    parse_display_schedule_into(display_schedule_aux, &display_schedule_aux_count, json, "Aux display schedule");
}

void migrate_schedule_from_legacy(void)
{
    display_schedule_count = 0;

    /* Always start with a time slot; use sec_time if set, else default 30s */
    display_schedule[display_schedule_count].type     = SLOT_TYPE_TIME;
    display_schedule[display_schedule_count].duration = eeprom_sec_time > 0 ? eeprom_sec_time : 30;
    display_schedule[display_schedule_count].entity[0] = '\0';
    display_schedule[display_schedule_count].label[0]  = '\0';
    display_schedule[display_schedule_count].name[0]   = '\0';
    display_schedule_count++;

    if (eeprom_sec_cgm > 0)
    {
        display_schedule[display_schedule_count].type     = SLOT_TYPE_CGM;
        display_schedule[display_schedule_count].duration = eeprom_sec_cgm;
        display_schedule[display_schedule_count].entity[0] = '\0';
        display_schedule[display_schedule_count].label[0]  = '\0';
        display_schedule[display_schedule_count].name[0]   = '\0';
        display_schedule_count++;
    }
    if (eeprom_sec_weather > 0)
    {
        display_schedule[display_schedule_count].type     = SLOT_TYPE_WEATHER_TEMP;
        display_schedule[display_schedule_count].duration = eeprom_sec_weather;
        display_schedule[display_schedule_count].entity[0] = '\0';
        display_schedule[display_schedule_count].label[0]  = '\0';
        display_schedule[display_schedule_count].name[0]   = '\0';
        display_schedule_count++;
    }

    /* Serialise into eeprom_disp_sched so it persists on next boot */
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < display_schedule_count; i++)
    {
        cJSON *slot = cJSON_CreateObject();
        cJSON_AddNumberToObject(slot, "t", display_schedule[i].type);
        cJSON_AddNumberToObject(slot, "d", display_schedule[i].duration);
        if (display_schedule[i].type == SLOT_TYPE_HA)
            cJSON_AddStringToObject(slot, "e", display_schedule[i].entity);
        if (display_schedule[i].label[0] != '\0')
            cJSON_AddStringToObject(slot, "l", display_schedule[i].label);
        if (display_schedule[i].name[0] != '\0')
            cJSON_AddStringToObject(slot, "n", display_schedule[i].name);
        cJSON_AddItemToArray(arr, slot);
    }
    char *out = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (out)
    {
        strncpy(eeprom_disp_sched, out, sizeof(eeprom_disp_sched) - 1);
        eeprom_disp_sched[sizeof(eeprom_disp_sched) - 1] = '\0';
        free(out);
        write_nvs_parameters();
    }
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Migrated legacy schedule: %d slots", display_schedule_count);
}

// HTTP server handle
static httpd_handle_t server = NULL;

// Server state tracking
static struct
{
    int active_connections;
    SemaphoreHandle_t mutex;
    bool is_restarting;
} server_state = {0, NULL, false};

// Helper function declarations
static bool check_memory_available(void);

// Add memory tracking structure
static struct
{
    size_t peak_usage;
    size_t current_usage;
    SemaphoreHandle_t mutex;
} memory_stats = {0, 0, NULL};

// Add memory tracking function
static void track_memory_allocation(size_t size)
{
    if (memory_stats.mutex && xSemaphoreTake(memory_stats.mutex, pdMS_TO_TICKS(100)) == pdTRUE)
    {
        memory_stats.current_usage += size;
        if (memory_stats.current_usage > memory_stats.peak_usage)
        {
            memory_stats.peak_usage = memory_stats.current_usage;
        }
        xSemaphoreGive(memory_stats.mutex);
    }
}

static void track_memory_free(size_t size)
{
    if (memory_stats.mutex && xSemaphoreTake(memory_stats.mutex, pdMS_TO_TICKS(100)) == pdTRUE)
    {
        if (memory_stats.current_usage >= size)
        {
            memory_stats.current_usage -= size;
        }
        xSemaphoreGive(memory_stats.mutex);
    }
}

// Helper function to check memory availability
static bool check_memory_available(void)
{
    size_t free_heap = esp_get_free_heap_size();
    size_t min_free_heap = MIN_FREE_HEAP;

    // Add extra margin for HTTP operations
    if (memory_stats.current_usage > 0)
    {
        min_free_heap += memory_stats.current_usage;
    }

    if (free_heap < min_free_heap)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Low memory: %d bytes free, %d bytes in use",
                    free_heap, memory_stats.current_usage);
        return false;
    }
    return true;
}

// WiFi scanning variables
static wifi_ap_record_t ap_records[MAX_AP_SCAN];
static uint16_t ap_count = 0;
static bool wifi_scan_running = false;
static bool wifi_scan_done = false;
static SemaphoreHandle_t scan_semaphore = NULL;

// Event handler for WiFi events
static void wifi_scan_event_handler(void *arg, esp_event_base_t event_base,
                                    int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_SCAN_DONE)
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi scan completed event received");

        // Get scan results
        uint16_t scan_count = MAX_AP_SCAN;
        memset(ap_records, 0, sizeof(ap_records));
        esp_err_t err = esp_wifi_scan_get_ap_records(&scan_count, ap_records);

        if (err == ESP_OK)
        {
            ap_count = scan_count;
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Found %d networks", ap_count);

            // Sort networks by RSSI (signal strength)
            for (int i = 0; i < ap_count - 1; i++)
            {
                for (int j = i + 1; j < ap_count; j++)
                {
                    if (ap_records[j].rssi > ap_records[i].rssi)
                    {
                        wifi_ap_record_t temp = ap_records[i];
                        ap_records[i] = ap_records[j];
                        ap_records[j] = temp;
                    }
                }
            }

            // Print found networks for debugging
            for (int i = 0; i < ap_count && i < 5; i++)
            {
                ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Network %d: SSID: %s, RSSI: %d, Auth: %d",
                            i, ap_records[i].ssid, ap_records[i].rssi, ap_records[i].authmode);
            }
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to get scan results: %s", esp_err_to_name(err));
            ap_count = 0;
        }

        wifi_scan_running = false;
        wifi_scan_done = true;
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Scan complete, status updated: running=%d, done=%d",
                    wifi_scan_running, wifi_scan_done);

        // Signal that scan is complete
        if (scan_semaphore != NULL)
        {
            xSemaphoreGive(scan_semaphore);
        }
    }
}

// Function to start WiFi network scan
static esp_err_t start_wifi_scan(void)
{
    // Check if a scan is already running
    if (wifi_scan_running)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Scan already in progress");
        return ESP_ERR_INVALID_STATE;
    }

    wifi_scan_running = true;
    wifi_scan_done = false;

    // Ensure we're in the right mode for scanning
    wifi_mode_t current_mode;
    esp_err_t mode_ret = esp_wifi_get_mode(&current_mode);
    if (mode_ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to get WiFi mode: %s", esp_err_to_name(mode_ret));
    }
    else if (current_mode != WIFI_MODE_APSTA && current_mode != WIFI_MODE_STA)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Setting WiFi mode to APSTA for scanning");
        esp_wifi_set_mode(WIFI_MODE_APSTA);
    }

    // Set scan configuration
    wifi_scan_config_t scan_config = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time.active.min = 100,
        .scan_time.active.max = 300};

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Starting WiFi scan...");

    // Start scan in non-blocking mode
    esp_err_t ret = esp_wifi_scan_start(&scan_config, false);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to start scan: %s", esp_err_to_name(ret));
        wifi_scan_running = false;

        // Even if scan fails, set the done flag to true so we don't get stuck
        wifi_scan_done = true;
        return ret;
    }

    return ESP_OK;
}

// Generic file handler for static files (HTML, CSS, JS)
esp_err_t generic_file_handler(httpd_req_t *req)
{
    // Check for captive portal detection endpoints
    const char *uri = req->uri;
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Serving file for URI: %s", uri);

    // Get the filename from the URI by stripping the leading slash and query string
    const char *uri_path = uri;
    if (uri_path[0] == '/')
    {
        uri_path++;
    }

    char filename_buf[128];
    const char *filename;
    if (strlen(uri_path) == 0)
    {
        filename = "index.html";
    }
    else
    {
        strncpy(filename_buf, uri_path, sizeof(filename_buf) - 1);
        filename_buf[sizeof(filename_buf) - 1] = '\0';
        char *query = strchr(filename_buf, '?');
        if (query != NULL)
        {
            *query = '\0';
        }
        char *fragment = strchr(filename_buf, '#');
        if (fragment != NULL)
        {
            *fragment = '\0';
        }
        if (filename_buf[0] == '\0')
        {
            filename = "index.html";
        }
        else
        {
            filename = filename_buf;
        }
    }

    // Log the requested file
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Serving file: %s", filename);

    // Try multiple possible paths for the file
    FILE *file = NULL;
    esp_err_t ret = ESP_FAIL;
    // Try to open file from SPIFFS
    char filepath[128];
    snprintf(filepath, sizeof(filepath), "/spiffs/%.110s", filename);

    file = fopen(filepath, "r");
    bool gzipped = false;
    if (file == NULL)
    {
        // Releases may ship web files gzipped (about 75% smaller on the
        // filesystem); the browser unpacks them. A plain file wins when both exist.
        char gzpath[sizeof(filepath) + 3];
        snprintf(gzpath, sizeof(gzpath), "%s.gz", filepath);
        file = fopen(gzpath, "r");
        gzipped = (file != NULL);
    }
    if (file != NULL)
    {
        // We read in 1 KB chunks already; the stdio buffer only cost heap per request.
        setvbuf(file, NULL, _IONBF, 0);
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "File found at: %s", filepath);
        ret = ESP_OK;
    }

    if (ret != ESP_OK)
    {
        // If file not found, redirect to captive portal
        httpd_resp_set_status(req, "302 Found");
        char location[256];
        snprintf(location, sizeof(location), "http://%s/index.html", portal_address_str);
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "File %s not found, redirecting to: %s", filepath, location);
        httpd_resp_set_hdr(req, "Location", location);
        httpd_resp_set_hdr(req, "X-Apple-Captive", "1");
        httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
        httpd_resp_set_hdr(req, "Connection", "close");

        char response[256];
        snprintf(response, sizeof(response),
                 "<html><body>Redirecting... <a href='http://%s/index.html'>Click here</a> if not redirected.</body></html>",
                 portal_address_dns);
        httpd_resp_send(req, response, HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    // Set content type based on file extension
    if (strstr(filename, ".html"))
    {
        httpd_resp_set_type(req, "text/html");
    }
    else if (strstr(filename, ".css"))
    {
        httpd_resp_set_type(req, "text/css");
    }
    else if (strstr(filename, ".js"))
    {
        httpd_resp_set_type(req, "application/javascript");
    }
    else if (strstr(filename, ".json"))
    {
        httpd_resp_set_type(req, "application/json");
    }
    else if (strstr(filename, ".jpg") || strstr(filename, ".jpeg"))
    {
        httpd_resp_set_type(req, "image/jpeg");
    }
    else if (strstr(filename, ".png"))
    {
        httpd_resp_set_type(req, "image/png");
    }

    // UI code/translations only change with an OTA asset update; user-editable
    // files (layouts, fonts, images) are deliberately left uncached.
    // Match the extension at the end: strstr(".js") also matched ".json".
    const char *ext = strrchr(filename, '.');
    if ((ext != NULL && (strcmp(ext, ".css") == 0 || strcmp(ext, ".js") == 0 || strcmp(ext, ".ico") == 0)) ||
        strncmp(filename, "i18n/", strlen("i18n/")) == 0)
    {
        httpd_resp_set_hdr(req, "Cache-Control", "max-age=600");
    }
    if (gzipped)
    {
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    }

    // Read and send file in chunks
    char chunk[1024];
    size_t bytes_read;
    while ((bytes_read = fread(chunk, 1, sizeof(chunk), file)) > 0)
    {
        if (httpd_resp_send_chunk(req, chunk, bytes_read) != ESP_OK)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to send chunk");
            fclose(file);
            return ESP_FAIL;
        }
    }
    httpd_resp_send_chunk(req, NULL, 0); // Send empty chunk to end response
    fclose(file);
    return ESP_OK;
}

#define MAX_LOG_LINE_LENGTH 256 // Maximum characters per log line chunk

// Helper: format a C string as a JSON-escaped string literal (with quotes).
// Writes to buf, returns the number of bytes written (excluding null terminator).
static int format_json_string(char *buf, int buf_size, const char *str)
{
    int j = 0;
    if (j < buf_size - 1) buf[j++] = '"';
    for (int i = 0; str[i] && j < buf_size - 2; i++)
    {
        unsigned char c = (unsigned char)str[i];
        if (c == '"' || c == '\\')
        {
            if (j + 2 > buf_size - 2) break;
            buf[j++] = '\\';
            buf[j++] = c;
        }
        else if (c == '\n')
        {
            if (j + 2 > buf_size - 2) break;
            buf[j++] = '\\';
            buf[j++] = 'n';
        }
        else if (c == '\r')
        {
            continue;
        }
        else if (c == '\t')
        {
            if (j + 2 > buf_size - 2) break;
            buf[j++] = '\\';
            buf[j++] = 't';
        }
        else if (c < 0x20)
        {
            if (j + 6 > buf_size - 2) break;
            j += snprintf(buf + j, buf_size - j, "\\u%04x", c);
        }
        else
        {
            buf[j++] = c;
        }
    }
    if (j < buf_size) buf[j++] = '"';
    if (j < buf_size) buf[j] = '\0';
    return j;
}

// Helper: send a string as a JSON array element via chunked HTTP transfer.
// Handles comma separation between elements. Sets *first to false after first call.
static void stream_json_array_string(httpd_req_t *req, const char *str, bool *first)
{
    char buf[1100];
    int off = 0;
    if (!*first)
    {
        buf[off++] = ',';
    }
    *first = false;
    off += format_json_string(buf + off, sizeof(buf) - off, str);
    httpd_resp_send_chunk(req, buf, off);
}

// Helper function to get query parameter value from URI
static const char *get_query_param(const char *uri, const char *param_name, char *out_buf, size_t out_len)
{
    const char *query_start = strchr(uri, '?');
    if (!query_start)
    {
        return NULL;
    }

    query_start++; // Skip '?'
    size_t param_name_len = strlen(param_name);
    const char *param_pos = query_start;

    while (*param_pos)
    {
        // Check if current position matches parameter name
        if (strncmp(param_pos, param_name, param_name_len) == 0 && param_pos[param_name_len] == '=')
        {
            const char *value_start = param_pos + param_name_len + 1; // Value after '='
            const char *value_end = strchr(value_start, '&');
            if (!value_end)
            {
                value_end = value_start + strlen(value_start); // End of string
            }

            size_t value_len = value_end - value_start;
            if (value_len >= out_len)
            {
                value_len = out_len - 1;
            }

            strncpy(out_buf, value_start, value_len);
            out_buf[value_len] = '\0';
            return out_buf;
        }

        // Move to next parameter (after '&' or end of string)
        param_pos = strchr(param_pos, '&');
        if (!param_pos)
            break;
        param_pos++; // Skip '&'
    }

    return NULL;
}

// Read one URL query parameter using the ESP-IDF query APIs (falls back to parsing req->uri).
static bool get_request_query_param(httpd_req_t *req, const char *key, char *out_buf, size_t out_len)
{
    if (!req || !key || !out_buf || out_len == 0)
    {
        return false;
    }

    out_buf[0] = '\0';

    size_t qlen = httpd_req_get_url_query_len(req);
    if (qlen > 0 && qlen < 512)
    {
        char qbuf[512];
        if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) == ESP_OK &&
            httpd_query_key_value(qbuf, key, out_buf, out_len) == ESP_OK)
        {
            return true;
        }
    }

    return get_query_param(req->uri, key, out_buf, out_len) != NULL;
}

// Helper function to calculate a bitmask of parameters to include in JSON response.
// Bit N corresponds to parameter pN.
static uint64_t calculate_include_mask(const char *group, const char *params)
{
    // If no filters specified, include everything (bits 0-63 set)
    if ((!group || group[0] == '\0') && (!params || params[0] == '\0'))
    {
        return ~0ULL;
    }

    uint64_t mask = 0;

    // Process group filter
    if (group && group[0] != '\0')
    {
        if (strcmp(group, "theme") == 0)
        {
            // p40, p41
            mask |= (1ULL << 40) | (1ULL << 41);
        }
        else if (strcmp(group, "settings") == 0)
        {
            // p00, p03, p09, p16, p34-p37, p39, p60-p63
            mask |= (1ULL << 0) | (1ULL << 3) | (1ULL << 9) | (1ULL << 16) |
                    (1ULL << 34) | (1ULL << 35) |
                    (1ULL << 36) | (1ULL << 37) | (1ULL << 39) |
                    (1ULL << 60) | (1ULL << 61) | (1ULL << 62) | (1ULL << 63);
        }
        else if (strcmp(group, "advanced") == 0)
        {
            // p01-p24, p42, p43, p46, p47, p50, p55, p56
            for (int i = 1; i <= 24; i++) mask |= (1ULL << i);
            mask |= (1ULL << 42) | (1ULL << 43) | (1ULL << 46) |
                    (1ULL << 47) | (1ULL << 50) | (1ULL << 55) | (1ULL << 56);
        }
            else if (strcmp(group, "integrations") == 0)
        {
            // p25-p33, p44, p45, p48, p49, p51-p54, p57-p59
            // p64-p66 (Weather Underground) are outside this mask; wu_settings_mask adds them.
            for (int i = 25; i <= 33; i++) mask |= (1ULL << i);
            mask |= (1ULL << 44) | (1ULL << 45) | (1ULL << 48) |
                    (1ULL << 49) | (1ULL << 51) | (1ULL << 52) |
                    (1ULL << 53) | (1ULL << 54) | (1ULL << 57) | (1ULL << 58) |
                    (1ULL << 59);
        }
    }

    // Process individual params filter (e.g. "p40,p41")
    if (params && params[0] != '\0')
    {
        const char *p = params;
        while ((p = strchr(p, 'p')) != NULL)
        {
            p++; // Skip 'p'
            if (isdigit((unsigned char)*p))
            {
                int p_num = atoi(p);
                if (p_num >= 0 && p_num < 64)
                {
                    mask |= (1ULL << p_num);
                }
            }
        }
    }

    return mask;
}

/* p64–p66 and p67 sit past the uint64 settings mask.
 * Bits: 1=p64, 2=p65, 4=p66, 8=p67 (scroll engine). */
// True when a ?params= list names p<num> (e.g. "68"), not a longer key that starts with it.
static bool params_list_has(const char *params, const char *num)
{
    const size_t n = strlen(num);
    for (const char *p = params; p && (p = strchr(p, 'p')) != NULL;)
    {
        p++;
        if (strncmp(p, num, n) == 0 && !isdigit((unsigned char)p[n]))
            return true;
    }
    return false;
}

static uint8_t wu_settings_mask(const char *group, const char *params)
{
    if ((!group || group[0] == '\0') && (!params || params[0] == '\0'))
        return 0xF;

    uint8_t bits = 0;
    if (group && strcmp(group, "integrations") == 0)
        bits |= 0x7;

    if (params && params[0] != '\0')
    {
        const char *p = params;
        while ((p = strchr(p, 'p')) != NULL)
        {
            p++;
            if (strncmp(p, "64", 2) == 0 && !isdigit((unsigned char)p[2]))
                bits |= 0x1;
            else if (strncmp(p, "65", 2) == 0 && !isdigit((unsigned char)p[2]))
                bits |= 0x2;
            else if (strncmp(p, "66", 2) == 0 && !isdigit((unsigned char)p[2]))
                bits |= 0x4;
            else if (strncmp(p, "67", 2) == 0 && !isdigit((unsigned char)p[2]))
                bits |= 0x8;
        }
    }
    return bits;
}

// Secrets (passwords, tokens, API keys) can only be replaced, never read back: GET reports
// whether each one is stored in "secrets_set" instead of returning its value.
static void add_secret_flag(cJSON *root, cJSON **set, const char *key, const char *value)
{
    if (!*set)
        *set = cJSON_AddObjectToObject(root, "secrets_set");
    if (*set)
        cJSON_AddBoolToObject(*set, key, value[0] != '\0');
}

esp_err_t send_json_settings(httpd_req_t *req)
{
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Settings GET request received");
    esp_err_t ret = ESP_OK;
    cJSON *root = cJSON_CreateObject();

    // Parse query parameters into local buffers to fix the static buffer overwrite bug in get_query_param
    char group_local[64] = {0};
    char params_local[256] = {0};
    get_request_query_param(req, "group", group_local, sizeof(group_local));
    get_request_query_param(req, "params", params_local, sizeof(params_local));

    if (group_local[0] != '\0' || params_local[0] != '\0')
    {
        ESP_LOG_WEB(ESP_LOG_DEBUG, TAG, "Query params: group=%s, params=%s",
                    group_local[0] != '\0' ? group_local : "none",
                    params_local[0] != '\0' ? params_local : "none");
    }

    // Pre-calculate inclusion mask once to optimize performance from O(N*M) to O(1)
    uint64_t mask = calculate_include_mask(group_local, params_local);
    uint8_t wu_mask = wu_settings_mask(group_local, params_local);
    cJSON *secrets = NULL;

    // Add parameters based on mask
    if (mask & (1ULL << 0)) cJSON_AddStringToObject(root, "p00", eeprom_hostname);
    if (mask & (1ULL << 34)) cJSON_AddStringToObject(root, "p34", eeprom_wifi_ssid);
    if (mask & (1ULL << 35)) add_secret_flag(root, &secrets, "p35", eeprom_wifi_pass);
    if (mask & (1ULL << 60)) cJSON_AddStringToObject(root, "p60", eeprom_static_ip);
    if (mask & (1ULL << 61)) cJSON_AddStringToObject(root, "p61", eeprom_static_gw);
    if (mask & (1ULL << 62)) cJSON_AddStringToObject(root, "p62", eeprom_static_nm);
    if (mask & (1ULL << 63)) cJSON_AddStringToObject(root, "p63", eeprom_static_dns);
    if (mask & (1ULL << 17)) cJSON_AddStringToObject(root, "p17", eeprom_lat);
    if (mask & (1ULL << 18)) cJSON_AddStringToObject(root, "p18", eeprom_lon);
    if (mask & (1ULL << 19)) cJSON_AddStringToObject(root, "p19", eeprom_timezone);
    if (mask & (1ULL << 19)) cJSON_AddStringToObject(root, "tz_iana", eeprom_iana_tz);
    if (mask & (1ULL << 46)) cJSON_AddNumberToObject(root, "p46", eeprom_wifi_start);
    if (mask & (1ULL << 47)) cJSON_AddNumberToObject(root, "p47", eeprom_wifi_end);
    if (mask & (1ULL << 4)) cJSON_AddStringToObject(root, "p04", eeprom_font[0]);
    if (mask & (1ULL << 5)) cJSON_AddStringToObject(root, "p05", eeprom_font[1]);
    if (mask & (1ULL << 20)) cJSON_AddNumberToObject(root, "p20", eeprom_lux_sensitivity);
    if (mask & (1ULL << 21)) cJSON_AddNumberToObject(root, "p21", eeprom_lux_threshold);
    if (mask & (1ULL << 22)) cJSON_AddNumberToObject(root, "p22", eeprom_dim_mode);
    if (mask & (1ULL << 55)) cJSON_AddNumberToObject(root, "p55", eeprom_dim_start);
    if (mask & (1ULL << 56)) cJSON_AddNumberToObject(root, "p56", eeprom_dim_end);
    if (mask & (1ULL << 16)) cJSON_AddStringToObject(root, "p16", eeprom_message);

    if (mask & (1ULL << 23))
    {
        cJSON *brightness_array = cJSON_CreateArray();
        for (int i = 0; i < 2; i++)
        {
            cJSON_AddItemToArray(brightness_array, cJSON_CreateNumber(eeprom_brightness_LED[i]));
        }
        cJSON_AddItemToObject(root, "p23", brightness_array);
    }
    // p68: gamma 2.2 slider level per profile, null where p23 applies. Sent along with p23.
    if ((mask & (1ULL << 23)) || params_list_has(params_local, "68"))
    {
        cJSON *level_array = cJSON_CreateArray();
        for (int i = 0; i < 2; i++)
            cJSON_AddItemToArray(level_array, eeprom_brightness_level[i] == BRIGHTNESS_LEVEL_UNSET
                                                  ? cJSON_CreateNull()
                                                  : cJSON_CreateNumber(eeprom_brightness_level[i]));
        cJSON_AddItemToObject(root, "p68", level_array);
        // Read-only: the duty at 100%, so the UI can label slider levels without /api/status.
        cJSON_AddNumberToObject(root, "led_max_duty", pwm_get_effective_max_power());
    }

    if (mask & (1ULL << 36)) cJSON_AddNumberToObject(root, "p36", eeprom_fahrenheit);
    if (mask & (1ULL << 37)) cJSON_AddNumberToObject(root, "p37", eeprom_12hour);
    if (mask & (1ULL << 24)) cJSON_AddNumberToObject(root, "p24", eeprom_show_leading_zero);
    if (mask & (1ULL << 50)) cJSON_AddNumberToObject(root, "p50", eeprom_dots_breathe);
    if (mask & (1ULL << 6)) cJSON_AddNumberToObject(root, "p06", eeprom_quiet_scroll);
    if (mask & (1ULL << 7)) cJSON_AddNumberToObject(root, "p07", eeprom_quiet_weather);
    if (mask & (1ULL << 10)) cJSON_AddNumberToObject(root, "p10", eeprom_color_filter[0]);
    if (mask & (1ULL << 11))
    {
        cJSON_AddNumberToObject(root, "p11", eeprom_color_filter[1]);
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Sending night_color_filter in JSON response: %u", eeprom_color_filter[1]);
    }

    if (mask & (1ULL << 12))
    {
        char day_color_hex[8];
        snprintf(day_color_hex, sizeof(day_color_hex), "#%02x%02x%02x",
                 eeprom_msg_red[0], eeprom_msg_green[0], eeprom_msg_blue[0]);
        cJSON_AddStringToObject(root, "p12", day_color_hex);
    }

    if (mask & (1ULL << 15))
    {
        char night_color_hex[8];
        snprintf(night_color_hex, sizeof(night_color_hex), "#%02x%02x%02x",
                 eeprom_msg_red[1], eeprom_msg_green[1], eeprom_msg_blue[1]);
        cJSON_AddStringToObject(root, "p15", night_color_hex);
    }

    if (mask & (1ULL << 13)) cJSON_AddNumberToObject(root, "p13", eeprom_msg_font);
    if (mask & (1ULL << 1)) cJSON_AddNumberToObject(root, "p01", eeprom_ofs_x);
    if (mask & (1ULL << 2)) cJSON_AddNumberToObject(root, "p02", eeprom_ofs_y);
    if (mask & (1ULL << 3)) cJSON_AddNumberToObject(root, "p03", eeprom_rotation);
    if (mask & (1ULL << 9)) cJSON_AddNumberToObject(root, "p09", eeprom_mirroring);
    if (mask & (1ULL << 8)) cJSON_AddNumberToObject(root, "p08", eeprom_show_grid);
    if (mask & (1ULL << 38)) cJSON_AddNumberToObject(root, "p38", eeprom_scroll_speed);
    if (mask & (1ULL << 14)) cJSON_AddNumberToObject(root, "p14", eeprom_scroll_delay);
    if (mask & (1ULL << 39)) cJSON_AddNumberToObject(root, "p39", eeprom_update_firmware);
    if (mask & (1ULL << 40)) cJSON_AddNumberToObject(root, "p40", eeprom_dark_theme);
    if (mask & (1ULL << 41)) cJSON_AddNumberToObject(root, "p41", eeprom_language);
    if (mask & (1ULL << 42)) cJSON_AddNumberToObject(root, "p42", eeprom_pwm_frequency);
    if (mask & (1ULL << 43)) cJSON_AddNumberToObject(root, "p43", eeprom_max_power);

    // Add Home Assistant integration settings
    if (mask & (1ULL << 25)) cJSON_AddStringToObject(root, "p25", eeprom_ha_url);
    if (mask & (1ULL << 26)) add_secret_flag(root, &secrets, "p26", eeprom_ha_token);
    if (mask & (1ULL << 27)) cJSON_AddNumberToObject(root, "p27", eeprom_ha_refresh_mins);

    // Add Stock Quote Service settings
    if (mask & (1ULL << 28)) add_secret_flag(root, &secrets, "p28", eeprom_stock_key);
    if (mask & (1ULL << 29)) cJSON_AddNumberToObject(root, "p29", eeprom_stock_refresh_mins);
    if (wu_mask & 0x1) cJSON_AddStringToObject(root, "p64", eeprom_wu_station);
    if (wu_mask & 0x2) add_secret_flag(root, &secrets, "p65", eeprom_wu_key);
    if (wu_mask & 0x4) cJSON_AddNumberToObject(root, "p66", eeprom_wu_refresh_mins);
    if (wu_mask & 0x8) cJSON_AddNumberToObject(root, "p67", eeprom_scroll_engine);

    // Add Dexcom settings
    if (mask & (1ULL << 30)) cJSON_AddNumberToObject(root, "p30", eeprom_dexcom_region);
    if (mask & (1ULL << 31)) cJSON_AddStringToObject(root, "p31", eeprom_glucose_username);
    if (mask & (1ULL << 32)) add_secret_flag(root, &secrets, "p32", eeprom_glucose_password);
    if (mask & (1ULL << 33)) cJSON_AddNumberToObject(root, "p33", eeprom_glucose_refresh);
    if (mask & (1ULL << 45)) cJSON_AddNumberToObject(root, "p45", glucose_validity_duration);
    if (mask & (1ULL << 48)) cJSON_AddNumberToObject(root, "p48", eeprom_sec_time);
    if (mask & (1ULL << 49)) cJSON_AddNumberToObject(root, "p49", eeprom_sec_cgm);
    if (mask & (1ULL << 57)) cJSON_AddNumberToObject(root, "p57", eeprom_sec_weather);
    if (mask & (1ULL << 58)) cJSON_AddStringToObject(root, "p58", eeprom_disp_sched);
    if (mask & (1ULL << 59)) cJSON_AddStringToObject(root, "p59", eeprom_disp_sched_aux);

    // Add Libre settings (region only - other fields are internal and set by API responses)
    if (mask & (1ULL << 44)) cJSON_AddNumberToObject(root, "p44", eeprom_libre_region);
    if (mask & (1ULL << 54)) cJSON_AddStringToObject(root, "p54", eeprom_ns_url);

    // Add Glucose Thresholds and Unit
    if (mask & (1ULL << 51)) cJSON_AddNumberToObject(root, "p51", eeprom_glucose_high);
    if (mask & (1ULL << 52)) cJSON_AddNumberToObject(root, "p52", eeprom_glucose_low);
    if (mask & (1ULL << 53)) cJSON_AddNumberToObject(root, "p53", eeprom_glucose_unit);

    // Convert to string and send response
    char *json_str = cJSON_PrintUnformatted(root);
    if (!json_str)
    {
        ESP_LOGE(TAG, "Failed to create JSON string");
        ret = ESP_FAIL;
        goto cleanup;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json_str, HTTPD_RESP_USE_STRLEN);

cleanup:
    if (json_str)
        cJSON_free(json_str);
    if (root)
        cJSON_Delete(root);
    return ret;
}

// Helper function for hostname validation
static bool is_valid_hostname_char(char c)
{
    return isalnum((unsigned char)c) || c == '-';
}

// Valid font names (from UI select options)
static const char *const VALID_FONTS[] = {
    "bold", "light", "lcd", "nixie", "robrito", "ficasso", "lichten",
    "kablame", "kablamo", "kaboom", "kabboom", "dreamsky", "solstice", "flap", "flapi", "user1", "user2"
};
static const int NUM_VALID_FONTS = sizeof(VALID_FONTS) / sizeof(VALID_FONTS[0]);

static bool is_valid_font_name(const char *name)
{
    if (!name || strlen(name) >= 12)
        return false;
    for (int i = 0; i < NUM_VALID_FONTS; i++)
    {
        if (strcmp(name, VALID_FONTS[i]) == 0)
            return true;
    }
    return false;
}

// Validate all JSON parameters against UI limits. Returns true if all valid.
// On failure, fills err_buf with error message (max err_size chars) and returns false.
static bool validate_json_params(cJSON *root, char *err_buf, size_t err_size)
{
    cJSON *item;
    const char *sval;
    size_t len;

#define CHECK_RANGE(param, val, min_val, max_val) do { \
    if ((val) < (min_val) || (val) > (max_val)) { \
        snprintf(err_buf, err_size, "Invalid %s: value %d out of range (%d-%d)", \
                 (param), (int)(val), (min_val), (max_val)); \
        return false; \
    } \
} while (0)

#define CHECK_DOUBLE_RANGE(param, val, min_val, max_val) do { \
    if ((val) < (min_val) || (val) > (max_val)) { \
        snprintf(err_buf, err_size, "Invalid %s: value %.1f out of range (%.1f-%.1f)", \
                 (param), (double)(val), (double)(min_val), (double)(max_val)); \
        return false; \
    } \
} while (0)

#define CHECK_STR_LEN(param, str, max_len) do { \
    if ((str) && (len = strlen(str)) > (max_len)) { \
        snprintf(err_buf, err_size, "Invalid %s: length %d exceeds max %d", \
                 (param), (int)len, (int)(max_len)); \
        return false; \
    } \
} while (0)

    /* p00 hostname */
    if ((item = cJSON_GetObjectItem(root, "p00")) && cJSON_IsString(item))
    {
        sval = item->valuestring;
        len = strlen(sval);
        if (len == 0 || len >= sizeof(eeprom_hostname))
        {
            snprintf(err_buf, err_size, "Invalid hostname: length must be 1-%d", (int)sizeof(eeprom_hostname) - 1);
            return false;
        }
        if (sval[0] == '-' || sval[len - 1] == '-')
        {
            snprintf(err_buf, err_size, "Invalid hostname: cannot start or end with hyphen");
            return false;
        }
        for (size_t i = 0; i < len; i++)
        {
            if (!is_valid_hostname_char(sval[i]))
            {
                snprintf(err_buf, err_size, "Invalid hostname: invalid character");
                return false;
            }
        }
    }

    /* p34 wifi_ssid */
    if ((item = cJSON_GetObjectItem(root, "p34")) && cJSON_IsString(item))
        CHECK_STR_LEN("wifi_ssid", item->valuestring, sizeof(eeprom_wifi_ssid) - 1);

    /* p35 wifi_pass */
    if ((item = cJSON_GetObjectItem(root, "p35")) && cJSON_IsString(item))
        CHECK_STR_LEN("wifi_pass", item->valuestring, sizeof(eeprom_wifi_pass) - 1);

    /* p60-p63 static IP settings — validate IPv4 format when non-empty */
    {
        static const char *static_ip_params[] = {"p60", "p61", "p62", "p63"};
        static const size_t static_ip_max_lens[] = {
            sizeof(eeprom_static_ip) - 1, sizeof(eeprom_static_gw) - 1,
            sizeof(eeprom_static_nm) - 1, sizeof(eeprom_static_dns) - 1
        };
        static const char *static_ip_names[] = {"static_ip", "static_gw", "static_nm", "static_dns"};

        for (int _si = 0; _si < 4; _si++) {
            item = cJSON_GetObjectItem(root, static_ip_params[_si]);
            if (!item || !cJSON_IsString(item)) continue;
            sval = item->valuestring;
            len = strlen(sval);
            if (len == 0) continue; /* empty = DHCP / default */
            if (len > static_ip_max_lens[_si]) {
                snprintf(err_buf, err_size, "Invalid %s: too long", static_ip_names[_si]);
                return false;
            }
            /* p63 may contain a comma-separated pair — validate each part */
            if (_si == 3) {
                char tmp63[40];
                strncpy(tmp63, sval, sizeof(tmp63) - 1);
                tmp63[sizeof(tmp63) - 1] = '\0';
                char *part2 = strchr(tmp63, ',');
                if (part2) { *part2 = '\0'; part2++; }
                if (ipaddr_addr(tmp63) == IPADDR_NONE) {
                    snprintf(err_buf, err_size, "Invalid static_dns: bad DNS1 address");
                    return false;
                }
                if (part2 && part2[0] != '\0' && ipaddr_addr(part2) == IPADDR_NONE) {
                    snprintf(err_buf, err_size, "Invalid static_dns: bad DNS2 address");
                    return false;
                }
            } else {
                char tmp_ip[16];
                strncpy(tmp_ip, sval, sizeof(tmp_ip) - 1);
                tmp_ip[sizeof(tmp_ip) - 1] = '\0';
                if (ipaddr_addr(tmp_ip) == IPADDR_NONE) {
                    snprintf(err_buf, err_size, "Invalid %s: not a valid IPv4 address", static_ip_names[_si]);
                    return false;
                }
            }
        }
    }

    /* p36 fahrenheit */
    if ((item = cJSON_GetObjectItem(root, "p36")) && cJSON_IsNumber(item))
        CHECK_RANGE("fahrenheit", item->valueint, 0, 1);

    /* p37 hour12 */
    if ((item = cJSON_GetObjectItem(root, "p37")) && cJSON_IsNumber(item))
        CHECK_RANGE("hour12", item->valueint, 0, 1);

    /* p24 show_leading_zero */
    if ((item = cJSON_GetObjectItem(root, "p24")) && cJSON_IsNumber(item))
        CHECK_RANGE("show_leading_zero", item->valueint, 0, 1);

    /* p50 dots_breathe */
    if ((item = cJSON_GetObjectItem(root, "p50")) && cJSON_IsNumber(item))
        CHECK_RANGE("dots_breathe", item->valueint, 0, 1);

    /* p39 update_firmware */
    if ((item = cJSON_GetObjectItem(root, "p39")) && cJSON_IsNumber(item))
        CHECK_RANGE("update_firmware", item->valueint, 0, 1);

    /* p17 lat */
    if ((item = cJSON_GetObjectItem(root, "p17")) && cJSON_IsString(item))
    {
        sval = item->valuestring;
        len = strlen(sval);
        if (len == 0)
            ; /* empty is valid */
        else if (len >= sizeof(eeprom_lat))
        {
            snprintf(err_buf, err_size, "Invalid lat: length exceeds max %d", (int)sizeof(eeprom_lat) - 1);
            return false;
        }
        else
        {
            char tmp[COORD_STR_SIZE];
            strncpy(tmp, sval, sizeof(tmp) - 1);
            tmp[sizeof(tmp) - 1] = '\0';
            if (!validate_coordinate(tmp, true))
            {
                snprintf(err_buf, err_size, "Invalid lat: invalid coordinate format");
                return false;
            }
        }
    }

    /* p18 lon */
    if ((item = cJSON_GetObjectItem(root, "p18")) && cJSON_IsString(item))
    {
        sval = item->valuestring;
        len = strlen(sval);
        if (len == 0)
            ;
        else if (len >= sizeof(eeprom_lon))
        {
            snprintf(err_buf, err_size, "Invalid lon: length exceeds max %d", (int)sizeof(eeprom_lon) - 1);
            return false;
        }
        else
        {
            char tmp[COORD_STR_SIZE];
            strncpy(tmp, sval, sizeof(tmp) - 1);
            tmp[sizeof(tmp) - 1] = '\0';
            if (!validate_coordinate(tmp, false))
            {
                snprintf(err_buf, err_size, "Invalid lon: invalid coordinate format");
                return false;
            }
        }
    }

    /* p19 timezone */
    if ((item = cJSON_GetObjectItem(root, "p19")) && cJSON_IsString(item))
    {
        sval = item->valuestring;
        len = strlen(sval);
        if (len >= TZ_LENGTH)
        {
            snprintf(err_buf, err_size, "Invalid timezone: length exceeds max %d", (int)TZ_LENGTH - 1);
            return false;
        }
        if (len > 0 && !validate_timezone(sval))
        {
            snprintf(err_buf, err_size, "Invalid timezone: use POSIX format (e.g. GMT-2 not GMT +2)");
            return false;
        }
    }

    /* tz_iana: human-readable IANA timezone (e.g. Europe/Athens) */
    if ((item = cJSON_GetObjectItem(root, "tz_iana")) && cJSON_IsString(item))
    {
        sval = item->valuestring;
        len = strlen(sval);
        if (len >= sizeof(eeprom_iana_tz))
        {
            snprintf(err_buf, err_size, "Invalid timezone region: too long");
            return false;
        }
        for (size_t i = 0; i < len; i++)
        {
            if (sval[i] == ';' || (unsigned char)sval[i] < 0x20)
            {
                snprintf(err_buf, err_size, "Invalid timezone region: bad character");
                return false;
            }
        }
    }

    /* p46 wifi_start, p47 wifi_end */
    if ((item = cJSON_GetObjectItem(root, "p46")) && cJSON_IsNumber(item))
        CHECK_RANGE("wifi_start", item->valueint, 0, 1439);
    if ((item = cJSON_GetObjectItem(root, "p47")) && cJSON_IsNumber(item))
        CHECK_RANGE("wifi_end", item->valueint, 0, 1439);

    /* p23 brightness_LED array - exactly 2 elements [day, night], each 0-100 */
    if ((item = cJSON_GetObjectItem(root, "p23")) && cJSON_IsArray(item))
    {
        int arr_size = cJSON_GetArraySize(item);
        if (arr_size > 2)
        {
            snprintf(err_buf, err_size, "Invalid brightness_LED: array size %d exceeds max 2", arr_size);
            return false;
        }
        for (int i = 0; i < arr_size; i++)
        {
            cJSON *elem = cJSON_GetArrayItem(item, i);
            if (cJSON_IsNumber(elem))
            {
                int val = (int)(elem->valuedouble + 0.5); /* works for both int and float JSON numbers */
                CHECK_RANGE("brightness_LED", val, 0, 100);
            }
        }
    }

    /* p68 brightness level array - [day, night], each 0-100 on the gamma scale, or null to unset */
    if ((item = cJSON_GetObjectItem(root, "p68")))
    {
        if (!cJSON_IsArray(item) || cJSON_GetArraySize(item) > 2)
        {
            snprintf(err_buf, err_size, "Invalid brightness_level: expected an array of up to 2");
            return false;
        }
        for (int i = 0; i < cJSON_GetArraySize(item); i++)
        {
            cJSON *elem = cJSON_GetArrayItem(item, i);
            if (cJSON_IsNumber(elem))
            {
                int val = (int)(elem->valuedouble + 0.5);
                CHECK_RANGE("brightness_level", val, 0, 100);
            }
            else if (!cJSON_IsNull(elem))
            {
                snprintf(err_buf, err_size, "Invalid brightness_level: expected a number or null");
                return false;
            }
        }
    }

    /* p20 lux_sensitivity */
    if ((item = cJSON_GetObjectItem(root, "p20")) && cJSON_IsNumber(item))
        CHECK_DOUBLE_RANGE("lux_sensitivity", item->valuedouble, 0, 50);

    /* p21 lux_threshold */
    if ((item = cJSON_GetObjectItem(root, "p21")) && cJSON_IsNumber(item))
        CHECK_DOUBLE_RANGE("lux_threshold", item->valuedouble, 0, 500);

    /* p04 dayfont, p05 nightfont */
    if ((item = cJSON_GetObjectItem(root, "p04")) && cJSON_IsString(item))
    {
        if (!is_valid_font_name(item->valuestring))
        {
            snprintf(err_buf, err_size, "Invalid dayfont: unknown font name");
            return false;
        }
    }
    if ((item = cJSON_GetObjectItem(root, "p05")) && cJSON_IsString(item))
    {
        if (!is_valid_font_name(item->valuestring))
        {
            snprintf(err_buf, err_size, "Invalid nightfont: unknown font name");
            return false;
        }
    }

    /* p22 dim_mode */
    if ((item = cJSON_GetObjectItem(root, "p22")) && cJSON_IsNumber(item))
        CHECK_RANGE("dim_mode", item->valueint, 0, 2);

    /* p55 dim_start, p56 dim_end */
    if ((item = cJSON_GetObjectItem(root, "p55")) && cJSON_IsNumber(item))
        CHECK_RANGE("dim_start", item->valueint, 0, 1439);
    if ((item = cJSON_GetObjectItem(root, "p56")) && cJSON_IsNumber(item))
        CHECK_RANGE("dim_end", item->valueint, 0, 1439);

    /* p16 message */
    if ((item = cJSON_GetObjectItem(root, "p16")) && cJSON_IsString(item))
        CHECK_STR_LEN("message", item->valuestring, SCROLL_MSG_LENGTH - 1);

    /* p06 quiet_scroll, p07 quiet_weather */
    if ((item = cJSON_GetObjectItem(root, "p06")) && cJSON_IsNumber(item))
        CHECK_RANGE("quiet_scroll", item->valueint, 0, 1);
    if ((item = cJSON_GetObjectItem(root, "p07")) && cJSON_IsNumber(item))
        CHECK_RANGE("quiet_weather", item->valueint, 0, 1);

    /* p10 color_filter, p11 night_color_filter */
    if ((item = cJSON_GetObjectItem(root, "p10")) && cJSON_IsNumber(item))
        CHECK_RANGE("color_filter", item->valueint, 0, 4);
    if ((item = cJSON_GetObjectItem(root, "p11")) && cJSON_IsNumber(item))
        CHECK_RANGE("night_color_filter", item->valueint, 0, 4);

    /* p12 msg_color, p15 night_msg_color - hex #RRGGBB */
    if ((item = cJSON_GetObjectItem(root, "p12")) && cJSON_IsString(item))
    {
        sval = item->valuestring;
        if (strlen(sval) != 0 && (strlen(sval) != 7 || sval[0] != '#' ||
            !isxdigit((unsigned char)sval[1]) || !isxdigit((unsigned char)sval[2]) ||
            !isxdigit((unsigned char)sval[3]) || !isxdigit((unsigned char)sval[4]) ||
            !isxdigit((unsigned char)sval[5]) || !isxdigit((unsigned char)sval[6])))
        {
            snprintf(err_buf, err_size, "Invalid msg_color: must be #RRGGBB hex format");
            return false;
        }
    }
    if ((item = cJSON_GetObjectItem(root, "p15")) && cJSON_IsString(item))
    {
        sval = item->valuestring;
        if (strlen(sval) != 0 && (strlen(sval) != 7 || sval[0] != '#' ||
            !isxdigit((unsigned char)sval[1]) || !isxdigit((unsigned char)sval[2]) ||
            !isxdigit((unsigned char)sval[3]) || !isxdigit((unsigned char)sval[4]) ||
            !isxdigit((unsigned char)sval[5]) || !isxdigit((unsigned char)sval[6])))
        {
            snprintf(err_buf, err_size, "Invalid night_msg_color: must be #RRGGBB hex format");
            return false;
        }
    }

    /* p01 ofs_x, p02 ofs_y */
    if ((item = cJSON_GetObjectItem(root, "p01")) && cJSON_IsNumber(item))
        CHECK_RANGE("ofs_x", item->valueint, 0, 160);
    if ((item = cJSON_GetObjectItem(root, "p02")) && cJSON_IsNumber(item))
        CHECK_RANGE("ofs_y", item->valueint, 0, 160);

    /* p03 rotation */
    if ((item = cJSON_GetObjectItem(root, "p03")) && cJSON_IsNumber(item))
        CHECK_RANGE("rotation", item->valueint, 0, 3);

    /* p09 mirroring, p08 show_grid */
    if ((item = cJSON_GetObjectItem(root, "p09")) && cJSON_IsNumber(item))
        CHECK_RANGE("mirroring", item->valueint, 0, 1);
    if ((item = cJSON_GetObjectItem(root, "p08")) && cJSON_IsNumber(item))
        CHECK_RANGE("show_grid", item->valueint, 0, 1);

    /* p38 scroll_speed */
    if ((item = cJSON_GetObjectItem(root, "p38")) && cJSON_IsNumber(item))
        CHECK_RANGE("scroll_speed", item->valueint, 1, 255);

    /* p14 scroll_delay (stored as uint8_t, max 255) */
    if ((item = cJSON_GetObjectItem(root, "p14")) && cJSON_IsNumber(item))
        CHECK_RANGE("scroll_delay", item->valueint, 30, 255);

    /* p67 scroll engine: 0 = LVGL, 1 = Frixos */
    if ((item = cJSON_GetObjectItem(root, "p67")) && cJSON_IsNumber(item))
        CHECK_RANGE("scroll_engine", item->valueint, SCROLL_ENGINE_LVGL, SCROLL_ENGINE_FRIXOS);

    /* p40 dark_theme, p41 language */
    if ((item = cJSON_GetObjectItem(root, "p40")) && cJSON_IsNumber(item))
        CHECK_RANGE("dark_theme", item->valueint, 0, 1);
    if ((item = cJSON_GetObjectItem(root, "p41")) && cJSON_IsNumber(item))
        CHECK_RANGE("language", item->valueint, 0, 8);

    /* p42 pwm_frequency */
    if ((item = cJSON_GetObjectItem(root, "p42")) && cJSON_IsNumber(item))
        CHECK_RANGE("pwm_frequency", item->valueint, PWM_MIN_FREQUENCY_HZ, PWM_MAX_FREQUENCY_HZ);

    /* p43 max_power */
    if ((item = cJSON_GetObjectItem(root, "p43")) && cJSON_IsNumber(item))
        CHECK_RANGE("max_power", item->valueint, 1, 1023);

    /* p13 msg_font */
    if ((item = cJSON_GetObjectItem(root, "p13")) && cJSON_IsNumber(item))
        CHECK_RANGE("msg_font", item->valueint, 0, 4);

    /* p25 ha_url, p26 ha_token */
    if ((item = cJSON_GetObjectItem(root, "p25")) && cJSON_IsString(item))
        CHECK_STR_LEN("ha_url", item->valuestring, sizeof(eeprom_ha_url) - 1);
    if ((item = cJSON_GetObjectItem(root, "p26")) && cJSON_IsString(item))
        CHECK_STR_LEN("ha_token", item->valuestring, sizeof(eeprom_ha_token) - 1);

    /* p27 ha_refresh_mins */
    if ((item = cJSON_GetObjectItem(root, "p27")) && cJSON_IsNumber(item))
        CHECK_RANGE("ha_refresh_mins", item->valueint, 1, 7200);

    /* p28 stock_key */
    if ((item = cJSON_GetObjectItem(root, "p28")) && cJSON_IsString(item))
        CHECK_STR_LEN("stock_key", item->valuestring, sizeof(eeprom_stock_key) - 1);

    /* p29 stock_refresh_mins */
    if ((item = cJSON_GetObjectItem(root, "p29")) && cJSON_IsNumber(item))
        CHECK_RANGE("stock_refresh_mins", item->valueint, 1, 1440);

    if ((item = cJSON_GetObjectItem(root, "p64")) && cJSON_IsString(item))
    {
        size_t n = strlen(item->valuestring);
        if (n > sizeof(eeprom_wu_station) - 1)
        {
            snprintf(err_buf, err_size, "Invalid wu_station: length %d exceeds max %d",
                     (int)n, (int)(sizeof(eeprom_wu_station) - 1));
            return false;
        }
        for (size_t i = 0; i < n; i++)
        {
            if (!isalnum((unsigned char)item->valuestring[i]))
            {
                snprintf(err_buf, err_size, "Invalid wu_station: use letters and digits only");
                return false;
            }
        }
    }
    if ((item = cJSON_GetObjectItem(root, "p65")) && cJSON_IsString(item))
        CHECK_STR_LEN("wu_key", item->valuestring, sizeof(eeprom_wu_key) - 1);
    if ((item = cJSON_GetObjectItem(root, "p66")) && cJSON_IsNumber(item))
        CHECK_RANGE("wu_refresh_mins", item->valueint, 5, 180);

    /* p30 dexcom_region */
    if ((item = cJSON_GetObjectItem(root, "p30")) && cJSON_IsNumber(item))
        CHECK_RANGE("dexcom_region", item->valueint, 0, 3);

    /* p31 glucose_username, p32 glucose_password */
    if ((item = cJSON_GetObjectItem(root, "p31")) && cJSON_IsString(item))
        CHECK_STR_LEN("glucose_username", item->valuestring, sizeof(eeprom_glucose_username) - 1);
    if ((item = cJSON_GetObjectItem(root, "p32")) && cJSON_IsString(item))
        CHECK_STR_LEN("glucose_password", item->valuestring, sizeof(eeprom_glucose_password) - 1);

    /* p33 glucose_refresh */
    if ((item = cJSON_GetObjectItem(root, "p33")) && cJSON_IsNumber(item))
        CHECK_RANGE("glucose_refresh", item->valueint, 1, 60);

    /* p45 glucose_validity_duration */
    if ((item = cJSON_GetObjectItem(root, "p45")) && cJSON_IsNumber(item))
        CHECK_RANGE("glucose_validity_duration", item->valueint, 10, 360);

    /* p48 sec_time, p49 sec_cgm, p57 sec_weather */
    if ((item = cJSON_GetObjectItem(root, "p48")) && cJSON_IsNumber(item))
        CHECK_RANGE("sec_time", item->valueint, 0, 120);
    if ((item = cJSON_GetObjectItem(root, "p49")) && cJSON_IsNumber(item))
        CHECK_RANGE("sec_cgm", item->valueint, 0, 120);
    if ((item = cJSON_GetObjectItem(root, "p57")) && cJSON_IsNumber(item))
        CHECK_RANGE("sec_weather", item->valueint, 0, 120);

    /* p44 libre_region */
    if ((item = cJSON_GetObjectItem(root, "p44")) && cJSON_IsNumber(item))
        CHECK_RANGE("libre_region", item->valueint, 0, 7);

    /* p54 ns_url */
    if ((item = cJSON_GetObjectItem(root, "p54")) && cJSON_IsString(item))
        CHECK_STR_LEN("ns_url", item->valuestring, 100);

    /* p51 glucose_high, p52 glucose_low */
    if ((item = cJSON_GetObjectItem(root, "p51")) && cJSON_IsNumber(item))
        CHECK_RANGE("glucose_high", item->valueint, 1, 400);
    if ((item = cJSON_GetObjectItem(root, "p52")) && cJSON_IsNumber(item))
        CHECK_RANGE("glucose_low", item->valueint, 1, 400);

    /* p53 glucose_unit */
    if ((item = cJSON_GetObjectItem(root, "p53")) && cJSON_IsNumber(item))
        CHECK_RANGE("glucose_unit", item->valueint, 0, 1);

    return true;
#undef CHECK_RANGE
#undef CHECK_DOUBLE_RANGE
#undef CHECK_STR_LEN
}

// ----------------
// /api/screen  (compact binary wire format; JSON is used only in the browser)
// ----------------

esp_err_t screen_get_handler(httpd_req_t *req)
{
    char *wire_buf = get_shared_buffer(FRIXOS_SCREEN_LAYOUT_WIRE_SIZE, "screen_wire");
    if (wire_buf == NULL)
    {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, "{\"status\":\"error\",\"error\":\"no_memory\"}", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    size_t written = 0;
    if (!screen_layout_wire_encode((uint8_t *)wire_buf, FRIXOS_SCREEN_LAYOUT_WIRE_SIZE, &written))
    {
        release_shared_buffer(wire_buf);
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, "{\"status\":\"error\",\"error\":\"encode\"}", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    httpd_resp_set_type(req, SCREEN_LAYOUT_MIME);
    esp_err_t ret = httpd_resp_send(req, wire_buf, written);
    release_shared_buffer(wire_buf);
    return ret;
}

static bool screen_post_content_type_ok(httpd_req_t *req)
{
    char content_type[64] = {0};
    if (httpd_req_get_hdr_value_str(req, "Content-Type", content_type, sizeof(content_type)) != ESP_OK)
        return false;
    return strstr(content_type, "application/octet-stream") != NULL ||
           strstr(content_type, "application/vnd.frixos.screen-layout") != NULL;
}

// Receives a layout, shows it and, when persist is set, saves it to flash.
static esp_err_t screen_receive_layout(httpd_req_t *req, bool persist)
{
    const int expected = (int)FRIXOS_SCREEN_LAYOUT_WIRE_SIZE;
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Screen POST content_len=%d expected=%d", req->content_len, expected);

    if (!screen_post_content_type_ok(req))
    {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req,
                        "{\"status\":\"error\",\"error\":\"bad_content_type\",\"hint\":\"refresh browser cache\"}",
                        HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    int remaining = req->content_len;
    if (remaining <= 0)
        remaining = expected;
    else if (remaining != expected)
    {
        char resp[96];
        snprintf(resp, sizeof(resp),
                 "{\"status\":\"error\",\"error\":\"invalid_length\",\"got\":%d,\"expected\":%d}",
                 req->content_len, expected);
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Screen POST bad length %d (expected %d)", req->content_len, expected);
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    char *wire_buf = get_shared_buffer(FRIXOS_SCREEN_LAYOUT_WIRE_SIZE, "screen_wire");
    if (wire_buf == NULL)
    {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, "{\"status\":\"error\",\"error\":\"no_memory\"}", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    int received = 0;
    while (remaining > 0)
    {
        int ret = httpd_req_recv(req, wire_buf + received, remaining);
        if (ret <= 0)
        {
            if (ret == HTTPD_SOCK_ERR_TIMEOUT)
                continue;
            release_shared_buffer(wire_buf);
            httpd_resp_set_status(req, "400 Bad Request");
            httpd_resp_set_type(req, "application/json");
            httpd_resp_send(req, "{\"status\":\"error\",\"error\":\"recv\"}", HTTPD_RESP_USE_STRLEN);
            return ESP_OK;
        }
        received += ret;
        remaining -= ret;
    }

    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Screen POST %d bytes, free heap %u",
                received, (unsigned)esp_get_free_heap_size());

    screen_layout_t new_layout;
    esp_err_t decode_err = screen_layout_wire_decode(
        (const uint8_t *)wire_buf, received, &new_layout,
        eeprom_font[0], eeprom_font[1], eeprom_aux_font[0], eeprom_aux_font[1],
        &eeprom_color_filter[0], &eeprom_color_filter[1]);
    release_shared_buffer(wire_buf);
    if (decode_err != ESP_OK)
    {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, "{\"status\":\"error\",\"error\":\"bad_wire\"}", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    eeprom_screen_layout = new_layout;
    screen_layout_sync_legacy_eeprom(&eeprom_screen_layout);
    settings_updated = true;

    if (persist && write_nvs_parameters() != ESP_OK)
    {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, "{\"status\":\"error\",\"error\":\"nvs\"}", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    schedule_parse_integrations();

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"status\":\"ok\"}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// POST /api/screen: show the layout and save it.
esp_err_t screen_post_handler(httpd_req_t *req)
{
    return screen_receive_layout(req, true);
}

// POST /api/screen/apply: show the layout only. A reboot brings back the saved one.
esp_err_t screen_apply_handler(httpd_req_t *req)
{
    return screen_receive_layout(req, false);
}

// POST /api/screen/save: save the layout on screen. The file is only written when it differs.
esp_err_t screen_save_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    if (write_nvs_parameters() != ESP_OK)
    {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_send(req, "{\"status\":\"error\",\"error\":\"nvs\"}", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }
    httpd_resp_send(req, "{\"status\":\"ok\"}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// Handler for settings form submission

esp_err_t settings_post_handler(httpd_req_t *req)
{
    // Track connection
    if (server_state.mutex && xSemaphoreTake(server_state.mutex, pdMS_TO_TICKS(1000)) == pdTRUE)
    {
        if (server_state.is_restarting)
        {
            xSemaphoreGive(server_state.mutex);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Server is restarting");
            return ESP_FAIL;
        }
        server_state.active_connections++;
        xSemaphoreGive(server_state.mutex);
    }

    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Settings POST request received, content_len=%d", req->content_len);
    int ret, remaining = req->content_len;

    // Get a shared buffer for HTTP data
    char *http_buffer = get_shared_buffer(HTTP_BUFFER_SIZE, "settings_post");
    if (!http_buffer)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to get shared buffer");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Server memory error");
        goto cleanup;
    }

    if (remaining > HTTP_BUFFER_SIZE - 1)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "POST data too large : %d", remaining);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Content too large");
        goto cleanup;
    }

    // Read POST data
    int received = 0;
    while (remaining > 0)
    {
        ret = httpd_req_recv(req, http_buffer + received, MIN(remaining, HTTP_BUFFER_SIZE - received - 1));
        if (ret <= 0)
        {
            if (ret == HTTPD_SOCK_ERR_TIMEOUT)
            {
                continue;
            }
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to receive data: %d", ret);
            goto cleanup;
        }
        received += ret;
        remaining -= ret;
    }
    http_buffer[received] = '\0';

    // Parse JSON data
    cJSON *root = cJSON_Parse(http_buffer);
    if (!root)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to parse JSON");
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Failed to parse JSON");
        goto cleanup;
    }

    // Validate all parameters against UI limits before applying any changes
    {
        char validation_err[128];
        if (!validate_json_params(root, validation_err, sizeof(validation_err)))
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "JSON validation failed: %s", validation_err);
            httpd_resp_set_status(req, "400 Bad Request");
            httpd_resp_set_type(req, "application/json");
            char err_json[192];
            snprintf(err_json, sizeof(err_json), "{\"status\":\"error\",\"message\":\"%s\"}", validation_err);
            httpd_resp_send(req, err_json, HTTPD_RESP_USE_STRLEN);
            cJSON_Delete(root);
            goto cleanup;
        }
    }

    // Store original values of critical settings to check if they changed
    char orig_hostname[33];
    char orig_wifi_ssid[33];
    char orig_wifi_pass[64];
    char orig_static_ip[16];
    char orig_static_gw[16];
    char orig_static_nm[16];
    char orig_static_dns[40];
    char orig_message[SCROLL_MSG_LENGTH]; // Add this line
    uint32_t orig_pwm_frequency = eeprom_pwm_frequency;

    // Copy original values
    strncpy(orig_hostname, eeprom_hostname, sizeof(orig_hostname));
    strncpy(orig_wifi_ssid, eeprom_wifi_ssid, sizeof(orig_wifi_ssid));
    strncpy(orig_wifi_pass, eeprom_wifi_pass, sizeof(orig_wifi_pass));
    strncpy(orig_static_ip, eeprom_static_ip, sizeof(orig_static_ip));
    strncpy(orig_static_gw, eeprom_static_gw, sizeof(orig_static_gw));
    strncpy(orig_static_nm, eeprom_static_nm, sizeof(orig_static_nm));
    strncpy(orig_static_dns, eeprom_static_dns, sizeof(orig_static_dns));
    strncpy(orig_message, eeprom_message, sizeof(orig_message)); // Add this line

    // Process network settings
    cJSON *hostname_json = cJSON_GetObjectItem(root, "p00"); // hostname
    if (cJSON_IsString(hostname_json))
    {
        const char *new_hostname = hostname_json->valuestring;
        size_t len = strlen(new_hostname);
        bool valid = true;

        if (len == 0 || len >= sizeof(eeprom_hostname))
        { // Check length (incl. null term)
            valid = false;
            ESP_LOGW(TAG, "Invalid hostname length: %d", len);
        }
        else if (new_hostname[0] == '-' || new_hostname[len - 1] == '-')
        {
            valid = false;
            ESP_LOGW(TAG, "Hostname cannot start or end with a hyphen: %s", new_hostname);
        }
        else
        {
            for (size_t i = 0; i < len; i++)
            {
                if (!is_valid_hostname_char(new_hostname[i]))
                {
                    valid = false;
                    ESP_LOGW(TAG, "Invalid character '%c' in hostname: %s", new_hostname[i], new_hostname);
                    break;
                }
            }
        }

        if (valid)
        {
            strncpy(eeprom_hostname, new_hostname, sizeof(eeprom_hostname) - 1);
            eeprom_hostname[sizeof(eeprom_hostname) - 1] = '\0'; // Ensure null termination
            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Accepted new hostname: %s", eeprom_hostname);
        }
        else
        {
            ESP_LOGW(TAG, "Received invalid hostname '%s'. Keeping current hostname '%s'.", new_hostname, eeprom_hostname);
            // Optional: Send an error back? For now, just log and ignore.
        }
    }

    cJSON *wifi_ssid = cJSON_GetObjectItem(root, "p34");
    if (cJSON_IsString(wifi_ssid))
    {
        strncpy(eeprom_wifi_ssid, wifi_ssid->valuestring, sizeof(eeprom_wifi_ssid) - 1);
    }

    cJSON *wifi_pass = cJSON_GetObjectItem(root, "p35");
    if (cJSON_IsString(wifi_pass))
    {
        strncpy(eeprom_wifi_pass, wifi_pass->valuestring, sizeof(eeprom_wifi_pass) - 1);
    }

    // Static IP settings (p60-p63) — empty string clears setting (reverts to DHCP)
    cJSON *static_ip_item = cJSON_GetObjectItem(root, "p60");
    if (cJSON_IsString(static_ip_item))
    {
        strncpy(eeprom_static_ip, static_ip_item->valuestring, sizeof(eeprom_static_ip) - 1);
        eeprom_static_ip[sizeof(eeprom_static_ip) - 1] = '\0';
    }
    cJSON *static_gw_item = cJSON_GetObjectItem(root, "p61");
    if (cJSON_IsString(static_gw_item))
    {
        strncpy(eeprom_static_gw, static_gw_item->valuestring, sizeof(eeprom_static_gw) - 1);
        eeprom_static_gw[sizeof(eeprom_static_gw) - 1] = '\0';
    }
    cJSON *static_nm_item = cJSON_GetObjectItem(root, "p62");
    if (cJSON_IsString(static_nm_item))
    {
        strncpy(eeprom_static_nm, static_nm_item->valuestring, sizeof(eeprom_static_nm) - 1);
        eeprom_static_nm[sizeof(eeprom_static_nm) - 1] = '\0';
    }
    cJSON *static_dns_item = cJSON_GetObjectItem(root, "p63");
    if (cJSON_IsString(static_dns_item))
    {
        strncpy(eeprom_static_dns, static_dns_item->valuestring, sizeof(eeprom_static_dns) - 1);
        eeprom_static_dns[sizeof(eeprom_static_dns) - 1] = '\0';
    }

    // Process display format settings
    cJSON *fahrenheit = cJSON_GetObjectItem(root, "p36");
    if (cJSON_IsNumber(fahrenheit))
    {
        eeprom_fahrenheit = (uint8_t)fahrenheit->valueint;
    }

    cJSON *hour12 = cJSON_GetObjectItem(root, "p37");
    if (cJSON_IsNumber(hour12))
    {
        eeprom_12hour = (uint8_t)hour12->valueint;
    }

    cJSON *show_leading_zero = cJSON_GetObjectItem(root, "p24");
    if (cJSON_IsNumber(show_leading_zero))
    {
        eeprom_show_leading_zero = (uint8_t)show_leading_zero->valueint;
    }

    cJSON *dots_breathe = cJSON_GetObjectItem(root, "p50");
    if (cJSON_IsNumber(dots_breathe))
    {
        int breathe_value = dots_breathe->valueint;
        if (breathe_value >= 0 && breathe_value <= 1)
        {
            eeprom_dots_breathe = (uint8_t)breathe_value;
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid dots_breathe value: %d, must be 0 or 1", breathe_value);
        }
    }

    // Process auto firmware update setting
    cJSON *update_firmware = cJSON_GetObjectItem(root, "p39");
    if (cJSON_IsNumber(update_firmware))
    {
        uint8_t was = eeprom_update_firmware;
        eeprom_update_firmware = (uint8_t)update_firmware->valueint;
        if (eeprom_update_firmware != was)
            f_ota_update_setting_changed();
    }

    // Process location settings
    cJSON *lat = cJSON_GetObjectItem(root, "p17");
    if (cJSON_IsString(lat))
    {
        strncpy(eeprom_lat, lat->valuestring, sizeof(eeprom_lat) - 1);
        eeprom_lat[sizeof(eeprom_lat) - 1] = '\0'; // Ensure null termination
        // Validate latitude before accepting
        if (!validate_coordinate(eeprom_lat, true))
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid latitude received: '%s', rejecting", eeprom_lat);
            strcpy(eeprom_lat, ""); // Clear invalid value
        }
    }

    cJSON *lon = cJSON_GetObjectItem(root, "p18");
    if (cJSON_IsString(lon))
    {
        strncpy(eeprom_lon, lon->valuestring, sizeof(eeprom_lon) - 1);
        eeprom_lon[sizeof(eeprom_lon) - 1] = '\0'; // Ensure null termination
        // Validate longitude before accepting
        if (!validate_coordinate(eeprom_lon, false))
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid longitude received: '%s', rejecting", eeprom_lon);
            strcpy(eeprom_lon, ""); // Clear invalid value
        }
    }

    cJSON *timezone = cJSON_GetObjectItem(root, "p19");
    if (cJSON_IsString(timezone))
    {
        strncpy(eeprom_timezone, timezone->valuestring, sizeof(eeprom_timezone) - 1);
        eeprom_timezone[sizeof(eeprom_timezone) - 1] = '\0';
        if (!validate_timezone(eeprom_timezone))
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid timezone received: '%s', rejecting (use POSIX format e.g. GMT-2 not GMT +2)", eeprom_timezone);
            strcpy(eeprom_timezone, "");
        }
    }

    cJSON *tz_iana = cJSON_GetObjectItem(root, "tz_iana");
    if (cJSON_IsString(tz_iana))
    {
        strncpy(eeprom_iana_tz, tz_iana->valuestring, sizeof(eeprom_iana_tz) - 1);
        eeprom_iana_tz[sizeof(eeprom_iana_tz) - 1] = '\0';
    }

    // Process WiFi Active Hours settings
    cJSON *wifi_start = cJSON_GetObjectItem(root, "p46");
    if (cJSON_IsNumber(wifi_start))
    {
        int start_value = wifi_start->valueint;
        if (start_value >= 0 && start_value <= 1439)
        {
            eeprom_wifi_start = (uint16_t)start_value;
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid wifi_start value: %d, must be 0-1439", start_value);
        }
    }

    cJSON *wifi_end = cJSON_GetObjectItem(root, "p47");
    if (cJSON_IsNumber(wifi_end))
    {
        int end_value = wifi_end->valueint;
        if (end_value >= 0 && end_value <= 1439)
        {
            eeprom_wifi_end = (uint16_t)end_value;
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid wifi_end value: %d, must be 0-1439", end_value);
        }
    }

    // Process LED brightness settings (eeprom_brightness_LED has exactly 2 elements)
    cJSON *brightness_array = cJSON_GetObjectItem(root, "p23");
    cJSON *level_array = cJSON_GetObjectItem(root, "p68");
    if (cJSON_IsArray(brightness_array))
    {
        for (int i = 0; i < cJSON_GetArraySize(brightness_array) && i < 2; i++)
        {
            cJSON *brightness_item = cJSON_GetArrayItem(brightness_array, i);
            if (cJSON_IsNumber(brightness_item))
            {
                int val = (int)(brightness_item->valuedouble + 0.5);
                // A client that only knows p23 (HA, scripts, older UI) changed this profile:
                // it wins over the slider level. Re-sending the same value keeps the level.
                if (!level_array && val != eeprom_brightness_LED[i])
                    eeprom_brightness_level[i] = BRIGHTNESS_LEVEL_UNSET;
                eeprom_brightness_LED[i] = (uint8_t)val;
            }
        }
    }
    // p68 sets the slider level and keeps p23 as its rounded percent, so p23-only clients
    // and older firmware still see roughly the right brightness.
    if (cJSON_IsArray(level_array))
    {
        for (int i = 0; i < cJSON_GetArraySize(level_array) && i < 2; i++)
        {
            cJSON *level_item = cJSON_GetArrayItem(level_array, i);
            if (cJSON_IsNull(level_item))
                eeprom_brightness_level[i] = BRIGHTNESS_LEVEL_UNSET;
            else if (cJSON_IsNumber(level_item))
            {
                uint8_t level = (uint8_t)(int)(level_item->valuedouble + 0.5);
                eeprom_brightness_level[i] = level;
                eeprom_brightness_LED[i] = pwm_percent_from_duty(pwm_duty_from_level(level));
                eeprom_brightness_level_p23[i] = eeprom_brightness_LED[i];
            }
        }
    }

    // Process light sensor settings
    cJSON *lux_sensitivity = cJSON_GetObjectItem(root, "p20");
    if (cJSON_IsNumber(lux_sensitivity))
    {
        eeprom_lux_sensitivity = (float)lux_sensitivity->valuedouble;
    }

    cJSON *lux_threshold = cJSON_GetObjectItem(root, "p21");
    if (cJSON_IsNumber(lux_threshold))
    {
        eeprom_lux_threshold = (float)lux_threshold->valuedouble;
    }

    // Process font settings
    cJSON *dayfont = cJSON_GetObjectItem(root, "p04");
    if (cJSON_IsString(dayfont))
    {
        strncpy(eeprom_font[0], dayfont->valuestring, sizeof(eeprom_font[0]) - 1);
    }

    cJSON *nightfont = cJSON_GetObjectItem(root, "p05");
    if (cJSON_IsString(nightfont))
    {
        strncpy(eeprom_font[1], nightfont->valuestring, sizeof(eeprom_font[1]) - 1);
    }

    // Process display settings
    cJSON *dim_mode = cJSON_GetObjectItem(root, "p22");
    if (cJSON_IsNumber(dim_mode))
    {
        int mode_value = dim_mode->valueint;
        if (mode_value >= DIM_MODE_BRIGHTNESS && mode_value <= DIM_MODE_TIME)
            eeprom_dim_mode = (uint8_t)mode_value;
        else
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid dim_mode value: %d, must be 0-2", mode_value);
    }

    cJSON *dim_start = cJSON_GetObjectItem(root, "p55");
    if (cJSON_IsNumber(dim_start))
    {
        int start_value = dim_start->valueint;
        if (start_value >= 0 && start_value <= 1439)
            eeprom_dim_start = (uint16_t)start_value;
        else
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid dim_start value: %d, must be 0-1439", start_value);
    }

    cJSON *dim_end = cJSON_GetObjectItem(root, "p56");
    if (cJSON_IsNumber(dim_end))
    {
        int end_value = dim_end->valueint;
        if (end_value >= 0 && end_value <= 1439)
            eeprom_dim_end = (uint16_t)end_value;
        else
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid dim_end value: %d, must be 0-1439", end_value);
    }

    cJSON *message = cJSON_GetObjectItem(root, "p16");
    if (cJSON_IsString(message))
    {
        strncpy(eeprom_message, message->valuestring, sizeof(eeprom_message) - 1);
        eeprom_message[sizeof(eeprom_message) - 1] = '\0'; // Ensure null termination
        /* Keep layout.scroll_text (display source of truth) in sync with p16. */
        screen_layout_apply_legacy_message(eeprom_message);
    }

    cJSON *quiet_scroll = cJSON_GetObjectItem(root, "p06");
    if (cJSON_IsNumber(quiet_scroll))
    {
        eeprom_quiet_scroll = (uint8_t)quiet_scroll->valueint;
    }

    cJSON *quiet_weather = cJSON_GetObjectItem(root, "p07");
    if (cJSON_IsNumber(quiet_weather))
    {
        eeprom_quiet_weather = (uint8_t)quiet_weather->valueint;
    }

    // Process color filter setting
    cJSON *color_filter = cJSON_GetObjectItem(root, "p10");
    if (cJSON_IsNumber(color_filter))
    {
        eeprom_color_filter[0] = (uint8_t)color_filter->valueint;
    }

    // Process message color setting
    cJSON *msg_color = cJSON_GetObjectItem(root, "p12");
    if (cJSON_IsString(msg_color))
    {
        const char *color_str = msg_color->valuestring;
        if (strlen(color_str) == 7 && color_str[0] == '#')
        {
            // Convert hex color to RGB
            char hex[3] = {0};
            hex[0] = color_str[1];
            hex[1] = color_str[2];
            eeprom_msg_red[0] = (uint8_t)strtol(hex, NULL, 16);
            hex[0] = color_str[3];
            hex[1] = color_str[4];
            eeprom_msg_green[0] = (uint8_t)strtol(hex, NULL, 16);
            hex[0] = color_str[5];
            hex[1] = color_str[6];
            eeprom_msg_blue[0] = (uint8_t)strtol(hex, NULL, 16);
        }
    }

    // Process display position settings
    cJSON *ofs_x = cJSON_GetObjectItem(root, "p01");
    if (cJSON_IsNumber(ofs_x))
    {
        eeprom_ofs_x = (uint8_t)ofs_x->valueint;
    }

    cJSON *ofs_y = cJSON_GetObjectItem(root, "p02");
    if (cJSON_IsNumber(ofs_y))
    {
        eeprom_ofs_y = (uint8_t)ofs_y->valueint;
    }

    cJSON *rotation = cJSON_GetObjectItem(root, "p03");
    if (cJSON_IsNumber(rotation))
    {
        eeprom_rotation = (uint8_t)rotation->valueint;
    }

    cJSON *mirroring = cJSON_GetObjectItem(root, "p09");
    if (cJSON_IsNumber(mirroring))
    {
        eeprom_mirroring = (uint8_t)mirroring->valueint;
    }

    cJSON *show_grid = cJSON_GetObjectItem(root, "p08");
    if (cJSON_IsNumber(show_grid))
    {
        eeprom_show_grid = (uint8_t)show_grid->valueint;
    }

    cJSON *scroll_speed = cJSON_GetObjectItem(root, "p38");
    if (cJSON_IsNumber(scroll_speed))
    {
        eeprom_scroll_speed = (uint8_t)scroll_speed->valueint;
    }

    cJSON *scroll_delay = cJSON_GetObjectItem(root, "p14");
    if (cJSON_IsNumber(scroll_delay))
    {
        int delay_value = (int)scroll_delay->valueint;
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Received scroll_delay: %d", delay_value);
        // Apply bounds checking: minimum 30, maximum 255 (uint8_t storage)
        if (delay_value < 30)
            delay_value = 30;
        if (delay_value > 255)
            delay_value = 255;
        eeprom_scroll_delay = (uint8_t)delay_value;
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Set eeprom_scroll_delay to: %u", eeprom_scroll_delay);
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "scroll_delay not found in POST data or not a number");
    }

    cJSON *scroll_engine = cJSON_GetObjectItem(root, "p67");
    if (cJSON_IsNumber(scroll_engine))
    {
        eeprom_scroll_engine = (uint8_t)scroll_engine->valueint;
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Scroll engine: %s",
                    eeprom_scroll_engine == SCROLL_ENGINE_LVGL ? "LVGL" : "Frixos");
    }

    cJSON *dark_theme = cJSON_GetObjectItem(root, "p40");
    if (cJSON_IsNumber(dark_theme))
    {
        eeprom_dark_theme = (uint8_t)dark_theme->valueint;
    }

    cJSON *language = cJSON_GetObjectItem(root, "p41");
    if (cJSON_IsNumber(language))
    {
        eeprom_language = (uint8_t)language->valueint;
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Language set to index: %d", eeprom_language);
    }

    // Process PWM frequency
    bool pwm_frequency_changed = false;
    cJSON *pwm_frequency = cJSON_GetObjectItem(root, "p42");
    if (cJSON_IsNumber(pwm_frequency))
    {
        int freq_value = (int)pwm_frequency->valueint;
        // Validate range 60-50000
        if (freq_value >= PWM_MIN_FREQUENCY_HZ && freq_value <= PWM_MAX_FREQUENCY_HZ)
        {
            eeprom_pwm_frequency = (uint32_t)freq_value;
            pwm_frequency_changed = true;
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "PWM frequency set to: %lu Hz", (unsigned long)eeprom_pwm_frequency);
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "PWM frequency out of range (%u-%u): %d, keeping current value",
                        PWM_MIN_FREQUENCY_HZ, PWM_MAX_FREQUENCY_HZ, freq_value);
        }
    }

    // Process max power
    cJSON *max_power = cJSON_GetObjectItem(root, "p43");
    if (cJSON_IsNumber(max_power))
    {
        int power_value = (int)max_power->valueint;
        // Validate range 1-1023
        if (power_value >= 1 && power_value <= 1023)
        {
            eeprom_max_power = (uint16_t)power_value;
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Max power set to: %u (effective max: %u, safe max: %u)",
                        eeprom_max_power, pwm_get_effective_max_power(), pwm_get_safe_maximum_power());
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Max power out of range (1-1023): %d, keeping current value", power_value);
        }
    }

    // Process night color filter
    cJSON *night_color_filter = cJSON_GetObjectItem(root, "p11");
    if (cJSON_IsNumber(night_color_filter))
    {
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Received night_color_filter: %d, setting eeprom_color_filter[1] to %u",
                    night_color_filter->valueint, (uint8_t)night_color_filter->valueint);
        eeprom_color_filter[1] = (uint8_t)night_color_filter->valueint;
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "night_color_filter not found in POST data or not a number");
    }

    // Process night message color
    cJSON *night_msg_color = cJSON_GetObjectItem(root, "p15");
    if (cJSON_IsString(night_msg_color))
    {
        const char *color_str = night_msg_color->valuestring;
        if (strlen(color_str) == 7 && color_str[0] == '#')
        {
            char hex[3] = {0};
            hex[0] = color_str[1];
            hex[1] = color_str[2];
            eeprom_msg_red[1] = (uint8_t)strtol(hex, NULL, 16);
            hex[0] = color_str[3];
            hex[1] = color_str[4];
            eeprom_msg_green[1] = (uint8_t)strtol(hex, NULL, 16);
            hex[0] = color_str[5];
            hex[1] = color_str[6];
            eeprom_msg_blue[1] = (uint8_t)strtol(hex, NULL, 16);
        }
    }

    // Process message font size
    cJSON *msg_font = cJSON_GetObjectItem(root, "p13");
    if (cJSON_IsNumber(msg_font))
    {
        int font_value = (int)msg_font->valueint;
        if (font_value >= 0 && font_value <= 4)
        {
            eeprom_msg_font = (uint8_t)font_value;
        }
    }

    // Track if any integration-related settings changed (needed to re-parse integrations)
    // These parameters are only sent when changed, so their presence indicates a change
    bool integration_settings_changed = false;

    // Process Home Assistant integration settings
    cJSON *ha_url = cJSON_GetObjectItem(root, "p25");
    if (cJSON_IsString(ha_url))
    {
        integration_settings_changed = true;
        strncpy(eeprom_ha_url, ha_url->valuestring, sizeof(eeprom_ha_url) - 1);
        eeprom_ha_url[sizeof(eeprom_ha_url) - 1] = '\0'; // Ensure null termination

        // Remove trailing slashes
        size_t len = strlen(eeprom_ha_url);
        while (len > 0 && eeprom_ha_url[len - 1] == '/')
        {
            eeprom_ha_url[len - 1] = '\0';
            len--;
        }
    }

    cJSON *ha_token = cJSON_GetObjectItem(root, "p26");
    if (cJSON_IsString(ha_token))
    {
        integration_settings_changed = true;
        strncpy(eeprom_ha_token, ha_token->valuestring, sizeof(eeprom_ha_token) - 1);
        eeprom_ha_token[sizeof(eeprom_ha_token) - 1] = '\0'; // Ensure null termination
    }

    cJSON *ha_refresh_mins = cJSON_GetObjectItem(root, "p27");
    if (cJSON_IsNumber(ha_refresh_mins))
    {
        eeprom_ha_refresh_mins = (uint16_t)ha_refresh_mins->valueint;
    }

    // Add Stock Quote Service settings
    cJSON *stock_key = cJSON_GetObjectItem(root, "p28");
    if (cJSON_IsString(stock_key))
    {
        integration_settings_changed = true;
        strncpy(eeprom_stock_key, stock_key->valuestring, sizeof(eeprom_stock_key) - 1);
        eeprom_stock_key[sizeof(eeprom_stock_key) - 1] = '\0'; // Ensure null termination
    }

    cJSON *stock_refresh_mins = cJSON_GetObjectItem(root, "p29");
    if (cJSON_IsNumber(stock_refresh_mins))
    {
        eeprom_stock_refresh_mins = (uint16_t)stock_refresh_mins->valueint;
    }

    cJSON *wu_station = cJSON_GetObjectItem(root, "p64");
    if (cJSON_IsString(wu_station))
    {
        integration_settings_changed = true;
        memset(&wu_obs, 0, sizeof(wu_obs));
        strncpy(eeprom_wu_station, wu_station->valuestring, sizeof(eeprom_wu_station) - 1);
        eeprom_wu_station[sizeof(eeprom_wu_station) - 1] = '\0';
    }

    cJSON *wu_key = cJSON_GetObjectItem(root, "p65");
    if (cJSON_IsString(wu_key))
    {
        integration_settings_changed = true;
        memset(&wu_obs, 0, sizeof(wu_obs));
        strncpy(eeprom_wu_key, wu_key->valuestring, sizeof(eeprom_wu_key) - 1);
        eeprom_wu_key[sizeof(eeprom_wu_key) - 1] = '\0';
    }

    cJSON *wu_refresh_mins = cJSON_GetObjectItem(root, "p66");
    if (cJSON_IsNumber(wu_refresh_mins))
    {
        integration_settings_changed = true;
        int mins = wu_refresh_mins->valueint;
        if (mins >= 5 && mins <= 180)
            eeprom_wu_refresh_mins = (uint16_t)mins;
    }

    // Dexcom settings
    if (cJSON_HasObjectItem(root, "p30"))
    {
        integration_settings_changed = true;
        int dexcom_region = cJSON_GetObjectItem(root, "p30")->valueint;
        if (dexcom_region >= 0 && dexcom_region <= 3)
        {
            eeprom_dexcom_region = (uint8_t)dexcom_region;
        }
    }
    // Shared glucose monitoring settings (p31, p32, p33)
    if (cJSON_HasObjectItem(root, "p31"))
    {
        integration_settings_changed = true;
        const char *glucose_username = cJSON_GetObjectItem(root, "p31")->valuestring;
        if (glucose_username && strlen(glucose_username) <= 64)
        {
            strncpy(eeprom_glucose_username, glucose_username, sizeof(eeprom_glucose_username) - 1);
            eeprom_glucose_username[sizeof(eeprom_glucose_username) - 1] = '\0';
        }
    }
    if (cJSON_HasObjectItem(root, "p32"))
    {
        integration_settings_changed = true;
        const char *glucose_password = cJSON_GetObjectItem(root, "p32")->valuestring;
        if (glucose_password && strlen(glucose_password) <= 64)
        {
            strncpy(eeprom_glucose_password, glucose_password, sizeof(eeprom_glucose_password) - 1);
            eeprom_glucose_password[sizeof(eeprom_glucose_password) - 1] = '\0';
        }
    }
    if (cJSON_HasObjectItem(root, "p33"))
    {
        int glucose_refresh = cJSON_GetObjectItem(root, "p33")->valueint;
        if (glucose_refresh >= 1 && glucose_refresh <= 60)
        {
            eeprom_glucose_refresh = (uint8_t)glucose_refresh;
        }
    }
    if (cJSON_HasObjectItem(root, "p45"))
    {
        int validity_duration = cJSON_GetObjectItem(root, "p45")->valueint;
        if (validity_duration >= 10 && validity_duration <= 360)
        {
            glucose_validity_duration = (uint16_t)validity_duration;
        }
    }
    if (cJSON_HasObjectItem(root, "p48"))
    {
        int sec_time = cJSON_GetObjectItem(root, "p48")->valueint;
        if (sec_time >= 0 && sec_time <= 120)
        {
            eeprom_sec_time = (uint8_t)sec_time;
        }
    }
    if (cJSON_HasObjectItem(root, "p49"))
    {
        int sec_cgm = cJSON_GetObjectItem(root, "p49")->valueint;
        if (sec_cgm >= 0 && sec_cgm <= 120)
        {
            eeprom_sec_cgm = (uint8_t)sec_cgm;
        }
    }
    if (cJSON_HasObjectItem(root, "p57"))
    {
        int sec_weather = cJSON_GetObjectItem(root, "p57")->valueint;
        if (sec_weather >= 0 && sec_weather <= 120)
        {
            eeprom_sec_weather = (uint8_t)sec_weather;
        }
    }

    // Libre settings (region only - credentials use shared glucose variables via p31, p32, p33)
    // Other Libre fields (patient_id, token, account_id, region_url) are internal and set by API responses, not via web interface
    if (cJSON_HasObjectItem(root, "p44"))
    {
        integration_settings_changed = true;
        int libre_region = cJSON_GetObjectItem(root, "p44")->valueint;
        if (libre_region >= 0 && libre_region <= 7)
        {
            eeprom_libre_region = (uint8_t)libre_region;
        }
    }

    if (cJSON_HasObjectItem(root, "p54"))
    {
        integration_settings_changed = true;
        cJSON *p54 = cJSON_GetObjectItem(root, "p54");
        const char *ns_url = cJSON_IsString(p54) ? p54->valuestring : NULL;
        if (ns_url && strlen(ns_url) <= 100)
        {
            strncpy(eeprom_ns_url, ns_url, sizeof(eeprom_ns_url) - 1);
            eeprom_ns_url[sizeof(eeprom_ns_url) - 1] = '\0';
        }
        else
        {
            eeprom_ns_url[0] = '\0';
        }
    }

    // Process glucose threshold settings
    if (cJSON_HasObjectItem(root, "p51"))
    {
        int glucose_high = cJSON_GetObjectItem(root, "p51")->valueint;
        if (glucose_high > 0 && glucose_high <= 400)
        {
            eeprom_glucose_high = (uint16_t)glucose_high;
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid glucose_high value: %d, must be 1-400", glucose_high);
        }
    }

    if (cJSON_HasObjectItem(root, "p52"))
    {
        int glucose_low = cJSON_GetObjectItem(root, "p52")->valueint;
        if (glucose_low > 0 && glucose_low <= 400)
        {
            eeprom_glucose_low = (uint16_t)glucose_low;
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid glucose_low value: %d, must be 1-400", glucose_low);
        }
    }

    // Process glucose unit setting
    if (cJSON_HasObjectItem(root, "p53"))
    {
        int unit_value = cJSON_GetObjectItem(root, "p53")->valueint;
        if (unit_value >= 0 && unit_value <= 1)
        {
            eeprom_glucose_unit = (uint8_t)unit_value;
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid glucose_unit value: %d, must be 0 or 1", unit_value);
        }
    }

    // p58: display schedule JSON
    if (cJSON_HasObjectItem(root, "p58"))
    {
        cJSON *p58 = cJSON_GetObjectItem(root, "p58");
        const char *sched_json = cJSON_IsString(p58) ? p58->valuestring : NULL;
        if (sched_json && strlen(sched_json) < sizeof(eeprom_disp_sched))
        {
            strncpy(eeprom_disp_sched, sched_json, sizeof(eeprom_disp_sched) - 1);
            eeprom_disp_sched[sizeof(eeprom_disp_sched) - 1] = '\0';
            parse_display_schedule(eeprom_disp_sched);
            // Re-register any new HA entities from the schedule via the consolidated
            // parse_integrations() call below.
            integration_settings_changed = true;
        }
    }

    // p59: aux digit display schedule JSON
    if (cJSON_HasObjectItem(root, "p59"))
    {
        cJSON *p59 = cJSON_GetObjectItem(root, "p59");
        const char *sched_json = cJSON_IsString(p59) ? p59->valuestring : NULL;
        if (sched_json && strlen(sched_json) < sizeof(eeprom_disp_sched_aux))
        {
            strncpy(eeprom_disp_sched_aux, sched_json, sizeof(eeprom_disp_sched_aux) - 1);
            eeprom_disp_sched_aux[sizeof(eeprom_disp_sched_aux) - 1] = '\0';
            parse_display_schedule_aux(eeprom_disp_sched_aux);
            integration_settings_changed = true;
        }
    }

    cJSON_Delete(root);

    // Reconfigure PWM frequency before saving so unsupported values do not get persisted.
    if (pwm_frequency_changed && reconfigure_led_pwm_frequency() != ESP_OK)
    {
        eeprom_pwm_frequency = orig_pwm_frequency;
        reconfigure_led_pwm_frequency();
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to reconfigure PWM frequency");
        goto cleanup;
    }

    // Save settings to NVS
    esp_err_t err = write_nvs_parameters();
    if (err != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Error saving settings to NVS");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to save settings");
        goto cleanup;
    }

    set_led_brightness_profile(font_index); // set the brightness again, in case something changed

    // Check if critical settings have changed
    bool critical_settings_changed = false;

    // Check if network settings changed
    if (strcmp(orig_wifi_ssid, eeprom_wifi_ssid) != 0 ||
        strcmp(orig_wifi_pass, eeprom_wifi_pass) != 0 ||
        strcmp(orig_hostname, eeprom_hostname) != 0 ||
        strcmp(orig_static_ip, eeprom_static_ip) != 0 ||
        strcmp(orig_static_gw, eeprom_static_gw) != 0 ||
        strcmp(orig_static_nm, eeprom_static_nm) != 0 ||
        strcmp(orig_static_dns, eeprom_static_dns) != 0)
    {
        critical_settings_changed = true;
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Network settings changed, device will restart");
    }

    // Check if message has changed and call parse_integrations if it has
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Orig message: %s, new message: %s", orig_message, eeprom_message);
    // A full parse also rebuilds the tokens, so it covers a message change too. The
    // deferred path only rebuilds tokens and leaves the integrations' timers alone.
    if (integration_settings_changed)
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Integration settings changed, parsing integrations");
        parse_integrations();
    }
    else if (strcmp(orig_message, eeprom_message) != 0)
    {
        /* Same deferred path as POST /api/screen: avoid running the full
         * integration scrape synchronously on the httpd task while shared
         * HTTP buffers are still held. */
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Message changed, scheduling integration parse");
        schedule_parse_integrations();
    }

    // Only restart if critical settings changed, otherwise just set the flag
    if (critical_settings_changed)
    {
        // Send success response with restart message
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, "{\"status\":\"ok\",\"message\":\"Settings saved, rebooting...\"}", HTTPD_RESP_USE_STRLEN);
        taskYIELD();

        // Create a task to reset after a brief delay to allow response to be sent
        xTaskCreate(&restart_device, "restart_task", 2048, (void *)"settings", 5, NULL);
    }
    else
    {
        // Set the flag for non-critical settings update
        settings_updated = true;
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Non-critical settings updated, no restart needed");

        // Send success response without restart message
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, "{\"status\":\"ok\",\"message\":\"Settings saved\"}", HTTPD_RESP_USE_STRLEN);
    }

    // Clean up and return
cleanup:
    // Release the shared buffer if we got one
    if (http_buffer)
    {
        release_shared_buffer(http_buffer);
    }

    // Decrement active connections
    if (server_state.mutex && xSemaphoreTake(server_state.mutex, pdMS_TO_TICKS(1000)) == pdTRUE)
    {
        if (server_state.active_connections > 0)
        {
            server_state.active_connections--;
        }
        xSemaphoreGive(server_state.mutex);
    }
    return ESP_OK;
}

// Add these constants at the top with other defines
#define HTTP_CLIENT_TIMEOUT_MS 10000    // 10 second timeout
#define HTTP_CLIENT_RETRY_COUNT 3       // Number of retries for failed requests
#define HTTP_CLIENT_RETRY_DELAY_MS 1000 // Delay between retries

// Add this helper function for HTTP client configuration
static esp_err_t configure_http_client(httpd_req_t *req)
{
    // Set socket options for better connection handling
    int sockfd = httpd_req_to_sockfd(req);
    if (sockfd < 0)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to get socket fd");
        return ESP_FAIL;
    }

    // Set socket timeout
    struct timeval tv;
    tv.tv_sec = HTTP_CLIENT_TIMEOUT_MS / 1000;
    tv.tv_usec = (HTTP_CLIENT_TIMEOUT_MS % 1000) * 1000;

    if (setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to set socket receive timeout");
        return ESP_FAIL;
    }

    if (setsockopt(sockfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) < 0)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to set socket send timeout");
        return ESP_FAIL;
    }

    // Enable TCP keepalive
    int keepAlive = 1;
    if (setsockopt(sockfd, SOL_SOCKET, SO_KEEPALIVE, &keepAlive, sizeof(keepAlive)) < 0)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Failed to set socket keepalive");
    }

    return ESP_OK;
}

// Update the status_api_handler to include HA memory stats
esp_err_t status_api_handler(httpd_req_t *req)
{
    // Configure HTTP client first
    esp_err_t ret = configure_http_client(req);
    if (ret != ESP_OK)
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to configure connection");
        return ESP_FAIL;
    }

    // Check memory availability first
    if (!check_memory_available())
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Server memory low");
        return ESP_FAIL;
    }

    // Track connection with retry logic
    int retry_count = 0;
    while (retry_count < HTTP_CLIENT_RETRY_COUNT)
    {
        if (server_state.mutex && xSemaphoreTake(server_state.mutex, pdMS_TO_TICKS(1000)) == pdTRUE)
        {
            if (server_state.is_restarting)
            {
                xSemaphoreGive(server_state.mutex);
                if (retry_count < HTTP_CLIENT_RETRY_COUNT - 1)
                {
                    retry_count++;
                    vTaskDelay(pdMS_TO_TICKS(HTTP_CLIENT_RETRY_DELAY_MS));
                    continue;
                }
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Server is restarting");
                return ESP_FAIL;
            }
            server_state.active_connections++;
            xSemaphoreGive(server_state.mutex);
            break;
        }
        retry_count++;
        if (retry_count >= HTTP_CLIENT_RETRY_COUNT)
        {
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to acquire server mutex");
            return ESP_FAIL;
        }
        vTaskDelay(pdMS_TO_TICKS(HTTP_CLIENT_RETRY_DELAY_MS));
    }

    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Status API request received");

    // Check if we should include logs and integration details
    char logs_buffer[8] = {0};
    get_request_query_param(req, "logs", logs_buffer, sizeof(logs_buffer));
    bool include_logs = (logs_buffer[0] != '\0' && strcmp(logs_buffer, "1") == 0);

    // Set response headers first to ensure proper HTTP response
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");

    // Create JSON with minimal initial allocation
    cJSON *root = cJSON_CreateObject();
    if (!root)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to create JSON root object");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to create response");
        goto cleanup;
    }
    track_memory_allocation(sizeof(cJSON));

    // Add only essential status information
    wifi_ap_record_t ap_info;
    bool wifi_connected = (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK);
    cJSON_AddBoolToObject(root, "wifi_connected", wifi_connected);
    if (wifi_connected)
    {
        cJSON_AddStringToObject(root, "connected_ssid", (char *)ap_info.ssid);
    }

    // Add system information (minimal)
    cJSON_AddStringToObject(root, "app", app);
    cJSON_AddStringToObject(root, "version", version);
    cJSON_AddNumberToObject(root, "fwversion", fwversion);
    cJSON_AddBoolToObject(root, "auth", auth_enabled()); // access password set

    cJSON_AddStringToObject(root, "revision", revision);
    cJSON_AddNumberToObject(root, "board_rev", eeprom_board_rev);
    cJSON_AddNumberToObject(root, "pwm_frequency", eeprom_pwm_frequency);
    cJSON_AddNumberToObject(root, "max_power", eeprom_max_power);
    cJSON_AddNumberToObject(root, "safe_max_power", pwm_get_safe_maximum_power());
    cJSON_AddNumberToObject(root, "effective_max_power", pwm_get_effective_max_power());
    cJSON_AddNumberToObject(root, "current_brightness", pwm_get_current_brightness());
    cJSON_AddNumberToObject(root, "led_duty", pwm_get_current_duty()); // exact 10-bit duty

    // Add additional system information
    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    uint32_t flash_size;
    esp_flash_get_size(NULL, &flash_size);

    cJSON_AddNumberToObject(root, "poh", current_poh);
    cJSON_AddNumberToObject(root, "chip_revision", chip_info.revision);
    cJSON_AddNumberToObject(root, "flash_size", flash_size);
    cJSON_AddNumberToObject(root, "cpu_freq", esp_rom_get_cpu_ticks_per_us() * 1000000);
    // BUILD_TIMESTAMP comes from build_time.h, regenerated by a CMake custom
    // target on every build (see main/CMakeLists.txt + gen_build_time.cmake).
    // Unlike __DATE__/__TIME__ or the app descriptor, this refreshes on ANY
    // recompile, not just when this file changes.
    cJSON_AddStringToObject(root, "compile_time", BUILD_TIMESTAMP);

    // Get MAC address
    uint8_t mac[6];
    esp_wifi_get_mac(WIFI_IF_STA, mac);
    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    cJSON_AddStringToObject(root, "mac_address", mac_str);

    // Get IP address
    esp_netif_ip_info_t ip_info;
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK)
    {
        char ip_str[16], gw_str[16], nm_str[16];
        snprintf(ip_str, sizeof(ip_str), IPSTR, IP2STR(&ip_info.ip));
        snprintf(gw_str, sizeof(gw_str), IPSTR, IP2STR(&ip_info.gw));
        snprintf(nm_str, sizeof(nm_str), IPSTR, IP2STR(&ip_info.netmask));
        cJSON_AddStringToObject(root, "ip_address", ip_str);
        cJSON_AddStringToObject(root, "ip_gw", gw_str);
        cJSON_AddStringToObject(root, "ip_nm", nm_str);

        // DNS servers
        esp_netif_dns_info_t dns_main = {0}, dns_backup = {0};
        char dns1_str[16] = "", dns2_str[16] = "";
        if (esp_netif_get_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns_main) == ESP_OK &&
            dns_main.ip.u_addr.ip4.addr != 0)
        {
            snprintf(dns1_str, sizeof(dns1_str), IPSTR, IP2STR(&dns_main.ip.u_addr.ip4));
        }
        if (esp_netif_get_dns_info(netif, ESP_NETIF_DNS_BACKUP, &dns_backup) == ESP_OK &&
            dns_backup.ip.u_addr.ip4.addr != 0)
        {
            snprintf(dns2_str, sizeof(dns2_str), IPSTR, IP2STR(&dns_backup.ip.u_addr.ip4));
        }
        cJSON_AddStringToObject(root, "ip_dns1", dns1_str);
        cJSON_AddStringToObject(root, "ip_dns2", dns2_str);
    }

    // Add memory status
    cJSON_AddNumberToObject(root, "free_heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "min_free_heap", esp_get_minimum_free_heap_size());
    cJSON_AddNumberToObject(root, "current_memory_usage", memory_stats.current_usage);
    cJSON_AddNumberToObject(root, "peak_memory_usage", memory_stats.peak_usage);

    // Add time status
    cJSON_AddNumberToObject(root, "time_valid", time_valid);
    cJSON_AddNumberToObject(root, "time_just_validated", time_just_validated);

    // Add weather and moon info
    cJSON_AddNumberToObject(root, "weather_icon_index", weather_icon_index);
    cJSON_AddNumberToObject(root, "moon_icon_index", moon_icon_index);

    // Add weather and time status with timestamps
    time_t current_time = time(NULL);
    bool weather_status = (current_time - last_weather_update) < (6 * 3600); // 6 hours
    bool time_status = (current_time - last_time_update) < (2 * 3600);       // 2 hours

    cJSON_AddBoolToObject(root, "weather_status", weather_status);
    cJSON_AddBoolToObject(root, "time_status", time_status);
    cJSON_AddNumberToObject(root, "last_weather_update", (double)last_weather_update);
    cJSON_AddNumberToObject(root, "last_time_update", (double)last_time_update);
    cJSON_AddNumberToObject(root, "uptime", (double)(esp_timer_get_time() / 1000000ULL));
    char scroll_stall[384];
    scroll_stall_report(scroll_stall, sizeof(scroll_stall));
    cJSON_AddStringToObject(root, "scroll_stall", scroll_stall);

    // Add sensor and location data
    // Add sensor data
    double lux = ltr303_get_frixos_lux();
    lux = round(lux * 100.0) / 100.0; // Round to 2 decimal places
    cJSON_AddNumberToObject(root, "lux", lux);
    cJSON_AddStringToObject(root, "latitude", my_lat);
    cJSON_AddStringToObject(root, "longitude", my_lon);
    cJSON_AddStringToObject(root, "timezone", my_timezone);
    display_lv_pool_json(root);

    // ?luxhist=1: rolling 24 h of 10-minute light averages for the brightness chart.
    char luxhist_buffer[8] = {0};
    get_request_query_param(req, "luxhist", luxhist_buffer, sizeof(luxhist_buffer));
    if (strcmp(luxhist_buffer, "1") == 0)
        luxlog_add_json(root);

    // ?stacks=1: lowest free stack (bytes) per task since boot, for sizing task stacks.
    char stacks_buffer[8] = {0};
    get_request_query_param(req, "stacks", stacks_buffer, sizeof(stacks_buffer));
    if (strcmp(stacks_buffer, "1") == 0)
    {
        static const char *const stack_task_names[] = {
            "display_task", "wifi_task", "integration_upd", "int_reparse", "esp_timer", "sys_evt",
            "mdns", "Tmr Svc", "httpd", "tiT", "wifi", "DnsServerTask", "main", "IDLE0", "IDLE1", "taskLVGL"};
        cJSON *stacks = cJSON_AddObjectToObject(root, "stack_free_min");
        for (size_t i = 0; stacks != NULL && i < sizeof(stack_task_names) / sizeof(stack_task_names[0]); i++)
        {
            TaskHandle_t h = xTaskGetHandle(stack_task_names[i]);
            if (h != NULL)
                cJSON_AddNumberToObject(stacks, stack_task_names[i],
                                        uxTaskGetStackHighWaterMark(h) * sizeof(StackType_t));
        }
        size_t ota_min = f_ota_stack_free_min();
        if (stacks != NULL && ota_min != SIZE_MAX)
            cJSON_AddNumberToObject(stacks, "ota_update_task", ota_min);
    }

    if (include_logs)
    {
        // Memory optimization: use chunked HTTP transfer to stream logs and
        // integration info directly, instead of building a large cJSON tree
        // (which would require ~15-20 KB peak heap for tree + serialized string).
        // This approach keeps peak heap at ~4 KB.

        // Serialize the base status fields (small, ~1-2 KB)
        char *base_json = cJSON_PrintUnformatted(root);
        track_memory_free(sizeof(cJSON));
        cJSON_Delete(root);
        root = NULL;

        if (!base_json)
        {
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to create response");
            goto cleanup;
        }

        // Send base JSON without the closing '}' — we'll append more fields
        size_t base_len = strlen(base_json);
        httpd_resp_send_chunk(req, base_json, base_len - 1);
        free(base_json);

        // Stream system_logs array directly from circular buffer
        httpd_resp_send_chunk(req, ",\"system_logs\":[", HTTPD_RESP_USE_STRLEN);
        if (weblog.capacity > 0 && weblog.buffer != NULL)
        {
            int start_index = weblog.full ? weblog.head : 0;
            int line_idx = 0;
            char line_buffer[MAX_LOG_LINE_LENGTH];
            bool first_log = true;

            for (int i = 0; i < weblog.size; i++)
            {
                int current_buf_idx = (start_index + i) % weblog.capacity;
                char c = weblog.buffer[current_buf_idx];

                bool end_of_line = (c == '\n');
                bool buffer_full = (line_idx >= MAX_LOG_LINE_LENGTH - 1);

                if (end_of_line || buffer_full)
                {
                    if (line_idx > 0)
                    {
                        line_buffer[line_idx] = '\0';
                        stream_json_array_string(req, line_buffer, &first_log);
                    }
                    line_idx = 0;
                    if (buffer_full && !end_of_line && c != '\r')
                    {
                        if (line_idx < MAX_LOG_LINE_LENGTH - 1)
                        {
                            line_buffer[line_idx++] = c;
                        }
                    }
                }
                else if (c != '\r')
                {
                    if (line_idx < MAX_LOG_LINE_LENGTH - 1)
                    {
                        line_buffer[line_idx++] = c;
                    }
                }
            }

            if (line_idx > 0)
            {
                line_buffer[line_idx] = '\0';
                stream_json_array_string(req, line_buffer, &first_log);
            }
        }
        httpd_resp_send_chunk(req, "]", 1);

        // Stream ha_tokens array (integration status info)
        httpd_resp_send_chunk(req, ",\"ha_tokens\":[", HTTPD_RESP_USE_STRLEN);
        {
            char info[512];
            bool first_entry = true;

            snprintf(info, sizeof(info), "Home Assistant tokens: %d, Last update: %s",
                     integration_active_tokens_count[INTEGRATION_HA],
                     ctime(&integration_last_update[INTEGRATION_HA]));
            stream_json_array_string(req, info, &first_entry);

            if (integration_active_tokens_count[INTEGRATION_HA] > 0)
            {
                for (int i = 0; i < integration_active_tokens_count[INTEGRATION_HA]; i++)
                {
                    snprintf(info, sizeof(info), "%d: %s entity %s path %s value %s", i,
                             integration_active_tokens[INTEGRATION_HA][i].name ? integration_active_tokens[INTEGRATION_HA][i].name : "(null)",
                             integration_active_tokens[INTEGRATION_HA][i].entity ? integration_active_tokens[INTEGRATION_HA][i].entity : "(null)",
                             integration_active_tokens[INTEGRATION_HA][i].path ? integration_active_tokens[INTEGRATION_HA][i].path : "(null)",
                             integration_active_tokens[INTEGRATION_HA][i].value);
                    stream_json_array_string(req, info, &first_entry);
                }
            }

            snprintf(info, sizeof(info), "\nStock (finnhub.io) tokens: %d, Last update: %s",
                     integration_active_tokens_count[INTEGRATION_STOCK],
                     ctime(&integration_last_update[INTEGRATION_STOCK]));
            stream_json_array_string(req, info, &first_entry);

            if (integration_active_tokens[INTEGRATION_STOCK] != NULL && integration_active_tokens_count[INTEGRATION_STOCK] > 0)
            {
                for (int i = 0; i < integration_active_tokens_count[INTEGRATION_STOCK]; i++)
                {
                    snprintf(info, sizeof(info), "%d: %s symbol %s value %s", i,
                             integration_active_tokens[INTEGRATION_STOCK][i].name ? integration_active_tokens[INTEGRATION_STOCK][i].name : "(null)",
                             integration_active_tokens[INTEGRATION_STOCK][i].entity ? integration_active_tokens[INTEGRATION_STOCK][i].entity : "(null)",
                             integration_active_tokens[INTEGRATION_STOCK][i].value);
                    stream_json_array_string(req, info, &first_entry);
                }
            }

            if (integration_active[INTEGRATION_DEXCOM])
            {
                snprintf(info, sizeof(info), "\nDexcom active: %d tokens, last update %s",
                         integration_active_tokens_count[INTEGRATION_DEXCOM],
                         ctime(&integration_last_update[INTEGRATION_DEXCOM]));
                stream_json_array_string(req, info, &first_entry);

                char glucose_value[64];
                if (glucose_data.current_gl_mgdl > 0)
                {
                    format_glucose_token(glucose_value, sizeof(glucose_value));
                    snprintf(info, sizeof(info), "[CGM:glucose] value %s", glucose_value);
                }
                else
                {
                    snprintf(info, sizeof(info), "[CGM:glucose] value N/A");
                }
                stream_json_array_string(req, info, &first_entry);
            }
            else
            {
                snprintf(info, sizeof(info), "\nDexcom not active");
                stream_json_array_string(req, info, &first_entry);
            }

            if (integration_active[INTEGRATION_FREESTYLE])
            {
                snprintf(info, sizeof(info), "\nFreeStyle Libre active: %d tokens, last update %s",
                         integration_active_tokens_count[INTEGRATION_FREESTYLE],
                         ctime(&integration_last_update[INTEGRATION_FREESTYLE]));
                stream_json_array_string(req, info, &first_entry);

                char glucose_value[64];
                if (glucose_data.current_gl_mgdl > 0)
                {
                    format_glucose_token(glucose_value, sizeof(glucose_value));
                    snprintf(info, sizeof(info), "[CGM:glucose] value %s", glucose_value);
                }
                else
                {
                    snprintf(info, sizeof(info), "[CGM:glucose] value N/A");
                }
                stream_json_array_string(req, info, &first_entry);
            }
            else
            {
                snprintf(info, sizeof(info), "\nFreeStyle Libre not active");
                stream_json_array_string(req, info, &first_entry);
            }

            if (integration_active[INTEGRATION_NIGHTSCOUT])
            {
                snprintf(info, sizeof(info), "\nNightscout active: %d tokens, last update %s",
                         integration_active_tokens_count[INTEGRATION_NIGHTSCOUT],
                         ctime(&integration_last_update[INTEGRATION_NIGHTSCOUT]));
                stream_json_array_string(req, info, &first_entry);

                char glucose_value[64];
                if (glucose_data.current_gl_mgdl > 0)
                {
                    format_glucose_token(glucose_value, sizeof(glucose_value));
                    snprintf(info, sizeof(info), "[CGM:glucose] value %s", glucose_value);
                }
                else
                {
                    snprintf(info, sizeof(info), "[CGM:glucose] value N/A");
                }
                stream_json_array_string(req, info, &first_entry);
            }
            else
            {
                snprintf(info, sizeof(info), "\nNightscout not active");
                stream_json_array_string(req, info, &first_entry);
            }

            if (integration_active[INTEGRATION_WU])
            {
                char temp[16];
                char age[8];
                time_t now = time(NULL);
                temp[0] = '-';
                temp[1] = '\0';
                wu_format_token("[wu:temp]", temp, sizeof(temp), eeprom_fahrenheit);
                wu_format_age(&wu_obs, now, age, sizeof(age));
                if (!wu_obs.valid)
                {
                    snprintf(info, sizeof(info), "\nWeather Underground: %s, no observation",
                             eeprom_wu_station);
                }
                else if (wu_obs_is_fresh(&wu_obs, now))
                {
                    snprintf(info, sizeof(info), "\nWeather Underground: %s, obs %s, temp %s",
                             eeprom_wu_station, age, temp);
                }
                else
                {
                    snprintf(info, sizeof(info), "\nWeather Underground: %s, stale %s, temp %s",
                             eeprom_wu_station, age, temp);
                }
                stream_json_array_string(req, info, &first_entry);
            }
            else
            {
                snprintf(info, sizeof(info), "\nWeather Underground not active");
                stream_json_array_string(req, info, &first_entry);
            }
        }
        httpd_resp_send_chunk(req, "]}", HTTPD_RESP_USE_STRLEN);
        httpd_resp_send_chunk(req, NULL, 0);
    }
    else
    {
        // No logs requested — the base JSON is small (~1-2 KB), send directly
        char *response = cJSON_PrintUnformatted(root);
        if (response)
        {
            httpd_resp_sendstr(req, response);
            free(response);
        }
        else
        {
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to create response");
        }
    }

cleanup:
    // Clean up JSON objects
    if (root)
    {
        track_memory_free(sizeof(cJSON));
        cJSON_Delete(root);
    }

    // Decrement active connections
    if (server_state.mutex && xSemaphoreTake(server_state.mutex, pdMS_TO_TICKS(1000)) == pdTRUE)
    {
        if (server_state.active_connections > 0)
        {
            server_state.active_connections--;
        }
        xSemaphoreGive(server_state.mutex);
    }

    return ESP_OK;
}

#define FILE_PATH "/spiffs/uploaded.bin"
#define MAX_FILE_SIZE (2500 * 1024) // 2500 KB max file size
#define ESP_FIRMWARE_MAGIC 0xE9

static bool upload_payload_is_firmware(const uint8_t *data, size_t len)
{
    return len > 0 && data[0] == ESP_FIRMWARE_MAGIC;
}

static void upload_ensure_filename(char *filename, size_t filename_size, bool filename_found, bool is_firmware)
{
    if (filename_found && filename[0] != '\0')
    {
        return;
    }

    if (is_firmware)
    {
        snprintf(filename, filename_size, "firmware.bin");
    }
    else
    {
        snprintf(filename, filename_size, "upload_%lu.dat", (unsigned long)(esp_timer_get_time() / 1000));
    }
}

typedef struct
{
    httpd_req_t *req;
    char *filename;
    size_t filename_size;
    bool filename_found;
    bool *is_firmware;
    bool *upload_destination_open;
    FILE **file;
    esp_ota_handle_t *ota_handle;
    const esp_partition_t **update_partition;
    char *filepath;
    size_t filepath_size;
    int *total_received;
    int content_len;
} upload_ctx_t;

static esp_err_t upload_open_destination(upload_ctx_t *ctx, const uint8_t *first_payload, size_t first_payload_len)
{
    if (*ctx->upload_destination_open)
    {
        return ESP_OK;
    }

    *ctx->is_firmware = upload_payload_is_firmware(first_payload, first_payload_len);
    upload_ensure_filename(ctx->filename, ctx->filename_size, ctx->filename_found, *ctx->is_firmware);

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Processing %s file: %s, size: %d bytes",
                *ctx->is_firmware ? "firmware" : "regular", ctx->filename, ctx->content_len);

    if (*ctx->is_firmware)
    {
        *ctx->update_partition = esp_ota_get_next_update_partition(NULL);
        if (!*ctx->update_partition)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to find OTA partition");
            httpd_resp_send_err(ctx->req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA partition found");
            return ESP_FAIL;
        }

        esp_err_t err = esp_ota_begin(*ctx->update_partition, OTA_SIZE_UNKNOWN, ctx->ota_handle);
        if (err != ESP_OK)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "OTA begin failed: %s", esp_err_to_name(err));
            httpd_resp_send_err(ctx->req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to start OTA process");
            return ESP_FAIL;
        }

        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "OTA update started for partition: %s", (*ctx->update_partition)->label);
    }
    else
    {
        snprintf(ctx->filepath, ctx->filepath_size, "/spiffs/%s", ctx->filename);
        *ctx->file = fopen(ctx->filepath, "wb");
        if (!*ctx->file)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to open file for writing: %s", ctx->filepath);
            httpd_resp_send_err(ctx->req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to create file");
            return ESP_FAIL;
        }
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "File opened for writing: %s", ctx->filepath);
    }

    *ctx->upload_destination_open = true;
    return ESP_OK;
}

static esp_err_t upload_write_payload(upload_ctx_t *ctx, const void *data, size_t len)
{
    if (len == 0)
    {
        return ESP_OK;
    }

    if (*ctx->is_firmware)
    {
        esp_err_t err = esp_ota_write(*ctx->ota_handle, data, len);
        if (err != ESP_OK)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "OTA write error: %s", esp_err_to_name(err));
            esp_ota_abort(*ctx->ota_handle);
            httpd_resp_send_err(ctx->req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA write error");
            return ESP_FAIL;
        }
    }
    else
    {
        size_t written = fwrite(data, 1, len, *ctx->file);
        if (written != len)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "File write error: %d of %d bytes written", written, len);
            fclose(*ctx->file);
            *ctx->file = NULL;
            httpd_resp_send_err(ctx->req, HTTPD_500_INTERNAL_SERVER_ERROR, "File write error");
            return ESP_FAIL;
        }
    }

    *ctx->total_received += len;
    return ESP_OK;
}

esp_err_t ota_post_handler(httpd_req_t *req)
{
    char buf[1024];
    char filename[128] = {0};
    int recv_len = 0, total_received = 0, remaining = req->content_len;
    bool is_multipart = false, filename_found = false;
    char end_marker[136] = {0}; // "\r\n--{boundary}" used to trim trailing boundary from file chunks
    esp_err_t err = ESP_OK;

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Upload request received with content length: %d", req->content_len);

    if (req->content_len <= 0)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Invalid content length: %d", req->content_len);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid content length");
        return ESP_FAIL;
    }

    // Check content type
    char content_type[128] = {0};
    size_t content_type_len = httpd_req_get_hdr_value_len(req, "Content-Type");

    if (content_type_len > 0 && content_type_len < sizeof(content_type) - 1)
    {
        httpd_req_get_hdr_value_str(req, "Content-Type", content_type, content_type_len + 1);
        is_multipart = (strstr(content_type, "multipart/form-data") != NULL);
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Content-Type: %s, multipart: %d", content_type, is_multipart);
        if (is_multipart)
        {
            char *b = strstr(content_type, "boundary=");
            if (b)
            {
                b += 9;
                char boundary[128] = {0};
                int i = 0;
                while (b[i] && b[i] != ';' && b[i] != '\r' && b[i] != '\n' && i < (int)sizeof(boundary) - 1)
                {
                    boundary[i] = b[i];
                    i++;
                }
                snprintf(end_marker, sizeof(end_marker), "\r\n--%s", boundary);
            }
        }
    }

    // Check if filename is provided in headers
    size_t filename_len = httpd_req_get_hdr_value_len(req, "X-Filename");
    if (filename_len > 0 && filename_len < sizeof(filename) - 1)
    {
        httpd_req_get_hdr_value_str(req, "X-Filename", filename, filename_len + 1);
        filename_found = true;
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Filename from X-Filename header: %s", filename);
    }

    // If no filename in header, check Content-Disposition
    if (!filename_found)
    {
        size_t disp_len = httpd_req_get_hdr_value_len(req, "Content-Disposition");
        if (disp_len > 0 && disp_len < sizeof(buf) - 1)
        {
            char disp_buf[256] = {0};
            httpd_req_get_hdr_value_str(req, "Content-Disposition", disp_buf, disp_len + 1);

            char *fname = strstr(disp_buf, "filename=");
            if (fname)
            {
                fname += 9; // Move past "filename="
                if (*fname == '"')
                    fname++; // Skip starting quote if present

                char *end = strchr(fname, '"');
                if (!end)
                    end = strchr(fname, ';');
                if (!end)
                    end = strchr(fname, '\r');
                if (!end)
                    end = strchr(fname, '\n');
                if (!end)
                    end = fname + strlen(fname);

                int name_len = end - fname;
                if (name_len > 0 && name_len < sizeof(filename) - 1)
                {
                    memset(filename, 0, sizeof(filename));
                    strncpy(filename, fname, name_len);
                    filename_found = true;
                    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Filename from Content-Disposition: %s", filename);
                }
            }
        }
    }

    // Read first multipart chunk to extract filename and skip form headers
    if (is_multipart && recv_len == 0)
    {
        recv_len = httpd_req_recv(req, buf, sizeof(buf) - 1);
        if (recv_len > 0)
        {
            buf[recv_len] = '\0'; // Null terminate for string operations

            // Look for Content-Disposition in the form data
            char *disp = strstr(buf, "Content-Disposition:");
            if (disp)
            {
                char *fname = strstr(disp, "filename=");
                if (fname)
                {
                    fname += 9; // Move past "filename="
                    if (*fname == '"')
                        fname++; // Skip starting quote

                    char *end = strchr(fname, '"');
                    if (!end)
                        end = strchr(fname, '\r');
                    if (!end)
                        end = strchr(fname, '\n');
                    if (end)
                    {
                        int name_len = end - fname;
                        if (!filename_found && name_len > 0 && name_len < sizeof(filename) - 1)
                        {
                            memset(filename, 0, sizeof(filename));
                            strncpy(filename, fname, name_len);
                            filename_found = true;
                            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Filename from multipart form: %s", filename);
                        }
                    }
                }
            }

            // Update remaining data to read
            remaining -= recv_len;
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to read first chunk: %d", recv_len);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to read uploaded data");
            return ESP_FAIL;
        }
    }

    bool is_firmware = false;
    bool upload_destination_open = false;

    // Prepare file or OTA handle
    FILE *file = NULL;
    esp_ota_handle_t ota_handle = 0;
    const esp_partition_t *update_partition = NULL;
    char filepath[256] = {0};

    upload_ctx_t upload_ctx = {
        .req = req,
        .filename = filename,
        .filename_size = sizeof(filename),
        .filename_found = filename_found,
        .is_firmware = &is_firmware,
        .upload_destination_open = &upload_destination_open,
        .file = &file,
        .ota_handle = &ota_handle,
        .update_partition = &update_partition,
        .filepath = filepath,
        .filepath_size = sizeof(filepath),
        .total_received = &total_received,
        .content_len = req->content_len,
    };

    // Process the first chunk if we already read it (multipart form data)
    if (is_multipart && recv_len > 0)
    {
        char *body_start = strstr(buf, "\r\n\r\n");
        if (body_start)
        {
            body_start += 4; // Move past CRLF separator
            int body_len = recv_len - (body_start - buf);

            if (body_len > 0)
            {
                ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Processing first chunk body: %d bytes", body_len);

                if (upload_open_destination(&upload_ctx, (const uint8_t *)body_start, body_len) != ESP_OK)
                {
                    return ESP_FAIL;
                }

                if (upload_write_payload(&upload_ctx, body_start, body_len) != ESP_OK)
                {
                    return ESP_FAIL;
                }

                ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "First chunk processed: %d bytes, total: %d", body_len, total_received);
            }
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "No body separator found in first chunk, skipping");
        }
    }

    // Continue receiving data
    int retry_count = 0;
    const int max_retries = 5;

    while (remaining > 0)
    {
        recv_len = httpd_req_recv(req, buf, MIN(remaining, sizeof(buf)));

        if (recv_len < 0)
        {
            if (recv_len == HTTPD_SOCK_ERR_TIMEOUT)
            {
                // Timeout - retry a few times
                retry_count++;
                ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Socket timeout (%d/%d), retrying...", retry_count, max_retries);

                if (retry_count >= max_retries)
                {
                    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Too many timeouts, aborting upload");

                    if (upload_destination_open)
                    {
                        if (is_firmware)
                        {
                            esp_ota_abort(ota_handle);
                        }
                        else if (file)
                        {
                            fclose(file);
                        }
                    }

                    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Upload timeout");
                    return ESP_FAIL;
                }

                // Continue to try again
                vTaskDelay(pdMS_TO_TICKS(100)); // Small delay before retry
                continue;
            }
            else
            {
                // Other errors
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Socket error: %d", recv_len);

                if (upload_destination_open)
                {
                    if (is_firmware)
                    {
                        esp_ota_abort(ota_handle);
                    }
                    else if (file)
                    {
                        fclose(file);
                    }
                }

                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Socket error");
                return ESP_FAIL;
            }
        }
        else if (recv_len == 0)
        {
            // Connection closed prematurely
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Connection closed with %d bytes remaining", remaining);
            break;
        }

        // For multipart data, search for the end boundary within this chunk and trim if found
        int write_len = recv_len;
        bool boundary_found = false;
        if (is_multipart && end_marker[0])
        {
            void *pos = memmem(buf, recv_len, end_marker, strlen(end_marker));
            if (pos)
            {
                write_len = (char *)pos - buf;
                boundary_found = true;
                ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Final boundary detected, trimming chunk to %d bytes", write_len);
            }
        }

        // Process received data
        if (!upload_destination_open)
        {
            if (upload_open_destination(&upload_ctx, (const uint8_t *)buf, write_len) != ESP_OK)
            {
                return ESP_FAIL;
            }
        }

        if (upload_write_payload(&upload_ctx, buf, write_len) != ESP_OK)
        {
            return ESP_FAIL;
        }

        if (boundary_found)
            break;

        // Update progress counters
        remaining -= recv_len;
        retry_count = 0; // Reset retry counter after successful read

        // Log progress periodically
        if (total_received % 10240 == 0 || total_received == req->content_len)
        {
            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Upload progress: %d/%d bytes (%.1f%%)",
                        total_received, req->content_len,
                        (float)total_received * 100 / req->content_len);
        }
    }

    // Finalize the upload
    if (!upload_destination_open)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Upload contained no file data");
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Upload contained no file data");
        return ESP_FAIL;
    }

    if (is_firmware)
    {
        err = esp_ota_end(ota_handle);
        if (err != ESP_OK)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "OTA end failed: %s", esp_err_to_name(err));
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                "Failed to finalize firmware update");
            return ESP_FAIL;
        }

        err = esp_ota_set_boot_partition(update_partition);
        if (err != ESP_OK)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to set boot partition: %s", esp_err_to_name(err));
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                "Failed to set boot partition");
            return ESP_FAIL;
        }

        // Send success response
        httpd_resp_set_type(req, "application/json");
        char response[256];
        snprintf(response, sizeof(response),
                 "{\"status\":\"ok\",\"message\":\"Firmware update successful, rebooting...\",\"size\":%d}",
                 total_received);
        httpd_resp_send(req, response, HTTPD_RESP_USE_STRLEN);

        // Schedule reboot task
        xTaskCreate(&restart_device, "restart_task", 2048, (void *)"fw_upload", 5, NULL);
    }
    else
    {
        // Close file handle
        fclose(file);

        // Verify the file size on disk
        struct stat file_stat;
        if (stat(filepath, &file_stat) == 0)
        {
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "File size verification: uploaded %d bytes, file size is %ld bytes",
                        total_received, file_stat.st_size);

            if (file_stat.st_size != total_received)
            {
                ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Size mismatch detected!");
            }
        }

        // Send success response
        httpd_resp_set_type(req, "application/json");
        char response[256];
        snprintf(response, sizeof(response),
                 "{\"status\":\"ok\",\"message\":\"File %s uploaded successfully\",\"size\":%d}",
                 filename, total_received);
        httpd_resp_send(req, response, HTTPD_RESP_USE_STRLEN);

        // Redraw on the display task: display_changed() here ran LVGL and the image
        // decoders on the httpd stack and overflowed it (8 KB, only ~60-300 B spare).
        settings_updated = true;
    }

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "File upload complete: %s, %d bytes received", filename, total_received);
    return ESP_OK;
}

// Handler for device reset
esp_err_t ota_reinstall_post_handler(httpd_req_t *req)
{
    if (!wifi_connected)
    {
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, "{\"status\":\"error\",\"message\":\"WiFi not connected\"}", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    if (ota_update_in_progress)
    {
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, "{\"status\":\"error\",\"message\":\"Update already in progress\"}", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"status\":\"ok\",\"message\":\"Reinstall started\"}", HTTPD_RESP_USE_STRLEN);

    f_ota_trigger_reinstall();
    return ESP_OK;
}

esp_err_t reset_post_handler(httpd_req_t *req)
{
    // Respond with success and indicate restart
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"status\":\"ok\",\"message\":\"Device is restarting...\"}", HTTPD_RESP_USE_STRLEN);

    // Create a task to reset after a brief delay to allow response to be sent
    xTaskCreate(&restart_device, "restart_task", 2048, (void *)"user", 5, NULL);

    return ESP_OK;
}

// Task to restart the device
void restart_device(void *pvParameter)
{
    vTaskDelay(pdMS_TO_TICKS(5000)); // wait 5 seconds to allow response to be sent
    f_reboot_restart(pvParameter ? (const char *)pvParameter : "user", NULL);
}

// Add these constants at the top with other defines
#define HTTP_SERVER_TIMEOUT_MS 5000
#define HTTP_SERVER_MAX_REQ_SIZE 4096
#define HTTP_SERVER_MAX_HEADERS 8
#define HTTP_SERVER_MAX_URI_HANDLERS 24
#define HTTP_SERVER_STACK_SIZE 8192 // Increased from 4096 to 8192 bytes

// Add HTTP server error tracking
static struct
{
    uint32_t parse_errors;
    uint32_t socket_errors;
    uint32_t timeout_errors;
    uint32_t last_error_time;
    SemaphoreHandle_t mutex;
} http_error_stats = {0, 0, 0, 0, NULL};

// Custom error handler for HTTP 400 errors
static esp_err_t http_400_error_handler(httpd_req_t *req, httpd_err_code_t error)
{
    uint32_t current_time = esp_timer_get_time() / 1000000; // Convert to seconds

    // Only log if it's a real request (not just network noise) and not too frequent
    if (strlen(req->uri) > 0 &&
        (current_time - http_error_stats.last_error_time) > 5)
    { // Log max once every 5 seconds
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "HTTP 400 error: URI='%s', method=%d, content_len=%d",
                    req->uri, req->method, req->content_len);
        http_error_stats.last_error_time = current_time;
    }
    return ESP_OK;
}

// Add HTTP request validation helper
static bool validate_http_request(httpd_req_t *req)
{
    if (!req)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Invalid request pointer");
        return false;
    }

    // Log ALL requests for debugging (including malformed ones)
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "HTTP request received: method=%d, content_len=%d, uri='%s'",
                req->method, req->content_len, req->uri);

    // Check request method
    if (req->method != HTTP_GET && req->method != HTTP_POST)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Invalid request method: %d", req->method);
        return false;
    }

    // Check content length for POST requests
    if (req->method == HTTP_POST && req->content_len > HTTP_SERVER_MAX_REQ_SIZE)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Request too large: %d bytes (max: %d)", req->content_len, HTTP_SERVER_MAX_REQ_SIZE);
        return false;
    }

    return true;
}

// Must be long enough for integration_update_task to finish a HA/Stock cycle while holding
// http_mutex (see f-integrations.c); otherwise POST /api/settings fails with 503 while the
// device is not doing firmware OTA at all.
#define HTTP_MUTEX_WEB_HANDLER_WAIT_MS 15000

// Wrapper for handlers that need HTTP mutex (OTA, integration SSL fetches, exclusive buffers)
static esp_err_t http_mutex_wrapper(httpd_req_t *req, esp_err_t (*handler)(httpd_req_t *))
{
    // Log the request before processing
    ESP_LOG_WEB(ESP_LOG_DEBUG, TAG, "Processing request: %s", req->uri);

    if (xSemaphoreTake(http_mutex, pdMS_TO_TICKS(HTTP_MUTEX_WEB_HANDLER_WAIT_MS)) != pdTRUE)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "HTTP mutex unavailable (firmware update or integration fetch in progress)");
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req,
                        "{\"status\":\"error\",\"message\":\"Web server busy; try again in a few seconds.\"}",
                        HTTPD_RESP_USE_STRLEN);
        return ESP_FAIL;
    }

    esp_err_t result = handler(req);
    xSemaphoreGive(http_mutex);

    // Log the result
    ESP_LOG_WEB(ESP_LOG_DEBUG, TAG, "Request processed with result: %s", esp_err_to_name(result));
    return result;
}

static bool is_valid_spiffs_filename(const char *filename)
{
    if (!filename || filename[0] == '\0' || strlen(filename) > 110)
    {
        return false;
    }

    // Forward slashes are allowed as path separators (LittleFS has real
    // subdirectories - css/, js/, i18n/), but the path must stay relative,
    // clean and inside the mount: no "..", no backslashes, no leading or
    // trailing slash, no empty segments.
    if (strstr(filename, "..") || strchr(filename, '\\') || strstr(filename, "//") ||
        filename[0] == '/' || filename[strlen(filename) - 1] == '/')
    {
        return false;
    }

    for (const char *p = filename; *p; p++)
    {
        if ((unsigned char)*p < 0x20)
        {
            return false;
        }
    }

    return true;
}

static void make_spiffs_path(char *out, size_t out_len, const char *filename)
{
    snprintf(out, out_len, "/spiffs/%.110s", filename);
}

static esp_err_t read_json_body(httpd_req_t *req, cJSON **root_out)
{
    if (!root_out || req->content_len <= 0 || req->content_len > HTTP_SERVER_MAX_REQ_SIZE)
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid request body");
        return ESP_FAIL;
    }

    char *body = malloc(req->content_len + 1);
    if (!body)
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }

    int received = 0;
    while (received < req->content_len)
    {
        int ret = httpd_req_recv(req, body + received, req->content_len - received);
        if (ret <= 0)
        {
            free(body);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Failed to read request body");
            return ESP_FAIL;
        }
        received += ret;
    }
    body[received] = '\0';

    cJSON *root = cJSON_Parse(body);
    free(body);

    if (!root)
    {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    *root_out = root;
    return ESP_OK;
}

// Subdirectory depth the file browser walks. LittleFS has real directories
// (SPIFFS was flat, everything sat at the root); the shipped tree is one
// level deep (css/, js/, i18n/) - 3 leaves margin without risking the 8 KB
// httpd stack (each recursion frame is ~550 B).
#define FILES_LIST_MAX_DEPTH 3

/* Stream one directory level as JSON entries, recursing into
 * subdirectories. `rel` is a caller-owned scratch buffer holding the path
 * relative to /spiffs ("" at the root); it is extended for each entry and
 * restored before moving to the next sibling. */
static void files_list_walk(httpd_req_t *req, char *rel, size_t rel_cap,
                            int depth, bool *first, int *count)
{
    char path[128];
    make_spiffs_path(path, sizeof(path), rel);
    DIR *dir = opendir(path);
    if (!dir)
    {
        return;
    }

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL)
    {
        const char *name = ent->d_name;
        // Legacy SPIFFS readdir returned full paths; LittleFS returns bare
        // entry names. Normalize both.
        if (strncmp(name, "/spiffs/", 8) == 0)
        {
            name += 8;
        }
        else if (name[0] == '/')
        {
            name++;
        }
        if (name[0] == '\0' || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        {
            continue;
        }

        size_t base_len = strlen(rel);
        if (snprintf(rel + base_len, rel_cap - base_len, "%s%s",
                     base_len ? "/" : "", name) >= (int)(rel_cap - base_len))
        {
            rel[base_len] = '\0';
            continue; // path too long for the browser - skip
        }

        make_spiffs_path(path, sizeof(path), rel);
        struct stat st;
        bool have_st = (stat(path, &st) == 0);
        if (have_st && S_ISDIR(st.st_mode))
        {
            if (depth < FILES_LIST_MAX_DEPTH)
            {
                files_list_walk(req, rel, rel_cap, depth + 1, first, count);
            }
        }
        else
        {
            char chunk[256];
            char escaped_name[160];
            format_json_string(escaped_name, sizeof(escaped_name), rel);
            snprintf(chunk, sizeof(chunk), "%s{\"name\":%s,\"size\":%u}",
                     *first ? "" : ",",
                     escaped_name,
                     (unsigned int)(have_st ? st.st_size : 0));
            httpd_resp_send_chunk(req, chunk, HTTPD_RESP_USE_STRLEN);
            *first = false;
            (*count)++;
        }
        rel[base_len] = '\0'; // restore for the next sibling
    }
    closedir(dir);
}

esp_err_t files_list_handler(httpd_req_t *req)
{
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Files list request received");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_send_chunk(req, "{\"files\":[", HTTPD_RESP_USE_STRLEN);

    bool first = true;
    int count = 0;
    char rel[112] = ""; // matches the 110-char filename cap
    files_list_walk(req, rel, sizeof(rel), 0, &first, &count);

    char chunk[48];
    snprintf(chunk, sizeof(chunk), "],\"count\":%d}", count);
    httpd_resp_send_chunk(req, chunk, HTTPD_RESP_USE_STRLEN);
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

esp_err_t files_delete_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    if (read_json_body(req, &root) != ESP_OK)
    {
        return ESP_FAIL;
    }

    cJSON *files = cJSON_GetObjectItem(root, "files");
    if (!cJSON_IsArray(files) || cJSON_GetArraySize(files) == 0)
    {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "No files specified");
        return ESP_FAIL;
    }

    int deleted = 0;
    int failed = 0;
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, files)
    {
        if (!cJSON_IsString(item) || !is_valid_spiffs_filename(item->valuestring))
        {
            failed++;
            continue;
        }

        char filepath[128];
        make_spiffs_path(filepath, sizeof(filepath), item->valuestring);
        if (remove(filepath) == 0)
        {
            deleted++;
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Failed to delete SPIFFS file %s: %s", filepath, strerror(errno));
            failed++;
        }
    }

    cJSON_Delete(root);
    settings_updated = true; // redraw on the display task, not the httpd stack

    char response[128];
    httpd_resp_set_type(req, "application/json");
    snprintf(response, sizeof(response),
             "{\"status\":\"%s\",\"deleted\":%d,\"failed\":%d}",
             failed == 0 ? "ok" : "error",
             deleted,
             failed);
    httpd_resp_send(req, response, HTTPD_RESP_USE_STRLEN);
    return failed == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t files_rename_handler(httpd_req_t *req)
{
    cJSON *root = NULL;
    if (read_json_body(req, &root) != ESP_OK)
    {
        return ESP_FAIL;
    }

    cJSON *old_name = cJSON_GetObjectItem(root, "oldName");
    cJSON *new_name = cJSON_GetObjectItem(root, "newName");
    if (!cJSON_IsString(old_name) || !cJSON_IsString(new_name) ||
        !is_valid_spiffs_filename(old_name->valuestring) ||
        !is_valid_spiffs_filename(new_name->valuestring))
    {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid filename");
        return ESP_FAIL;
    }

    char old_path[128];
    char new_path[128];
    make_spiffs_path(old_path, sizeof(old_path), old_name->valuestring);
    make_spiffs_path(new_path, sizeof(new_path), new_name->valuestring);

    struct stat st;
    if (stat(old_path, &st) != 0)
    {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Source file not found");
        return ESP_FAIL;
    }

    if (stat(new_path, &st) == 0)
    {
        cJSON_Delete(root);
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req, "{\"status\":\"error\",\"message\":\"Target file already exists\"}", HTTPD_RESP_USE_STRLEN);
        return ESP_FAIL;
    }

    if (rename(old_path, new_path) != 0)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to rename %s to %s: %s", old_path, new_path, strerror(errno));
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Rename failed");
        return ESP_FAIL;
    }

    cJSON_Delete(root);
    settings_updated = true; // redraw on the display task, not the httpd stack

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"status\":\"ok\",\"message\":\"File renamed\"}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t timezone_lookup_send_json(httpd_req_t *req, const char *iana, const char *posix)
{
    cJSON *root = cJSON_CreateObject();
    if (!root)
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }
    cJSON_AddStringToObject(root, "iana", iana);
    cJSON_AddStringToObject(root, "posix", posix);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json)
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    esp_err_t ret = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    free(json);
    return ret;
}

// GET /api/locate — perform a fresh IP geolocation (the same lookup the device
// does at startup) and return approximate coordinates for the "Locate me"
// button. Resolves a POSIX timezone from the IANA zone when possible.
static esp_err_t locate_handler(httpd_req_t *req)
{
    char lat[24] = "", lon[24] = "", city[64] = "", iana[64] = "", posix[TZ_LENGTH] = "";

    if (!wifi_ip_geolocate(lat, sizeof(lat), lon, sizeof(lon), city, sizeof(city), iana, sizeof(iana)))
    {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "IP geolocation failed");
        return ESP_FAIL;
    }

    if (iana[0])
        wifi_lookup_posix_timezone(iana, posix, sizeof(posix)); // best effort

    cJSON *root = cJSON_CreateObject();
    if (!root)
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }
    cJSON_AddStringToObject(root, "lat", lat);
    cJSON_AddStringToObject(root, "lon", lon);
    cJSON_AddStringToObject(root, "city", city);
    cJSON_AddStringToObject(root, "iana", iana);
    cJSON_AddStringToObject(root, "posix", posix);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json)
    {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    esp_err_t ret = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    free(json);
    return ret;
}

static esp_err_t locate_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, locate_handler);
}

static esp_err_t timezone_lookup_handler(httpd_req_t *req)
{
    char location[64] = "";
    char lat_buf[24] = "";
    char lon_buf[24] = "";
    char iana[64] = "";
    char posix[TZ_LENGTH] = "";

    if (get_request_query_param(req, "location", location, sizeof(location)))
    {
        strncpy(iana, location, sizeof(iana) - 1);
        iana[sizeof(iana) - 1] = '\0';
        if (!wifi_lookup_posix_timezone(iana, posix, sizeof(posix)))
        {
            httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Timezone not found");
            return ESP_FAIL;
        }
        return timezone_lookup_send_json(req, iana, posix);
    }

    if (get_request_query_param(req, "lat", lat_buf, sizeof(lat_buf)) &&
        get_request_query_param(req, "lon", lon_buf, sizeof(lon_buf)))
    {
        if (!validate_coordinate(lat_buf, true) || !validate_coordinate(lon_buf, false))
        {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid coordinates");
            return ESP_FAIL;
        }
        double lat = strtod(lat_buf, NULL);
        double lon = strtod(lon_buf, NULL);
        if (!wifi_lookup_iana_from_coords(lat, lon, iana, sizeof(iana)) ||
            !wifi_lookup_posix_timezone(iana, posix, sizeof(posix)))
        {
            httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Timezone not found");
            return ESP_FAIL;
        }
        return timezone_lookup_send_json(req, iana, posix);
    }

    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing location or lat/lon");
    return ESP_FAIL;
}

static esp_err_t timezone_lookup_wrapper(httpd_req_t *req)
{
    // lat/lon hits timeapi.io over TLS. Take that lock before http_mutex so a
    // lookup cannot block on SSL while HA, already holding SSL, waits for http_mutex.
    char location[64] = "";
    char lat_buf[24] = "";
    char lon_buf[24] = "";
    bool needs_tls = !get_request_query_param(req, "location", location, sizeof(location)) &&
                     get_request_query_param(req, "lat", lat_buf, sizeof(lat_buf)) &&
                     get_request_query_param(req, "lon", lon_buf, sizeof(lon_buf));

    if (needs_tls && !acquire_ssl_semaphore("timezone_lookup"))
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "SSL lock unavailable (timezone lookup)");
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_send(req,
                        "{\"status\":\"error\",\"message\":\"TLS busy; try again in a few seconds.\"}",
                        HTTPD_RESP_USE_STRLEN);
        return ESP_FAIL;
    }

    esp_err_t err = http_mutex_wrapper(req, timezone_lookup_handler);
    if (needs_tls)
        release_ssl_semaphore();
    return err;
}

// Status handler wrapper with validation
static esp_err_t status_handler_wrapper(httpd_req_t *req)
{
    if (!validate_http_request(req))
    {
        if (http_error_stats.mutex && xSemaphoreTake(http_error_stats.mutex, pdMS_TO_TICKS(100)) == pdTRUE)
        {
            http_error_stats.parse_errors++;
            xSemaphoreGive(http_error_stats.mutex);
        }
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid request");
        return ESP_FAIL;
    }

    // Status requests should always work - don't use HTTP mutex for them
    // This ensures the web UI can always get status data
    return status_api_handler(req);
}

// Wrapper for settings GET handler
static esp_err_t settings_get_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, send_json_settings);
}

// Wrapper for settings POST handler
static esp_err_t settings_post_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, settings_post_handler);
}

// Wrapper for screen layout GET handler
static esp_err_t screen_get_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, screen_get_handler);
}

// Wrapper for screen layout POST handler
static esp_err_t screen_post_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, screen_post_handler);
}

static esp_err_t screen_apply_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, screen_apply_handler);
}

static esp_err_t screen_save_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, screen_save_handler);
}

// Wrapper for OTA POST handler
static esp_err_t ota_post_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, ota_post_handler);
}

// Wrapper for OTA reinstall POST handler
static esp_err_t ota_reinstall_post_wrapper(httpd_req_t *req)
{
    return ota_reinstall_post_handler(req);
}

// Wrapper for reset POST handler
static esp_err_t reset_post_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, reset_post_handler);
}

// Wrapper for WiFi scan start handler
static esp_err_t wifi_scan_start_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, wifi_scan_start_handler);
}

// Wrapper for WiFi scan status handler
static esp_err_t wifi_scan_status_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, wifi_scan_status_handler);
}

static esp_err_t files_list_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, files_list_handler);
}

static esp_err_t files_delete_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, files_delete_handler);
}

static esp_err_t files_rename_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, files_rename_handler);
}

// Wrapper for generic file handler
static esp_err_t generic_file_wrapper(httpd_req_t *req)
{
    return http_mutex_wrapper(req, generic_file_handler);
}

// Catch-all handler for any unhandled POST requests
static esp_err_t catch_all_handler(httpd_req_t *req)
{
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Unhandled POST request: URI='%s', method=%d, content_len=%d",
                req->uri, req->method, req->content_len);

    // Send a proper 404 response instead of letting it cause parsing errors
    httpd_resp_set_status(req, "404 Not Found");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"error\":\"Not Found\"}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// Update start_webserver with improved configuration
esp_err_t start_webserver()
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    // Basic configuration
    config.stack_size = HTTP_SERVER_STACK_SIZE;
    config.max_uri_handlers = HTTP_SERVER_MAX_URI_HANDLERS;
    config.max_resp_headers = HTTP_SERVER_MAX_HEADERS;
    config.uri_match_fn = httpd_uri_match_wildcard; // vital, otherwise our wildcard handler doesn't work
    config.backlog_conn = 3;                        // Reduced to prevent connection buildup
    config.lru_purge_enable = true;
    config.max_open_sockets = 7;      // Limit concurrent connections
    config.keep_alive_enable = false; // Disable keep-alive to prevent parsing issues

    // Timeout settings
    config.send_wait_timeout = HTTP_SERVER_TIMEOUT_MS / 1000;
    config.recv_wait_timeout = HTTP_SERVER_TIMEOUT_MS / 1000;

    // Task settings
    config.task_priority = tskIDLE_PRIORITY + 5;
    config.core_id = 0;
    config.server_port = 80;

    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Starting HTTP server with config: stack=%d, max_handlers=%d, max_headers=%d",
                config.stack_size, config.max_uri_handlers, config.max_resp_headers);

    // Initialize HTTP error tracking
    if (!http_error_stats.mutex)
    {
        http_error_stats.mutex = xSemaphoreCreateMutex();
        if (!http_error_stats.mutex)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to create HTTP error tracking mutex");
            return ESP_FAIL;
        }
    }

    // Check memory before starting server
    if (!check_memory_available())
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Not enough memory to start server");
        return ESP_ERR_NO_MEM;
    }

    // Stop existing server if running
    if (server != NULL)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Stopping existing server before restart");
        stop_webserver();
        vTaskDelay(pdMS_TO_TICKS(100)); // Give time for cleanup
    }

    auth_init(); // before the first request is served

    // Start server
    esp_err_t ret = httpd_start(&server, &config);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to start HTTP server: %s", esp_err_to_name(ret));
        return ret;
    }

    // Register custom error handler to catch parsing errors
    httpd_register_err_handler(server, HTTPD_400_BAD_REQUEST, http_400_error_handler);

    // Register URI handlers with improved error handling
    httpd_uri_t uri_handler;

    // Status handler with validation
    uri_handler.uri = "/api/status";
    uri_handler.method = HTTP_GET;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)status_handler_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register status handler");
        return ret;
    }

    uri_handler.uri = "/api/locate";
    uri_handler.method = HTTP_GET;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)locate_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register locate handler");
        return ret;
    }

    uri_handler.uri = "/api/timezone";
    uri_handler.method = HTTP_GET;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)timezone_lookup_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register timezone handler");
        return ret;
    }

    // Settings GET handler
    uri_handler.uri = "/api/settings";
    uri_handler.method = HTTP_GET;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)settings_get_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register settings GET handler");
        return ret;
    }

    // Settings POST handler
    uri_handler.uri = "/api/settings";
    uri_handler.method = HTTP_POST;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)settings_post_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register settings POST handler");
        return ret;
    }

    // Screen layout GET handler
    uri_handler.uri = "/api/screen";
    uri_handler.method = HTTP_GET;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)screen_get_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register screen GET handler");
        return ret;
    }

    // Screen layout POST handler
    uri_handler.uri = "/api/screen";
    uri_handler.method = HTTP_POST;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)screen_post_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register screen POST handler");
        return ret;
    }

    uri_handler.uri = "/api/screen/apply";
    uri_handler.method = HTTP_POST;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)screen_apply_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register screen apply handler");
        return ret;
    }

    uri_handler.uri = "/api/screen/save";
    uri_handler.method = HTTP_POST;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)screen_save_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register screen save handler");
        return ret;
    }

    // OTA handler
    uri_handler.uri = "/api/ota";
    uri_handler.method = HTTP_POST;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)ota_post_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register OTA handler");
        return ret;
    }

    uri_handler.uri = "/api/ota/reinstall";
    uri_handler.method = HTTP_POST;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)ota_reinstall_post_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register OTA reinstall handler");
        return ret;
    }

    // Reset handler
    uri_handler.uri = "/api/reset";
    uri_handler.method = HTTP_POST;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)reset_post_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register reset handler");
        return ret;
    }

    // WiFi scan handlers
    uri_handler.uri = "/api/wifi/scan";
    uri_handler.method = HTTP_GET;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)wifi_scan_start_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register WiFi scan handler");
        return ret;
    }

    uri_handler.uri = "/api/wifi/status";
    uri_handler.method = HTTP_GET;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)wifi_scan_status_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register WiFi status handler");
        return ret;
    }

    uri_handler.uri = "/api/files";
    uri_handler.method = HTTP_GET;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)files_list_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register files list handler");
        return ret;
    }

    uri_handler.uri = "/api/files/delete";
    uri_handler.method = HTTP_POST;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)files_delete_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register files delete handler");
        return ret;
    }

    uri_handler.uri = "/api/files/rename";
    uri_handler.method = HTTP_POST;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)files_rename_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register files rename handler");
        return ret;
    }

    uri_handler.uri = "/api/auth/challenge";
    uri_handler.method = HTTP_GET;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)auth_challenge_handler;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register %s", uri_handler.uri);
        return ret;
    }

    uri_handler.uri = "/api/auth/login";
    uri_handler.method = HTTP_POST;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)auth_login_handler;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register %s", uri_handler.uri);
        return ret;
    }

    uri_handler.uri = "/api/auth/logout";
    uri_handler.method = HTTP_POST;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)auth_logout_handler;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register %s", uri_handler.uri);
        return ret;
    }

    uri_handler.uri = "/api/auth/password";
    uri_handler.method = HTTP_POST;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)auth_password_handler;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register %s", uri_handler.uri);
        return ret;
    }

    // Register wildcard handler for all other paths
    uri_handler.uri = "/*"; // Wildcard for all other paths
    uri_handler.method = HTTP_GET;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)generic_file_wrapper;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register wildcard handler");
        return ret;
    }

    // Add a catch-all handler for any other methods to prevent parsing errors
    uri_handler.uri = "/*";
    uri_handler.method = HTTP_POST;
    uri_handler.handler = auth_gate;
    uri_handler.user_ctx = (void *)catch_all_handler;
    ret = httpd_register_uri_handler(server, &uri_handler);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register catch-all POST handler");
        return ret;
    }

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "HTTP server started successfully");
    return ESP_OK;
}

// Update stop_webserver with improved cleanup
void stop_webserver()
{
    if (server)
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Stopping HTTP server");

        // Take mutex to prevent new connections
        if (server_state.mutex && xSemaphoreTake(server_state.mutex, pdMS_TO_TICKS(1000)) == pdTRUE)
        {
            server_state.is_restarting = true;
            xSemaphoreGive(server_state.mutex);
        }

        // Wait for active connections to complete
        int retry_count = 0;
        while (server_state.active_connections > 0 && retry_count < 50)
        {
            vTaskDelay(pdMS_TO_TICKS(100));
            retry_count++;
        }

        // Force close all connections
        httpd_stop(server);
        server = NULL;

        // Clean up error tracking
        if (http_error_stats.mutex)
        {
            vSemaphoreDelete(http_error_stats.mutex);
            http_error_stats.mutex = NULL;
        }

        // Reset server state
        if (server_state.mutex && xSemaphoreTake(server_state.mutex, pdMS_TO_TICKS(1000)) == pdTRUE)
        {
            server_state.active_connections = 0;
            server_state.is_restarting = false;
            xSemaphoreGive(server_state.mutex);
        }

        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "HTTP server stopped");
    }
}

// Handler for starting WiFi scan
esp_err_t wifi_scan_start_handler(httpd_req_t *req)
{
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi scan start request received");

    // Clear any previous results
    ap_count = 0;
    wifi_scan_done = false;

    if (!wifi_scan_running)
    {
        esp_err_t result = start_wifi_scan();
        if (result != ESP_OK)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to start scan: %s", esp_err_to_name(result));
            wifi_scan_done = true;
            wifi_scan_running = false;

            // Return error response
            httpd_resp_set_type(req, "application/json");
            httpd_resp_send(req, "{\"status\":\"error\",\"message\":\"Failed to start WiFi scan\"}", HTTPD_RESP_USE_STRLEN);
            return ESP_FAIL;
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Scan started successfully");
        }
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Scan already running, ignoring request");
    }

    // Return success response
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"status\":\"ok\",\"message\":\"WiFi scan started\"}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// Handler for getting WiFi scan status and results
// Memory optimization: uses chunked HTTP transfer instead of cJSON tree.
// Reduces peak heap from ~15 KB (150 cJSON nodes + serialized string) to ~1.5 KB.
esp_err_t wifi_scan_status_handler(httpd_req_t *req)
{
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi scan status request received");

    httpd_resp_set_type(req, "application/json");

    char chunk[256];
    snprintf(chunk, sizeof(chunk), "{\"scanning\":%s,\"scan_done\":%s",
             wifi_scan_running ? "true" : "false",
             wifi_scan_done ? "true" : "false");
    httpd_resp_send_chunk(req, chunk, HTTPD_RESP_USE_STRLEN);

    if (wifi_scan_done && ap_count > 0)
    {
// Create a map to track unique SSIDs and their strongest signal
// We'll use a simple array-based approach since we have limited memory
#define MAX_UNIQUE_NETWORKS MAX_AP_SCAN
        struct
        {
            char ssid[33];
            int8_t rssi;
            uint8_t authmode;
            int index; // Index in ap_records
        } unique_networks[MAX_UNIQUE_NETWORKS];
        int unique_count = 0;

        // First pass: find unique networks with strongest signal
        for (int i = 0; i < ap_count; i++)
        {
            // Convert SSID bytes to proper string (it might not be null-terminated)
            char ssid_str[33] = {0}; // 32 bytes for SSID + null terminator
            memcpy(ssid_str, (char *)ap_records[i].ssid, sizeof(ap_records[i].ssid));
            ssid_str[sizeof(ap_records[i].ssid) - 1] = '\0';

            // Skip empty SSIDs
            if (strlen(ssid_str) == 0)
            {
                continue;
            }

            // Check if we've seen this SSID before
            bool found = false;
            for (int j = 0; j < unique_count; j++)
            {
                if (strcmp(unique_networks[j].ssid, ssid_str) == 0)
                {
                    // Found a duplicate SSID, keep the one with stronger signal
                    if (ap_records[i].rssi > unique_networks[j].rssi)
                    {
                        unique_networks[j].rssi = ap_records[i].rssi;
                        unique_networks[j].authmode = ap_records[i].authmode;
                        unique_networks[j].index = i;
                    }
                    found = true;
                    break;
                }
            }

            // If not found and we have space, add it to unique networks
            if (!found && unique_count < MAX_UNIQUE_NETWORKS)
            {
                strncpy(unique_networks[unique_count].ssid, ssid_str, sizeof(unique_networks[unique_count].ssid) - 1);
                unique_networks[unique_count].rssi = ap_records[i].rssi;
                unique_networks[unique_count].authmode = ap_records[i].authmode;
                unique_networks[unique_count].index = i;
                unique_count++;
            }
        }

        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Found %d unique networks out of %d total networks", unique_count, ap_count);

        // Stream each network as a JSON object — no cJSON tree needed
        httpd_resp_send_chunk(req, ",\"networks\":[", HTTPD_RESP_USE_STRLEN);
        for (int i = 0; i < unique_count; i++)
        {
            int rssi_percentage = 2 * (100 + unique_networks[i].rssi);
            if (rssi_percentage > 99)
                rssi_percentage = 99;
            if (rssi_percentage < 0)
                rssi_percentage = 0;
            bool requires_password = (unique_networks[i].authmode != WIFI_AUTH_OPEN);

            char escaped_ssid[96];
            format_json_string(escaped_ssid, sizeof(escaped_ssid), unique_networks[i].ssid);

            snprintf(chunk, sizeof(chunk),
                     "%s{\"ssid\":%s,\"rssi\":%d,\"signal_strength\":%d,\"requires_password\":%s}",
                     i > 0 ? "," : "",
                     escaped_ssid,
                     unique_networks[i].rssi,
                     rssi_percentage,
                     requires_password ? "true" : "false");
            httpd_resp_send_chunk(req, chunk, HTTPD_RESP_USE_STRLEN);
        }

        snprintf(chunk, sizeof(chunk), "],\"count\":%d}", unique_count);
        httpd_resp_send_chunk(req, chunk, HTTPD_RESP_USE_STRLEN);
    }
    else
    {
        httpd_resp_send_chunk(req, ",\"count\":0}", HTTPD_RESP_USE_STRLEN);
    }

    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

// Initialize settings server
esp_err_t init_settings_server()
{
    esp_err_t ret;

    // Initialize memory tracking mutex
    memory_stats.mutex = xSemaphoreCreateMutex();
    if (memory_stats.mutex == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to create memory tracking mutex");
        return ESP_FAIL;
    }

    // Initialize server state mutex
    server_state.mutex = xSemaphoreCreateMutex();
    if (server_state.mutex == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to create server state mutex");
        vSemaphoreDelete(memory_stats.mutex);
        return ESP_FAIL;
    }

    // Initialize server state
    if (xSemaphoreTake(server_state.mutex, pdMS_TO_TICKS(1000)) == pdTRUE)
    {
        server_state.active_connections = 0;
        server_state.is_restarting = false;
        xSemaphoreGive(server_state.mutex);
    }

    // Initialize WiFi scan semaphore
    scan_semaphore = xSemaphoreCreateBinary();
    if (scan_semaphore == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to create WiFi scan semaphore");
        vSemaphoreDelete(memory_stats.mutex);
        vSemaphoreDelete(server_state.mutex);
        return ESP_FAIL;
    }

    // Register WiFi event handler for scan results
    ret = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, &wifi_scan_event_handler, NULL);
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to register WiFi event handler");
        vSemaphoreDelete(memory_stats.mutex);
        vSemaphoreDelete(server_state.mutex);
        vSemaphoreDelete(scan_semaphore);
        return ret;
    }

    // Start the webserver
    ret = start_webserver();
    if (ret != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to start webserver");
        vSemaphoreDelete(memory_stats.mutex);
        vSemaphoreDelete(server_state.mutex);
        vSemaphoreDelete(scan_semaphore);
        return ret;
    }

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Web server started");
    return ESP_OK;
}

// In the start_webserver function, add the new endpoint
// Extended settings are now handled by the main settings_post_handler