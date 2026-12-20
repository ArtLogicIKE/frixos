/*
 * WiFi and Network Management for Frixos
 * 
 * This module handles:
 * - WiFi connection management
 * - DHCP NTP server detection and usage
 * - mDNS service initialization
 * - Weather and location data retrieval
 * - OTA update management
 * 
 * DHCP NTP Feature:
 * When receiving a DHCP address, the system checks for NTP servers in DHCP options.
 * If local network NTP servers are detected, they are used instead of public servers.
 * This improves time synchronization accuracy in enterprise environments.
 */

#include "frixos.h"
#include "config.h"
#include "f-integrations.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "esp_http_client.h"
#include "esp_tls.h"
#include "cJSON.h"
#include "esp_system.h"
#include "esp_err.h"
#include "nvs_flash.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "mdns.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "lwip/ip4_addr.h"
#include "lwip/dhcp.h"
#include "lwip/netif.h"

#include "f-wifi.h"
#include "f-time.h"
#include "f-provisioning.h"
#include "f-ota.h"
#include "f-membuffer.h"
#include "f-json.h"

int response_len = 0;
char *wifi_http_buffer = NULL;

static const char *TAG = "f-wifi";
volatile bool wifi_connected = false; // volatile as it may be update within an ISR
bool wifi_first_connect = false;
bool mdns_initialized = false;
bool manufacturer_mode = false;
// Added for OTA updates
#define OTA_CHECK_DELAY_MS (60 * 1000) // after boot storm (weather + CGM TLS)
esp_timer_handle_t ota_update_timer = NULL;
// Added for mDNS periodic announcements
#define MDNS_ANNOUNCEMENT_INTERVAL_MS (20 * 1000) // 20 seconds
esp_timer_handle_t mdns_announcement_timer = NULL;
// Added for WiFi Active Hours
#define WIFI_ACTIVE_HOURS_CHECK_INTERVAL_MS (10 * 60 * 1000) // 10 minutes
esp_timer_handle_t wifi_active_hours_timer = NULL;
volatile bool wifi_disabled_by_active_hours = false; // Track if WiFi is disabled due to active hours

// Global Variables
char my_ip[18], city[64], country[64], internal_ip[18];
double dlat = 0.0, dlon = 0.0;

// Weather Variables
char icon_today[16] = "";
time_t sunrise = 0, sunset = 0;
bool weather_valid = false;
esp_timer_handle_t weather_timer = NULL;
double weather_high, weather_low;
char greeting[64] = "Hello";

uint64_t weather_delay_ms = 30 * 60 * 1000; // 30 minutes — twice an hour, polite for met.no
esp_timer_handle_t location_timer;
uint64_t location_delay_ms = 100; // Start with 0.1 seconds
static int weather_retry_attempts = 0;
#define WEATHER_RETRY_DELAY_MS (30 * 1000) // 30 seconds
#define WEATHER_MAX_RETRIES 2

void str_replace_char(char *str, char find, char replace);

// Add these global variables at the top with other globals
static bool is_forecast_request = false;
static double forecast_high = -100.0;
static double forecast_low = 100.0;
static int forecast_temp_count = 0;

// Met.no streaming-parser state. We never hold the whole response in memory:
// instead we feed bytes into the shared 4 KB wifi_http_buffer, and as soon as
// the buffer would overflow we process every fully-contained timeseries entry
// (each begins with the marker {"time":"...") and shift the trailing partial
// entry back to offset 0. See metno_process_buffer().
static bool   is_metno_request = false;
static int    metno_entry_idx = 0;
static int    metno_today_yday = 0;
static int    metno_today_year = 0;
static double metno_day_hi[3] = { -1000.0, -1000.0, -1000.0 };
static double metno_day_lo[3] = {  1000.0,  1000.0,  1000.0 };
static char   metno_pending_lm[64] = {0};   // Last-Modified seen during in-flight request
static char   metno_last_modified[64] = {0};// Last-Modified saved from previous successful response
static int    metno_last_sunrise_yday = -1;
static int    metno_last_sunrise_year = -1;
static char   metno_measurement_time[32] = {0}; // ISO-8601 time of closest-to-now entry
static time_t metno_ref_time = 0;               // snapshot of now for closest-entry pick
static time_t metno_closest_diff = 0;
static bool   metno_have_closest = false;

// NTP server functionality removed - using default servers only

// Function prototypes
void ota_update_timer_callback(void *arg);
void mdns_announcement_timer_callback(void *arg);
static void wifi_active_hours_timer_callback(void *arg);
static bool is_wifi_active_hours(void);
static void shutdown_mdns_on_link_loss(void);
static void copy_mdns_hostname_label(char *dst, size_t dst_sz);

// Background-work notifications for wifi_task. esp_timer callbacks must NOT
// block (they run on a single high-priority task pinned to PRO_CPU and back
// up the entire timer queue if they do TLS HTTP), so weather/location/sunrise
// fetches are performed by wifi_task after a notification.
#define WIFI_NOTIFY_WEATHER  (1u << 0)
#define WIFI_NOTIFY_LOCATION (1u << 1)
#define WIFI_NOTIFY_MDNS_INIT (1u << 2)
static TaskHandle_t wifi_task_handle = NULL;

// One-shot timer used to delay esp_wifi_connect() after a disconnect without
// sleeping inside the default event loop task (which would back up every
// other event in the system on PRO_CPU).
static esp_timer_handle_t wifi_reconnect_timer = NULL;
#define WIFI_RECONNECT_DELAY_MS 5000

static void wifi_reconnect_timer_callback(void *arg)
{
    if (!wifi_disabled_by_active_hours)
    {
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "WiFi reconnect timer fired, calling esp_wifi_connect()");
        esp_wifi_connect();
    }
}

// Function to check if WiFi is connected
bool is_wifi_connected(void)
{
    wifi_ap_record_t ap_info;
    return (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK);
}



// Function to URL-encode a string.
// The caller MUST ensure the output buffer is large enough.
// Unsafe characters (non-alphanumeric except -_.~) are converted to %XX.
void url_encode_string(const char *input, char *output)
{
    if (!input || !output)
        return;

    // First pass: calculate the required length
    size_t needed_len = 0;
    for (const char *p = input; *p; p++)
    {
        // Check if the character is alphanumeric or one of the safe characters (-_.~)
        if (isalnum((unsigned char)*p) || *p == '-' || *p == '_' || *p == '.' || *p == '~')
        {
            needed_len += 1;
        }
        else
        {
            needed_len += 3; // %XX
        }
    }
    needed_len++; // For null terminator

    // Note: We assume the caller provided a buffer of at least needed_len.
    // A safer version might check output buffer size or allocate dynamically.

    // Second pass: build the encoded string
    char *dst = output;
    for (const char *p = input; *p; p++)
    {
        if (isalnum((unsigned char)*p) || *p == '-' || *p == '_' || *p == '.' || *p == '~')
        {
            *dst++ = *p; // Safe character, copy directly
        }
        else
        {
            // Unsafe character, encode as %XX
            snprintf(dst, 4, "%%%02X", (unsigned char)*p);
            dst += 3;
        }
    }
    *dst = '\0'; // Null terminate
}

// Single mDNS host label for mdns_hostname_set (no ".local" suffix; see ESP-IDF mDNS docs)
static void copy_mdns_hostname_label(char *dst, size_t dst_sz)
{
    if (dst_sz == 0)
        return;
    strncpy(dst, eeprom_hostname, dst_sz - 1);
    dst[dst_sz - 1] = '\0';
    size_t n = strlen(dst);
    if (n >= 6 && strcasecmp(dst + n - 6, ".local") == 0)
        dst[n - 6] = '\0';
}

// Stop mDNS when STA loses IP or disconnects so clients do not cache stale records / broken stack state
static void shutdown_mdns_on_link_loss(void)
{
    if (mdns_announcement_timer != NULL)
        esp_timer_stop(mdns_announcement_timer);

    if (mdns_initialized)
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Stopping mDNS (link down or IP lost)");
        mdns_free();
        mdns_initialized = false;
    }
}

// Initialize mDNS service
void initialize_mdns(void)
{
    if (mdns_initialized)
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "mDNS already initialized, stopping previous instance");
        mdns_free();
        mdns_initialized = false;
    }

    char mdns_host[sizeof(eeprom_hostname)];
    copy_mdns_hostname_label(mdns_host, sizeof(mdns_host));
    if (mdns_host[0] == '\0')
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "mDNS: empty hostname, skipping init");
        return;
    }

    // Initialize mDNS
    esp_err_t err = mdns_init();
    if (err != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to initialize mDNS: %s", esp_err_to_name(err));
        return;
    }

    // Set hostname
    err = mdns_hostname_set(mdns_host);
    if (err != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to set mDNS hostname: %s", esp_err_to_name(err));
        mdns_free();
        return;
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "mDNS hostname set to: %s", mdns_host);
    }

    // Set default instance
    err = mdns_instance_name_set("Frixos Configuration Web Server");
    if (err != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to set mDNS instance name: %s", esp_err_to_name(err));
        mdns_free();
        return;
    }

    char device_name[64];
    snprintf(device_name, sizeof(device_name), "frixos projection clock %s", eeprom_hostname);

    // Add service with more parameters
    mdns_txt_item_t serviceTxtData[] = {
        {"board", "esp32"},
        {"device", device_name},
        {"version", version}};

    err = mdns_service_add(NULL, "_http", "_tcp", 80,
                           serviceTxtData, sizeof(serviceTxtData) / sizeof(serviceTxtData[0]));
    if (err != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to add mDNS service: %s", esp_err_to_name(err));
        mdns_free();
        mdns_initialized = false;
        return;
    }

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "mDNS initialized. Hostname: %s.local", mdns_host);
    mdns_initialized = true;
}

// OTA update timer callback
void ota_update_timer_callback(void *arg)
{
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "OTA Update Timer");

    // Trigger the OTA update thread
    f_ota_trigger_update();

    // Restart the timer for the next check interval
    if (ota_update_timer != NULL)
    {
        esp_err_t err = esp_timer_start_once(ota_update_timer, (uint64_t)(UPDATE_CHECK_INTERVAL * (uint64_t)(1000000))); // Convert seconds to microseconds
        if (err != ESP_OK)
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Failed to restart OTA update timer: %s", esp_err_to_name(err));
        }
    }
}

