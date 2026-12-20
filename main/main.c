#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>
#include <dirent.h>
#include "time.h"
#include <stdarg.h>    // Add this for va_list, vsnprintf
#include <sys/param.h> // Add this for min/max macros

// Define min macro if not already defined
#ifndef min
#define min(a, b) (((a) < (b)) ? (a) : (b))
#endif

#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_http_server.h"
#include <sys/stat.h>

#include "frixos.h"
#include "f-reboot.h"
#include "f-auth.h"
#include "f-display.h"
#include "f-wifi.h"
#include "f-pwm.h"
#include "f-ota.h"
#include "f-provisioning.h"
#include "f-integrations.h"
#include "f-membuffer.h"

// Add necessary NVS includes if they are missing
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_timer.h"
#include "f-manifest.h"
#include "f-screen-layout-bin.h"

// Boot fail count for auto-rescue mode (3 failed boots -> rescue once).
// Rescue is staged: the first time only the screen layout is reset; if the
// device keeps failing without a successful boot, the next rescue wipes NVS.
// While OTA writes SPIFFS the bar is raised - see check_boot_fail_count().
#define BOOT_FAIL_THRESHOLD 3
#define BOOT_FAIL_THRESHOLD_DURING_OTA 9
#define BOOT_SUCCESS_DELAY_SEC 10
#define NVS_BOOT_NAMESPACE "frixos"
#define NVS_BOOT_FAIL_KEY "boot_fail_count"
#define NVS_RESCUE_STAGE_KEY "rescue_stage" // 1 = layout already reset, next rescue wipes NVS

static int rescue_mode_this_boot = 0;   // Set by check_boot_fail_count(): full rescue (erase NVS)
static int rescue_layout_this_boot = 0; // Set by check_boot_fail_count(): reset the screen layout only

// versioning variables
const char app[10] = "Frixos";
const char version[10] = "2.98b";
static const char *TAG = "frixos main"; // in case we use ESP_LOGE -rror/W-arning/I-info (also D-ebug/V-erbose)
const int fwversion = 76;
const int rescuemode = 0; // 0 = normal, 1 = rescue mode
const char *revision = "A-G"; // 0=A-G, 1=H, 2=I; set from eeprom_board_rev

// Mutex for HTTP operations
SemaphoreHandle_t http_mutex = NULL;

// Define constants based on Arduino EEPROM structure/usage
#define ARDUINO_NVS_NAMESPACE "eeprom" // Placeholder - Verify this namespace from Arduino code
#define ARDUINO_NVS_KEY "eeprom"       // Placeholder - Verify this key from Arduino code
#define EEPROM_SIZE 512                // ACTUAL EEPROM_SIZE from old code
#define EEPROM_SIG_1 0xF0              // As mentioned in comments
#define EEPROM_NAMESPACE "frixos"      // Define the NEW NVS namespace
#define SETTINGS_LOCAL_PATH "/spiffs/settings.local"
#define SETTINGS_LOCAL_TMP_PATH "/spiffs/settings.local.tmp"

/* Local setting types - avoid conflict with ESP-IDF nvs_type_t (NVS_TYPE_*) */
typedef enum {
    SETTING_TYPE_STR,
    SETTING_TYPE_U8,
    SETTING_TYPE_U16,
    SETTING_TYPE_U32,
    SETTING_TYPE_BLOB
} setting_type_t;

typedef struct {
    const char *key;
    setting_type_t type;
    void *ptr;
    size_t size;  // Used for string max length or blob size
} nvs_setting_t;

LV_FONT_DECLARE(lv_font_montserrat_8);
LV_FONT_DECLARE(lv_font_montserrat_10);
LV_FONT_DECLARE(lv_font_montserrat_12);

// EEPROM parameters and default values
char eeprom_hostname[33] = "frixos";
char eeprom_wifi_ssid[33] = "";
char eeprom_wifi_pass[64] = "";
char eeprom_static_ip[16]  = "";             // p60: Static IP (empty = DHCP)
char eeprom_static_gw[16]  = "";             // p61: Default gateway
char eeprom_static_nm[16]  = "255.255.255.0"; // p62: Subnet mask
char eeprom_static_dns[40] = "";             // p63: DNS servers, comma-separated
uint16_t eeprom_wifi_start = 0;                                     // WiFi active-hours start, minutes from midnight (0-1439)
uint16_t eeprom_wifi_end = 0;                                       // WiFi active-hours end, minutes from midnight (0-1439)
uint16_t eeprom_dim_start = 0;                                      // Time-of-day dimming start, minutes from midnight (0-1439)
uint16_t eeprom_dim_end = 0;                                        // Time-of-day dimming end, minutes from midnight (0-1439)
char eeprom_lat[COORD_STR_SIZE] = "", my_lat[COORD_STR_SIZE] = ""; // "48.123456";
char eeprom_lon[COORD_STR_SIZE] = "", my_lon[COORD_STR_SIZE] = ""; // "16.123456";
char eeprom_timezone[TZ_LENGTH] = "", my_timezone[TZ_LENGTH] = ""; // EET-2EEST,M3.5.0/3,M10.5.0/4";
char eeprom_iana_tz[64] = "";                                      // human-readable IANA tz, e.g. "Europe/Athens"
char eeprom_font[2][12] = {"bold", "light"};                       // [0] = day font, [1] = night font
char eeprom_aux_font[2][12] = {"bold", "bold"};                    // [0] = day aux digit font, [1] = night aux
float eeprom_lux_sensitivity = 6.0;
float eeprom_lux_threshold = 16.0;
uint8_t eeprom_brightness_LED[2] = {94, 30}; // in pct
// Brightness slider position on the gamma 2.2 scale (p68), day/night; BRIGHTNESS_LEVEL_UNSET = use p23.
uint8_t eeprom_brightness_level[2] = {BRIGHTNESS_LEVEL_UNSET, BRIGHTNESS_LEVEL_UNSET};
// p23 as it was when p68 was set: if p23 later differs, something unaware of p68 changed it.
uint8_t eeprom_brightness_level_p23[2] = {0, 0};
uint8_t eeprom_dim_mode = DIM_MODE_BRIGHTNESS;
uint8_t eeprom_fahrenheit = 1;
uint8_t eeprom_12hour = 1;
uint8_t eeprom_quiet_scroll = 1;
uint8_t eeprom_quiet_weather = 1;
uint8_t eeprom_show_leading_zero = 0;     // Show leading zero for single digit hour
uint8_t eeprom_dots_breathe = 0;          // Disable breathing effect for time dots (0=show, 1=don't show)
uint8_t eeprom_color_filter[2] = {0, 0};  // [0] = day, [1] = night
uint8_t eeprom_msg_red[2] = {255, 255};   // Default to white color for both day and night
uint8_t eeprom_msg_green[2] = {255, 255}; // Default to white color for both day and night
uint8_t eeprom_msg_blue[2] = {255, 255};  // Default to white color for both day and night
uint8_t eeprom_msg_font = 0;              // Default to 8pt (0=8pt, 1=10pt, 2=12pt, 3=14pt, 4=16pt)
uint8_t eeprom_ofs_x = 22;
uint8_t eeprom_ofs_y = 22;
uint8_t eeprom_rotation = 3;        // 0 = 0°, 1 = 90°, 2 = 180°, 3 = 270°
uint8_t eeprom_mirroring = 0;       // 0 = normal, 1 = mirrored
uint8_t eeprom_show_grid = 0;       // 0 = no grid, 1 = show grid
uint8_t eeprom_update_firmware = 1; // yes, auto update firmware
uint8_t eeprom_dark_theme = 1;      // Default to dark theme (1 = dark, 0 = light)
uint8_t eeprom_language = 0;        // Default to English (0=en, 1=de, 2=fr, 3=it, 4=pt, 5=sv, 6=da, 7=pl)
uint8_t eeprom_scroll_speed = 10;   // Default scroll speed in pixels per second
uint8_t eeprom_scroll_delay = 60;   // Default scroll delay in milliseconds (30-255)
uint8_t eeprom_scroll_engine = SCROLL_ENGINE_FRIXOS; // p67: hand-rolled belt, not LVGL's animation
char eeprom_message[SCROLL_MSG_LENGTH] = "[device]: [greeting] [day], [date] [mon], now [temp] today [high]-[low], hum. [hum], sun [rise]-[set]";