// mDNS announcement timer callback
void mdns_announcement_timer_callback(void *arg)
{
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "mDNS Announcement Timer triggered");

    if (wifi_connected && mdns_initialized)
    {
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "WiFi connected, sending mDNS announcement");
        mdns_service_instance_name_set("_http", "_tcp", "Frixos Configuration Web Server");
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "mDNS announcement sent for %s.local", eeprom_hostname);
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "WiFi disconnected or mDNS not initialized, skipping announcement");
    }

    // Restart the timer for the next announcement
    if (mdns_announcement_timer != NULL)
    {
        esp_err_t err = esp_timer_start_once(mdns_announcement_timer, MDNS_ANNOUNCEMENT_INTERVAL_MS * 1000);
        if (err != ESP_OK)
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Failed to restart mDNS announcement timer: %s", esp_err_to_name(err));
        }
    }
}

// Helper function to check if WiFi should be active based on active hours
static bool is_wifi_active_hours(void)
{
    // If both start and end are 0, WiFi is always ON (no restrictions)
    if (eeprom_wifi_start == 0 && eeprom_wifi_end == 0)
    {
        return true;
    }
    
    // If start == end (non-zero), WiFi is always ON (24/7)
    if (eeprom_wifi_start == eeprom_wifi_end && eeprom_wifi_start != 0)
    {
        return true;
    }
    
    // Check if time is valid (year > 2025)
    time_t now;
    struct tm timeinfo;
    time(&now);
    localtime_r(&now, &timeinfo);
    
    if (timeinfo.tm_year + 1900 <= 2025)
    {
        // Time not valid, don't disable WiFi
        return true;
    }
    
        int current_min = timeinfo.tm_hour * 60 + timeinfo.tm_min;
    return is_time_in_range(eeprom_wifi_start, eeprom_wifi_end, current_min);
}

// WiFi Active Hours timer callback
static void wifi_active_hours_timer_callback(void *arg)
{
    bool should_be_on = is_wifi_active_hours();
    bool currently_connected = is_wifi_connected();
        
    if (!should_be_on && currently_connected)
    {
        // Should be OFF but currently connected - disconnect WiFi
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi Active Hours: Disabling WiFi (current hour outside active hours)");
        wifi_disabled_by_active_hours = true;
        esp_wifi_disconnect();
    }
    else if (should_be_on && !currently_connected && wifi_disabled_by_active_hours)
    {
        // Should be ON but currently disconnected due to active hours - connect WiFi
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi Active Hours: Enabling WiFi (current hour within active hours)");
        wifi_disabled_by_active_hours = false;
        esp_wifi_connect();
    }
}

// WiFi event handler
void wifi_event_handler(void *arg, esp_event_base_t event_base,
                        int32_t event_id, void *event_data)
{
    static int retry_count = 0;
    if (event_base == WIFI_EVENT)
    {
        if (event_id == WIFI_EVENT_STA_START)
        {
            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "WiFi station mode started");
        }
        else if (event_id == WIFI_EVENT_STA_DISCONNECTED)
        {
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi disconnected, retry %d", retry_count);
            wifi_connected = false;

            // Stop OTA update timer when disconnected. Keep the handle so
            // GOT_IP can reuse it - NULLing without delete leaked a timer
            // on every roam/flap.
            if (ota_update_timer != NULL)
            {
                esp_timer_stop(ota_update_timer);
            }

            shutdown_mdns_on_link_loss();

            // Don't reconnect if WiFi was intentionally disabled due to active hours
            if (!wifi_disabled_by_active_hours)
            {
                // Schedule a deferred reconnect via esp_timer instead of
                // sleeping here. This event handler runs on the default event
                // loop task (PRO_CPU); blocking it for 5s would queue every
                // other system event behind us and was visibly contributing
                // to ping latency / unreachable bursts during link flaps.
                if (wifi_reconnect_timer != NULL)
                {
                    esp_timer_stop(wifi_reconnect_timer); // no-op if not running
                    esp_err_t terr = esp_timer_start_once(
                        wifi_reconnect_timer,
                        (uint64_t)WIFI_RECONNECT_DELAY_MS * 1000);
                    if (terr != ESP_OK)
                    {
                        ESP_LOG_WEB(ESP_LOG_WARN, TAG,
                                    "wifi_reconnect_timer start failed: %s, reconnecting now",
                                    esp_err_to_name(terr));
                        esp_wifi_connect();
                    }
                }
                else
                {
                    // Timer not yet created (very early boot). Fall back to
                    // an immediate reconnect without the 5s pause; better
                    // than blocking the event loop.
                    esp_wifi_connect();
                }
                retry_count++;
            }
            else
            {
                ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi intentionally disabled due to active hours - not reconnecting");
            }
        }
    }
    else if (event_base == IP_EVENT)
    {
        if (event_id == IP_EVENT_STA_LOST_IP)
        {
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "STA lost IP, stopping mDNS");
            shutdown_mdns_on_link_loss();
        }
        else if (event_id == IP_EVENT_STA_GOT_IP)
        {
            ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
            snprintf(internal_ip, sizeof(internal_ip), IPSTR, IP2STR(&event->ip_info.ip));
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
            retry_count = 0;
            if (manufacturer_mode) // if in manufacturer mode, use custom device name
            {
                uint8_t mac[6];
                esp_efuse_mac_get_default(mac);
                snprintf(eeprom_hostname, sizeof(eeprom_hostname), "frixos-%02X", mac[5]);
                poh_reset_for_manufacturer_mode();
            }
            wifi_connected = true;
            
            // Set up IP address display on first boot connection
            if (!wifi_first_connect)
            {
                snprintf(boot_ip_address, sizeof(boot_ip_address), "%s", internal_ip);
                show_ip_on_boot = true;
                ip_display_start_time = 0; // Will be set when message is displayed
                ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Will display IP address %s for %d seconds", boot_ip_address, IP_DISPLAY_DURATION_SEC);
            }

            // mdns_init/hostname_set/service_add allocate buffers and bind a
            // socket; defer to wifi_task so the default event loop returns
            // quickly and doesn't queue up other WiFi/IP events.
            if (wifi_task_handle != NULL)
                xTaskNotify(wifi_task_handle, WIFI_NOTIFY_MDNS_INIT, eSetBits);

            // Create and start OTA update timer if not already created
            if (ota_update_timer == NULL)
            {
                esp_timer_create_args_t ota_timer_args = {
                    .callback = &ota_update_timer_callback,
                    .name = "ota_update_timer"};
                ESP_ERROR_CHECK(esp_timer_create(&ota_timer_args, &ota_update_timer));
            }
            else
            {
                esp_timer_stop(ota_update_timer);
            }

            // Start OTA update timer with initial delay
            esp_err_t err = esp_timer_start_once(ota_update_timer, OTA_CHECK_DELAY_MS * 1000);
            if (err != ESP_OK)
            {
                ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Failed to start OTA update timer: %s", esp_err_to_name(err));
            }
            else
            {
                ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "OTA update timer started, first check in %d seconds", OTA_CHECK_DELAY_MS / 1000);
            }

            // Create and start mDNS announcement timer if not already created
            if (mdns_announcement_timer == NULL)
            {
                esp_timer_create_args_t mdns_timer_args = {
                    .callback = &mdns_announcement_timer_callback,
                    .name = "mdns_announcement_timer"};
                ESP_ERROR_CHECK(esp_timer_create(&mdns_timer_args, &mdns_announcement_timer));
            }

            // Start mDNS announcement timer with initial delay of 1 second
            err = esp_timer_start_once(mdns_announcement_timer, 1000 * 1000); // 1 second in microseconds
            if (err != ESP_OK)
            {
                ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Failed to start mDNS announcement timer: %s", esp_err_to_name(err));
            }
            else
            {
                ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "mDNS announcement timer started, first announcement in 1 second");
            }
            
            // If WiFi reconnected and we're within active hours, trigger integrations
            if (is_wifi_active_hours())
            {
                ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi reconnected within active hours - triggering integrations");
                extern void force_integration_update(void);
                force_integration_update();
            }
            wifi_disabled_by_active_hours = false; // Reset flag on successful connection
        }
    }
}

int map_weather_icon(const char *icon)
{
    if (strncmp(icon, "01", 2) == 0)
        return 0;
    if (strncmp(icon, "02", 2) == 0)
        return 1;
    if (strncmp(icon, "03", 2) == 0)
        return 2;
    if (strncmp(icon, "04", 2) == 0)
        return 3;
    if (strncmp(icon, "09", 2) == 0)
        return 4;
    if (strncmp(icon, "10", 2) == 0)
        return 4;
    if (strncmp(icon, "11", 2) == 0)
        return 5;
    if (strncmp(icon, "13", 2) == 0)
        return 6;
    if (strncmp(icon, "50", 2) == 0)
        return 7;
    return -1;
}

// esp_timer callbacks below must do *no* blocking work. They only signal
// wifi_task to do the HTTP/TLS fetch on its own task context (APP_CPU).
void weather_timer_callback(void *arg)
{
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "ESP Weather timer triggered.");
    if (wifi_task_handle != NULL)
        xTaskNotify(wifi_task_handle, WIFI_NOTIFY_WEATHER, eSetBits);
}

void location_timer_callback(void *arg)
{
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "ESP Location timer triggered.");
    if (wifi_task_handle != NULL)
        xTaskNotify(wifi_task_handle, WIFI_NOTIFY_LOCATION, eSetBits);
}

// Heavy fetch logic, run from wifi_task (NOT esp_timer). Reschedules the
// matching timer based on success/failure.
static void wifi_task_do_weather(void)
{
    if (ota_update_in_progress)
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Weather deferred: OTA in progress");
        ESP_ERROR_CHECK(esp_timer_start_once(weather_timer, WEATHER_RETRY_DELAY_MS * 1000));
        return;
    }

    uint32_t low_memory_skips = ssl_low_memory_skip_count();
    bool ok = wifi_get_metno_weather();
    // Skipped for lack of memory, not a real failure: retry soon, without using up a retry.
    bool memory_skip = !ok && ssl_low_memory_skip_count() != low_memory_skips;
    boot_round_done(BOOT_ROUND_WEATHER);

    // we might as well calculate the moon phase too
    // we do it here, with every weather, but also when NTP is synchronized
    moon_icon_index = get_moon_index();
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Moon phase: %d", moon_icon_index);

    if (ok)
    {
        weather_retry_attempts = 0;
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Weather next in %.1f minutes.", (weather_delay_ms / (1000 * 60.0)));
        ESP_ERROR_CHECK(esp_timer_start_once(weather_timer, weather_delay_ms * 1000));
    }
    else if (memory_skip)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Weather skipped (low memory), retry in %.0f seconds.",
                    WEATHER_RETRY_DELAY_MS / 1000.0);
        ESP_ERROR_CHECK(esp_timer_start_once(weather_timer, WEATHER_RETRY_DELAY_MS * 1000));
    }
    else if (weather_retry_attempts < WEATHER_MAX_RETRIES)
    {
        weather_retry_attempts++;
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Weather fetch failed, retry %d/%d in %.0f seconds.",
                    weather_retry_attempts, WEATHER_MAX_RETRIES, WEATHER_RETRY_DELAY_MS / 1000.0);
        ESP_ERROR_CHECK(esp_timer_start_once(weather_timer, WEATHER_RETRY_DELAY_MS * 1000));
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Weather fetch failed after %d retries, resuming regular schedule.",
                    WEATHER_MAX_RETRIES);
        weather_retry_attempts = 0;
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Weather next in %.1f minutes.", (weather_delay_ms / (1000 * 60.0)));
        ESP_ERROR_CHECK(esp_timer_start_once(weather_timer, weather_delay_ms * 1000));
    }
}

static void wifi_task_do_location(void)
{
    if (wifi_get_location()) // If successful
    {
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Location acquired successfully, stopping retries.");

        // Use default NTP servers
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Initializing NTP with default servers");
        sync_time_with_ntp();
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Could not acquire location, next attempt in %.0f seconds.", location_delay_ms / 1000.0);
        // Didn't work this time
        // Increase delay for next attempt (10s, 20s, 30s, ...)
        location_delay_ms += 10000;
        // Restart the timer with the new delay
        ESP_ERROR_CHECK(esp_timer_start_once(location_timer, location_delay_ms * 1000));
    }

    // if this is the first connection, launch the weather timer
    if (wifi_first_connect == false)
    {
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "First connection, launching weather timer");
        wifi_first_connect = true; // first connection done
        // launch the weather timer
        ESP_ERROR_CHECK(esp_timer_start_once(weather_timer, 100 * 1000)); // start in 100ms
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Not first connection, skipping weather timer, but restarting NTP");
        
        // Use default NTP servers
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Initializing NTP with default servers");
        sync_time_with_ntp();
    }
}

void wifi_task(void *pvParameters)
{
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Wifi task (wifi_task) started.");

    wifi_task_handle = xTaskGetCurrentTaskHandle();

    // Start the OTA update thread
    f_ota_start_update_thread();

    // Register event handlers for WiFi events
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, &wifi_event_handler, NULL));

    // Create a one-shot timer for location retrieval
    esp_timer_create_args_t location_timer_args = {
        .callback = &location_timer_callback,
        .name = "location_timer"};
    ESP_ERROR_CHECK(esp_timer_create(&location_timer_args, &location_timer));

    esp_timer_create_args_t weather_timer_args = {
        .callback = &weather_timer_callback,
        .name = "weather_timer"};
    ESP_ERROR_CHECK(esp_timer_create(&weather_timer_args, &weather_timer));

    // Create WiFi Active Hours timer
    esp_timer_create_args_t wifi_active_hours_timer_args = {
        .callback = &wifi_active_hours_timer_callback,
        .name = "wifi_active_hours_timer"};
    ESP_ERROR_CHECK(esp_timer_create(&wifi_active_hours_timer_args, &wifi_active_hours_timer));

    // Create WiFi reconnect timer (used by event handler to defer reconnect
    // without sleeping in the default event loop task on PRO_CPU).
    esp_timer_create_args_t wifi_reconnect_timer_args = {
        .callback = &wifi_reconnect_timer_callback,
        .name = "wifi_reconnect_timer"};
    ESP_ERROR_CHECK(esp_timer_create(&wifi_reconnect_timer_args, &wifi_reconnect_timer));
    
    // Start WiFi Active Hours timer (first check after 10 minutes, then periodic)
    esp_err_t err = esp_timer_start_periodic(wifi_active_hours_timer, WIFI_ACTIVE_HOURS_CHECK_INTERVAL_MS * 1000); // Convert to microseconds
    if (err != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to start WiFi Active Hours timer: %s", esp_err_to_name(err));
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi Active Hours timer started - checking every 10 minutes");
    }

    int location_check_started = 0;

    while (1)
    {
        // only start trying to get location after WiFi is connected
        if (wifi_connected && !location_check_started)
        {
            location_check_started = 1;
            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "New internet connection - initializing location.");
            // Start the location timer (first attempt in 10s)
            ESP_ERROR_CHECK(esp_timer_start_once(location_timer, location_delay_ms * 1000));
        }

        // Wait up to 1s for any background work the esp_timer callbacks asked
        // us to do, so the heavy TLS HTTP fetches happen in this task instead
        // of in the high-priority esp_timer task on PRO_CPU.
        uint32_t notify_bits = 0;
        if (xTaskNotifyWait(0, UINT32_MAX, &notify_bits, pdMS_TO_TICKS(1000)) == pdTRUE)
        {
            if (notify_bits & WIFI_NOTIFY_MDNS_INIT)
                initialize_mdns();
            if (notify_bits & WIFI_NOTIFY_LOCATION)
                wifi_task_do_location();
            if (notify_bits & WIFI_NOTIFY_WEATHER)
                wifi_task_do_weather();
        }
    }
    vTaskDelete(NULL);
}

// Add this new function before http_event_handler
static void process_forecast_chunk(const char *chunk, int len) {
    char value_buffer[64];
    char *remaining = (char *)chunk;
    
    while (remaining && (remaining - chunk) < len) {
        char *temp_str = get_value_from_JSON_string(remaining, "temp_min", value_buffer, sizeof(value_buffer), &remaining);
        if (strcmp(temp_str, "-") != 0) {
            double temp_value = strtod(temp_str, NULL);
            forecast_temp_count++;
            if (temp_value < forecast_low) {
                forecast_low = temp_value;
            }
        }
        
        temp_str = get_value_from_JSON_string(remaining, "temp_max", value_buffer, sizeof(value_buffer), &remaining);
        if (strcmp(temp_str, "-") != 0) {
            double temp_value = strtod(temp_str, NULL);
            forecast_temp_count++;
            if (temp_value > forecast_high) {
                forecast_high = temp_value;
            }
        }
    }
}

// Forward declaration — defined in the met.no section below.
static int metno_process_buffer(char *buf, int buf_used, bool final);

// HTTP_EVENT_ERROR carries the esp-tls error handle. Those lines are ESP_LOGE
// on the HTTP_CLIENT / esp-tls tags, so they reach the serial console and not
// the web log. Copy the codes here, while the handle is still valid.
static void log_http_tls_error(esp_http_client_event_t *evt)
{
    if (evt->data == NULL)
        return;

    int mbedtls_code = 0;
    esp_err_t tls_err = esp_tls_get_and_clear_last_error((esp_tls_error_handle_t)evt->data, &mbedtls_code, NULL);
    int sock_err = 0;
    esp_tls_get_and_clear_error_type((esp_tls_error_handle_t)evt->data, ESP_TLS_ERR_TYPE_SYSTEM, &sock_err);
    if (tls_err == ESP_ERR_INVALID_STATE)
        return;
    if (tls_err == ESP_OK && mbedtls_code == 0 && sock_err == 0)
        return;

    unsigned mbedtls_hex = (unsigned)(mbedtls_code < 0 ? -mbedtls_code : mbedtls_code);
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG,
                "TLS %s (0x%x) mbedtls=-0x%04x errno=%d free=%u largest=%u",
                esp_err_to_name(tls_err), (unsigned)tls_err, mbedtls_hex, sock_err,
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    switch (evt->event_id)
    {
    case HTTP_EVENT_ERROR:
        log_http_tls_error(evt);
        break;
    case HTTP_EVENT_ON_HEADER:
        if (is_metno_request && evt->header_key && evt->header_value &&
            strcasecmp(evt->header_key, "Last-Modified") == 0)
        {
            strlcpy(metno_pending_lm, evt->header_value, sizeof(metno_pending_lm));
        }
        break;
    case HTTP_EVENT_ON_CONNECTED:
    case HTTP_EVENT_REDIRECT:
        // Reset the shared response buffer at the start of every request (and on
        // a redirect, which restarts the response). The buffer persists across
        // calls — it is not released after every request — so without this a new
        // request's data appends *after* the previous response and parsers read
        // the stale leading bytes. That is why a city search returned the
        // previous city's timezone (cJSON_Parse picked up the old JSON object).
        response_len = 0;
        if (wifi_http_buffer != NULL)
            wifi_http_buffer[0] = '\0';
        break;
    case HTTP_EVENT_DISCONNECTED:
    case HTTP_EVENT_HEADERS_SENT:
    case HTTP_EVENT_ON_HEADERS_COMPLETE:
    case HTTP_EVENT_ON_STATUS_CODE:
        break;

    case HTTP_EVENT_ON_DATA:
        if (is_forecast_request) {
            // Process forecast data incrementally
            process_forecast_chunk(evt->data, evt->data_len);
        } else {
            // Get a shared buffer if we don't have one
            if (wifi_http_buffer == NULL)
            {
                wifi_http_buffer = get_shared_buffer(HTTP_BUFFER_SIZE, "HTTP_RESPONSE");
                if (wifi_http_buffer == NULL)
                {
                    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to get shared buffer for HTTP response");
                    return ESP_FAIL;
                }
                response_len = 0;
            }

            int incoming = evt->data_len;
            const char *src = (const char *)evt->data;

            if (is_metno_request)
            {
                // Streaming met.no: consume the incoming chunk in pieces, draining
                // the buffer whenever it is too full to accept more bytes.
                while (incoming > 0)
                {
                    int slack = (HTTP_BUFFER_SIZE - 1) - response_len;
                    if (slack <= 0)
                    {
                        // Buffer full. Process every complete entry and shift
                        // the partial trailing entry to offset 0.
                        int kept = metno_process_buffer(wifi_http_buffer, response_len, false);
                        if (kept <= 0 || kept >= response_len)
                        {
                            // No marker found in 4 KB → entry too big. Drop and resync.
                            ESP_LOG_WEB(ESP_LOG_ERROR, TAG,
                                        "Met.no entry > %d bytes, dropping buffer", HTTP_BUFFER_SIZE);
                            response_len = 0;
                        }
                        else
                        {
                            int tail = response_len - kept;
                            memmove(wifi_http_buffer, wifi_http_buffer + kept, tail);
                            response_len = tail;
                            wifi_http_buffer[response_len] = '\0';
                        }
                        slack = (HTTP_BUFFER_SIZE - 1) - response_len;
                        if (slack <= 0) { response_len = 0; slack = HTTP_BUFFER_SIZE - 1; }
                    }
                    int take = (incoming < slack) ? incoming : slack;
                    memcpy(wifi_http_buffer + response_len, src, take);
                    response_len += take;
                    wifi_http_buffer[response_len] = '\0';
                    src += take;
                    incoming -= take;
                }
            }
            else if ((response_len + incoming) < HTTP_BUFFER_SIZE)
            {
                memcpy(wifi_http_buffer + response_len, src, incoming);
                response_len += incoming;
                wifi_http_buffer[response_len] = '\0';
            }
            else
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Response buffer overflow!");
                response_len = 0;
            }
        }
        break;
    case HTTP_EVENT_ON_FINISH:
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "HTTP Event: FINISH");
        break;
    default:
        break;
    }
    return ESP_OK;
}