screen_layout_t eeprom_screen_layout = {0};

static const nvs_setting_t settings_table[] = {
    {"wifi_ssid", SETTING_TYPE_STR, eeprom_wifi_ssid, sizeof(eeprom_wifi_ssid)},
    {"wifi_pass", SETTING_TYPE_STR, eeprom_wifi_pass, sizeof(eeprom_wifi_pass)},
    {"hostname", SETTING_TYPE_STR, eeprom_hostname, sizeof(eeprom_hostname)},
    {"latitude", SETTING_TYPE_STR, eeprom_lat, sizeof(eeprom_lat)},
    {"longitude", SETTING_TYPE_STR, eeprom_lon, sizeof(eeprom_lon)},
    {"timezone", SETTING_TYPE_STR, eeprom_timezone, sizeof(eeprom_timezone)},
    {"iana_tz", SETTING_TYPE_STR, eeprom_iana_tz, sizeof(eeprom_iana_tz)},
    {"dayfont", SETTING_TYPE_STR, eeprom_font[0], sizeof(eeprom_font[0])},
    {"nightfont", SETTING_TYPE_STR, eeprom_font[1], sizeof(eeprom_font[1])},
    {"dim_disable", SETTING_TYPE_U8, &eeprom_dim_mode, 0},
    {"dim_start", SETTING_TYPE_U16, &eeprom_dim_start, 0},
    {"dim_end", SETTING_TYPE_U16, &eeprom_dim_end, 0},
    {"fahrenheit", SETTING_TYPE_U8, &eeprom_fahrenheit, 0},
    {"12hour", SETTING_TYPE_U8, &eeprom_12hour, 0},
    {"wifi_start", SETTING_TYPE_U16, &eeprom_wifi_start, 0},
    {"wifi_end", SETTING_TYPE_U16, &eeprom_wifi_end, 0},
    {"quiet_scroll", SETTING_TYPE_U8, &eeprom_quiet_scroll, 0},
    {"quiet_weather", SETTING_TYPE_U8, &eeprom_quiet_weather, 0},
    {"lead_zero", SETTING_TYPE_U8, &eeprom_show_leading_zero, 0},
    {"dots_breathe", SETTING_TYPE_U8, &eeprom_dots_breathe, 0},
    {"color_filter", SETTING_TYPE_U8, &eeprom_color_filter[0], 0},
    {"msg_red", SETTING_TYPE_U8, &eeprom_msg_red[0], 0},
    {"msg_green", SETTING_TYPE_U8, &eeprom_msg_green[0], 0},
    {"msg_blue", SETTING_TYPE_U8, &eeprom_msg_blue[0], 0},
    {"night_filter", SETTING_TYPE_U8, &eeprom_color_filter[1], 0},
    {"night_msg_red", SETTING_TYPE_U8, &eeprom_msg_red[1], 0},
    {"night_msg_green", SETTING_TYPE_U8, &eeprom_msg_green[1], 0},
    {"night_msg_blue", SETTING_TYPE_U8, &eeprom_msg_blue[1], 0},
    {"msg_font", SETTING_TYPE_U8, &eeprom_msg_font, 0},
    {"offset_x", SETTING_TYPE_U8, &eeprom_ofs_x, 0},
    {"offset_y", SETTING_TYPE_U8, &eeprom_ofs_y, 0},
    {"rotation", SETTING_TYPE_U8, &eeprom_rotation, 0},
    {"mirroring", SETTING_TYPE_U8, &eeprom_mirroring, 0},
    {"show_grid", SETTING_TYPE_U8, &eeprom_show_grid, 0},
    {"update_firm", SETTING_TYPE_U8, &eeprom_update_firmware, 0},
    {"dark_theme", SETTING_TYPE_U8, &eeprom_dark_theme, 0},
    {"scroll_speed", SETTING_TYPE_U8, &eeprom_scroll_speed, 0},
    {"scroll_delay", SETTING_TYPE_U8, &eeprom_scroll_delay, 0},
    {"scroll_eng", SETTING_TYPE_U8, &eeprom_scroll_engine, 0},
    {"language", SETTING_TYPE_U8, &eeprom_language, 0},
    {"brightness", SETTING_TYPE_BLOB, eeprom_brightness_LED, sizeof(eeprom_brightness_LED)},
    {"bright_lvl", SETTING_TYPE_BLOB, eeprom_brightness_level, sizeof(eeprom_brightness_level)},
    {"bright_lvl_p23", SETTING_TYPE_BLOB, eeprom_brightness_level_p23, sizeof(eeprom_brightness_level_p23)},
    {"lux_sens", SETTING_TYPE_BLOB, &eeprom_lux_sensitivity, sizeof(eeprom_lux_sensitivity)},
    {"lux_thresh", SETTING_TYPE_BLOB, &eeprom_lux_threshold, sizeof(eeprom_lux_threshold)},
    {"message", SETTING_TYPE_STR, eeprom_message, sizeof(eeprom_message)},
    {"ha_url", SETTING_TYPE_STR, eeprom_ha_url, sizeof(eeprom_ha_url)},
    {"ha_token", SETTING_TYPE_STR, eeprom_ha_token, sizeof(eeprom_ha_token)},
    {"ha_refresh", SETTING_TYPE_U16, &eeprom_ha_refresh_mins, 0},
    {"stock_key", SETTING_TYPE_STR, eeprom_stock_key, sizeof(eeprom_stock_key)},
    {"stock_refresh", SETTING_TYPE_U16, &eeprom_stock_refresh_mins, 0},
    {"wu_station", SETTING_TYPE_STR, eeprom_wu_station, sizeof(eeprom_wu_station)},
    {"wu_key", SETTING_TYPE_STR, eeprom_wu_key, sizeof(eeprom_wu_key)},
    {"wu_refresh", SETTING_TYPE_U16, &eeprom_wu_refresh_mins, 0},
    {"dexcom_region", SETTING_TYPE_U8, &eeprom_dexcom_region, 0},
    {"glucose_high", SETTING_TYPE_U16, &eeprom_glucose_high, 0},
    {"glucose_low", SETTING_TYPE_U16, &eeprom_glucose_low, 0},
    {"libre_region", SETTING_TYPE_U8, &eeprom_libre_region, 0},
    {"ns_url", SETTING_TYPE_STR, eeprom_ns_url, sizeof(eeprom_ns_url)},
    {"cgm_username", SETTING_TYPE_STR, eeprom_glucose_username, sizeof(eeprom_glucose_username)},
    {"cgm_password", SETTING_TYPE_STR, eeprom_glucose_password, sizeof(eeprom_glucose_password)},
    {"cgm_refresh", SETTING_TYPE_U8, &eeprom_glucose_refresh, 0},
    {"cgm_validity", SETTING_TYPE_U16, &glucose_validity_duration, 0},
    {"sec_time", SETTING_TYPE_U8, &eeprom_sec_time, 0},
    {"sec_cgm", SETTING_TYPE_U8, &eeprom_sec_cgm, 0},
    {"sec_weather", SETTING_TYPE_U8, &eeprom_sec_weather, 0},
    {"disp_sched", SETTING_TYPE_STR, eeprom_disp_sched, sizeof(eeprom_disp_sched)},
    {"disp_sched_aux", SETTING_TYPE_STR, eeprom_disp_sched_aux, sizeof(eeprom_disp_sched_aux)},
    {"cgm_unit", SETTING_TYPE_U8, &eeprom_glucose_unit, 0},
    {"pwm_frequency", SETTING_TYPE_U32, &eeprom_pwm_frequency, 0},
    {"max_power", SETTING_TYPE_U16, &eeprom_max_power, 0},
    {"static_ip",  SETTING_TYPE_STR, eeprom_static_ip,  sizeof(eeprom_static_ip)},
    {"static_gw",  SETTING_TYPE_STR, eeprom_static_gw,  sizeof(eeprom_static_gw)},
    {"static_nm",  SETTING_TYPE_STR, eeprom_static_nm,  sizeof(eeprom_static_nm)},
    {"static_dns", SETTING_TYPE_STR, eeprom_static_dns, sizeof(eeprom_static_dns)},
};
#define SETTINGS_COUNT (sizeof(settings_table) / sizeof(settings_table[0]))