/**
 * Validate latitude/longitude string
 * Returns true if the string is a valid numeric coordinate within valid range
 */
bool validate_coordinate(const char *coord_str, bool is_latitude)
{
    if (coord_str == NULL || strlen(coord_str) == 0)
    {
        return false;
    }

    // Check if string contains only valid characters: digits, decimal point, and optional minus sign
    for (int i = 0; coord_str[i] != '\0'; i++)
    {
        char c = coord_str[i];
        if (!((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+'))
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid coordinate contains non-numeric character: '%c' in '%s'", c, coord_str);
            return false;
        }
    }

    // Try to parse as double
    char *endptr;
    double value = strtod(coord_str, &endptr);
    
    // Check if entire string was consumed (valid number)
    if (*endptr != '\0')
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid coordinate format: '%s' (unparsed: '%s')", coord_str, endptr);
        return false;
    }

    // Check range
    if (is_latitude)
    {
        if (value < -90.0 || value > 90.0)
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Latitude out of range: %.7f (must be -90 to 90)", value);
            return false;
        }
    }
    else
    {
        if (value < -180.0 || value > 180.0)
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Longitude out of range: %.7f (must be -180 to 180)", value);
            return false;
        }
    }

    return true;
}

/**
 * Validate POSIX TZ string before passing to setenv/tzset/localtime.
 * Invalid strings (e.g. "GMT +2" with space) can crash newlib on ESP-IDF.
 * POSIX format: std offset[dst...] - no spaces, std 3+ chars, offset [+-]hh[:mm[:ss]]
 * Returns true if string is safe to use.
 */
bool validate_timezone(const char *tz_str)
{
    if (tz_str == NULL)
        return false;
    /* Empty is valid - caller will use UTC fallback */
    if (tz_str[0] == '\0')
        return true;

    for (size_t i = 0; tz_str[i] != '\0'; i++)
    {
        char c = tz_str[i];
        /* Reject spaces - main cause of tzset/localtime crashes */
        if (c == ' ' || c == '\t')
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid timezone: spaces not allowed in POSIX TZ (e.g. use GMT+2 not GMT +2)");
            return false;
        }
        /* Reject control chars */
        if ((unsigned char)c < 0x20)
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid timezone: control character 0x%02x", (unsigned char)c);
            return false;
        }
        /* Valid POSIX TZ chars: letters, digits, + - : , . / < > */
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '+' || c == '-' || c == ':' || c == ',' || c == '.' || c == '/' || c == '<' || c == '>'))
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid timezone: illegal character '%c' (0x%02x)", c, (unsigned char)c);
            return false;
        }
    }
    return true;
}

// Timezone table files. timezone.txt is the pristine, read-only IANA->POSIX
// table shipped in SPIFFS and tracked by the OTA manifest; the firmware must
// NEVER write to it, or its hash diverges from the signed manifest and every
// OTA reconcile needlessly re-downloads it (and an interrupted rewrite can
// leave it truncated, so local lookups start missing entries that are actually
// present). Zones learned at runtime from the update server are appended to a
// SEPARATE file that is not in the manifest, so both survive OTA independently.
#define TZ_TABLE_PATH "/spiffs/timezone.txt"
#define TZ_LEARNED_PATH "/spiffs/timezone_learned.txt"

// Scan one "location;posix_tz" table for `needle` (spaces already normalised to
// underscores). Returns 1 = found (copied into out), 0 = scanned but absent,
// -1 = could not open (missing file / IO error) — kept distinct from "absent"
// so callers don't mistake an unreadable table for "not in the table" and hit
// the update server for a zone that is in fact present.
static int scan_tz_file(const char *path, const char *needle, char *out, size_t out_len)
{
    FILE *file = fopen(path, "r");
    if (!file)
        return -1;
    char line[192];
    while (fgets(line, sizeof(line), file))
    {
        strtok(line, "\r\n");
        str_replace_char(line, ' ', '_');
        char *loc_part = strtok(line, ";");
        char *tz_part = strtok(NULL, ";");
        if (loc_part && tz_part && strcasecmp(loc_part, needle) == 0)
        {
            strncpy(out, tz_part, out_len - 1);
            out[out_len - 1] = '\0';
            fclose(file);
            return 1;
        }
    }
    fclose(file);
    return 0;
}

// Resolve `needle` (normalised) against the pristine table then the learned
// table. Sets *table_readable to true when the pristine table could be opened,
// so the caller may escalate a genuine miss to the update server; false means
// SPIFFS/the table could not be read (an infrastructure error) and the caller
// must NOT query the server — that would only log a bogus placeholder for a
// zone that is very likely present locally.
static bool lookup_local_timezone(const char *needle, char *out, size_t out_len,
                                  bool *table_readable)
{
    int r = scan_tz_file(TZ_TABLE_PATH, needle, out, out_len);
    if (r == 1)
    {
        if (table_readable)
            *table_readable = true;
        return true;
    }
    // The learned file is optional; -1 (does not exist) is normal, not an error.
    if (scan_tz_file(TZ_LEARNED_PATH, needle, out, out_len) == 1)
    {
        if (table_readable)
            *table_readable = true;
        return true;
    }
    if (table_readable)
        *table_readable = (r == 0); // pristine table was actually read
    return false;
}

// Append a server-learned zone to the runtime table only (never the pristine,
// manifest-tracked table). `loc` must already be normalised (spaces->'_').
static void save_learned_timezone(const char *loc, const char *tz)
{
    FILE *file = fopen(TZ_LEARNED_PATH, "a");
    if (file)
    {
        fprintf(file, "%s;%s\n", loc, tz);
        fclose(file);
    }
    else
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Could not open %s to save learned timezone", TZ_LEARNED_PATH);
}

bool wifi_lookup_posix_timezone(const char *iana_location, char *out, size_t out_len)
{
    if (!iana_location || !out || out_len == 0)
        return false;

    out[0] = '\0';

    char normalized[64];
    strncpy(normalized, iana_location, sizeof(normalized) - 1);
    normalized[sizeof(normalized) - 1] = '\0';
    str_replace_char(normalized, ' ', '_');

    bool table_readable = false;
    if (lookup_local_timezone(normalized, out, out_len, &table_readable))
        return validate_timezone(out);

    if (!table_readable)
    {
        // Couldn't read the pristine table (SPIFFS not mounted / file missing).
        // Don't ask the server for a zone that is almost certainly present in
        // the table we failed to open.
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG,
                    "Timezone table %s unreadable; skipping server lookup for '%s'",
                    TZ_TABLE_PATH, iana_location);
        return false;
    }

    char url[128];
    char escaped_location[64];
    url_encode_string(iana_location, escaped_location);
    snprintf(url, sizeof(url), "%s/timezone?location=%s", UPDATE_SERVER_BASE, escaped_location);

    esp_http_client_config_t config = {
        .url = url,
        .event_handler = http_event_handler,
        .timeout_ms = 5000,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL)
        return false;

    esp_err_t err = esp_http_client_perform(client);
    bool found = false;
    if (err == ESP_OK && wifi_http_buffer != NULL)
    {
        char *nl = strchr(wifi_http_buffer, '\n');
        if (nl)
            *nl = '\0';
        // validate_timezone() accepts "" (UTC fallback), so guard non-empty too
        // or we'd save a useless empty learned entry from a 200-with-empty-body.
        if (wifi_http_buffer[0] != '\0' && validate_timezone(wifi_http_buffer))
        {
            strncpy(out, wifi_http_buffer, out_len - 1);
            out[out_len - 1] = '\0';
            found = true;
            save_learned_timezone(normalized, out);
        }
    }
    esp_http_client_cleanup(client);
    return found;
}

bool wifi_lookup_iana_from_coords(double lat, double lon, char *out, size_t out_len)
{
    if (!out || out_len == 0)
        return false;

    out[0] = '\0';

    char url[192];
    snprintf(url, sizeof(url),
             "https://timeapi.io/api/TimeZone/coordinate?latitude=%.7f&longitude=%.7f",
             lat, lon);

    esp_http_client_config_t config = {
        .url = url,
        .event_handler = http_event_handler,
        .timeout_ms = 8000,
        .crt_bundle_attach = custom_crt_bundle_attach, // TLS: timeapi.io is HTTPS
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
    };

    if (!acquire_ssl_semaphore("wifi_lookup_iana_from_coords"))
        return false;

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL)
    {
        release_ssl_semaphore();
        return false;
    }

    esp_err_t err = esp_http_client_perform(client);
    bool found = false;
    if (err == ESP_OK && wifi_http_buffer != NULL)
    {
        cJSON *json = cJSON_Parse(wifi_http_buffer);
        if (json)
        {
            cJSON *tz = cJSON_GetObjectItem(json, "timeZone");
            if (cJSON_IsString(tz) && tz->valuestring[0] != '\0')
            {
                strncpy(out, tz->valuestring, out_len - 1);
                out[out_len - 1] = '\0';
                found = true;
            }
            cJSON_Delete(json);
        }
    }
    esp_http_client_cleanup(client);
    release_ssl_semaphore();
    return found;
}

/**
 * On-demand IP geolocation (the same ip-api.com lookup the device performs at
 * startup), exposed for the web UI's "Locate me" button. Read-only: it does NOT
 * touch the my_lat/my_lon/my_timezone globals — it just returns the approximate
 * location of the device's egress IP. Any out pointer may be NULL.
 */
bool wifi_ip_geolocate(char *lat_out, size_t lat_len, char *lon_out, size_t lon_len,
                       char *city_out, size_t city_len, char *iana_out, size_t iana_len)
{
    if (lat_out && lat_len) lat_out[0] = '\0';
    if (lon_out && lon_len) lon_out[0] = '\0';
    if (city_out && city_len) city_out[0] = '\0';
    if (iana_out && iana_len) iana_out[0] = '\0';

    esp_http_client_config_t config = {
        .url = "http://ip-api.com/json/?fields=country,city,lat,lon,timezone,query",
        .event_handler = http_event_handler,
        .timeout_ms = 5000,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL)
        return false;

    esp_err_t err = esp_http_client_perform(client);
    bool ok = false;
    if (err == ESP_OK && esp_http_client_get_status_code(client) == 200 && wifi_http_buffer != NULL)
    {
        cJSON *json = cJSON_Parse(wifi_http_buffer);
        if (json)
        {
            cJSON *lat = cJSON_GetObjectItem(json, "lat");
            cJSON *lon = cJSON_GetObjectItem(json, "lon");
            cJSON *city = cJSON_GetObjectItem(json, "city");
            cJSON *tz = cJSON_GetObjectItem(json, "timezone");
            if (cJSON_IsNumber(lat) && cJSON_IsNumber(lon))
            {
                char buf[32];
                snprintf(buf, sizeof(buf), "%2.7lf", lat->valuedouble);
                bool lat_ok = validate_coordinate(buf, true);
                if (lat_ok && lat_out && lat_len) { strncpy(lat_out, buf, lat_len - 1); lat_out[lat_len - 1] = '\0'; }
                snprintf(buf, sizeof(buf), "%2.7lf", lon->valuedouble);
                bool lon_ok = validate_coordinate(buf, false);
                if (lon_ok && lon_out && lon_len) { strncpy(lon_out, buf, lon_len - 1); lon_out[lon_len - 1] = '\0'; }
                ok = lat_ok && lon_ok;
            }
            if (cJSON_IsString(city) && city_out && city_len) { strncpy(city_out, city->valuestring, city_len - 1); city_out[city_len - 1] = '\0'; }
            if (cJSON_IsString(tz) && iana_out && iana_len) { strncpy(iana_out, tz->valuestring, iana_len - 1); iana_out[iana_len - 1] = '\0'; }
            cJSON_Delete(json);
        }
    }
    esp_http_client_cleanup(client);
    return ok;
}

/**
 * Fetch Weather Data from OpenWeatherMap (legacy, kept for reference / fallback).
 * No longer wired into the weather timer — wifi_get_metno_weather() is used instead.
 */
bool wifi_get_openweather(void)
{
    bool result = false;
    char weather_url[512];

    // Validate coordinates before constructing URL
    if (!validate_coordinate(my_lat, true))
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Invalid latitude value: '%s'. Skipping weather fetch.", my_lat);
        return false;
    }

    if (!validate_coordinate(my_lon, false))
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Invalid longitude value: '%s'. Skipping weather fetch.", my_lon);
        return false;
    }

    // Get current weather
    snprintf(weather_url, sizeof(weather_url),
             "http://api.openweathermap.org/data/2.5/weather?lat=%s&lon=%s&appid=%s&units=metric",
             my_lat, my_lon, WEATHER_API_KEY);

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Fetching Weather from %.10s...", weather_url);

    esp_http_client_config_t config = {
        .url = weather_url,
        .event_handler = http_event_handler,
        .timeout_ms = 5000,
        .buffer_size = 2048,
        .buffer_size_tx = 512,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    esp_err_t err = esp_http_client_perform(client);

    if (err == ESP_OK)
    {
        int status_code = esp_http_client_get_status_code(client);
        if (status_code == 200 && wifi_http_buffer != NULL)
        {
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Weather data received successfully");

            char value_buffer[64];

            // Get weather icon from the first weather array item
            get_value_from_JSON_string(wifi_http_buffer, "icon", icon_today, sizeof(icon_today), NULL);
            if (strcmp(icon_today, "-") != 0)
                weather_icon_index = map_weather_icon(icon_today);

            // Get main weather data
            char *temp = get_value_from_JSON_string(wifi_http_buffer, "temp", value_buffer, sizeof(value_buffer), NULL);
            if (strcmp(temp, "-") != 0)
                weather_temp = strtod(temp, NULL);

            char *humidity = get_value_from_JSON_string(wifi_http_buffer, "humidity", value_buffer, sizeof(value_buffer), NULL);
            if (strcmp(humidity, "-") != 0)
                weather_humidity = strtod(humidity, NULL);

            // Get sunrise/sunset from sys
            char *sunrise_str = get_value_from_JSON_string(wifi_http_buffer, "sunrise", value_buffer, sizeof(value_buffer), NULL);
            if (strcmp(sunrise_str, "-") != 0)
                sunrise = (time_t)strtoll(sunrise_str, NULL, 10);

            char *sunset_str = get_value_from_JSON_string(wifi_http_buffer, "sunset", value_buffer, sizeof(value_buffer), NULL);
            if (strcmp(sunset_str, "-") != 0)
                sunset = (time_t)strtoll(sunset_str, NULL, 10);

            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Weather data: Icon %s (index %d), Temp: %.1f°C, Humidity: %.1f%%",
                        icon_today, weather_icon_index, weather_temp, weather_humidity);
            time(&last_weather_update);
            weather_valid = true;
            weather_has_updated = true;
            result = true;
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HTTP request failed, Status Code: %d", status_code);
        }
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HTTP request error: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);

    // Get forecast
    snprintf(weather_url, sizeof(weather_url),
             "http://api.openweathermap.org/data/2.5/forecast?lat=%s&lon=%s&appid=%s&units=metric&cnt=8",
             my_lat, my_lon, WEATHER_API_KEY);

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Fetching Forecast from: %.10s...", weather_url);

    // Reset forecast tracking variables
    is_forecast_request = true;
    forecast_high = -100.0;
    forecast_low = 100.0;
    forecast_temp_count = 0;

    config.buffer_size = 2048;
    config.buffer_size_tx = 512;
    client = esp_http_client_init(&config);
    err = esp_http_client_perform(client);

    if (err == ESP_OK)
    {
        int status_code = esp_http_client_get_status_code(client);
        if (status_code == 200)
        {
            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Forecast data processed successfully");
            weather_high = forecast_high;
            weather_low = forecast_low;
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Found %d temperature readings, High: %.1f°C, Low: %.1f°C", 
                forecast_temp_count, weather_high, weather_low);
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HTTP request failed for Forecast, Status Code: %d", status_code);
        }
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HTTP request error for Forecast: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    is_forecast_request = false;

    // Clean up the buffer after both requests are done
    if (wifi_http_buffer != NULL)
    {
        release_shared_buffer(wifi_http_buffer);
        wifi_http_buffer = NULL;
    }
    response_len = 0;

    return result;
}

// =====================================================================
// Met.no Locationforecast 2.0 + Sunrise 3.0 integration
// =====================================================================
// No API key. Mandatory unique User-Agent (WEATHER_USER_AGENT). HTTPS only;
// TLS verification is skipped via custom_crt_bundle_attach (same as Dexcom/
// Freestyle/Nightscout). Conditional GET via Last-Modified is honored: a 304
// keeps the previously parsed values valid.
//
// The "complete" payload is far larger than the 4 KB shared buffer, so we
// stream-parse: bytes are appended to wifi_http_buffer; whenever it would
// overflow we run metno_process_buffer() which finds every fully-contained
// timeseries entry (each starts with {"time":"...) and processes it via
// process_one_metno_entry(), then shifts the partial trailing entry back to
// offset 0. Each entry fits in 4 KB; we never hold the full document.
// All streaming state (entry index, day high/low buckets, Last-Modified) lives
// in static globals declared near the top of this file alongside the existing
// is_forecast_request flag.