static esp_err_t nvs_read_setting(nvs_handle_t handle, const nvs_setting_t *setting)
{
  esp_err_t err = ESP_OK;
  size_t size = setting->size;
  switch (setting->type)
  {
  case SETTING_TYPE_STR:
    err = nvs_get_str(handle, setting->key, (char *)setting->ptr, &size);
    break;
  case SETTING_TYPE_U8:
    err = nvs_get_u8(handle, setting->key, (uint8_t *)setting->ptr);
    break;
  case SETTING_TYPE_U16:
    err = nvs_get_u16(handle, setting->key, (uint16_t *)setting->ptr);
    break;
  case SETTING_TYPE_U32:
    err = nvs_get_u32(handle, setting->key, (uint32_t *)setting->ptr);
    break;
  case SETTING_TYPE_BLOB:
    err = nvs_get_blob(handle, setting->key, setting->ptr, &size);
    break;
  }
  return err;
}

static esp_err_t nvs_write_setting(nvs_handle_t handle, const nvs_setting_t *setting)
{
  esp_err_t err = ESP_OK;
  switch (setting->type)
  {
  case SETTING_TYPE_STR:
    err = nvs_set_str(handle, setting->key, (const char *)setting->ptr);
    break;
  case SETTING_TYPE_U8:
    err = nvs_set_u8(handle, setting->key, *(uint8_t *)setting->ptr);
    break;
  case SETTING_TYPE_U16:
    err = nvs_set_u16(handle, setting->key, *(uint16_t *)setting->ptr);
    break;
  case SETTING_TYPE_U32:
    err = nvs_set_u32(handle, setting->key, *(uint32_t *)setting->ptr);
    break;
  case SETTING_TYPE_BLOB:
    err = nvs_set_blob(handle, setting->key, setting->ptr, setting->size);
    break;
  }
  return err;
}

// Add Home Assistant integration parameters
char eeprom_ha_url[200] = {0};
char eeprom_ha_token[255] = {0};
uint16_t eeprom_ha_refresh_mins = 1;

// Add Stock Quote Service variables
char eeprom_stock_key[64] = {0};
uint16_t eeprom_stock_refresh_mins = 5;

char eeprom_wu_station[17] = {0};
char eeprom_wu_key[65] = {0};
uint16_t eeprom_wu_refresh_mins = 15;

// Dexcom settings
uint8_t eeprom_dexcom_region = 0;     // 0=disabled, 1=US, 2=Japan, 3=Rest of World
uint16_t eeprom_glucose_high = 175;   // Default high threshold in mg/dL
uint16_t eeprom_glucose_low = 70;     // Default low threshold in mg/dL
uint8_t eeprom_glucose_unit = 0;      // Glucose display unit: 0=mg/dL, 1=mmol/L
uint32_t eeprom_pwm_frequency = 200;  // Default PWM frequency in Hz (range 60-50000)
uint16_t eeprom_max_power = PWM_SETTINGS_MAX_POWER; // Default max power (range 1-1023)
// Board revision in NVS: 0=A-G (safe 750), 1=H (850), 2=I (560)
uint8_t eeprom_board_rev = 0;

static void apply_board_rev_label(void)
{
  switch (eeprom_board_rev)
  {
  case 1:
    revision = "H";
    break;
  case 2:
    revision = "I";
    break;
  default:
    revision = "A-G";
    break;
  }
}

// LibreLinkUp settings
uint8_t eeprom_libre_region = 0; // 0=disabled, 1=US, 2=Japan, 3=Rest of World

// Shared glucose monitoring settings (used by both Dexcom and Libre)
char eeprom_glucose_username[64] = {0};
char eeprom_glucose_password[64] = {0};
uint8_t eeprom_glucose_refresh = 5;      // Default to 5 minutes
uint16_t glucose_validity_duration = 60; // Default to 60 minutes
uint8_t eeprom_sec_time = 25;            // Alternate time display duration (0-120 seconds) — legacy, used for migration
uint8_t eeprom_sec_cgm = 5;              // Alternate CGM display duration (0-120 seconds) — legacy, used for migration
uint8_t eeprom_sec_weather = 0;          // Alternate weather temperature display duration — legacy, used for migration
char eeprom_disp_sched[512] = {0};       // Display schedule JSON (p58)
char eeprom_disp_sched_aux[512] = {0};   // Aux digit display schedule JSON (p59)

/* Display schedule parsed from eeprom_disp_sched */
display_slot_t display_schedule[MAX_DISPLAY_SLOTS];
int            display_schedule_count = 0;
display_slot_t display_schedule_aux[MAX_DISPLAY_SLOTS];
int            display_schedule_aux_count = 0;
char eeprom_libre_patient_id[64] = {0};
char eeprom_libre_token[1024] = {0}; // LibreLinkUp tokens reached 520 chars in Dec 2026
char libre_account_id[64] = {0};
char eeprom_libre_region_url[128] = {0};
char eeprom_ns_url[101] = {0}; // Nightscout URL (max 100 chars), NVS key ns_url

// Unified glucose data storage (shared by both Dexcom and Freestyle)
glucose_data_t glucose_data = {0};

// Power On Hours tracking
uint32_t eeprom_poh = 0;  // Power on hours counter
uint32_t current_poh = 0; // Current runtime POH counter (not yet flushed)
time_t last_poh_save = 0; // Last time POH was saved to settings.local
static bool poh_from_settings_local = false; // true if settings.local already had poh at boot

int weather_icon_index = -1;
int moon_icon_index = -1;
int time_just_validated = -1, time_valid = 0;
time_t last_weather_update = 0;      // Store timestamp of last weather update
time_t last_time_update = 0;         // Store timestamp of last time sync
bool settings_updated = false;       // Flag to indicate non-critical settings were updated
bool weather_has_updated = false;    // Flag to indicate weather data has been updated
bool ota_update_in_progress = false; // Flag to indicate OTA update is in progress
bool ota_reinstall_in_progress = false; // Flag to indicate firmware reinstall (not upgrade) is in progress
bool ota_updating_message = false;