// Compute UTC time_t from individual UTC date/time components without relying
// on timegm() (not exposed by ESP-IDF newlib).
static time_t metno_make_utc_time(int year, int mon, int mday, int hh, int mm, int ss)
{
    static const int dim[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    long days = 0;
    for (int y = 1970; y < year; y++)
    {
        bool leap = (y % 4 == 0) && ((y % 100 != 0) || (y % 400 == 0));
        days += leap ? 366 : 365;
    }
    for (int m = 1; m < mon; m++)
    {
        days += dim[m - 1];
        if (m == 2)
        {
            bool leap = (year % 4 == 0) && ((year % 100 != 0) || (year % 400 == 0));
            if (leap) days += 1;
        }
    }
    days += mday - 1;
    return (time_t)((long long)days * 86400LL + (long long)hh * 3600 + (long long)mm * 60 + ss);
}

// Parse an ISO-8601 timestamp. Accepts "...Z" and "...±HH:MM" forms, with or
// without seconds. Returns 0 on parse failure.
static time_t metno_parse_iso8601(const char *s)
{
    if (!s || !*s) return 0;
    int year, mon, mday, hh, mm, ss = 0;
    char tz_sign = 0;
    int  off_h = 0, off_m = 0;

    // Pattern 1: with seconds, "Z"
    if (sscanf(s, "%d-%d-%dT%d:%d:%dZ", &year, &mon, &mday, &hh, &mm, &ss) == 6)
        return metno_make_utc_time(year, mon, mday, hh, mm, ss);
    // Pattern 2: with seconds and offset
    if (sscanf(s, "%d-%d-%dT%d:%d:%d%c%d:%d",
               &year, &mon, &mday, &hh, &mm, &ss, &tz_sign, &off_h, &off_m) == 9 &&
        (tz_sign == '+' || tz_sign == '-'))
    {
        time_t utc_naive = metno_make_utc_time(year, mon, mday, hh, mm, ss);
        long off = (long)off_h * 3600 + (long)off_m * 60;
        return (tz_sign == '+') ? (utc_naive - off) : (utc_naive + off);
    }
    // Pattern 3: no seconds, "Z"
    if (sscanf(s, "%d-%d-%dT%d:%dZ", &year, &mon, &mday, &hh, &mm) == 5)
        return metno_make_utc_time(year, mon, mday, hh, mm, 0);
    // Pattern 4: no seconds, with offset
    if (sscanf(s, "%d-%d-%dT%d:%d%c%d:%d",
               &year, &mon, &mday, &hh, &mm, &tz_sign, &off_h, &off_m) == 8 &&
        (tz_sign == '+' || tz_sign == '-'))
    {
        time_t utc_naive = metno_make_utc_time(year, mon, mday, hh, mm, 0);
        long off = (long)off_h * 3600 + (long)off_m * 60;
        return (tz_sign == '+') ? (utc_naive - off) : (utc_naive + off);
    }
    return 0;
}

// Diagnostic logging knob for the met.no calls only. Bumps the ESP log level
// for mbedTLS, esp-tls, and the HTTP transport to VERBOSE just for the
// duration of one perform(), then restores prior levels. We rely on
// CONFIG_MBEDTLS_DEBUG=y / CONFIG_MBEDTLS_DEBUG_LEVEL=4 being set in
// sdkconfig.ssl so the debug-emitting code is actually compiled in;
// otherwise these calls are harmless no-ops.
typedef struct {
    esp_log_level_t mbedtls;
    esp_log_level_t esp_tls;
    esp_log_level_t esp_tls_mbedtls;
    esp_log_level_t transport_base;
    esp_log_level_t http_client;
    esp_log_level_t transport_ssl;
} metno_log_saved_t;

static void metno_logs_verbose(metno_log_saved_t *s)
{
    s->mbedtls         = esp_log_level_get("mbedtls");
    s->esp_tls         = esp_log_level_get("esp-tls");
    s->esp_tls_mbedtls = esp_log_level_get("esp-tls-mbedtls");
    s->transport_base  = esp_log_level_get("transport_base");
    s->http_client     = esp_log_level_get("HTTP_CLIENT");
    s->transport_ssl   = esp_log_level_get("transport_ssl");
    esp_log_level_set("mbedtls",         ESP_LOG_VERBOSE);
    esp_log_level_set("esp-tls",         ESP_LOG_VERBOSE);
    esp_log_level_set("esp-tls-mbedtls", ESP_LOG_VERBOSE);
    esp_log_level_set("transport_base",  ESP_LOG_VERBOSE);
    esp_log_level_set("HTTP_CLIENT",     ESP_LOG_VERBOSE);
    esp_log_level_set("transport_ssl",   ESP_LOG_VERBOSE);
}

static void metno_logs_restore(const metno_log_saved_t *s)
{
    esp_log_level_set("mbedtls",         s->mbedtls);
    esp_log_level_set("esp-tls",         s->esp_tls);
    esp_log_level_set("esp-tls-mbedtls", s->esp_tls_mbedtls);
    esp_log_level_set("transport_base",  s->transport_base);
    esp_log_level_set("HTTP_CLIENT",     s->http_client);
    esp_log_level_set("transport_ssl",   s->transport_ssl);
}

// Map a met.no symbol_code (e.g. "partlycloudy_day", "lightrainshowers_night",
// "heavysnowandthunder") to the existing 0-7 icon-sprite index used by
// f-display.c. Order matters: thunder dominates snow/sleet which dominates
// rain, so the most specific weather appears.
int map_metno_symbol(const char *symbol)
{
    if (!symbol || !*symbol) return -1;
    if (strstr(symbol, "thunder") != NULL) return 5;
    if (strstr(symbol, "snow") != NULL || strstr(symbol, "sleet") != NULL) return 6;    
    if (strstr(symbol, "rain") != NULL) return 4; // rainshowers day also included
    if (strncmp(symbol, "fog", 3) == 0) return 7;
    if (strncmp(symbol, "cloudy", 6) == 0) return 3;
    if (strncmp(symbol, "partlycloudy", 12) == 0) return 2;
    if (strncmp(symbol, "fair", 4) == 0) return 1;
    if (strncmp(symbol, "clearsky", 8) == 0) return 0;
    return -1;
}

// Bucket a parsed timeseries time_t into one of three day slots: 0=today,
// 1=tomorrow, 2=day-after, all in local time. Returns -1 if outside that
// window (so we ignore later forecast entries when computing day high/low).
static int metno_day_bucket(time_t et)
{
    if (et <= 0) return -1;
    struct tm el;
    localtime_r(&et, &el);
    if (el.tm_year == metno_today_year && el.tm_yday == metno_today_yday) return 0;
    if (el.tm_year == metno_today_year && el.tm_yday == metno_today_yday + 1) return 1;
    if (el.tm_year == metno_today_year && el.tm_yday == metno_today_yday + 2) return 2;
    // Year-end wrap-around
    if (el.tm_year == metno_today_year + 1 && metno_today_yday >= 364 && el.tm_yday == 0) return 1;
    if (el.tm_year == metno_today_year + 1 && metno_today_yday >= 363 && el.tm_yday <= 1) return 2;
    return -1;
}

// Extract the current-conditions symbol_code from a met.no timeseries entry.
// met.no serialises the forecast sub-blocks in ALPHABETICAL key order, so an
// entry reads: instant, next_12_hours, next_1_hours, next_6_hours. A blind
// search for the first "symbol_code" therefore returns the 12-hour outlook, not
// the near-term conditions - which shows a rain icon on a clear morning when
// rain is forecast later that day (Athens, 2026-07-09: next_12_hours was
// rainshowers_day while next_1_hours was clearsky_day). Pick the shortest
// available horizon explicitly, scoping the search to that block.
static void metno_get_symbol(const char *entry, char *out, size_t out_len)
{
    static const char *blocks[] = {"\"next_1_hours\"", "\"next_6_hours\"", "\"next_12_hours\""};
    for (size_t i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++)
    {
        const char *b = strstr(entry, blocks[i]);
        if (b)
        {
            get_value_from_JSON_string(b, "symbol_code", out, out_len, NULL);
            if (strcmp(out, "-") != 0)
                return;
        }
    }
    strlcpy(out, "-", out_len);
}

// Apply current-conditions fields from a single met.no timeseries entry.
static void metno_apply_entry_weather(const char *entry, const char *time_str)
{
    char val[64];

    if (time_str[0] && strcmp(time_str, "-") != 0)
        strlcpy(metno_measurement_time, time_str, sizeof(metno_measurement_time));

    get_value_from_JSON_string(entry, "air_temperature", val, sizeof(val), NULL);
    if (strcmp(val, "-") != 0) weather_temp = strtod(val, NULL);

    get_value_from_JSON_string(entry, "relative_humidity", val, sizeof(val), NULL);
    if (strcmp(val, "-") != 0) weather_humidity = strtod(val, NULL);

    get_value_from_JSON_string(entry, "wind_speed", val, sizeof(val), NULL);
    if (strcmp(val, "-") != 0) weather_wind_speed_mps = strtod(val, NULL);

    get_value_from_JSON_string(entry, "wind_speed_of_gust", val, sizeof(val), NULL);
    weather_gust_mps = (strcmp(val, "-") != 0) ? strtod(val, NULL) : -1.0; // met.no has gusts only for the Nordics

    get_value_from_JSON_string(entry, "wind_from_direction", val, sizeof(val), NULL);
    if (strcmp(val, "-") != 0)
    {
        int d = (int)(strtod(val, NULL) + 0.5);
        d %= 360;
        if (d < 0) d += 360;
        weather_wind_dir_deg = d;
    }

    get_value_from_JSON_string(entry, "air_pressure_at_sea_level", val, sizeof(val), NULL);
    if (strcmp(val, "-") != 0)
    {
        double new_p = strtod(val, NULL);
        if (weather_pressure_prev_hpa > 0.0)
        {
            double diff = new_p - weather_pressure_prev_hpa;
            if      (diff >  0.5) weather_pressure_trend =  1;
            else if (diff < -0.5) weather_pressure_trend = -1;
            else                  weather_pressure_trend =  0;
        }
        weather_pressure_prev_hpa = (weather_pressure_hpa > 0.0) ? weather_pressure_hpa : new_p;
        weather_pressure_hpa = new_p;
    }

    metno_get_symbol(entry, val, sizeof(val));
    if (strcmp(val, "-") != 0)
    {
        int sidx = map_metno_symbol(val);
        if (sidx >= 0)
        {
            weather_icon_index = sidx;
            strlcpy(icon_today, val, sizeof(icon_today));
        }
    }

    get_value_from_JSON_string(entry, "precipitation_amount", val, sizeof(val), NULL);
    weather_precip_mm = (strcmp(val, "-") != 0) ? strtod(val, NULL) : 0.0;

    get_value_from_JSON_string(entry, "probability_of_precipitation", val, sizeof(val), NULL);
    weather_precip_prob = (strcmp(val, "-") != 0) ? strtod(val, NULL) : 0.0;

    // met.no Locationforecast uses ultraviolet_index_clear_sky in instant.details.
    // Keep _max as a compatibility fallback for older payload variants.
    get_value_from_JSON_string(entry, "ultraviolet_index_clear_sky", val, sizeof(val), NULL);
    if (strcmp(val, "-") == 0)
        get_value_from_JSON_string(entry, "ultraviolet_index_clear_sky_max", val, sizeof(val), NULL);
    weather_uv = (strcmp(val, "-") != 0) ? strtod(val, NULL) : 0.0;
}

// Pull a fresh value out of a single met.no timeseries entry's text. The
// JSON parser uses strstr("\"key\""), so a partial-name key like "wind_speed"
// will not match "wind_speed_of_gust" — substrings are guarded by the quotes.
static void process_one_metno_entry(const char *entry, int idx)
{
    char val[64];
    char time_str[64];

    (void)idx;

    // time → day bucket (used for high/low across today + 2 days)
    get_value_from_JSON_string(entry, "time", time_str, sizeof(time_str), NULL);
    time_t et = (time_str[0] && strcmp(time_str, "-") != 0) ? metno_parse_iso8601(time_str) : 0;
    int day = metno_day_bucket(et);

    // air_temperature → bucket high/low for today + next 2 days
    get_value_from_JSON_string(entry, "air_temperature", val, sizeof(val), NULL);
    if (strcmp(val, "-") != 0)
    {
        double t = strtod(val, NULL);
        if (day >= 0)
        {
            if (t > metno_day_hi[day]) metno_day_hi[day] = t;
            if (t < metno_day_lo[day]) metno_day_lo[day] = t;
        }
    }

    // Current conditions come from the entry whose time is closest to now.
    if (et > 0)
    {
        time_t diff = (et >= metno_ref_time) ? (et - metno_ref_time) : (metno_ref_time - et);
        if (!metno_have_closest || diff < metno_closest_diff)
        {
            metno_have_closest = true;
            metno_closest_diff = diff;
            metno_apply_entry_weather(entry, time_str);
        }
    }
}

// Drain wifi_http_buffer up to the last fully-contained timeseries entry.
// Returns the offset of the partial trailing entry (its starting marker)
// which the caller must keep for the next chunk. If `final` is true, the
// trailing entry is treated as complete (last entry of the response).
// Returns buf_used if the whole buffer was consumed.
static int metno_process_buffer(char *buf, int buf_used, bool final)
{
    static const char marker[] = "{\"time\":\"";
    static const int  marker_len = 9;

    if (buf_used <= 0) return buf_used;
    buf[buf_used] = '\0';  // strstr needs a NUL; caller leaves one byte slack

    int pos = 0;
    while (pos < buf_used)
    {
        char *m = strstr(buf + pos, marker);
        if (!m) return buf_used;            // no markers anywhere → keep nothing? actually drop everything before
        int m_off = m - buf;
        char *next = strstr(m + marker_len, marker);
        int entry_end;
        if (next)
        {
            entry_end = (int)(next - buf);
        }
        else if (final)
        {
            entry_end = buf_used;
        }
        else
        {
            // No further marker — this entry is still being received.
            return m_off;
        }
        char saved = buf[entry_end];
        buf[entry_end] = '\0';
        process_one_metno_entry(buf + m_off, metno_entry_idx);
        buf[entry_end] = saved;
        metno_entry_idx++;
        pos = entry_end;
    }
    return buf_used;
}

/**
 * Fetch sunrise/sunset for the device coordinates from
 * api.met.no/weatherapi/sunrise/3.0/sun. The response is tiny (~250 bytes)
 * so it fits comfortably in the shared 4 KB wifi_http_buffer with no
 * streaming. Stores results in `sunrise`/`sunset` as Unix UTC time_t
 * (display layer uses localtime_r). Called at startup and once per local
 * calendar day from wifi_get_metno_weather().
 */
bool wifi_get_metno_sunrise(void)
{
    if (!validate_coordinate(my_lat, true) || !validate_coordinate(my_lon, false))
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Sunrise: invalid coordinates, skipping");
        return false;
    }

    time_t now = 0;
    time(&now);
    struct tm now_local;
    localtime_r(&now, &now_local);

    // YYYY-MM-DD + NUL
    char date_str[11];
    if (strftime(date_str, sizeof(date_str), "%Y-%m-%d", &now_local) == 0)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Sunrise: failed to format local date");
        return false;
    }

    // Send a stable precision to met.no regardless of stored coordinate text.
    char lat_4[16], lon_4[16];
    snprintf(lat_4, sizeof(lat_4), "%.4f", strtod(my_lat, NULL));
    snprintf(lon_4, sizeof(lon_4), "%.4f", strtod(my_lon, NULL));

    char url[256];
    snprintf(url, sizeof(url),
             "https://api.met.no/weatherapi/sunrise/3.0/sun?lat=%s&lon=%s&date=%s",
             lat_4, lon_4, date_str);

    // Buffered (non-streaming) — uses the regular branch of http_event_handler
    // which fills wifi_http_buffer up to HTTP_BUFFER_SIZE.
    is_metno_request = false;
    is_forecast_request = false;
    if (wifi_http_buffer != NULL)
    {
        release_shared_buffer(wifi_http_buffer);
        wifi_http_buffer = NULL;
    }
    response_len = 0;

    // Serialize TLS connections with the rest of the integrations so the
    // mbedTLS record buffers (~4 KB in + ~4 KB out) are never duplicated.
    if (!acquire_ssl_semaphore("wifi_get_metno_sunrise"))
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Sunrise: SSL lock failed");
        return false;
    }

    // Heap check after the lock (see wifi_get_metno_weather) so a concurrent
    // integration TLS doesn't make us skip a fetch we'd otherwise have room for.
    size_t free_heap = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    if (free_heap < 20000)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Sunrise: low heap %d after lock, skipping", free_heap);
        release_ssl_semaphore();
        return false;
    }

    esp_http_client_config_t config = {
        .url = url,
        .event_handler = http_event_handler,
        .timeout_ms = 8000,
        .crt_bundle_attach = custom_crt_bundle_attach,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .tls_version = ESP_TLS_VER_TLS_1_2,
        .user_agent = WEATHER_USER_AGENT,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    esp_http_client_set_header(client, "Accept", "application/json");
    esp_http_client_set_header(client, "Connection", "close");

    metno_log_saved_t saved_logs;
    metno_logs_verbose(&saved_logs);

    bool ok = false;
    esp_err_t err = esp_http_client_perform(client);
    int status = (err == ESP_OK) ? esp_http_client_get_status_code(client) : -1;

    metno_logs_restore(&saved_logs);
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Sunrise HTTP %d, %d bytes", status, response_len);

    if (err == ESP_OK && status == 200 && wifi_http_buffer && response_len > 0)
    {
        char val[40];
        // Grab the "sunrise":{"time":"..."} block then read its "time".
        char *blk_end = NULL;
        get_value_from_JSON_string(wifi_http_buffer, "sunrise", val, sizeof(val), &blk_end);
        // The above returns the {} block contents but our buffer still contains
        // the raw text. Easier: pull the two "time":"..." occurrences directly
        // — there are exactly two of them in the response, in order: sunrise
        // then sunset.
        char *rem = NULL;
        get_value_from_JSON_string(wifi_http_buffer, "time", val, sizeof(val), &rem);
        time_t r = (val[0] && strcmp(val, "-") != 0) ? metno_parse_iso8601(val) : 0;
        time_t s = 0;
        if (rem)
        {
            get_value_from_JSON_string(rem, "time", val, sizeof(val), NULL);
            if (val[0] && strcmp(val, "-") != 0) s = metno_parse_iso8601(val);
        }
        if (r > 0 && s > 0)
        {
            sunrise = r;
            sunset  = s;
            metno_last_sunrise_yday = now_local.tm_yday;
            metno_last_sunrise_year = now_local.tm_year;
            ok = true;
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Sunrise %ld, sunset %ld (date %s)",
                        (long)sunrise, (long)sunset, date_str);
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Sunrise: parse failed (r=%ld s=%ld)",
                        (long)r, (long)s);
        }
    }
    else if (err != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Sunrise HTTP error: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
    if (wifi_http_buffer != NULL)
    {
        release_shared_buffer(wifi_http_buffer);
        wifi_http_buffer = NULL;
    }
    response_len = 0;
    release_ssl_semaphore();
    return ok;
}

/**
 * Fetch current weather + 3-day forecast from met.no Locationforecast 2.0
 * /complete using a streaming parser over the existing 4 KB shared buffer.
 *
 * Approach: bytes are accumulated into wifi_http_buffer; whenever it fills
 * we call metno_process_buffer() which scans for {"time":"..." entry markers,
 * processes every fully-contained timeseries entry via process_one_metno_entry
 * (which extracts current values from entry 0 and feeds today / +1 / +2 day
 * temperature buckets for high/low from later entries), then shifts the
 * partial trailing entry back to offset 0.
 *
 * Conditional GET: an If-Modified-Since header is sent on every request; on
 * 304 we keep the previously parsed values and just update last_weather_update.
 *
 * Also re-fetches sunrise/sunset on the first call after local-time midnight.
 */
bool wifi_get_metno_weather(void)
{
    if (!validate_coordinate(my_lat, true) || !validate_coordinate(my_lon, false))
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Met.no: invalid coordinates '%s','%s'", my_lat, my_lon);
        return false;
    }

    // Snapshot today's local-day index for the streaming parser to bucket against.
    time_t now_t = 0;
    time(&now_t);
    struct tm tnow;
    localtime_r(&now_t, &tnow);
    metno_today_yday = tnow.tm_yday;
    metno_today_year = tnow.tm_year;
    metno_ref_time = now_t;

    // Refresh sunrise/sunset on the first call of a new local day (or first run).
    // After the sunrise TLS connection is torn down, give mbedTLS / lwIP a brief
    // moment to fully release socket and TLS state before we open another TLS
    // connection to the same host. Without this, back-to-back calls have been
    // observed to return MBEDTLS_ERR_SSL_BAD_INPUT_DATA (-0x7100) on the second
    // call's response read.
    if (metno_last_sunrise_yday < 0 ||
        metno_last_sunrise_year != tnow.tm_year ||
        metno_last_sunrise_yday != tnow.tm_yday)
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "New local day or first run; fetching sunrise");
        wifi_get_metno_sunrise();
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    // Send a stable precision to met.no regardless of stored coordinate text.
    char lat_4[16], lon_4[16];
    snprintf(lat_4, sizeof(lat_4), "%.4f", strtod(my_lat, NULL));
    snprintf(lon_4, sizeof(lon_4), "%.4f", strtod(my_lon, NULL));

    char url[256];
    snprintf(url, sizeof(url),
             "https://api.met.no/weatherapi/locationforecast/2.0/complete?lat=%s&lon=%s",
             lat_4, lon_4);
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Fetching met.no weather: %s...", url);

    // Reset streaming state. Day buckets use sentinels that the final
    // assignment below converts to skip-if-empty.
    metno_entry_idx = 0;
    metno_measurement_time[0] = '\0';
    metno_have_closest = false;
    for (int i = 0; i < 3; i++) { metno_day_hi[i] = -1000.0; metno_day_lo[i] = 1000.0; }
    metno_pending_lm[0] = '\0';

    if (wifi_http_buffer != NULL)
    {
        release_shared_buffer(wifi_http_buffer);
        wifi_http_buffer = NULL;
    }
    response_len = 0;
    is_metno_request = true;
    is_forecast_request = false;

    // Serialize TLS connections so mbedTLS record buffers stay singleton.
    if (!acquire_ssl_semaphore("wifi_get_metno_weather"))
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Met.no: SSL lock failed");
        is_metno_request = false;
        return false;
    }

    // Check heap AFTER acquiring the SSL lock: any concurrent integration TLS
    // (e.g. a CGM fetch) has now released its ~20 KB, so this reflects the heap
    // actually available to us — not a transient dip that would make us skip
    // even though serialization would have given us room.
    size_t free_heap = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    if (free_heap < 20000)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Met.no: low heap %d after lock, skipping", free_heap);
        is_metno_request = false;
        release_ssl_semaphore();
        return false;
    }

    esp_http_client_config_t config = {
        .url = url,
        .event_handler = http_event_handler,
        .timeout_ms = 10000,
        .crt_bundle_attach = custom_crt_bundle_attach,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .tls_version = ESP_TLS_VER_TLS_1_2,
        .user_agent = WEATHER_USER_AGENT,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    esp_http_client_set_header(client, "Accept", "application/json");
    esp_http_client_set_header(client, "Connection", "close");
    if (metno_last_modified[0] != '\0')
        esp_http_client_set_header(client, "If-Modified-Since", metno_last_modified);

    metno_log_saved_t saved_logs;
    metno_logs_verbose(&saved_logs);

    bool result = false;
    esp_err_t err = esp_http_client_perform(client);
    int status = (err == ESP_OK) ? esp_http_client_get_status_code(client) : -1;

    metno_logs_restore(&saved_logs);
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Met.no status %d, parsed %d entries, lm='%s'",
                status, metno_entry_idx, metno_pending_lm);

    if (err == ESP_OK && status == 304)
    {
        // Not modified — existing parsed values are still valid.
        time(&last_weather_update);
        weather_valid = true;
        result = true;
    }
    else if (err == ESP_OK && status == 200)
    {
        // Drain the trailing partial entry as the final entry.
        if (wifi_http_buffer && response_len > 0)
        {
            metno_process_buffer(wifi_http_buffer, response_len, true);
        }

        if (metno_entry_idx > 0)
        {
            // Today's high/low and 3-day high/low from the bucketed instants.
            if (metno_day_hi[0] > -999.0)
            {
                weather_high = metno_day_hi[0];
                weather_low  = metno_day_lo[0];
            }
            double h3 = metno_day_hi[0], l3 = metno_day_lo[0];
            for (int i = 1; i < 3; i++)
            {
                if (metno_day_hi[i] > -999.0 && metno_day_hi[i] > h3) h3 = metno_day_hi[i];
                if (metno_day_lo[i] <  999.0 && metno_day_lo[i] < l3) l3 = metno_day_lo[i];
            }
            if (h3 > -999.0)
            {
                weather_3day_high = h3;
                weather_3day_low  = l3;
            }

            ESP_LOG_WEB(ESP_LOG_INFO, TAG,
                        "Met.no: T=%.1f°C H=%.0f%% W=%.1fm/s@%d° G=%.1f P=%.0fhPa(t%d) PR=%.1fmm/%.0f%% UV=%.1f Hi/Lo=%.1f/%.1f 3d=%.1f/%.1f time=%s",
                        weather_temp, weather_humidity,
                        weather_wind_speed_mps, weather_wind_dir_deg,
                        weather_gust_mps,
                        weather_pressure_hpa, weather_pressure_trend,
                        weather_precip_mm, weather_precip_prob, weather_uv,
                        weather_high, weather_low,
                        weather_3day_high, weather_3day_low,
                        metno_measurement_time[0] ? metno_measurement_time : "?");

            time(&last_weather_update);
            weather_valid = true;
            weather_has_updated = true;
            result = true;
            if (metno_pending_lm[0] != '\0')
                strlcpy(metno_last_modified, metno_pending_lm, sizeof(metno_last_modified));
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Met.no: no entries parsed from stream");
        }
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Met.no fetch failed: err=%s status=%d",
                    esp_err_to_name(err), status);
    }

    is_metno_request = false;
    esp_http_client_cleanup(client);
    if (wifi_http_buffer != NULL)
    {
        release_shared_buffer(wifi_http_buffer);
        wifi_http_buffer = NULL;
    }
    response_len = 0;
    release_ssl_semaphore();
    return result;
}