// IP address display on boot
bool show_ip_on_boot = false;
bool ip_message_set = false;
int64_t ip_display_start_time = 0; // Changed to int64_t for esp_timer_get_time()
char boot_ip_address[18] = "";
uint8_t font_index = 0;
double weather_temp, weather_humidity;
// Met.no extended weather fields. All in metric base units; the display layer
// converts to imperial when eeprom_fahrenheit is set.
double weather_wind_speed_mps = 0.0;       // m/s, from instant.details.wind_speed
double weather_gust_mps = -1.0;            // m/s, from instant.details.wind_speed_of_gust (-1 if absent)
int    weather_wind_dir_deg = 0;           // degrees, from instant.details.wind_from_direction
double weather_precip_mm = 0.0;            // mm, next_1_hours.details.precipitation_amount
double weather_precip_prob = 0.0;          // %, next_1_hours.details.probability_of_precipitation (0 if absent)
double weather_uv = 0.0;                   // dimensionless, next_1_hours.details.ultraviolet_index_clear_sky_max
double weather_pressure_hpa = 0.0;         // hPa, instant.details.air_pressure_at_sea_level
double weather_pressure_prev_hpa = 0.0;    // hPa, value from previous successful fetch (for trend)
int    weather_pressure_trend = 0;         // -1=falling, 0=steady, +1=rising
double weather_3day_high = -100.0;         // °C, max instant temperature over today + next 2 calendar days
double weather_3day_low  =  100.0;         // °C, min instant temperature over today + next 2 calendar days

i2c_master_bus_handle_t i2c_bus;
ltr303_dev_t ltr_dev;
char ltr303_gain = 7;             // gain of x7
char ltr303_integration_time = 3; // 500ms

CircularLog weblog = {0}; // Explicitly initialize to zero

#include <dirent.h>
#include <stdio.h>

void list_files(const char *path)
{
  DIR *dir = opendir(path);
  if (dir == NULL)
  {
    printf("Failed to open directory: %s\n", path);
    return;
  }

  struct dirent *entry;
  while ((entry = readdir(dir)) != NULL)
  {
    printf("Found file: %s\n", entry->d_name);
  }

  closedir(dir);
}

bool init_circular_log(CircularLog *log, int capacity)
{
  ESP_LOGI(TAG, "Initializing circular log with capacity %d", capacity);

  log->buffer = (char *)malloc(capacity);
  if (log->buffer == NULL)
  {
    // Handle allocation failure
    ESP_LOGE(TAG, "Failed to allocate memory for weblog buffer! Requested size: %d", capacity);
    log->capacity = 0;
    return false; // Indicate failure
  }

  ESP_LOGI(TAG, "Successfully allocated %d bytes for weblog buffer", capacity);

  log->capacity = capacity;
  log->head = 0;
  log->size = 0;
  log->full = false;
  memset(log->buffer, 0, capacity);

  ESP_LOGI(TAG, "Circular log initialized successfully");
  return true; // Indicate success
}

void free_circular_log(CircularLog *log)
{
  if (log->buffer != NULL)
  {
    free(log->buffer);
    log->buffer = NULL;
    log->capacity = 0;
    log->head = 0;
    log->size = 0;
    log->full = false;
  }
}

void append_to_log(CircularLog *log, const char *message)
{
  if (log->buffer == NULL || log->capacity == 0 || message == NULL)
    return; // Don't append if not initialized or message is null

  int len = strlen(message);
  for (int i = 0; i < len; i++)
  {
    log->buffer[log->head] = message[i];
    log->head = (log->head + 1) % log->capacity;

    if (!log->full)
    {
      log->size++;
      if (log->size == log->capacity)
        log->full = true;
    }
  }
}

void get_log_content(CircularLog *log, char *output, int max_len)
{
  if (log->buffer == NULL || log->capacity == 0)
  {
    output[0] = '\0';
    return; // Return empty string if not initialized
  }

  int start = log->full ? log->head : 0;
  int count = log->full ? log->capacity : log->size;
  int output_idx = 0;

  // Copy data from the circular buffer to the output buffer
  for (int i = 0; i < count && output_idx < max_len - 1; i++)
  {
    output[output_idx++] = log->buffer[start];
    start = (start + 1) % log->capacity;
  }
  output[output_idx] = '\0'; // Null-terminate the output string
}

// New function to log to console and weblog array
void ESP_LOG_WEB(esp_log_level_t level, const char *tag, const char *format, ...)
{
  // Check if weblog is properly initialized before using it
  if (weblog.buffer == NULL || weblog.capacity == 0)
  {
    // If weblog is not initialized, just log to console and return
    va_list args_console;
    va_start(args_console, format);
    esp_log_writev(level, tag, format, args_console);
    va_end(args_console);
    return;
  }

  // only log to weblog if level is less than INFO (WARN, ERROR).
  if (level <= ESP_LOG_INFO)
  {
    // Get current time for timestamp
    time_t now;
    struct tm timeinfo;
    char timestamp[10]; // Buffer for "HH:MM "

    time(&now);
    localtime_r(&now, &timeinfo);

    // Check if we have a valid time (year > 2020 as a simple heuristic)
    if (timeinfo.tm_year + 1900 > 2020)
    {
      // Format time as "HH:MM "
      snprintf(timestamp, sizeof(timestamp), "%02d:%02d ",
               timeinfo.tm_hour, timeinfo.tm_min);
    }
    else
    {
      // If time is not set yet, use "--:-- " placeholder
      strcpy(timestamp, "--:-- ");
    }

    // Format the new log message with timestamp for weblog
    va_list args_web;
    va_start(args_web, format);

    // Format the full message with timestamp into a temporary buffer
    char log_message[256];
    char *p = log_message;

    // Copy timestamp
    strcpy(p, timestamp);
    p += strlen(timestamp);

    // Format the message after timestamp
    vsnprintf(p, sizeof(log_message) - strlen(timestamp), format, args_web);

    // Add to circular buffer
    append_to_log(&weblog, log_message);
    append_to_log(&weblog, "\n");

    va_end(args_web);
  }

  // Format and print the log message to console using ESP_LOGI mechanism
  // We need to re-start the va_list as it might have been consumed by vsnprintf
  va_list args_console;
  va_start(args_console, format);
  esp_log_writev(level, tag, format, args_console);
  va_end(args_console);

  // Print an extra newline for better readability in console, along with the current thread/core info
  char thread_info_prefix[64];
  snprintf(thread_info_prefix, sizeof(thread_info_prefix), " [%s@%d]\n",
           pcTaskGetName(NULL), // Get current task name
           xPortGetCoreID());   // Get current core ID

  esp_log_write(level, tag, thread_info_prefix);
}

void ESP_LOGI_STACK(const char *tag, const char *msg)
{
  size_t stack_free_bytes = uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
  ESP_LOG_WEB(ESP_LOG_INFO, tag, "%s heap %lu stack %u bytes", msg, esp_get_free_heap_size(), (unsigned)stack_free_bytes);
}

void startup_diags(void)
{
  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "%s %s (v%d)", app, version, fwversion);

  /* Print chip information */
  esp_chip_info_t chip_info;
  uint32_t flash_size;
  esp_chip_info(&chip_info);
  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "%s chip with %d CPU core(s), %s%s%s%s, ",
              CONFIG_IDF_TARGET,
              chip_info.cores,
              (chip_info.features & CHIP_FEATURE_WIFI_BGN) ? "WiFi/" : "",
              (chip_info.features & CHIP_FEATURE_BT) ? "BT" : "",
              (chip_info.features & CHIP_FEATURE_BLE) ? "BLE" : "",
              (chip_info.features & CHIP_FEATURE_IEEE802154) ? ", 802.15.4 (Zigbee/Thread)" : "");

  unsigned major_rev = chip_info.revision / 100;
  unsigned minor_rev = chip_info.revision % 100;
  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "silicon v%d.%d, ", major_rev, minor_rev);
  if (esp_flash_get_size(NULL, &flash_size) != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Flash size failed");
    return;
  }

  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "%" PRIu32 "MB %s flash\n", flash_size / (uint32_t)(1024 * 1024),
              (chip_info.features & CHIP_FEATURE_EMB_FLASH) ? "embedded" : "external");

  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Min heap %" PRIu32, esp_get_minimum_free_heap_size());
}

/** Check boot fail count; after 3 consecutive failed boots set rescue_layout_this_boot,
 *  or rescue_mode_this_boot if the layout was already reset without a successful boot since.
 *  Call early in app_main, after nvs_flash_init. */
static void check_boot_fail_count(void)
{
  nvs_handle_t h;
  esp_err_t err = nvs_open(NVS_BOOT_NAMESPACE, NVS_READWRITE, &h);
  if (err != ESP_OK)
  {
    ESP_LOGW(TAG, "Cannot open NVS for boot count: %s", esp_err_to_name(err));
    return;
  }

  uint8_t fail_count = 0;
  nvs_get_u8(h, NVS_BOOT_FAIL_KEY, &fail_count); // ignore error, default 0

  fail_count++;
  nvs_set_u8(h, NVS_BOOT_FAIL_KEY, fail_count);
  nvs_commit(h);

  // While an OTA/self-heal is writing SPIFFS, crash-reboots are expected and
  // the interrupted update resumes safely (files are hash-verified, finished
  // ones are skipped). Raise the rescue bar so those crashes don't wipe the
  // user's settings; keep a higher ceiling as the bricking-loop safety valve.
  uint8_t threshold = manifest_get_ota_in_progress()
                          ? BOOT_FAIL_THRESHOLD_DURING_OTA
                          : BOOT_FAIL_THRESHOLD;

  if (fail_count > threshold) // at least threshold failed boots, next one resets settings
  {
    // A crashing screen layout (LittleFS file) survives an NVS wipe, so reset it
    // first and keep the settings; wipe NVS only if the device still fails.
    uint8_t stage = 0;
    nvs_get_u8(h, NVS_RESCUE_STAGE_KEY, &stage); // ignore error, default 0
    if (stage == 0)
    {
      rescue_layout_this_boot = 1;
      ESP_LOGW(TAG, "Auto-rescue: %u failed boots, resetting screen layout (settings kept)", (unsigned)fail_count);
    }
    else
    {
      rescue_mode_this_boot = 1;
      ESP_LOGW(TAG, "Auto-rescue: %u failed boots after layout reset, entering rescue mode (erase NVS, keep WiFi and POH)", (unsigned)fail_count);
    }
    auth_erase(); // the multi-restart reset is how an owner removes a forgotten access password
    ESP_LOGW(TAG, "Auto-rescue: access password removed");
    nvs_set_u8(h, NVS_RESCUE_STAGE_KEY, stage == 0 ? 1 : 0);
    nvs_set_u8(h, NVS_BOOT_FAIL_KEY, 0); // reset after entering rescue
    nvs_commit(h);
  }
  else
  {
    ESP_LOGI(TAG, "Boot fail count: %u/%u", (unsigned)fail_count, (unsigned)threshold);
  }
  nvs_close(h);
}

/** Clear boot fail count on successful boot.
 *  Called by the BOOT_SUCCESS_DELAY_SEC one-shot timer armed at startup. */
static void clear_boot_fail_count(void)
{
  nvs_handle_t h;
  if (nvs_open(NVS_BOOT_NAMESPACE, NVS_READWRITE, &h) != ESP_OK)
    return;
  nvs_set_u8(h, NVS_BOOT_FAIL_KEY, 0);
  nvs_set_u8(h, NVS_RESCUE_STAGE_KEY, 0);
  nvs_commit(h);
  nvs_close(h);
  ESP_LOGI(TAG, "Boot success: cleared fail count");
}

static esp_timer_handle_t s_boot_success_timer = NULL;

static void boot_success_timer_cb(void *arg)
{
  (void)arg;
  clear_boot_fail_count();
  if (s_boot_success_timer)
  {
    esp_timer_delete(s_boot_success_timer);
    s_boot_success_timer = NULL;
  }
}

/** Wipe the NVS partition so stale pages are actually reclaimed, then write
 *  back only WiFi and board revision (already loaded in RAM). POH lives in
 *  settings.local on LittleFS and is not touched. Other keys stay absent and
 *  fall back to compile-time defaults on the next boot.
 *  If the erase fails, fall back to overwriting the settings table in place. */
static void rescue_erase_nvs(void)
{
  ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Rescue: erasing NVS partition to reclaim pages");

  esp_err_t err = nvs_flash_deinit();
  if (err != ESP_OK && err != ESP_ERR_NVS_NOT_INITIALIZED)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Rescue NVS deinit failed: %s", esp_err_to_name(err));
  }

  err = nvs_flash_erase();
  if (err != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Rescue NVS erase failed: %s", esp_err_to_name(err));
    write_nvs_parameters();
    return;
  }

  err = nvs_flash_init();
  if (err != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Rescue NVS re-init failed: %s", esp_err_to_name(err));
    return;
  }

  nvs_handle_t h;
  err = nvs_open(EEPROM_NAMESPACE, NVS_READWRITE, &h);
  if (err != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Rescue NVS reopen failed: %s", esp_err_to_name(err));
    return;
  }

  esp_err_t set_err;
  if ((set_err = nvs_set_str(h, "wifi_ssid", eeprom_wifi_ssid)) != ESP_OK)
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Rescue restore wifi_ssid: %s", esp_err_to_name(set_err));
  if ((set_err = nvs_set_str(h, "wifi_pass", eeprom_wifi_pass)) != ESP_OK)
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Rescue restore wifi_pass: %s", esp_err_to_name(set_err));
  if ((set_err = nvs_set_u8(h, "board_rev", eeprom_board_rev)) != ESP_OK)
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Rescue restore board_rev: %s", esp_err_to_name(set_err));

  err = nvs_commit(h);
  nvs_close(h);
  if (err != ESP_OK)
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Rescue restore commit failed: %s", esp_err_to_name(err));
  else
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Rescue: restored WiFi and board_rev after NVS erase");
}