void str_replace_char(char *str, char find, char replace) {
    char *ptr;
    while ((ptr = strchr(str, find)) != NULL) {
        *ptr = replace;
    }
}
// Function to fetch geolocation data
bool wifi_get_location()
{
    bool result = false;
    char internet_location[64] = "";

    strcpy(my_timezone, "");
    strcpy(my_lat, "");
    strcpy(my_lon, "");

    // use eeprom defaults, if any
    if (strlen(eeprom_timezone))
    {
        if (validate_timezone(eeprom_timezone))
        {
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Using EEPROM timezone: %s", eeprom_timezone);
            strcpy(my_timezone, eeprom_timezone);
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid timezone in EEPROM: '%s', clearing", eeprom_timezone);
            strcpy(eeprom_timezone, "");
        }
    }

    if (strlen(eeprom_lat))
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Using EEPROM latitude: %s", eeprom_lat);
        // Validate before using
        if (validate_coordinate(eeprom_lat, true))
        {
            strcpy(my_lat, eeprom_lat);
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid latitude in EEPROM: '%s', clearing", eeprom_lat);
            strcpy(my_lat, "");
            // Clear invalid value from eeprom_lat to prevent reuse
            strcpy(eeprom_lat, "");
        }
    }

    if (strlen(eeprom_lon))
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Using EEPROM longitude: %s", eeprom_lon);
        // Validate before using
        if (validate_coordinate(eeprom_lon, false))
        {
            strcpy(my_lon, eeprom_lon);
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid longitude in EEPROM: '%s', clearing", eeprom_lon);
            strcpy(my_lon, "");
            // Clear invalid value from eeprom_lon to prevent reuse
            strcpy(eeprom_lon, "");
        }
    }

    // Timezone priority: explicit POSIX (already in my_timezone) > human-readable
    // IANA setting > automatic IP detection. Seed internet_location from the IANA
    // setting so the lookup below resolves it and the IP timezone won't override.
    if (strlen(my_timezone) == 0 && strlen(eeprom_iana_tz) > 0)
    {
        strncpy(internet_location, eeprom_iana_tz, sizeof(internet_location) - 1);
        internet_location[sizeof(internet_location) - 1] = '\0';
    }

    // Only perform query if needed (at least one of the values is missing)
    if (strlen(my_timezone) == 0 || strlen(my_lat) == 0 || strlen(my_lon) == 0)
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "No location data, IP reverse lookup");
        esp_http_client_config_t config = {
            .url = "http://ip-api.com/json/?fields=country,city,lat,lon,timezone,query",
            .event_handler = http_event_handler,
            .timeout_ms = 5000,
        };

        esp_http_client_handle_t client = esp_http_client_init(&config);
        if (client == NULL)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to initialize HTTP client");
            return false;
        }

        esp_err_t err = esp_http_client_perform(client);
        if (err == ESP_OK)
        {
            int status_code = esp_http_client_get_status_code(client);
            if (status_code == 200 && wifi_http_buffer != NULL)
            {
                // Parse JSON response
                ESP_LOG_WEB(ESP_LOG_INFO, TAG, "HTTP response %s", wifi_http_buffer);
                cJSON *json = cJSON_Parse(wifi_http_buffer);
                if (json)
                {
                    cJSON *query = cJSON_GetObjectItem(json, "query");
                    cJSON *city_obj = cJSON_GetObjectItem(json, "city");
                    cJSON *country_obj = cJSON_GetObjectItem(json, "country");
                    cJSON *lat = cJSON_GetObjectItem(json, "lat");
                    cJSON *lon = cJSON_GetObjectItem(json, "lon");
                    cJSON *timezone = cJSON_GetObjectItem(json, "timezone");

                    if (query)
                        strcpy(my_ip, query->valuestring);
                    if (city_obj)
                        strcpy(city, city_obj->valuestring);
                    if (country_obj)
                        strcpy(country, country_obj->valuestring);
                    if (lat && strlen(my_lat) == 0)
                    {
                        dlat = lat->valuedouble;
                        snprintf(my_lat, sizeof(my_lat), "%.7f", dlat);
                        // Validate the coordinate from API
                        if (!validate_coordinate(my_lat, true))
                        {
                            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid latitude from API: %.7f, clearing", dlat);
                            strcpy(my_lat, "");
                        }
                    }
                    if (lon && strlen(my_lon) == 0)
                    {
                        dlon = lon->valuedouble;
                        snprintf(my_lon, sizeof(my_lon), "%.7f", dlon);
                        // Validate the coordinate from API
                        if (!validate_coordinate(my_lon, false))
                        {
                            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid longitude from API: %.7f, clearing", dlon);
                            strcpy(my_lon, "");
                        }
                    }
                    if (timezone && strlen(my_timezone) == 0 && strlen(internet_location) == 0)
                        strcpy(internet_location, timezone->valuestring); // ip-api IANA, only if user IANA unset

                    cJSON_Delete(json);
                }
                else
                {
                    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to parse JSON response");
                }
            }
            else
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HTTP request failed, Status Code: %d", status_code);
            }
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HTTP request error: %s", esp_err_to_name(err));
        }

        esp_http_client_cleanup(client);
    }

    // Read timezone file
    if (strlen(internet_location) > 0)
    {
        str_replace_char(internet_location, ' ', '_');

        bool table_readable = false;
        char tz[TZ_LENGTH] = {0};
        if (lookup_local_timezone(internet_location, tz, sizeof(tz), &table_readable))
        {
            strncpy(my_timezone, tz, TZ_LENGTH - 1);
            my_timezone[TZ_LENGTH - 1] = '\0';
            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Found timezone: %s for location: %s", my_timezone, internet_location);
        }
        else if (!table_readable)
        {
            // SPIFFS/timezone.txt could not be read - fall back to UTC without
            // asking the update server. The zone is almost certainly in the
            // table we failed to open, and a server query would only create a
            // bogus placeholder there while still returning nothing useful.
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG,
                        "Timezone table %s unreadable; using UTC without server lookup", TZ_TABLE_PATH);
        }
        else
        {
            // Genuinely absent from the local table: ask the update server, and
            // on success remember it in the learned table (never the pristine
            // one). Response is a plain POSIX TZ string; empty/invalid -> UTC.
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "No timezone found locally, asking update server");
            char url[128];
            // HTML escape the internet_location
            char escaped_location[64];
            url_encode_string(internet_location, escaped_location);
            snprintf(url, sizeof(url), "%s/timezone?location=%s", UPDATE_SERVER_BASE, escaped_location);
            esp_http_client_config_t config = {
                .url = url,
                .event_handler = http_event_handler,
                .timeout_ms = 5000,
            };

            esp_http_client_handle_t client = esp_http_client_init(&config);
            if (client == NULL)
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to initialize HTTP client");
                return false;
            }

            esp_err_t err = esp_http_client_perform(client);
            if (err == ESP_OK && wifi_http_buffer != NULL)
            {
                /* Trim trailing newline from response */
                char *nl = strchr(wifi_http_buffer, '\n');
                if (nl) *nl = '\0';
                if (wifi_http_buffer[0] != '\0' && validate_timezone(wifi_http_buffer))
                {
                    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Timezone found: %s is %s", internet_location, wifi_http_buffer);
                    strncpy(my_timezone, wifi_http_buffer, TZ_LENGTH - 1);
                    my_timezone[TZ_LENGTH - 1] = '\0';
                    save_learned_timezone(internet_location, my_timezone);
                }
                else
                    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Invalid/empty timezone from server: '%s', ignoring", wifi_http_buffer);
            }
            esp_http_client_cleanup(client);
        }
    }
    else
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "No location available to resolve a timezone");

    // if all else fails, set timezone to UTC
    if (strlen(my_timezone) == 0)
        strcpy(my_timezone, "UTC");

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "External IP: %s", my_ip);
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Location: %s/%s at %s, %s, TZ: %s", city, country, my_lat, my_lon, my_timezone);

    // timezone should be more than UTC
    result = (strlen(my_timezone) > 3) || (strlen(my_lat) > 0) || (strlen(my_lon) > 0);

    return result;
}

// HTTP POST utility function
esp_err_t f_http_post(const char *url, const char *data)
{
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = 5000,
        .method = HTTP_METHOD_POST,
        .buffer_size = 1024,
        .buffer_size_tx = 1024};

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to initialize HTTP client");
        return ESP_FAIL;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to open HTTP connection: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return err;
    }

    int content_length = strlen(data);
    int write_len = esp_http_client_write(client, data, content_length);
    if (write_len < 0)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to write POST data");
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    err = esp_http_client_perform(client);
    esp_http_client_cleanup(client);

    return err;
}