void startup_read_eeprom(void)
{
  esp_err_t err;

  // 1. Initialize NVS (unchanged)
  err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "NVS truncated, erasing");
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);

  nvs_handle_t nvs_handle;
  err = nvs_open(EEPROM_NAMESPACE, NVS_READONLY, &nvs_handle);

  if (err != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "NVS open %s: %s", EEPROM_NAMESPACE, esp_err_to_name(err));
    // Consider setting default values here if NVS isn't available
    // set_default_parameters(); // Example function call
  }
  else
  {
    err = nvs_get_u8(nvs_handle, "board_rev", &eeprom_board_rev);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND)
    {
      ESP_LOG_WEB(ESP_LOG_WARN, TAG, "NVS Read Error eeprom_board_rev: %s", esp_err_to_name(err));
    }
    apply_board_rev_label();

    /* Migration: POH used to live in NVS. Keep a copy in RAM until
     * settings.local is loaded (and the NVS key is erased) after LittleFS mounts. */
    err = nvs_get_u32(nvs_handle, "poh", &eeprom_poh);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND)
    {
      ESP_LOG_WEB(ESP_LOG_WARN, TAG, "NVS Read Error poh: %s", esp_err_to_name(err));
    }

    for (int i = 0; i < SETTINGS_COUNT; i++)
    {
      const nvs_setting_t *s = &settings_table[i];

      // In rescue mode, read only WiFi credentials; other keys stay at in-RAM defaults.
      if ((rescuemode == 1 || rescue_mode_this_boot) && i > 1)
        continue;

      err = nvs_read_setting(nvs_handle, s);

      if (err == ESP_ERR_NVS_INVALID_LENGTH && s->type == SETTING_TYPE_U32)
      {
        /* Special case for pwm_frequency migration */
        uint16_t val16;
        if (nvs_get_u16(nvs_handle, s->key, &val16) == ESP_OK)
        {
          *(uint32_t *)s->ptr = val16;
          err = ESP_OK;
        }
      }

      if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND)
      {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "NVS Read Error %s: %s", s->key, esp_err_to_name(err));
      }
    }

    if (rescuemode == 1 || rescue_mode_this_boot)
    {
      // WiFi + board_rev were read from NVS above; POH is in settings.local (or RAM from NVS migration).
      // Layout file is deleted after LittleFS mounts.
      screen_layout_apply_factory_defaults(&eeprom_screen_layout);
      screen_layout_sync_legacy_eeprom(&eeprom_screen_layout);
      strcpy(my_lat, eeprom_lat);
      strcpy(my_lon, eeprom_lon);
      strcpy(my_timezone, eeprom_timezone);
      migrate_schedule_from_legacy();

      nvs_close(nvs_handle);
      rescue_erase_nvs();
      return;
    }

    // Synchronize global variables from NVS strings
    strcpy(my_lat, eeprom_lat);
    strcpy(my_lon, eeprom_lon);
    strcpy(my_timezone, eeprom_timezone);

    if (eeprom_pwm_frequency < PWM_MIN_FREQUENCY_HZ)
      eeprom_pwm_frequency = PWM_MIN_FREQUENCY_HZ;
    if (eeprom_pwm_frequency > PWM_MAX_FREQUENCY_HZ)
      eeprom_pwm_frequency = PWM_MAX_FREQUENCY_HZ;

    // A slider level (p68) only stands while p23 is still the value it set. Older firmware
    // (after a downgrade) or a restored backup that changed p23 wins over it.
    for (int i = 0; i < 2; i++)
      if (eeprom_brightness_level[i] != BRIGHTNESS_LEVEL_UNSET &&
          (eeprom_brightness_level[i] > 100 || eeprom_brightness_LED[i] != eeprom_brightness_level_p23[i]))
        eeprom_brightness_level[i] = BRIGHTNESS_LEVEL_UNSET;

    // 30 ms/px (brief default) was twice as fast as intended; 65 ms beats
    // the panel refresh. Custom values are left alone.
    if (eeprom_scroll_delay == 65 || eeprom_scroll_delay == 30)
    {
      uint8_t from = eeprom_scroll_delay;
      eeprom_scroll_delay = 60;
      ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Migrated scroll delay %ums -> 60ms", (unsigned)from);
      write_nvs_parameters();
    }
    if (eeprom_scroll_engine > SCROLL_ENGINE_FRIXOS)
      eeprom_scroll_engine = SCROLL_ENGINE_FRIXOS;

    // Load display schedule from JSON; migrate from legacy params if absent
    if (eeprom_disp_sched[0] != '\0')
        parse_display_schedule(eeprom_disp_sched);
    else
        migrate_schedule_from_legacy();

    if (eeprom_disp_sched_aux[0] != '\0')
        parse_display_schedule_aux(eeprom_disp_sched_aux);
    else
        display_schedule_aux_count = 0;

    // Close NVS
    nvs_close(nvs_handle);

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "HTTPD_MAX_REQ_HDR_LEN=%u",
                (unsigned)CONFIG_HTTPD_MAX_REQ_HDR_LEN);

    // 5. Log final parameters
    ESP_LOG_WEB(ESP_LOG_INFO, TAG,
                "Final params:\n"
                "  Network:     hostname=%s, wifi_ssid=%s, wifi_start=%u, wifi_end=%u\n"
                "  Location:    lat=%s, lon=%s, tz=%s\n"
                "  Fonts:       day=%s, night=%s\n"
                "  Display:     dim=%u, F=%u, 12h=%u, q_scr=%u, q_wea=%u, lead_zero=%u, dots_breathe=%u, filter=[%u,%u]\n"
                "  Message:     rgb=([%u,%u,%u],[%u,%u,%u]), font=%u, offset=(%u,%u), rot=%u, mirror=%u, grid=%u\n"
                "  Message txt: %s\n"
                "  UI:          update=%u, dark=%u, lang=%u, scroll_dly=%u, scroll_speed=%u\n"
                "  Brightness:  led=[%u,%u], lux_sens=%.1f, lux_thresh=%.1f\n"
                "  HomeAssist:  url=%s, ha_refresh=%u (token redacted)\n"
                "  Stock:       stock_refresh=%u (key redacted)\n"
                "  Dexcom:      region=%u, refresh=%u, high=%u, low=%u\n"
                "  Libre:       region=%u, ns_url=%s\n"
                "  CGM:         username=%s, validity=%u, sec_time=%u, sec_cgm=%u, unit=%u (password redacted)\n"
                "  PWM:         freq=%u, max_power=%u, board_rev=%u, poh=%u",
                eeprom_hostname, eeprom_wifi_ssid, eeprom_wifi_start, eeprom_wifi_end,
                eeprom_lat, eeprom_lon, eeprom_timezone,
                eeprom_font[0], eeprom_font[1],
                eeprom_dim_mode, eeprom_fahrenheit, eeprom_12hour,
                eeprom_quiet_scroll, eeprom_quiet_weather,
                eeprom_show_leading_zero, eeprom_dots_breathe,
                eeprom_color_filter[0], eeprom_color_filter[1],
                eeprom_msg_red[0], eeprom_msg_green[0], eeprom_msg_blue[0],
                eeprom_msg_red[1], eeprom_msg_green[1], eeprom_msg_blue[1],
                eeprom_msg_font,
                eeprom_ofs_x, eeprom_ofs_y, eeprom_rotation, eeprom_mirroring,
                eeprom_show_grid,
                eeprom_message,
                eeprom_update_firmware, eeprom_dark_theme, eeprom_language, eeprom_scroll_delay, eeprom_scroll_speed,
                eeprom_brightness_LED[0], eeprom_brightness_LED[1],
                eeprom_lux_sensitivity, eeprom_lux_threshold,
                eeprom_ha_url, eeprom_ha_refresh_mins,
                eeprom_stock_refresh_mins,
                eeprom_dexcom_region, eeprom_glucose_refresh, eeprom_glucose_high, eeprom_glucose_low,
                eeprom_libre_region, eeprom_ns_url,
                eeprom_glucose_username, glucose_validity_duration, eeprom_sec_time, eeprom_sec_cgm, eeprom_glucose_unit,
                eeprom_pwm_frequency, eeprom_max_power, eeprom_board_rev, eeprom_poh);
  }

} // end startup_read_eeprom

static bool nvs_is_full(esp_err_t err)
{
  return err == ESP_ERR_NVS_NOT_ENOUGH_SPACE || err == ESP_ERR_NVS_NO_FREE_PAGES;
}

static esp_err_t write_nvs_settings(nvs_handle_t nvs_handle)
{
  if (eeprom_pwm_frequency == 133)
    eeprom_pwm_frequency = 200;

  esp_err_t first_err = ESP_OK;
  for (int i = 0; i < SETTINGS_COUNT; i++)
  {
    const nvs_setting_t *s = &settings_table[i];

    if (manufacturer_mode && strcmp(s->key, "hostname") == 0)
      continue;

    esp_err_t err = nvs_write_setting(nvs_handle, s);
    if (err != ESP_OK)
    {
      ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "NVS Write Error %s: %s", s->key, esp_err_to_name(err));
      if (first_err == ESP_OK)
        first_err = err;
      if (nvs_is_full(err))
        return err;
    }
  }

  esp_err_t err = nvs_set_u8(nvs_handle, "board_rev", eeprom_board_rev);
  if (err != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "NVS Write Error board_rev: %s", esp_err_to_name(err));
    if (first_err == ESP_OK)
      first_err = err;
    if (nvs_is_full(err))
      return err;
  }

  err = nvs_commit(nvs_handle);
  if (err != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to commit NVS data: %s", esp_err_to_name(err));
    return err;
  }
  if (first_err == ESP_OK)
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Parameters saved to NVS successfully");
  return first_err;
}

/** Wipe the NVS partition and rewrite current RAM settings plus board_rev and
 *  OTA flags. One-shot: if the live dataset still does not fit, return the error. */
static esp_err_t nvs_reformat_and_rewrite(void)
{
  uint32_t gen = manifest_get_applied_generation();
  bool ota_in_prog = manifest_get_ota_in_progress();
  bool self_heal = manifest_get_self_heal_pending();

  ESP_LOG_WEB(ESP_LOG_WARN, TAG, "NVS full; erasing partition and rewriting settings from RAM");

  esp_err_t err = nvs_flash_deinit();
  if (err != ESP_OK && err != ESP_ERR_NVS_NOT_INITIALIZED)
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "NVS deinit failed: %s", esp_err_to_name(err));

  err = nvs_flash_erase();
  if (err != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "NVS erase failed: %s", esp_err_to_name(err));
    return err;
  }

  err = nvs_flash_init();
  if (err != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "NVS re-init failed: %s", esp_err_to_name(err));
    return err;
  }

  nvs_handle_t h;
  err = nvs_open(EEPROM_NAMESPACE, NVS_READWRITE, &h);
  if (err != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "NVS reopen after erase failed: %s", esp_err_to_name(err));
    return err;
  }

  err = write_nvs_settings(h);
  nvs_close(h);

  manifest_set_applied_generation(gen);
  manifest_set_ota_in_progress(ota_in_prog);
  manifest_set_self_heal_pending(self_heal);
  return err;
}

esp_err_t write_nvs_parameters(void)
{
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
  {
    err = nvs_reformat_and_rewrite();
  }
  else if (err != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "nvs_flash_init: %s", esp_err_to_name(err));
    return err;
  }
  else
  {
    nvs_handle_t nvs_handle;
    err = nvs_open(EEPROM_NAMESPACE, NVS_READWRITE, &nvs_handle);
    if (err != ESP_OK)
    {
      ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Error opening NVS handle: %s", esp_err_to_name(err));
      return err;
    }

    err = write_nvs_settings(nvs_handle);
    nvs_close(nvs_handle);
    if (nvs_is_full(err))
      err = nvs_reformat_and_rewrite();
  }

  if (err != ESP_OK)
    return err;

  esp_err_t layout_err = screen_layout_file_save();
  if (layout_err == ESP_ERR_INVALID_STATE)
    return err; // LittleFS not mounted yet (early boot / rescue NVS rewrite)
  if (layout_err != ESP_OK)
    return layout_err;

  return err;
}

double ltr303_get_frixos_lux()
{
  uint16_t ch0 = 0, ch1 = 0;
  if (!ltr303_get_data(&ltr_dev, &ch0, &ch1))
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "LTR303 Failed reading data. Error=%d", ltr303_get_error(&ltr_dev));
  };

  double lux = 0.0;
  // get reading from ALS sensor
  ltr303_get_lux(ltr303_gain, ltr303_integration_time, ch0, ch1, &lux);
  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "LTR303 reading: %.2lf = %d, %d", lux, ch0, ch1);
  return lux;
}

void startup_ltr303(void)
{

  // 3) Initialize the LTR303 device with new driver
  ltr303_init(&ltr_dev, i2c_bus, LTR303_DEFAULT_I2C_ADDR);

  // 4) Check if device is present
  if (!ltr303_begin(&ltr_dev))
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "LTR303 not responding!");
    return;
  }

  // 5) Power up sensor
  ltr303_set_power_up(&ltr_dev);

  // set gain
  ltr303_set_control(&ltr_dev, ltr303_gain, true, true);
  // Set measurement rate (integrationTime=3 => 400ms, measurementRate=3 => 500ms)
  ltr303_set_measurement_rate(&ltr_dev, 3, 3);

  uint8_t part_id = 0;
  if (ltr303_get_part_id(&ltr_dev, &part_id))
  {
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "LTR 303 available, ID %d", part_id);
  }
  else
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "LTR 303 not available");
  }
}

// OTA progress callback function
void ota_progress_callback(int progress, const char *message)
{
  // don't really care to have any updates; this feels superfluous anyway, should kill it at some point
  // ESP_LOG_WEB(ESP_LOG_INFO, TAG, "OTA Progress: %d%% - %s", progress, message);
}

static void nvs_erase_poh_key(void)
{
  nvs_handle_t h;
  if (nvs_open(EEPROM_NAMESPACE, NVS_READWRITE, &h) != ESP_OK)
    return;
  if (nvs_erase_key(h, "poh") == ESP_OK)
    nvs_commit(h);
  nvs_close(h);
}

static esp_err_t settings_local_save(void)
{
  FILE *f = fopen(SETTINGS_LOCAL_TMP_PATH, "w");
  if (!f)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Cannot write %s", SETTINGS_LOCAL_TMP_PATH);
    return ESP_FAIL;
  }

  int n = fprintf(f, "# Local device settings (not shipped by OTA)\npoh=%" PRIu32 "\n", eeprom_poh);
  fclose(f);
  if (n < 0)
  {
    remove(SETTINGS_LOCAL_TMP_PATH);
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed writing %s", SETTINGS_LOCAL_TMP_PATH);
    return ESP_FAIL;
  }

  remove(SETTINGS_LOCAL_PATH);
  if (rename(SETTINGS_LOCAL_TMP_PATH, SETTINGS_LOCAL_PATH) != 0)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Cannot install %s", SETTINGS_LOCAL_PATH);
    remove(SETTINGS_LOCAL_TMP_PATH);
    return ESP_FAIL;
  }

  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "POH saved to %s: %" PRIu32 " hours", SETTINGS_LOCAL_PATH, eeprom_poh);
  return ESP_OK;
}

static void settings_local_load(void)
{
  FILE *f = fopen(SETTINGS_LOCAL_PATH, "r");
  bool from_file = false;
  if (f)
  {
    char line[64];
    while (fgets(line, sizeof(line), f))
    {
      char *s = line;
      while (*s == ' ' || *s == '\t')
        s++;
      if (*s == '#' || *s == '\0' || *s == '\n' || *s == '\r')
        continue;
      if (strncmp(s, "poh=", 4) == 0)
      {
        eeprom_poh = (uint32_t)strtoul(s + 4, NULL, 10);
        from_file = true;
      }
    }
    fclose(f);
  }

  current_poh = eeprom_poh;
  last_poh_save = time(NULL);

  if (!from_file)
  {
    if (settings_local_save() != ESP_OK)
      return; // keep the NVS copy until the file write succeeds
  }
  else
  {
    poh_from_settings_local = true;
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "POH %" PRIu32 " from %s", eeprom_poh, SETTINGS_LOCAL_PATH);
  }

  nvs_erase_poh_key();
}

void poh_reset_for_manufacturer_mode(void)
{
  if (poh_from_settings_local)
    return;
  if (current_poh == 0 && eeprom_poh == 0)
    return;
  current_poh = 0;
  eeprom_poh = 0;
  if (settings_local_save() == ESP_OK)
    last_poh_save = time(NULL);
  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "POH reset to 0 (manufacturer mode)");
}

// POH timer callback function - called every hour
void poh_timer_callback(void *arg)
{
  if (manufacturer_mode)
    return;

  current_poh++;
  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "POH incremented to %u hours", current_poh);

  time_t now = time(NULL);
  if (now - last_poh_save < 8 * 3600)
    return;

  eeprom_poh = current_poh;
  if (settings_local_save() == ESP_OK)
    last_poh_save = now;
}

void startup_spiffs()
{

  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Mounting LittleFS filesystem...");
  // LittleFS replaced SPIFFS in fw 70. Same partition and the same "/spiffs"
  // VFS prefix (every file path in the firmware keeps working). On the first
  // boot after upgrading from a SPIFFS firmware the mount fails (the
  // partition still holds SPIFFS data) and format_if_mount_failed wipes it -
  // that wipe is deliberate: it is what frees devices whose SPIFFS was too
  // full/fragmented to ever write an update again. The file set is
  // re-downloaded below via self-heal against the signed manifest.
  esp_vfs_littlefs_conf_t conf = {
      .base_path = "/spiffs",         // keep the historic VFS mount point
      .partition_label = "spiffs",    // same data partition as before
      .format_if_mount_failed = true, // first boot after SPIFFS: format
      .dont_mount = false,
  };

  esp_err_t ret = esp_vfs_littlefs_register(&conf);

  if (ret != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Couldn't mount LittleFS filesystem");
  }
  else
  {
    size_t total = 0, used = 0;
    ret = esp_littlefs_info(conf.partition_label, &total, &used);
    if (ret != ESP_OK)
      ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Failed to get LittleFS partition information (%i)", ret);
    else
      ESP_LOG_WEB(ESP_LOG_INFO, TAG, "LittleFS mounted ok: total: %d used: %d", total, used);

    // Empty or freshly-formatted filesystem (no stored manifest): flag
    // self-heal so the OTA task re-downloads the full verified file set as
    // soon as WiFi is up, instead of waiting for the next update check.
    // Dev builds that must keep a locally flashed UI set DISABLE_AUTO_OTA=1,
    // which stops the OTA task before it touches any file.
    struct stat st;
    if (stat(MANIFEST_PATH, &st) != 0)
    {
      ESP_LOG_WEB(ESP_LOG_WARN, TAG, "No stored manifest (fresh filesystem) - scheduling self-heal");
      manifest_set_self_heal_pending(true);
    }
  }

  // register the filesystem with LVGL so we can open files
  lv_fs_posix_init();
}

void startup_threads()
{
  // Create a task, pinned to core 1, to take care of display stuff
  xTaskCreatePinnedToCore(
      display_task,   /* Task function. */
      "display_task", /* name of task, from f-display.c */
      6656,           /* 4452 B peak measured on fw 72 + 25% + 1 KB */
      NULL,           /* parameter of the task */
      4,              /* above wifi_task so a 1 s notify cannot preempt a blit */
      NULL,           /* Task handle to keep track of created task */
      1);             /* ping to the APP core */

  // Create a task on APP_CPU (core 1) to handle Internet/Web background work.
  // Heavy TLS HTTP fetches (weather, location, OTA report) happen here so they
  // don't compete with WiFi/lwIP/httpd on PRO_CPU (core 0).
  xTaskCreatePinnedToCore(
      wifi_task,
      "wifi_task",
      7168,
      NULL,
      3,
      NULL,
      1); // APP_CPU
}

void startup_poh_timer()
{
  // Create POH timer
  esp_timer_create_args_t poh_timer_args = {
      .callback = &poh_timer_callback,
      .name = "poh_timer"};

  esp_timer_handle_t poh_timer;
  esp_err_t err = esp_timer_create(&poh_timer_args, &poh_timer);
  if (err != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to create POH timer: %s", esp_err_to_name(err));
    return;
  }

  // Start POH timer - runs every hour (3600 seconds = 3600000000 microseconds)
  err = esp_timer_start_periodic(poh_timer, 3600000000ULL);
  if (err != ESP_OK)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to start POH timer: %s", esp_err_to_name(err));
    esp_timer_delete(poh_timer);
    return;
  }

  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "POH timer started - will increment every hour, save every 8 hours");
}

void app_main(void)
{
  ESP_LOGI(TAG, "Starting Frixos application...");
  ESP_LOGI(TAG, "Initial free heap: %lu bytes", esp_get_free_heap_size());

  // Initialize NVS early for boot fail count (before anything that can crash)
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
  {
    ESP_LOGW(TAG, "NVS partition needs format. Erasing and re-initializing.");
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);

  check_boot_fail_count();

  // warn level for the serial log; the web log is still going to show INFO and below.
  esp_log_level_set("*", ESP_LOG_INFO);

  // Initialize the circular log buffer
  if (!init_circular_log(&weblog, DEFAULT_LOG_BUFFER_SIZE))
  {
    // Handle initialization failure, perhaps by trying a smaller size or disabling web logging
    ESP_LOGE(TAG, "Weblog initialization failed. Web logging might be unavailable.");
    // Try with a smaller buffer size
    if (!init_circular_log(&weblog, 512))
    {
      ESP_LOGE(TAG, "Weblog initialization failed even with smaller buffer. Disabling web logging.");
    }
  }
  else
  {
    ESP_LOGI(TAG, "Weblog initialized successfully with buffer size %d", DEFAULT_LOG_BUFFER_SIZE);
  }

  ESP_LOGI(TAG, "Free heap after weblog init: %lu bytes", esp_get_free_heap_size());

  init_buffer_management();
  ESP_LOGI(TAG, "Buffer management initialized successfully");
  ESP_LOGI(TAG, "Free heap after buffer management init: %lu bytes", esp_get_free_heap_size());

  // Initialize the default event loop
  ESP_ERROR_CHECK(esp_event_loop_create_default());

  http_mutex = xSemaphoreCreateMutex(); // create a mutex for "important" http operations

  f_reboot_capture(); // before anything else can restart
  startup_diags();

  startup_read_eeprom();
  startup_ltr303();
  startup_lcd();
  startup_lvgl();
  startup_spiffs();
  settings_local_load();
  if (rescue_mode_this_boot || rescuemode == 1)
  {
    screen_layout_file_remove();
  }
  else
  {
    if (rescue_layout_this_boot)
    {
      ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Auto-rescue: repeated failed boots, resetting screen layout to factory defaults");
      screen_layout_file_remove(); // the load below then falls back to the factory layout
    }
    screen_layout_file_load();
    if (eeprom_screen_layout.scroll_delay == 65 || eeprom_screen_layout.scroll_delay == 30)
    {
      uint8_t from = eeprom_screen_layout.scroll_delay;
      eeprom_screen_layout.scroll_delay = 60;
      eeprom_scroll_delay = 60;
      ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Migrated layout scroll delay %ums -> 60ms", (unsigned)from);
      write_nvs_parameters();
    }
  }
  startup_integrations();
  startup_display();
  startup_threads();   // threads need to start before provisioning, if we want a functioning display
  startup_poh_timer(); // start POH timer

  provision_init();                                   // start wifi connection or provisioning
  f_ota_verify();                                     // so far so good; finalize the last OTA update (if any)
  f_ota_set_progress_callback(ota_progress_callback); // Set up OTA progress callback
  vTaskDelay(pdMS_TO_TICKS(4000));                    // Wait 4 seconds for tasks to initialize
  if (rescue_mode_this_boot)
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Auto-rescue reset complete, rebooting for clean startup");
    set_scroll_message("Settings reset, restarting...");
    vTaskDelay(pdMS_TO_TICKS(2000));
    f_reboot_restart("rescue", NULL);
  }
  if (rescue_layout_this_boot)
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Auto-rescue layout reset complete, rebooting");
    set_scroll_message("Layout reset, restarting...");
    vTaskDelay(pdMS_TO_TICKS(2000));
    f_reboot_restart("rescue_layout", NULL);
  }
  startup_led_pwm();
  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Startup complete");
  ssl_startup_gate_open();

  // Start 120s success timer: clear boot fail count on successful run
  esp_timer_handle_t success_timer = NULL;
  esp_timer_create_args_t success_args = {
      .callback = boot_success_timer_cb,
      .name = "boot_success"};
  if (esp_timer_create(&success_args, &success_timer) == ESP_OK)
  {
    s_boot_success_timer = success_timer;
    esp_timer_start_once(success_timer, BOOT_SUCCESS_DELAY_SEC * 1000000ULL);
  }
}
