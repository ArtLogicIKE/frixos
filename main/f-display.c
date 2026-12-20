//
// display-related functions
//
// This module handles:
// - Display initialization and management
// - Time display with digit sprites
// - Weather and moon phase display
// - Message scrolling and centering (messages that fit in the centered area are static, otherwise scroll)
// - Display brightness control based on ambient light
// - Integration status display (Dexcom glucose, etc.)

#include "frixos.h"
#include "f-reboot.h"
#include "f-display.h"
#include "f-pwm.h"
#include "f-time.h"
#include "f-wifi.h"
#include "f-settings.h"
#include "f-integrations.h"
#include "f-dexcom.h"
#include "f-graph.h"
#include "f-wu.h"
#include "f-luxlog.h"

#include "time.h"
#include "math.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "esp_debug_helpers.h"
#include "esp_cpu_utils.h"
#include "esp_memory_utils.h"
#include "esp_lcd_st7735.h"
#include <unistd.h>
#include "lvgl.h"
// Exported by LVGL but only declared in its private headers.
void lv_image_header_cache_drop(const void *src);

/* Bitmap fonts have unused rows above glyphs inside line_height; trim bg only, not text.
 * Keep in sync with SCREEN_LABEL_BG_TOP_TRIM in spiffs/index.js. */
#define LABEL_BG_TOP_TRIM 2

static const char *TAG = "f-display";
char days[][10] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
char months[][4] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// Language-specific translations
// Language index: 0=en, 1=de, 2=fr, 3=it, 4=pt, 5=sv, 6=da, 7=pl, 8=es
static const char *greetings[9][4] = {
    // English
    {"Good Morning", "Good Afternoon", "Good Evening", "Good Night"},
    // German
    {"Guten Morgen", "Guten Nachmittag", "Guten Abend", "Gute Nacht"},
    // French
    {"Bonjour", "Bon Après-midi", "Bonsoir", "Bonne Nuit"},
    // Italian
    {"Buongiorno", "Buon Pomeriggio", "Buonasera", "Buona Notte"},
    // Portuguese
    {"Bom Dia", "Boa Tarde", "Boa Noite", "Boa Noite"},
    // Swedish
    {"God Morgon", "God Eftermiddag", "God Kväll", "God Natt"},
    // Danish
    {"God Morgen", "God Eftermiddag", "God Aften", "God Nat"},
    // Polish
    {"Dzień Dobr", "Dzień Dobr", "Dobry Wieczór", "Dobranoc"},
    // Spanish
    {"Buenos Días", "Buenas Tardes", "Buenas Noches", "Buenas Noches"}};

static const char *day_names[9][7] = {
    // English
    {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"},
    // German
    {"Son", "Mon", "Die", "Mit", "Don", "Fre", "Sam"},
    // French
    {"Dim", "Lun", "Mar", "Mer", "Jeu", "Ven", "Sam"},
    // Italian
    {"Dom", "Lun", "Mar", "Mer", "Gio", "Ven", "Sab"},
    // Portuguese
    {"Dom", "Seg", "Ter", "Qua", "Qui", "Sex", "Sab"},
    // Swedish
    {"Sön", "Mån", "Tis", "Ons", "Tor", "Fre", "Lör"},
    // Danish
    {"Søn", "Man", "Tir", "Ons", "Tor", "Fre", "Lør"},
    // Polish
    {"Nie", "Pon", "Wt", "Śr", "Czw", "Pt", "Sob"},
    // Spanish
    {"Dom", "Lun", "Mar", "Mié", "Jue", "Vie", "Sáb"}};

static const char *month_names[9][12] = {
    // English
    {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"},
    // German
    {"Jan", "Feb", "Mär", "Apr", "Mai", "Jun", "Jul", "Aug", "Sep", "Okt", "Nov", "Dez"},
    // French
    {"Jan", "Fév", "Mar", "Avr", "Mai", "Jun", "Jul", "Aoû", "Sep", "Oct", "Nov", "Déc"},
    // Italian
    {"Gen", "Feb", "Mar", "Apr", "Mag", "Giu", "Lug", "Ago", "Set", "Ott", "Nov", "Dic"},
    // Portuguese
    {"Jan", "Fev", "Mar", "Abr", "Mai", "Jun", "Jul", "Ago", "Set", "Out", "Nov", "Dez"},
    // Swedish
    {"Jan", "Feb", "Mar", "Apr", "Maj", "Jun", "Jul", "Aug", "Sep", "Okt", "Nov", "Dec"},
    // Danish
    {"Jan", "Feb", "Mar", "Apr", "Maj", "Jun", "Jul", "Aug", "Sep", "Okt", "Nov", "Dec"},
    // Polish
    {"Sty", "Lut", "Mar", "Kwi", "Maj", "Cze", "Lip", "Sie", "Wrz", "Paź", "Lis", "Gru"},
    // Spanish
    {"Ene", "Feb", "Mar", "Abr", "May", "Jun", "Jul", "Ago", "Sep", "Oct", "Nov", "Dic"}};
char msg_scrolling[SCROLL_MSG_LENGTH]; // scrolling message text
double lux = 0;
// Include the generated sprite sheet image
lv_obj_t *img_digits_sprite = NULL,
         *img_digits_sprite_aux = NULL,
         *img_weather = NULL,
         *img_moon = NULL,
         *img_ampm = NULL,
         *img_logo = NULL,
         *img_glucose = NULL,
         *img_glucose_trend = NULL,
         *img_wifi = NULL,
         *img_mgdl = NULL,
         *img_mgdl_aux = NULL;

lv_obj_t *label_msg_clip = NULL; // message box; children scroll inside
lv_obj_t *label_msg = NULL;
lv_obj_t *label_msg_loop = NULL; // second label for seamless infinite scrolling
lv_obj_t *label_static[SCREEN_STATIC_TEXT_COUNT] = {NULL};

// User JPG icons: one lv_image per slot, pointed at S:/icon<N>.jpg. Static images
// kept in flash and decoded on draw (LV cache is 0), so no bitmap is held in RAM.
// icon_src_ok[i] caches whether icon<i+1>.jpg exists (refreshed in display_changed)
// so the hot visibility path doesn't stat SPIFFS every loop.
lv_obj_t *img_icon[SCREEN_ICON_COUNT] = {NULL};
static bool icon_src_ok[SCREEN_ICON_COUNT] = {false};

// Generic graph widget canvas (RGB565). The buffer is lazily (re)allocated at
// the configured width x height to keep heap pressure low — important when the
// graph coincides with a heavy TLS fetch (e.g. CGM). Realloc only happens on
// the display task under the LVGL lock, so it never races the renderer.
lv_obj_t *graph_canvas = NULL;
static uint8_t *graph_canvas_buf = NULL;
// Set by display_changed() so the next update_graph() redraws immediately on a
// config edit instead of waiting for the next sample.
static bool graph_force_redraw = false;
lv_obj_t *label_digit = NULL;
lv_obj_t *label_digit_aux = NULL;
static lv_obj_t *label_degree = NULL;
static lv_obj_t *label_degree_aux = NULL;
/** Degree unit glyph (°C or °F from the digit strip) shown after a weather temperature. */
static lv_obj_t *img_unit = NULL;
static lv_obj_t *img_unit_aux = NULL;

// Define digit width & height (adjust based on actual sprite sheet)
#define DIGIT_WIDTH 18          // Width of each digit in the sprite sheet
#define DIGIT_HEIGHT 36         // Height of each digit
#define SPRITE_SHEET_COLUMNS 10 // Number of digits in the sprite sheet
/** Minus sign: an 11th glyph after the 9 in the strip. A 10-glyph strip has nothing there,
 *  so the slot just stays empty. */
#define DIGIT_MINUS 10
/** Degree units after the minus: °C and °F glyphs (ring on top, letter below). A strip
 *  narrower than DIGIT_UNIT_GLYPHS glyphs keeps the white text degree sign instead. */
#define DIGIT_DEG_C 11
#define DIGIT_DEG_F 12
#define DIGIT_UNIT_GLYPHS 13
/** Largest whole part shown with one decimal when negative (the minus needs digit[0]). */
#define VALUE_MAX_WHOLE_NEG 99
/** Free pixels between decimal dot and adjacent digit glyphs (mmol/L glucose display). */
#define MMOL_DECIMAL_SIDE_GAP_PX 1
/** If LVGL has not laid out the dot image yet, assume this width (typical theme dot). */
#define MMOL_DOT_WIDTH_FALLBACK_PX 4
/** Vertical offset of the decimal dot from the top of the digits (weather/HA one-decimal values). */
#define VALUE_DECIMAL_DOT_Y_PX 30
/** Largest whole-number part a weather/HA value shows (three digits). */
#define VALUE_MAX_WHOLE 999
/** Input cap before scaling to tenths, so a huge state string cannot overflow the int conversion. */
#define VALUE_PARSE_CAP 9999.0
/** Tenths per whole unit, for the one-decimal weather/HA readout. */
#define TENTHS_PER_UNIT 10
/** Gap between the right edge of digit slot 2 and the glucose unit label (standalone widget). */
#define GLUCOSE_WIDGET_UNIT_GAP_AFTER_DIGIT2 3
/** Trim leading space for standalone mmol/L glucose (pixels). */
#define GLUCOSE_WIDGET_MMOL_LEADING_TRIM_PX 2
/** Right edge of the time digits, relative to the time widget x. */
#define TIME_SLOT_RIGHT_PX 78
/** Width of the glucose unit sprite (img_mgdl, 12x24). */
#define GLUCOSE_UNIT_W_PX 12
/** Gap between the glucose value and its unit inside the time slot. */
#define GLUCOSE_UNIT_GAP_PX 1
/** Unit x offset relative to the time widget, so the unit ends at TIME_SLOT_RIGHT_PX. */
#define GLUCOSE_UNIT_X_PX (TIME_SLOT_RIGHT_PX - GLUCOSE_UNIT_W_PX)
/** Right edge (exclusive) of the glucose value, relative to the time widget x. */
#define GLUCOSE_VALUE_RIGHT_PX (GLUCOSE_UNIT_X_PX - GLUCOSE_UNIT_GAP_PX)

#define NUM_DIGITS 4                   // the 4 time digits
#define label_msg_ofs_y (25 + 25 + 14) // y offset for the message label
#define MSG_WIDTH 128                  // width of the message area
#define MSG_EXTRA_WIDTH 0            // extra width for the message area, useful for scolling but bad for centering
#define MSG_CENTER_WIDTH (MSG_WIDTH - MSG_EXTRA_WIDTH) // visible width when message is centered
#define FADE_STEPS 14
#define FADE_INTERVAL 200       // Time between steps in ms
#define MAX_TOKEN_COUNT 100     // Maximum number of tokens to prevent memory issues
#define MAX_FONT_INDEX 5        // Maximum font index (0=8pt .. 4=16pt, 5=5pt tiny)
#define MIN_ANIMATION_TIME 1000 // Minimum animation time in milliseconds

int label_scroll_pos = 0, label_max_pos = MSG_WIDTH;
bool label_scroll_swap = false; // which physical label is leftmost in the scroll belt

// Frixos belt. Each wake moves one pixel, then the next pixel is due one
// scroll delay after that paint. A late loop holds the line instead of
// skipping ahead, so the on-screen gap stays the delay. 10 ms is one FreeRTOS
// tick and divides the 60 ms/px default; the schedule poll stays off a frame
// that will paint inside that tick.
#define SCROLL_LOOP_MS 10
#define SCROLL_BELT_GAP 20
#define SCROLL_CANVAS_MAX_H 24
static int64_t scroll_t0_us = 0;         // time origin of the current message
static int scroll_seed_px = 0;           // belt offset (px) at scroll_t0_us
static int64_t scroll_last_traveled = 0; // pixels already consumed from that origin
static int scroll_last_ipos = 0;         // label-belt fallback offset, (-period, 0]
static bool scroll_last_valid = false;   // false until a message has been placed
static uint8_t *scroll_strip = NULL;     // 1-bit text + gap, rasterized once
static int scroll_strip_w = 0;
static int scroll_strip_stride = 0;      // bytes per row
static int scroll_strip_h = 0;
static int scroll_col = 0;               // strip column at the left of the window
static int scroll_view_w = MSG_WIDTH; // on-screen message box, not always the panel width
static int scroll_view_h = 0;
static int scroll_canvas_w = 0;
static int scroll_canvas_h = 0;
static int scroll_canvas_stride = 0;
static int scroll_ink_y0 = 0; // first row of this message that has glyph pixels
static int scroll_ink_y1 = 0;
static uint8_t scroll_fg_r, scroll_fg_g, scroll_fg_b;
static uint8_t scroll_bg_r, scroll_bg_g, scroll_bg_b;
static uint8_t scroll_canvas_buf[MSG_WIDTH * 2 * SCROLL_CANVAS_MAX_H] __attribute__((aligned(4)));
static lv_obj_t *label_msg_canvas = NULL;
static uint8_t applied_scroll_engine = 0xFF; // engine last configured on the labels
static uint8_t applied_scroll_delay = 0;      // delay baked into the LVGL animation
lv_obj_t *digit_objs[NUM_DIGITS] = {NULL, NULL, NULL, NULL};
lv_obj_t *dots[2] = {NULL, NULL};
lv_obj_t *aux_digit_objs[NUM_DIGITS] = {NULL, NULL, NULL, NULL};
lv_obj_t *aux_dots[2] = {NULL, NULL};

/* LCD IO and panel */
static esp_lcd_panel_io_handle_t lcd_io = NULL;
static esp_lcd_panel_handle_t lcd_panel = NULL;

/* LVGL display and touch */
static lv_display_t *lvgl_disp = NULL;

int last_minute = -1;      // Store the last updated minute
time_t ota_start_time = 0; // Track when OTA update started
time_t now;
struct tm timeinfo;

typedef struct
{
  const display_slot_t *schedule;
  int count;
  int current_idx;
  time_t slot_start;
  bool alternate_active;
  bool showing_glucose;
  bool showing_weather;
  bool showing_ha;
} schedule_runner_t;

static schedule_runner_t primary_runner;
static schedule_runner_t aux_runner;

static void sync_schedule_runners(void);
static bool layout_show_weather_on_digits(const screen_layout_profile_t *layout,
                                          const schedule_runner_t *runner,
                                          screen_element_id_t elem);
static bool layout_show_ha_on_digits(const screen_layout_profile_t *layout,
                                     const schedule_runner_t *runner,
                                     screen_element_id_t elem);
static bool layout_show_time_digits(const screen_layout_profile_t *layout,
                                    const schedule_runner_t *runner,
                                    screen_element_id_t elem);
static bool layout_show_glucose_on_digits(const screen_layout_profile_t *layout,
                                          const schedule_runner_t *runner,
                                          screen_element_id_t elem);

// fader stuff
static int fade_step = 0;
static bool fading_in = true;                // Flag to track direction
static esp_timer_handle_t fade_timer = NULL; // ESP timer handle
static bool fade_update_needed = false;      // Flag to indicate fade update is needed
static int label_size = 0;
static char last_scroll_msg[SCROLL_MSG_LENGTH];
static uint8_t last_scroll_font = 0xFF; // font index active when last_scroll_msg was set

LV_FONT_DECLARE(frixos_5);    // Tiny5 pixel font, full ASCII, label font index 5 ("5pt")
LV_FONT_DECLARE(frixos_8);
LV_FONT_DECLARE(graph_tiny5); // 5px pixel font (Tiny5) subset for graph axis labels
LV_FONT_DECLARE(frixos_10);
LV_FONT_DECLARE(frixos_11);
LV_FONT_DECLARE(frixos_12);
LV_FONT_DECLARE(frixos_14);
LV_FONT_DECLARE(frixos_16);

static void fade_timer_cb(void *arg);
void create_grid(lv_obj_t *layer);
void show_object(lv_obj_t *obj, bool show);

// Helper functions for modular display_task
static void handle_als_and_brightness(uint32_t loop_counter);
static void handle_wifi_status_icon(void);
static void handle_screen_layout_on_wifi(void);
static void handle_integration_and_messages(void);
static void update_static_text_labels(void);
static void apply_screen_layout_positions(void);
static void apply_screen_layout_z_order(const screen_layout_profile_t *layout);
static uint8_t screen_scroll_delay_ms(void);
static void handle_alternate_mode_switching(time_t now, uint32_t loop_counter, bool *should_update_display);
static void update_display_content(time_t now);
static void scroll_service(void);
static void stall_note(const char *name, int64_t us);
void display_string_substring(const char *text, int32_t x, int32_t y,
                              int32_t start_pixel, int32_t width_pixels,
                              lv_obj_t *label_obj, const lv_font_t *font);
static uint32_t decode_utf8(const char *text, int text_len, int pos, int *bytes_consumed);
static inline const screen_widget_t *active_screen_widget(screen_element_id_t id)
{
  return &eeprom_screen_layout.profile[font_index].widget[id];
}
static inline int layout_abs_x(const screen_widget_t *w)
{
  return w->x;
}
static inline int layout_abs_y(const screen_widget_t *w)
{
  return w->y;
}

/* Scroll message position before layout coordinates are applied (pre-WiFi). */
#define BOOT_MSG_X 0
#define BOOT_MSG_Y 86

static bool screen_layout_positions_live = false;
static inline uint8_t active_message_font_index(void)
{
  const screen_widget_t *w_msg = active_screen_widget(SCREEN_ELEM_MESSAGE);
  return w_msg->font <= MAX_FONT_INDEX ? w_msg->font : 0;
}

static uint8_t screen_scroll_delay_ms(void)
{
  return eeprom_screen_layout.scroll_delay > 0 ? eeprom_screen_layout.scroll_delay : eeprom_scroll_delay;
}

/* Widget width, or the panel from x to the right edge when width is unset. */
static int message_view_width(int x)
{
  const screen_widget_t *w = active_screen_widget(SCREEN_ELEM_MESSAGE);
  int width = (w != NULL && w->width > 0) ? (int)w->width : LCD_H_RES;
  if (x < 0)
    x = 0;
  if (x >= LCD_H_RES)
    return 1;
  if (width > LCD_H_RES - x)
    width = LCD_H_RES - x;
  if (width < 1)
    width = 1;
  return width;
}

static void place_message_clip(int x, int y)
{
  if (label_msg_clip == NULL)
    return;
  int h = get_selected_font_height(active_message_font_index());
  if (h < 1)
    h = 8;
  if (y < 0)
    y = 0;
  if (y >= LCD_V_RES)
    y = LCD_V_RES - 1;
  if (y + h > LCD_V_RES)
    h = LCD_V_RES - y;
  scroll_view_w = message_view_width(x);
  scroll_view_h = h;
  lv_obj_set_pos(label_msg_clip, x, y);
  lv_obj_set_size(label_msg_clip, scroll_view_w, h);
}

static void apply_scroll_belt(int ipos, int scroll_period)
{
  if (label_msg_clip != NULL && lv_obj_has_flag(label_msg_clip, LV_OBJ_FLAG_HIDDEN))
    return;

  const lv_font_t *font = get_selected_font(active_message_font_index());
  const char *msg = last_scroll_msg;
  const int x1 = ipos;
  const int x2 = ipos + scroll_period;
  const bool vis1 = (x1 < scroll_view_w) && (x1 + label_max_pos > 0);
  const bool vis2 = (x2 < scroll_view_w) && (x2 + label_max_pos > 0);

  if (vis1)
  {
    lv_obj_clear_flag(label_msg, LV_OBJ_FLAG_HIDDEN);
    display_string_substring(msg, 0, 0, -x1, scroll_view_w, label_msg, font);
  }
  else
    lv_obj_add_flag(label_msg, LV_OBJ_FLAG_HIDDEN);

  if (vis2)
  {
    lv_obj_clear_flag(label_msg_loop, LV_OBJ_FLAG_HIDDEN);
    display_string_substring(msg, 0, 0, -x2, scroll_view_w, label_msg_loop, font);
  }
  else
    lv_obj_add_flag(label_msg_loop, LV_OBJ_FLAG_HIDDEN);
}

static bool frixos_scroll_running(void)
{
  return eeprom_scroll_engine == SCROLL_ENGINE_FRIXOS && label_size > scroll_view_w && scroll_last_valid;
}

static bool frixos_clip_visible(void)
{
  return label_msg_clip != NULL && !lv_obj_has_flag(label_msg_clip, LV_OBJ_FLAG_HIDDEN);
}

static void scroll_timebase_mark(void)
{
  scroll_seed_px = scroll_view_w > 0 ? scroll_view_w : MSG_WIDTH;
  scroll_t0_us = esp_timer_get_time();
  scroll_last_traveled = 0;
}

/* Pixels owed since the origin. Does not consume them. */
static int scroll_clock_position(int *pixels, int *ipos, int64_t *traveled_out)
{
  if (!frixos_scroll_running())
    return 0;
  int period = label_max_pos + SCROLL_BELT_GAP;
  if (period < 1)
    period = 1;
  uint32_t delay = screen_scroll_delay_ms();
  if (delay < 1)
    delay = 1;
  int64_t traveled = (esp_timer_get_time() - scroll_t0_us) / ((int64_t)delay * 1000);
  int64_t delta = traveled - scroll_last_traveled;
  if (delta < 1)
    return 0;
  if (delta > 1000)
  {
    traveled = scroll_last_traveled + 1000;
    delta = 1000;
  }
  int64_t pos = (int64_t)scroll_seed_px - traveled;
  int p = (int)(pos % period);
  if (p > 0)
    p -= period;
  if (pixels)
    *pixels = (int)delta;
  if (ipos)
    *ipos = p;
  if (traveled_out)
    *traveled_out = traveled;
  return (int)delta;
}

/* True when the belt's integer pixel will change this pass. */
static bool message_scroll_step_due(void)
{
  return scroll_clock_position(NULL, NULL, NULL) >= 1;
}

/* True if this pass steps, or the next tick would. Keeps the 1 s
 * schedule poll and other LVGL work off frames that paint the belt. */
static bool message_scroll_busy(bool step_now)
{
  if (!frixos_scroll_running() || !frixos_clip_visible())
    return false;
  if (step_now)
    return true;
  uint32_t delay = screen_scroll_delay_ms();
  if (delay < 1)
    delay = 1;
  int64_t div = (int64_t)delay * 1000;
  int64_t now = esp_timer_get_time();
  int64_t t0 = (now - scroll_t0_us) / div;
  int64_t t1 = (now + (int64_t)SCROLL_LOOP_MS * 1000 - scroll_t0_us) / div;
  return t1 != t0;
}

/* Longest run of each display-loop section, so a boot redraw cannot hide a
 * later stall. Read from /api/status. Names are string literals. */
#define STALL_KEEP 16
static struct
{
  const char *n;
  int32_t ms;
  int32_t ntimes;
} stall_ev[STALL_KEEP];
static bool stall_live = false;

static void stall_note(const char *name, int64_t us)
{
  if (!stall_live || us < 20000 || name == NULL)
    return;
  int32_t ms = (int32_t)(us / 1000);
  for (int i = 0; i < STALL_KEEP; i++)
  {
    if (stall_ev[i].n == name)
    {
      stall_ev[i].ntimes++;
      if (ms > stall_ev[i].ms)
        stall_ev[i].ms = ms;
      return;
    }
    if (stall_ev[i].n == NULL)
    {
      stall_ev[i].n = name;
      stall_ev[i].ms = ms;
      stall_ev[i].ntimes = 1;
      return;
    }
  }
}

void scroll_stall_report(char *buf, size_t n)
{
  if (buf == NULL || n == 0)
    return;
  buf[0] = '\0';
  size_t used = 0;
  for (int i = 0; i < STALL_KEEP; i++)
  {
    if (stall_ev[i].n == NULL)
      break;
    int u = snprintf(buf + used, n - used, "%s%s:%ld/%ld",
                     used == 0 ? "" : " ",
                     stall_ev[i].n,
                     (long)stall_ev[i].ms,
                     (long)stall_ev[i].ntimes);
    if (u < 0 || used + (size_t)u >= n)
      return;
    used += (size_t)u;
  }
  if (used == 0)
    snprintf(buf, n, "-");
}

static int glyph_ink(const uint8_t *bmp, uint16_t stride, uint16_t box_w, int x, int y)
{
  unsigned bit = stride == 0 ? (unsigned)(y * box_w + x) : (unsigned)(y * (int)stride * 8 + x);
  return (bmp[bit >> 3] >> (7 - (bit & 7))) & 1;
}

static int frixos_text_width(const char *text, const lv_font_t *font, bool pump)
{
  int width = 0;
  int len = (int)strlen(text);
  int glyphs = 0;
  for (int i = 0; i < len;)
  {
    int n = 0, n2 = 0;
    uint32_t cp = decode_utf8(text, len, i, &n);
    if (n <= 0)
      break;
    uint32_t next = 0;
    if (i + n < len)
      next = decode_utf8(text, len, i + n, &n2);
    lv_font_glyph_dsc_t g;
    if (lv_font_get_glyph_dsc(font, &g, cp, next))
      width += g.adv_w;
    i += n;
    if (pump && (++glyphs & 7) == 0)
      scroll_service();
  }
  return width;
}

/* Stamp the 1-bpp glyphs into the strip. Rows are MSB-first, matching the fonts. */
static void frixos_strip_draw(uint8_t *strip, int stride, int strip_h, int text_w,
                              const char *text, const lv_font_t *font, bool pump)
{
  int pen = 0;
  int glyphs = 0;
  int len = (int)strlen(text);
  const int line_h = (int)font->line_height;
  const int base = (int)font->base_line;
  for (int i = 0; i < len;)
  {
    int n = 0, n2 = 0;
    uint32_t cp = decode_utf8(text, len, i, &n);
    if (n <= 0)
      break;
    uint32_t next = 0;
    if (i + n < len)
      next = decode_utf8(text, len, i + n, &n2);
    lv_font_glyph_dsc_t g;
    if (!lv_font_get_glyph_dsc(font, &g, cp, next))
    {
      i += n;
      continue;
    }
    if (g.box_w > 0 && g.box_h > 0 && g.format == LV_FONT_GLYPH_FORMAT_A1 && font->get_glyph_bitmap != NULL)
    {
      g.req_raw_bitmap = 1;
      const uint8_t *bmp = font->get_glyph_bitmap(&g, NULL);
      if (bmp != NULL)
      {
        int y0 = (line_h - base) - (int)g.box_h - (int)g.ofs_y;
        for (int gy = 0; gy < (int)g.box_h; gy++)
        {
          int sy = y0 + gy;
          if ((unsigned)sy >= (unsigned)strip_h)
            continue;
          for (int gx = 0; gx < (int)g.box_w; gx++)
          {
            if (!glyph_ink(bmp, g.stride, g.box_w, gx, gy))
              continue;
            int sx = pen + (int)g.ofs_x + gx;
            if ((unsigned)sx >= (unsigned)text_w)
              continue;
            strip[sy * stride + (sx >> 3)] |= (uint8_t)(0x80u >> (sx & 7));
          }
        }
      }
    }
    pen += g.adv_w;
    i += n;
    /* The belt keeps moving on the old strip while this one is rasterized. */
    if (pump && (++glyphs & 3) == 0)
      scroll_service();
  }
}

static void frixos_colors_store(const screen_widget_t *w)
{
  scroll_fg_r = w->color_r;
  scroll_fg_g = w->color_g;
  scroll_fg_b = w->color_b;
  scroll_bg_r = w->bg_r;
  scroll_bg_g = w->bg_g;
  scroll_bg_b = w->bg_b;
}

static bool frixos_colors_differ(const screen_widget_t *w)
{
  return w->color_r != scroll_fg_r || w->color_g != scroll_fg_g || w->color_b != scroll_fg_b ||
         w->bg_r != scroll_bg_r || w->bg_g != scroll_bg_g || w->bg_b != scroll_bg_b;
}

static void frixos_put_px(int x, int y, uint8_t r, uint8_t g, uint8_t b)
{
  uint16_t packed = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
  uint8_t *p = scroll_canvas_buf + y * scroll_canvas_stride + x * 2;
  p[0] = (uint8_t)packed;
  p[1] = (uint8_t)(packed >> 8);
}

static void frixos_scroll_column(int x, int src)
{
  const int stride = scroll_strip_stride;
  int rows = scroll_strip_h;
  if (scroll_canvas_h > 0 && rows > scroll_canvas_h)
    rows = scroll_canvas_h;
  for (int y = 0; y < rows; y++)
  {
    int on = (scroll_strip[y * stride + (src >> 3)] >> (7 - (src & 7))) & 1;
    if (on)
      frixos_put_px(x, y, scroll_fg_r, scroll_fg_g, scroll_fg_b);
    else if (y < LABEL_BG_TOP_TRIM)
      frixos_put_px(x, y, 0, 0, 0);
    else
      frixos_put_px(x, y, scroll_bg_r, scroll_bg_g, scroll_bg_b);
  }
}

/* Visible window. Falls back to the canvas once it is bound so a paint cannot
 * run past the buffer. */
static int frixos_view_w(void)
{
  int w = scroll_view_w > 0 ? scroll_view_w : MSG_WIDTH;
  if (scroll_canvas_w > 0 && w > scroll_canvas_w)
    w = scroll_canvas_w;
  return w;
}

static bool frixos_scroll_bind(int w, int h)
{
  if (label_msg_canvas == NULL || w < 1 || h < 1 || h > SCROLL_CANVAS_MAX_H)
    return false;
  int stride_px = (int)lv_draw_buf_width_to_stride(w, LV_COLOR_FORMAT_RGB565);
  if (stride_px < w * 2 || (size_t)stride_px * (size_t)h > sizeof(scroll_canvas_buf))
    return false;
  if (scroll_canvas_w != w || scroll_canvas_h != h)
  {
    lv_canvas_set_buffer(label_msg_canvas, scroll_canvas_buf, w, h, LV_COLOR_FORMAT_RGB565);
    scroll_canvas_w = w;
    scroll_canvas_h = h;
  }
  scroll_canvas_stride = stride_px;
  lv_obj_set_size(label_msg_canvas, w, h);
  lv_obj_set_pos(label_msg_canvas, 0, 0);
  return true;
}

/* Rows with no ink anywhere in the strip (including the gap) never change
 * when the window shifts, so they stay out of the per-frame flush. */
static void frixos_scroll_measure_ink(void)
{
  scroll_ink_y0 = 0;
  scroll_ink_y1 = scroll_strip_h > 0 ? scroll_strip_h - 1 : 0;
  if (scroll_strip == NULL || scroll_strip_h < 1 || scroll_strip_stride < 1)
    return;
  int y0 = -1;
  int y1 = -1;
  for (int y = 0; y < scroll_strip_h; y++)
  {
    const uint8_t *row = scroll_strip + (size_t)y * (size_t)scroll_strip_stride;
    for (int b = 0; b < scroll_strip_stride; b++)
    {
      if (row[b] == 0)
        continue;
      if (y0 < 0)
        y0 = y;
      y1 = y;
      break;
    }
  }
  if (y0 >= 0)
  {
    scroll_ink_y0 = y0;
    scroll_ink_y1 = y1;
  }
}

static void frixos_scroll_invalidate_ink(void)
{
  if (label_msg_canvas == NULL)
    return;
  lv_area_t coords;
  lv_obj_get_coords(label_msg_canvas, &coords);
  lv_area_t area = coords;
  area.y1 = coords.y1 + scroll_ink_y0;
  area.y2 = coords.y1 + scroll_ink_y1;
  if (area.y1 < coords.y1)
    area.y1 = coords.y1;
  if (area.y2 > coords.y2)
    area.y2 = coords.y2;
  if (area.y1 > area.y2)
    return;
  lv_obj_invalidate_area(label_msg_canvas, &area);
}

static void frixos_scroll_paint(void)
{
  if (scroll_strip == NULL || scroll_strip_w < 1)
    return;
  int view_w = frixos_view_w();
  for (int x = 0; x < view_w; x++)
    frixos_scroll_column(x, (scroll_col + x) % scroll_strip_w);
}

/* Shift the visible window one pixel left and fill the new right column.
 * Only the ink rows are marked dirty. */
static void frixos_scroll_shift(void)
{
  if (scroll_strip == NULL || scroll_strip_w < 1 || label_msg_canvas == NULL)
    return;
  int view_w = frixos_view_w();
  if (view_w < 1)
    return;
  int src = (scroll_col + view_w) % scroll_strip_w;
  int rows = scroll_strip_h < scroll_canvas_h ? scroll_strip_h : scroll_canvas_h;
  for (int y = 0; y < rows; y++)
  {
    uint8_t *row = scroll_canvas_buf + y * scroll_canvas_stride;
    memmove(row, row + 2, (size_t)(view_w - 1) * 2);
  }
  scroll_col++;
  if (scroll_col >= scroll_strip_w)
    scroll_col = 0;
  frixos_scroll_column(view_w - 1, src);
  frixos_scroll_invalidate_ink();
}

static void frixos_scroll_discard(void)
{
  free(scroll_strip);
  scroll_strip = NULL;
  scroll_strip_w = 0;
  if (label_msg_canvas != NULL)
    lv_obj_add_flag(label_msg_canvas, LV_OBJ_FLAG_HIDDEN);
}

static void frixos_label_reset(void)
{
  frixos_scroll_discard();
  lv_obj_set_style_text_align(label_msg, LV_TEXT_ALIGN_LEFT, 0);
  lv_obj_set_style_text_align(label_msg_loop, LV_TEXT_ALIGN_LEFT, 0);
  int period = label_max_pos + SCROLL_BELT_GAP;
  if (period < 1)
    period = 1;
  int ipos = scroll_view_w % period;
  if (ipos > 0)
    ipos -= period;
  scroll_last_ipos = ipos;
  scroll_last_valid = true;
  apply_scroll_belt(ipos, period);
  scroll_timebase_mark();
}

/* Rasterize into a private buffer. pump lets the installed belt step while this
 * runs, so the caller must not already hold the LVGL lock. */
static bool frixos_strip_build(const char *text, const lv_font_t *font, bool pump,
                               uint8_t **out_buf, int *out_w, int *out_stride,
                               int *out_h, int *out_text_w)
{
  if (font == NULL || text == NULL || out_buf == NULL)
    return false;
  int line_h = (int)font->line_height;
  if (line_h < 1 || line_h > SCROLL_CANVAS_MAX_H)
    return false;
  int text_w = frixos_text_width(text, font, pump);
  if (text_w < 1)
    return false;

  int strip_w = text_w + SCROLL_BELT_GAP;
  int stride = (strip_w + 7) >> 3;
  uint8_t *buf = calloc(1, (size_t)stride * (size_t)line_h);
  if (buf == NULL)
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "scroll strip alloc %u failed", (unsigned)((size_t)stride * (size_t)line_h));
    return false;
  }
  frixos_strip_draw(buf, stride, line_h, text_w, text, font, pump);
  *out_buf = buf;
  if (out_w)
    *out_w = strip_w;
  if (out_stride)
    *out_stride = stride;
  if (out_h)
    *out_h = line_h;
  if (out_text_w)
    *out_text_w = text_w;
  return true;
}

/* Install a strip built by frixos_strip_build. Takes ownership of buf.
 * Caller holds the LVGL lock. Returns false when the canvas cannot be bound;
 * the label belt is the fallback. */
static bool frixos_scroll_commit(uint8_t *buf, int strip_w, int stride, int line_h, int text_w,
                                 const screen_widget_t *w)
{
  if (buf == NULL || w == NULL || label_msg_canvas == NULL)
  {
    free(buf);
    return false;
  }
  int h = scroll_view_h > 0 && scroll_view_h < line_h ? scroll_view_h : line_h;
  if (h < 1 || strip_w < 1)
  {
    free(buf);
    return false;
  }

  free(scroll_strip);
  scroll_strip = buf;
  scroll_strip_w = strip_w;
  scroll_strip_stride = stride;
  scroll_strip_h = line_h;
  label_max_pos = text_w;
  frixos_scroll_measure_ink();

  int view_w = scroll_view_w > 0 ? scroll_view_w : MSG_WIDTH;
  int ipos = view_w % strip_w;
  if (ipos > 0)
    ipos -= strip_w;
  scroll_col = -ipos;
  scroll_last_ipos = ipos;
  scroll_last_valid = true;

  frixos_colors_store(w);
  if (!frixos_scroll_bind(view_w, h))
  {
    frixos_scroll_discard();
    return false;
  }
  frixos_scroll_paint();
  lv_obj_add_flag(label_msg, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(label_msg_loop, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(label_msg_canvas, LV_OBJ_FLAG_HIDDEN);
  lv_obj_invalidate(label_msg_canvas);
  scroll_timebase_mark();
  return true;
}

static void frixos_scroll_recolor(const screen_widget_t *w)
{
  frixos_colors_store(w);
  frixos_scroll_paint();
  if (label_msg_canvas != NULL)
    lv_obj_invalidate(label_msg_canvas);
}

/* One pixel is on screen. The next one is due `delay` after this paint, so a
 * late wake does not owe a second pixel. */
static void scroll_deadline_from_paint(int ipos, int64_t now)
{
  scroll_seed_px = ipos;
  scroll_last_ipos = ipos;
  scroll_t0_us = now;
  scroll_last_traveled = 0;
}

/* Move exactly one pixel when the delay has elapsed. Returns true when a
 * column changed and the caller should flush it. */
static bool frixos_scroll_advance(void)
{
  if (scroll_clock_position(NULL, NULL, NULL) < 1)
    return false;

  int period = label_max_pos + SCROLL_BELT_GAP;
  if (period < 1)
    period = 1;
  int ipos = scroll_last_ipos - 1;
  if (ipos <= -period)
    ipos += period;

  int64_t now = esp_timer_get_time();
  if (scroll_strip != NULL && scroll_strip_w > 0)
    frixos_scroll_shift();
  else
    apply_scroll_belt(ipos, period);
  scroll_deadline_from_paint(ipos, now);
  return true;
}

/* Paint one owed pixel if the delay has elapsed, and flush that column before
 * releasing the lock. The LVGL task's own refresh is 50 ms and would otherwise
 * combine two steps into one panel update. Safe to call when nothing is due.
 * Must not be called while this task already holds the LVGL lock. */
static void scroll_service(void)
{
  if (!message_scroll_step_due())
    return;
  int64_t t0 = esp_timer_get_time();
  lvgl_port_lock(0);
  int64_t locked = esp_timer_get_time();
  stall_note("scroll_lock", locked - t0);
  if (frixos_scroll_advance())
    lv_refr_now(lv_display_get_default());
  stall_note("scroll_draw", esp_timer_get_time() - locked);
  lvgl_port_unlock();
}

static void text_label_draw_trim_bg(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_DRAW_MAIN_BEGIN)
    return;

  lv_obj_t *label = lv_event_get_current_target(e);
  lv_layer_t *layer = lv_event_get_layer(e);
  lv_area_t bg_coords;
  lv_obj_get_coords(label, &bg_coords);
  bg_coords.y1 += LABEL_BG_TOP_TRIM;
  if (bg_coords.y1 > bg_coords.y2)
    return;

  lv_draw_rect_dsc_t draw_dsc;
  lv_draw_rect_dsc_init(&draw_dsc);
  draw_dsc.base.layer = layer;
  draw_dsc.bg_color = lv_obj_get_style_bg_color_filtered(label, LV_PART_MAIN);
  draw_dsc.bg_opa = LV_OPA_COVER;
  draw_dsc.radius = lv_obj_get_style_radius(label, LV_PART_MAIN);
  lv_draw_rect(layer, &draw_dsc, &bg_coords);
}

static lv_obj_t *trim_bg_labels[SCREEN_STATIC_TEXT_COUNT + 4];
static int trim_bg_labels_count = 0;

static bool label_has_trim_bg_draw(lv_obj_t *label)
{
  for (int i = 0; i < trim_bg_labels_count; i++)
  {
    if (trim_bg_labels[i] == label)
      return true;
  }
  return false;
}

static void register_label_trim_bg_draw(lv_obj_t *label)
{
  if (label == NULL || label_has_trim_bg_draw(label))
    return;
  if (trim_bg_labels_count < (int)(sizeof(trim_bg_labels) / sizeof(trim_bg_labels[0])))
    trim_bg_labels[trim_bg_labels_count++] = label;
  lv_obj_add_event_cb(label, text_label_draw_trim_bg, LV_EVENT_DRAW_MAIN_BEGIN, NULL);
}

static void apply_text_widget_background(lv_obj_t *label, const screen_widget_t *w, uint8_t font_idx)
{
  if (font_idx > MAX_FONT_INDEX)
    font_idx = 0;
  lv_obj_set_style_pad_all(label, 0, LV_PART_MAIN);
  lv_obj_set_height(label, get_selected_font_height(font_idx));
  lv_obj_set_style_bg_color(label, lv_color_make(w->bg_r, w->bg_g, w->bg_b), LV_PART_MAIN);
  /* Default widget bg is suppressed; trimmed bg is drawn in text_label_draw_trim_bg. */
  lv_obj_set_style_bg_opa(label, LV_OPA_TRANSP, LV_PART_MAIN);
}

static void apply_message_widget_styles(const screen_widget_t *w)
{
  if (label_msg == NULL || w == NULL)
    return;

  lv_color_t msg_color = lv_color_make(w->color_r, w->color_g, w->color_b);
  lv_obj_set_style_text_color(label_msg, msg_color, 0);
  if (label_msg_clip != NULL)
    apply_text_widget_background(label_msg_clip, w, active_message_font_index());
  if (label_msg_loop != NULL)
    lv_obj_set_style_text_color(label_msg_loop, msg_color, 0);
}

static void apply_static_text_widget(lv_obj_t *label, const screen_widget_t *w, const char *text)
{
  const uint8_t font_idx = w->font <= MAX_FONT_INDEX ? w->font : 0;
  lv_obj_set_style_text_font(label, get_selected_font(font_idx), 0);
  lv_obj_set_style_text_color(label, lv_color_make(w->color_r, w->color_g, w->color_b), 0);
  apply_text_widget_background(label, w, font_idx);

  int label_w = w->width > 0 ? w->width : (LCD_H_RES - layout_abs_x(w));
  if (label_w < 1)
    label_w = 1;
  lv_obj_set_width(label, label_w);
  lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);

  lv_text_align_t align = LV_TEXT_ALIGN_LEFT;
  if (w->align == SCREEN_MSG_ALIGN_CENTER)
    align = LV_TEXT_ALIGN_CENTER;
  else if (w->align == SCREEN_MSG_ALIGN_RIGHT)
    align = LV_TEXT_ALIGN_RIGHT;
  lv_obj_set_style_text_align(label, align, 0);
  if (screen_layout_positions_live)
    lv_obj_set_pos(label, layout_abs_x(w), layout_abs_y(w));
  lv_label_set_text(label, text);
}

static void update_static_text_labels(void)
{
  const screen_layout_profile_t *layout = &eeprom_screen_layout.profile[font_index];
  static char rendered[SCREEN_STATIC_TEXT_COUNT][SCREEN_STATIC_TEXT_LENGTH];

  for (int i = 0; i < SCREEN_STATIC_TEXT_COUNT; i++)
  {
    rendered[i][0] = '\0';
    if (label_static[i] == NULL)
      continue;
    int64_t t0 = esp_timer_get_time();
    replace_placeholders(layout->static_text[i], rendered[i], sizeof(rendered[i]));
    stall_note("static_txt", esp_timer_get_time() - t0);
    scroll_service();
  }

  int64_t t0 = esp_timer_get_time();
  lvgl_port_lock(0);
  for (int i = 0; i < SCREEN_STATIC_TEXT_COUNT; i++)
  {
    if (label_static[i] == NULL)
      continue;
    const screen_widget_t *w = &layout->widget[SCREEN_ELEM_TEXT_1 + i];
    apply_static_text_widget(label_static[i], w, rendered[i]);
    show_object(label_static[i], w->enabled != 0 && time_valid);
  }
  lvgl_port_unlock();
  stall_note("static_lv", esp_timer_get_time() - t0);
}

int check_file(char *filename); // defined later; used by update_icon_srcs

// Point each icon image at S:/icon<N>.jpg if that file exists, caching the result
// in icon_src_ok[] so the visibility path doesn't stat SPIFFS every loop. Called
// from display_changed() (boot, layout/theme change, and after an icon upload +
// re-apply). The JPG stays in flash; LVGL decodes it on draw (cache is 0).
static void update_icon_srcs(void)
{
  char path[32];
  char src[24];
  for (int i = 0; i < SCREEN_ICON_COUNT; i++)
  {
    if (img_icon[i] == NULL)
      continue;
    snprintf(path, sizeof(path), "/spiffs/icon%d.jpg", i + 1);
    if (check_file(path))
    {
      snprintf(src, sizeof(src), "S:/icon%d.jpg", i + 1);
      lv_image_set_src(img_icon[i], src);
      lv_image_set_inner_align(img_icon[i], LV_ALIGN_TOP_LEFT);
      icon_src_ok[i] = true;
    }
    else
    {
      icon_src_ok[i] = false;
      show_object(img_icon[i], false);
    }
  }
}

static void update_digit_label_widget(lv_obj_t *label,
                                      const screen_widget_t *w,
                                      const schedule_runner_t *runner,
                                      screen_element_id_t pair_elem,
                                      const char *configured_text)
{
  char rendered[SCREEN_STATIC_TEXT_LENGTH];
  const char *display_text = configured_text;
  bool show = label != NULL && w->enabled != 0 && time_valid;

  if (show)
  {
    const screen_layout_profile_t *layout = &eeprom_screen_layout.profile[font_index];
    const bool show_time = layout_show_time_digits(layout, runner, pair_elem);
    const bool show_glucose = layout_show_glucose_on_digits(layout, runner, pair_elem);
    const bool show_weather = layout_show_weather_on_digits(layout, runner, pair_elem);
    const bool show_ha = layout_show_ha_on_digits(layout, runner, pair_elem);
    const bool slot_named = (show_time || show_glucose || show_weather || show_ha)
                            && runner->count > 0
                            && runner->schedule[runner->current_idx].name[0] != '\0';

    if (slot_named)
      display_text = runner->schedule[runner->current_idx].name;
    else
    {
      int64_t t0 = esp_timer_get_time();
      replace_placeholders(configured_text, rendered, sizeof(rendered));
      stall_note("digit_txt", esp_timer_get_time() - t0);
      display_text = rendered;
    }
  }

  int64_t t0 = esp_timer_get_time();
  lvgl_port_lock(0);
  if (!show)
  {
    if (label)
      show_object(label, false);
  }
  else
  {
    apply_static_text_widget(label, w, display_text);
    show_object(label, true);
  }
  lvgl_port_unlock();
  stall_note("digit_lv", esp_timer_get_time() - t0);
  scroll_service();
}

static void update_digit_label_widgets(void)
{
  const screen_layout_profile_t *layout = &eeprom_screen_layout.profile[font_index];

  sync_schedule_runners();
  update_digit_label_widget(label_digit,
                            &layout->widget[SCREEN_ELEM_DIGIT_LABEL],
                            &primary_runner,
                            SCREEN_ELEM_TIME,
                            layout->digit_label_text);
  update_digit_label_widget(label_digit_aux,
                            &layout->widget[SCREEN_ELEM_DIGIT_LABEL_AUX],
                            &aux_runner,
                            SCREEN_ELEM_TIME_AUX,
                            layout->digit_label_aux_text);
}
void update_weather_msg(void);
void display_string_substring(const char *text, int32_t x, int32_t y,
                              int32_t start_pixel, int32_t width_pixels,
                              lv_obj_t *label_obj, const lv_font_t *font);
void init_char_width_cache(const lv_font_t *font);
void invalidate_char_width_cache(void);
static bool is_glucose_on();
static bool is_glucose_fresh();

// Gamma curve definitions for ST7735S
#define ST7735_GMCTRP1 0xE0 // Positive gamma correction
#define ST7735_GMCTRN1 0xE1 // Negative gamma correction

#define ST77XX_MADCTL 0x36
#define ST77XX_MADCTL_RGB 0x00
#define ST7735_MADCTL_MH 0x04
#define ST7735_MADCTL_BGR 0x08
#define ST77XX_MADCTL_ML 0x10
#define ST77XX_MADCTL_MV 0x20
#define ST77XX_MADCTL_MX 0x40
#define ST77XX_MADCTL_MY 0x80

// values for rotating display
// 8 values, the first for are the 'regular' ones, the next 4 are the mirrored ones (flipper LCD)
// horizontal/vertical are relative here, our display is mounted sideways, so our horizontal is really vertical...
uint8_t madctl_value[8] =
    {
        ST7735_MADCTL_BGR,                                                         // vertical bottom-to-top
        ST77XX_MADCTL_MY | ST77XX_MADCTL_MV | ST7735_MADCTL_BGR,                   // horizontal upside-down
        ST77XX_MADCTL_MX | ST77XX_MADCTL_MY | ST7735_MADCTL_BGR,                   // vertical top-to-bottom
        ST77XX_MADCTL_MX | ST77XX_MADCTL_MV | ST7735_MADCTL_BGR,                   // horizontal
        ST77XX_MADCTL_MY | ST7735_MADCTL_BGR,                                      // vertical bottom-to-top
        ST77XX_MADCTL_MV | ST7735_MADCTL_BGR,                                      // horizontal upside-down
        ST77XX_MADCTL_MX | ST7735_MADCTL_BGR,                                      // vertical top-to-bottom
        ST77XX_MADCTL_MX | ST77XX_MADCTL_MV | ST77XX_MADCTL_MY | ST7735_MADCTL_BGR // horizontal
};

void set_display_color_filter(uint8_t curve)
{
  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Display color filter: %d", curve);
  /*
  uint16_t color_filters[4] = {0xFFFF, 0x07E0, 0x001F, 0xF800};
  uint16_t color_mask = color_filters[curve];
  */
  panel_st7735_set_color_channel(lcd_panel, curve); // lcd driver will actually touch all the data before drawing, unless curve is 0
}

void st7735_set_rotation_and_mirror(uint8_t rotation, uint8_t mirror)
{
  if (mirror)
    rotation += 4; // use the mirrored values

  esp_lcd_panel_io_tx_param(lcd_io, ST77XX_MADCTL, &madctl_value[rotation], 1);
}

esp_err_t startup_lcd(void)
{
  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "LCD startup");
  esp_err_t ret = ESP_OK;

  /* LCD backlight */
  gpio_config_t bk_gpio_config = {
      .mode = GPIO_MODE_OUTPUT,
      .pin_bit_mask = 1ULL << LCD_GPIO_BL};
  ESP_ERROR_CHECK(gpio_config(&bk_gpio_config));

  /* LCD initialization */
  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "SPI bus init");
  const spi_bus_config_t buscfg = {
      .sclk_io_num = LCD_GPIO_SCLK,
      .mosi_io_num = LCD_GPIO_MOSI,
      .miso_io_num = GPIO_NUM_NC,
      .quadwp_io_num = GPIO_NUM_NC,
      .quadhd_io_num = GPIO_NUM_NC,
      .max_transfer_sz = LCD_H_RES * LCD_DRAW_BUFF_HEIGHT * sizeof(uint16_t),
  };

  ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_SPI_NUM, &buscfg, SPI_DMA_CH_AUTO), TAG, "SPI init failed");

  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Panel IO install");
  const esp_lcd_panel_io_spi_config_t io_config = {
      .dc_gpio_num = LCD_GPIO_DC,
      .cs_gpio_num = LCD_GPIO_CS,
      .pclk_hz = LCD_PIXEL_CLK_HZ,
      .lcd_cmd_bits = LCD_CMD_BITS,
      .lcd_param_bits = LCD_PARAM_BITS,
      .spi_mode = 0,
      .trans_queue_depth = 10,
  };
  ESP_GOTO_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_SPI_NUM, &io_config, &lcd_io), err, TAG, "New panel IO failed");

  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "LCD driver install");
  const esp_lcd_panel_dev_config_t panel_config = {
      .reset_gpio_num = LCD_GPIO_RST,
      .rgb_ele_order = LCD_RGB_ELEMENT_ORDER,
      .bits_per_pixel = LCD_BITS_PER_PIXEL,
  };

  // ESP_GOTO_ON_ERROR(esp_lcd_new_panel_st7789(lcd_io, &panel_config, &lcd_panel), err, TAG, "New panel failed");
  ESP_GOTO_ON_ERROR(esp_lcd_new_panel_st7735(lcd_io, &panel_config, &lcd_panel), err, TAG, "New panel failed");
  esp_lcd_panel_reset(lcd_panel);
  esp_lcd_panel_init(lcd_panel);
  esp_lcd_panel_mirror(lcd_panel, true, true);
  esp_lcd_panel_disp_on_off(lcd_panel, true);

  /* LCD backlight on */
  // ESP_ERROR_CHECK(gpio_set_level(LCD_GPIO_BL, LCD_BL_ON_LEVEL));
  // we don't use backlight on a projection LCD :)

  return ret;

err:
  if (lcd_panel)
  {
    esp_lcd_panel_del(lcd_panel);
  }
  if (lcd_io)
  {
    esp_lcd_panel_io_del(lcd_io);
  }
  spi_bus_free(LCD_SPI_NUM);

  return ret;
}

/* 5 ms tick, used only while an LVGL animation is actually running.
 * The port's own tick stays at CONFIG_LV_DEF_REFR_PERIOD. esp_lvgl_port
 * keeps that period in a private timer, so the fast tick is a separate
 * esp_timer that replaces it for the animation and is stopped when the
 * animation stops. The belt does not start an LVGL animation. */
#define LVGL_ANIM_TICK_MS 5
static esp_timer_handle_t lvgl_anim_tick = NULL;
static bool lvgl_anim_tick_on = false;

static void lvgl_anim_tick_cb(void *arg)
{
  (void)arg;
  lv_tick_inc(LVGL_ANIM_TICK_MS);
}

/* The port tick only advances time. The animation refresher is what steps
 * the label scroller, and it is created at LV_DEF_REFR_PERIOD. Match it to
 * the tick that is actually running. */
static void lvgl_set_anim_period(uint32_t period_ms)
{
  lv_timer_t *tmr = lv_anim_get_timer();
  if (tmr != NULL)
    lv_timer_set_period(tmr, period_ms);
}

/* Caller holds lvgl_port_lock. */
static void lvgl_sync_anim_tick(void)
{
  const bool want = eeprom_scroll_engine == SCROLL_ENGINE_LVGL && lv_anim_count_running() > 0;
  if (want == lvgl_anim_tick_on)
    return;

  if (want)
  {
    /* lvgl_port_stop disables LVGL timers before it stops the tick.
     * Turn them back on before installing the 5 ms tick. On any failure
     * the 50 ms port tick is resumed so the panel does not lose time. */
    if (lvgl_port_stop() != ESP_OK)
    {
      /* stop() disables LVGL timers before esp_timer_stop. Put them back
       * and make sure the 50 ms tick is running. */
      lv_timer_enable(true);
      lvgl_port_resume();
      return;
    }
    lv_timer_enable(true);
    if (lvgl_anim_tick == NULL)
    {
      const esp_timer_create_args_t args = {
          .callback = &lvgl_anim_tick_cb,
          .name = "lvgl_anim_tick",
      };
      if (esp_timer_create(&args, &lvgl_anim_tick) != ESP_OK)
      {
        lvgl_port_resume();
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "LVGL anim tick create failed");
        return;
      }
    }
    if (esp_timer_start_periodic(lvgl_anim_tick, (uint64_t)LVGL_ANIM_TICK_MS * 1000) != ESP_OK)
    {
      lvgl_port_resume();
      ESP_LOG_WEB(ESP_LOG_WARN, TAG, "LVGL anim tick start failed");
      return;
    }
    lvgl_anim_tick_on = true;
    lvgl_set_anim_period(LVGL_ANIM_TICK_MS);
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "LVGL tick %d ms (animation)", LVGL_ANIM_TICK_MS);
    return;
  }

  if (lvgl_anim_tick != NULL)
    esp_timer_stop(lvgl_anim_tick);
  if (lvgl_port_resume() != ESP_OK)
  {
    /* 50 ms tick did not come back. Keep the 5 ms tick so time still moves. */
    if (lvgl_anim_tick == NULL ||
        esp_timer_start_periodic(lvgl_anim_tick, (uint64_t)LVGL_ANIM_TICK_MS * 1000) != ESP_OK)
      ESP_LOG_WEB(ESP_LOG_WARN, TAG, "LVGL tick resume failed");
    return;
  }
  lvgl_anim_tick_on = false;
  lvgl_set_anim_period(CONFIG_LV_DEF_REFR_PERIOD);
  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "LVGL tick %d ms", CONFIG_LV_DEF_REFR_PERIOD);
}

esp_err_t startup_lvgl(void)
{
  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "LVGL startup");

  /* Initialize LVGL port - this will create the LVGL task and call lv_init() internally */
  const lvgl_port_cfg_t lvgl_cfg = {
      .task_priority = 5,       /* Flush ahead of display_task (4). Was 8, above every TLS task on each wake. */
      .task_stack = 8192+2048,       /* LVGL task stack size SUPER LARGE STACK */
      .task_affinity = 1,       /* LVGL task pinned to core (core 1 for our display tasks, -1 would be no affinity) */
      .task_max_sleep_ms = 100, /* 100ms */
      .timer_period_ms = CONFIG_LV_DEF_REFR_PERIOD /* 50. 5 ms only while an LVGL animation runs */
  };
  ESP_RETURN_ON_ERROR(lvgl_port_init(&lvgl_cfg), TAG, "LVGL port initialization failed");

  /* Add LCD screen */
  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Add LCD screen");
  const lvgl_port_display_cfg_t disp_cfg = {
      .io_handle = lcd_io,
      .panel_handle = lcd_panel,
      .buffer_size = LCD_H_RES * LCD_DRAW_BUFF_HEIGHT * sizeof(uint16_t),
      .double_buffer = LCD_DRAW_BUFF_DOUBLE,
      .hres = LCD_H_RES,
      .vres = LCD_V_RES,
      .monochrome = false,
      /* Rotation values must be same as used in esp_lcd for initial settings of the screen */
      .rotation = {
          .swap_xy = false,
          .mirror_x = true,
          .mirror_y = true,
      },
      .flags = {
          .buff_dma = true,
          .full_refresh = false, // Disable full refresh to avoid memory issues
          .buff_spiram = false,  // Explicitly disable SPIRAM for better performance
#if LVGL_VERSION_MAJOR >= 9
          .swap_bytes = true,
#endif
      }};
  lvgl_disp = lvgl_port_add_disp(&disp_cfg);
  lvgl_port_lock(0); // the LVGL task is already running
  lv_display_set_rotation(lvgl_disp, LV_DISPLAY_ROTATION_90);
  lvgl_port_unlock();

  return ESP_OK;
}

// The calibration grid is drawn as a screen-level overlay, NOT as a set of
// lv_line objects. On this heap-constrained device the min free heap can dip to
// ~1 KB during TLS handshakes (weather/CGM); the previous ~14 line objects'
// persistent object/style allocations were enough to tip the system into OOM
// and reset it once the graph/CGM/weather paths were active. A draw callback
// costs zero persistent heap. It runs on LV_EVENT_DRAW_POST of the top layer,
// which LVGL draws after the active screen for every refreshed area, so it is
// always above every widget.

static bool grid_cb_registered = false;

// Reference grid line positions in 128x128 panel space. Vertical lines are red,
// horizontal lines green, with a green centre cross at x=64 / y=64.
static const int32_t grid_v_lines[] = {20, 30, 40, 90, 100, 110};
static const int32_t grid_h_lines[] = {20, 30, 40, 90, 100, 110};

// Each grid line is one LVGL draw task from the 24 KB LVGL pool. At boot the pool
// can be nearly full, and a failed draw task allocation is a fatal LVGL assert, so
// skip the overlay for this frame when the pool is low.
#define GRID_MIN_LV_FREE (4 * 1024)

static void grid_draw_event_cb(lv_event_t *e)
{
  if (!eeprom_show_grid)
    return;

  lv_mem_monitor_t mon;
  lv_mem_monitor(&mon);
  if (mon.free_size < GRID_MIN_LV_FREE)
    return;

  lv_layer_t *layer = lv_event_get_layer(e);

  lv_draw_line_dsc_t dsc;
  lv_draw_line_dsc_init(&dsc);
  dsc.width = 1;
  dsc.opa = LV_OPA_COVER;

  // Vertical lines (red).
  dsc.color = lv_color_make(0xFF, 0x00, 0x00);
  for (size_t i = 0; i < sizeof(grid_v_lines) / sizeof(grid_v_lines[0]); i++)
  {
    dsc.p1.x = grid_v_lines[i]; dsc.p1.y = 0;
    dsc.p2.x = grid_v_lines[i]; dsc.p2.y = 128;
    lv_draw_line(layer, &dsc);
  }

  // Horizontal lines + centre cross (green).
  dsc.color = lv_color_make(0x00, 0xFF, 0x00);
  for (size_t i = 0; i < sizeof(grid_h_lines) / sizeof(grid_h_lines[0]); i++)
  {
    dsc.p1.x = 0;   dsc.p1.y = grid_h_lines[i];
    dsc.p2.x = 128; dsc.p2.y = grid_h_lines[i];
    lv_draw_line(layer, &dsc);
  }
  dsc.p1.x = 64; dsc.p1.y = 0;   dsc.p2.x = 64;  dsc.p2.y = 128; // centre V
  lv_draw_line(layer, &dsc);
  dsc.p1.x = 0;  dsc.p1.y = 64;  dsc.p2.x = 128; dsc.p2.y = 64;  // centre H
  lv_draw_line(layer, &dsc);
}

// Retained for source compatibility with the old object-based grid: the draw
// callback already renders on the top layer, so nothing to re-raise.
static void raise_grid_foreground(void) {}

void create_grid(lv_obj_t *layer)
{
  if (grid_cb_registered)
    return;
  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Register grid overlay");
  lv_obj_add_event_cb(layer, grid_draw_event_cb, LV_EVENT_DRAW_POST, NULL);
  grid_cb_registered = true;
}

void show_grid(uint8_t show)
{
  // eeprom_show_grid is the source of truth read by the draw callback; just make
  // sure the overlay callback is installed, then invalidate so the toggle shows.
  static int shown = -1;
  create_grid(lv_layer_top());
  if (shown != (int)show)
    lv_obj_invalidate(lv_layer_top());
  shown = show;
}

/* LVGL circular scroller. anim_duration is one full pass (text width plus the
 * three spaces LVGL inserts between copies), so the ms-per-pixel matches the
 * scroll delay. Caller holds the LVGL lock. Restarts the animation. */
static void apply_lvgl_scroll(const char *msg, const lv_font_t *font, int text_w)
{
  lv_obj_add_flag(label_msg_loop, LV_OBJ_FLAG_HIDDEN);
  lv_obj_clear_flag(label_msg, LV_OBJ_FLAG_HIDDEN);
  lv_obj_set_style_text_align(label_msg, LV_TEXT_ALIGN_LEFT, 0);
  lv_obj_set_pos(label_msg, 0, 0);
  lv_obj_set_width(label_msg, scroll_view_w);

  int32_t space_w = lv_font_get_glyph_width(font, ' ', ' ');
  if (space_w < 1)
    space_w = 1;
  uint32_t distance = (uint32_t)text_w + (uint32_t)space_w * 3;
  uint32_t anim_time = (uint32_t)screen_scroll_delay_ms() * distance;
  if (anim_time < MIN_ANIMATION_TIME)
    anim_time = MIN_ANIMATION_TIME;
  lv_obj_set_style_anim_duration(label_msg, anim_time, LV_PART_MAIN);

  lv_label_set_long_mode(label_msg, LV_LABEL_LONG_CLIP);
  lv_label_set_text(label_msg, msg);
  lv_label_set_long_mode(label_msg, LV_LABEL_LONG_SCROLL_CIRCULAR);
  label_max_pos = text_w;
}

// warning - assumes it is running in a port lock/unlock wrapper
void set_scroll_message(const char *msg)
{
  // Add null pointer check
  if (msg == NULL || label_msg == NULL)
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "set_scroll_message: null pointer");
    return;
  }
  uint8_t msg_font = active_message_font_index();
  // Validate font index bounds
  if (msg_font > MAX_FONT_INDEX)
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "set_scroll_message: invalid font %d, using default", msg_font);
    msg_font = 0;
  }
  // Get the selected font and validate it
  const lv_font_t *font = get_selected_font(msg_font);
  if (font == NULL)
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "set_scroll_message: invalid font, using default");
    font = &frixos_8; // Use default font
  }

  // Measure new text width
  lv_point_t size;
  lv_text_get_size(&size, msg, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);

  // If the text content AND font are unchanged, preserve the in-progress
  // scroll state so the belt never resets to the right edge mid-cycle.
  // An engine switch counts as a change so the other scroller takes over.
  bool content_changed = (strcmp(msg, last_scroll_msg) != 0) || (msg_font != last_scroll_font);
  const bool engine_changed = applied_scroll_engine != eeprom_scroll_engine;
  const uint8_t delay_now = screen_scroll_delay_ms();
  const bool delay_changed = applied_scroll_delay != delay_now;
  if (engine_changed)
    content_changed = true;

  if (msg != last_scroll_msg)
  {
    strncpy(last_scroll_msg, msg, sizeof(last_scroll_msg) - 1);
    last_scroll_msg[sizeof(last_scroll_msg) - 1] = '\0';
  }
  last_scroll_font = msg_font;

  const screen_widget_t *w_msg = active_screen_widget(SCREEN_ELEM_MESSAGE);
  const int msg_x = screen_layout_positions_live ? layout_abs_x(w_msg) : BOOT_MSG_X;
  const int msg_y = screen_layout_positions_live ? layout_abs_y(w_msg) : BOOT_MSG_Y;
  const bool use_frixos = eeprom_scroll_engine != SCROLL_ENGINE_LVGL;
  int preview_w = message_view_width(msg_x);

  uint8_t *new_strip = NULL;
  int new_w = 0, new_stride = 0, new_h = 0, new_text_w = 0;
  bool have_strip = false;
  if (use_frixos && size.x > preview_w && (content_changed || scroll_strip == NULL))
  {
    int64_t t_strip = esp_timer_get_time();
    have_strip = frixos_strip_build(msg, font, true, &new_strip, &new_w, &new_stride, &new_h, &new_text_w);
    stall_note("strip", esp_timer_get_time() - t_strip);
  }

  int64_t t_wait = esp_timer_get_time();
  lvgl_port_lock(0);
  stall_note("msg_wait", esp_timer_get_time() - t_wait);
  int64_t t_lv = esp_timer_get_time();
  lv_obj_set_style_text_font(label_msg, font, 0);
  lv_obj_set_style_text_font(label_msg_loop, font, 0);
  label_size = size.x;
  apply_message_widget_styles(w_msg);
  place_message_clip(msg_x, msg_y);

  if (label_size > scroll_view_w && use_frixos)
  { // Frixos belt: a 1-bit strip scrolled one presented pixel at a time.
    if (engine_changed)
    {
      lv_label_set_long_mode(label_msg, LV_LABEL_LONG_CLIP);
      lv_label_set_long_mode(label_msg_loop, LV_LABEL_LONG_CLIP);
    }
    label_max_pos = label_size;
    int view_h = scroll_strip_h;
    if (scroll_view_h > 0 && (view_h < 1 || scroll_view_h < view_h))
      view_h = scroll_view_h;
    if (have_strip)
    {
      if (!frixos_scroll_commit(new_strip, new_w, new_stride, new_h, new_text_w, w_msg) && content_changed)
        frixos_label_reset();
      new_strip = NULL;
    }
    else if (content_changed || scroll_strip == NULL)
      frixos_label_reset();
    else if (scroll_canvas_w != scroll_view_w || scroll_canvas_h != view_h)
    {
      frixos_colors_store(w_msg);
      if (frixos_scroll_bind(scroll_view_w, view_h))
      {
        frixos_scroll_paint();
        lv_obj_invalidate(label_msg_canvas);
      }
    }
    else if (frixos_colors_differ(w_msg))
      frixos_scroll_recolor(w_msg);
  }
  else if (label_size > scroll_view_w)
  { // LVGL's own circular animation, kept as the comparison engine.
    free(new_strip);
    new_strip = NULL;
    // Leave a running anim alone unless the text, font, engine, or delay changed.
    frixos_scroll_discard();
    if (content_changed || delay_changed)
      apply_lvgl_scroll(msg, font, size.x);
  }
  else
  { // centered
    free(new_strip);
    new_strip = NULL;
    frixos_scroll_discard();
    const int centered_label_width = scroll_view_w;

    lv_label_set_long_mode(label_msg, LV_LABEL_LONG_CLIP);
    lv_label_set_text(label_msg, msg);
    lv_obj_set_style_text_align(label_msg, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(label_msg, centered_label_width);
    lv_obj_set_pos(label_msg, 0, 0);
    lv_obj_clear_flag(label_msg, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(label_msg_loop, LV_OBJ_FLAG_HIDDEN);
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "set_scroll_message: centered");
    label_max_pos = 0;
  }
  applied_scroll_engine = eeprom_scroll_engine;
  applied_scroll_delay = delay_now;
  lvgl_sync_anim_tick();
  lvgl_port_unlock();
  stall_note("msg_lv", esp_timer_get_time() - t_lv);
}

// LVGL asserts (e.g. its pool running out) halt in a busy loop by default, which
// starves every task on core 1 until the display watchdog fires. LV_ASSERT_HANDLER
// (main/lv_assert/frixos_lv_assert.h) calls this instead: record where it failed in
// RTC memory, which survives the restart, and restart now. The next boot logs it.
#define LV_ASSERT_REC_MAGIC 0x4C564153u
typedef struct
{
  uint32_t magic;
  int line;
  char file[24];
  uint32_t bt[8];
} lv_assert_rec_t;
static RTC_NOINIT_ATTR lv_assert_rec_t lv_assert_rec;

void frixos_lv_assert_failed(const char *file, int line)
{
  const char *base = file;
  for (const char *p = file; *p; p++)
    if (*p == '/' || *p == '\\')
      base = p + 1;
  strlcpy(lv_assert_rec.file, base, sizeof(lv_assert_rec.file));
  lv_assert_rec.line = line;
  esp_backtrace_frame_t fr = {0};
  esp_backtrace_get_start(&fr.pc, &fr.sp, &fr.next_pc);
  for (size_t i = 0; i < sizeof(lv_assert_rec.bt) / sizeof(lv_assert_rec.bt[0]); i++)
  {
    lv_assert_rec.bt[i] = fr.pc;
    if (fr.pc != 0 && (fr.next_pc == 0 || !esp_stack_ptr_is_sane(fr.sp) || !esp_backtrace_get_next_frame(&fr)))
      fr.pc = 0;
  }
  lv_assert_rec.magic = LV_ASSERT_REC_MAGIC;
  char detail[40];
  snprintf(detail, sizeof(detail), "%s:%d", lv_assert_rec.file, line);
  f_reboot_restart("lv_assert", detail);
}

static void log_previous_lv_assert(void)
{
  if (lv_assert_rec.magic != LV_ASSERT_REC_MAGIC)
    return;
  lv_assert_rec.magic = 0;
  lv_assert_rec.file[sizeof(lv_assert_rec.file) - 1] = '\0';
  const uint32_t *b = lv_assert_rec.bt;
  ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Restarted after LVGL assert %s:%d bt %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx",
              lv_assert_rec.file, lv_assert_rec.line, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
}

// this is reboot only stuff
void startup_display(void)
{
  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Display startup");
  log_previous_lv_assert();
  graph_init(); // graph ring mutex + zeroed state, before any sampler/render
  lv_obj_t *scr = lv_scr_act();

  lvgl_port_lock(0);
  st7735_set_rotation_and_mirror(eeprom_rotation, eeprom_mirroring);
  show_grid(eeprom_show_grid); // will create the grid if needed

  // Set the background color to BLACK
  lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0); // (R,G,B)
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

  img_logo = lv_image_create(lv_scr_act());
  lv_image_set_src(img_logo, "S:/logo.jpg");
  lv_image_set_inner_align(img_logo, LV_ALIGN_CENTER);
  lv_obj_align(img_logo, LV_ALIGN_TOP_LEFT, 42, 32);

  label_msg_clip = lv_obj_create(scr);
  if (label_msg_clip == NULL)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to create message clip");
    return;
  }
  lv_obj_remove_style_all(label_msg_clip);
  lv_obj_clear_flag(label_msg_clip, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_clear_flag(label_msg_clip, LV_OBJ_FLAG_CLICKABLE);
#if LVGL_VERSION_MAJOR >= 9
  lv_obj_clear_flag(label_msg_clip, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
#endif
  lv_obj_set_scrollbar_mode(label_msg_clip, LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_style_pad_all(label_msg_clip, 0, 0);
  lv_obj_set_style_border_width(label_msg_clip, 0, 0);
  lv_obj_set_style_bg_opa(label_msg_clip, LV_OPA_TRANSP, 0);
  place_message_clip(BOOT_MSG_X, BOOT_MSG_Y);

  label_msg = lv_label_create(label_msg_clip);
  label_msg_loop = lv_label_create(label_msg_clip);
  if (label_msg == NULL || label_msg_loop == NULL)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to create message labels");
    return;
  }
  lv_label_set_long_mode(label_msg, LV_LABEL_LONG_CLIP);
  lv_label_set_long_mode(label_msg_loop, LV_LABEL_LONG_CLIP);
  lv_obj_set_width(label_msg, LV_SIZE_CONTENT);
  lv_obj_set_width(label_msg_loop, LV_SIZE_CONTENT);
  lv_obj_set_style_text_font(label_msg, get_selected_font(active_message_font_index()), 0);
  lv_obj_set_style_text_font(label_msg_loop, get_selected_font(active_message_font_index()), 0);
  lv_obj_set_style_text_align(label_msg, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_align(label_msg_loop, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_pos(label_msg, 0, 0);
  lv_obj_set_style_bg_opa(label_msg, LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_opa(label_msg_loop, LV_OPA_TRANSP, 0);
  lv_obj_add_flag(label_msg_loop, LV_OBJ_FLAG_HIDDEN); // hidden until scrolling active

  label_msg_canvas = lv_canvas_create(label_msg_clip);
  if (label_msg_canvas != NULL)
  {
    lv_obj_add_flag(label_msg_canvas, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(label_msg_canvas, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(label_msg_canvas, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_border_width(label_msg_canvas, 0, 0);
    lv_obj_set_style_pad_all(label_msg_canvas, 0, 0);
    lv_obj_set_pos(label_msg_canvas, 0, 0);
  }

  // Optimize label for smooth scrolling
  // lv_obj_set_style_anim_speed(label_msg, 150, LV_PART_MAIN); // Optimized animation speed for smoothness
  // lv_obj_set_style_anim_time(label_msg, 1000, LV_PART_MAIN); // Base animation time

  set_scroll_message("Starting...");

  for (int i = 0; i < SCREEN_STATIC_TEXT_COUNT; i++)
  {
    label_static[i] = lv_label_create(lv_scr_act());
    lv_label_set_long_mode(label_static[i], LV_LABEL_LONG_CLIP);
    lv_obj_add_flag(label_static[i], LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_opa(label_static[i], LV_OPA_COVER, LV_PART_MAIN);
  }

  label_digit = lv_label_create(lv_scr_act());
  lv_label_set_long_mode(label_digit, LV_LABEL_LONG_CLIP);
  lv_obj_add_flag(label_digit, LV_OBJ_FLAG_HIDDEN);
  lv_obj_set_style_bg_opa(label_digit, LV_OPA_COVER, LV_PART_MAIN);
  label_digit_aux = lv_label_create(lv_scr_act());
  lv_label_set_long_mode(label_digit_aux, LV_LABEL_LONG_CLIP);
  lv_obj_add_flag(label_digit_aux, LV_OBJ_FLAG_HIDDEN);
  lv_obj_set_style_bg_opa(label_digit_aux, LV_OPA_COVER, LV_PART_MAIN);

  img_digits_sprite = lv_image_create(lv_scr_act());
  img_weather = lv_image_create(lv_scr_act());
  img_moon = lv_image_create(lv_scr_act());
  img_glucose = lv_image_create(lv_scr_act());
  img_glucose_trend = lv_image_create(lv_scr_act());
  img_wifi = lv_image_create(lv_scr_act());

  // Generic graph: create the canvas object but DON'T allocate its ~10.8 KB
  // RGB565 buffer yet. The buffer is allocated lazily the first time a graph
  // element is enabled (update_graph), so devices without a graph pay nothing.
  graph_canvas = lv_canvas_create(lv_scr_act());
  lv_obj_add_flag(graph_canvas, LV_OBJ_FLAG_HIDDEN);
  img_mgdl = lv_image_create(lv_scr_act());
  img_mgdl_aux = lv_image_create(lv_scr_act());
  img_ampm = lv_image_create(lv_scr_act()); // AMPM indicator
  label_degree = lv_label_create(lv_scr_act());
  lv_label_set_text(label_degree, "\xc2\xb0");
  lv_obj_set_style_text_color(label_degree, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(label_degree, &frixos_11, 0);
  lv_obj_add_flag(label_degree, LV_OBJ_FLAG_HIDDEN);
  label_degree_aux = lv_label_create(lv_scr_act());
  lv_label_set_text(label_degree_aux, "\xc2\xb0");
  lv_obj_set_style_text_color(label_degree_aux, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_style_text_font(label_degree_aux, &frixos_11, 0);
  lv_obj_add_flag(label_degree_aux, LV_OBJ_FLAG_HIDDEN);
  img_unit = lv_image_create(lv_scr_act());
  lv_obj_add_flag(img_unit, LV_OBJ_FLAG_HIDDEN);
  img_unit_aux = lv_image_create(lv_scr_act());
  lv_obj_add_flag(img_unit_aux, LV_OBJ_FLAG_HIDDEN);
  for (int i = 0; i < 4; i++)
  {
    digit_objs[i] = lv_image_create(lv_scr_act());
    lv_obj_add_flag(digit_objs[i], LV_OBJ_FLAG_HIDDEN);
    aux_digit_objs[i] = lv_image_create(lv_scr_act());
    lv_obj_add_flag(aux_digit_objs[i], LV_OBJ_FLAG_HIDDEN);
  }
  for (int i = 0; i < 2; i++)
  {
    dots[i] = lv_image_create(lv_scr_act());
    lv_obj_add_flag(dots[i], LV_OBJ_FLAG_HIDDEN);
    aux_dots[i] = lv_image_create(lv_scr_act());
    lv_obj_add_flag(aux_dots[i], LV_OBJ_FLAG_HIDDEN);
  }
  for (int i = 0; i < SCREEN_ICON_COUNT; i++)
  {
    img_icon[i] = lv_image_create(lv_scr_act());
    lv_image_set_inner_align(img_icon[i], LV_ALIGN_TOP_LEFT);
    lv_obj_add_flag(img_icon[i], LV_OBJ_FLAG_HIDDEN);
  }

  // hide objects
  lv_obj_add_flag(img_digits_sprite, LV_OBJ_FLAG_HIDDEN);
  img_digits_sprite_aux = lv_image_create(lv_scr_act());
  lv_obj_add_flag(img_digits_sprite_aux, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(img_moon, LV_OBJ_FLAG_HIDDEN);          // Hide
  lv_obj_add_flag(img_ampm, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(img_weather, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(img_glucose, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(img_glucose_trend, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(img_wifi, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(img_mgdl, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(img_mgdl_aux, LV_OBJ_FLAG_HIDDEN);

  register_label_trim_bg_draw(label_msg_clip);
  for (int i = 0; i < SCREEN_STATIC_TEXT_COUNT; i++)
    register_label_trim_bg_draw(label_static[i]);
  register_label_trim_bg_draw(label_digit);
  register_label_trim_bg_draw(label_digit_aux);

  lvgl_port_unlock(); // Unlock LVGL

  display_changed(); // set the objects to the initial state
}

int check_file(char *filename)
{
  FILE *fp = fopen(filename, "r");
  if (fp != NULL)
  {
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "check_file: %s found", filename);
    fclose(fp);
    return 1;
  }
  else
  {
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "check_file: %s not found", filename);
    return 0;
  }
}

void find_file(char *filename, char len, char *theme, char *item)
{

  // look for BMP files first, then JPG
  // Try theme-specific file first
  snprintf(filename, len, "/spiffs/%s-%s.bmp", theme, item);
  if (check_file(filename))
  {
    // Theme-specific file exists, return without /spiffs/
    snprintf(filename, len, "S:/%s-%s.bmp", theme, item);
    return;
  }

  // Try default file
  snprintf(filename, len, "/spiffs/default-%s.bmp", item);
  if (check_file(filename))
  {
    // Default file exists, return without /spiffs/
    snprintf(filename, len, "S:/default-%s.bmp", item);
    return;
  }

  // Try theme-specific file first
  snprintf(filename, len, "/spiffs/%s-%s.jpg", theme, item);
  if (check_file(filename))
  {
    // Theme-specific file exists, return without /spiffs/
    snprintf(filename, len, "S:/%s-%s.jpg", theme, item);
    return;
  }

  // Try default file
  snprintf(filename, len, "/spiffs/default-%s.jpg", item);
  if (check_file(filename))
  {
    // Default file exists, return without /spiffs/
    snprintf(filename, len, "S:/default-%s.jpg", item);
    return;
  }

  // Fallback to logo
  snprintf(filename, len, "S:/logo.jpg");
}

void show_object(lv_obj_t *obj, bool show)
{
  if (!obj) // sanity check
    return;

  if (show) // show the object
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
  else // hide the object
    lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

const lv_font_t *get_selected_font(uint8_t font_index)
{
  static const lv_font_t *font_array[] = {
      &frixos_8,  // index 0: 8pt (bitmap)
      &frixos_10, // index 1: 10pt (bitmap)
      &frixos_12, // index 2: 12pt (bitmap)
      &frixos_14, // index 3: 14pt (bitmap)
      &frixos_16, // index 4: 16pt (bitmap)
      &frixos_5,  // index 5: 5pt (Tiny5 pixel font, full ASCII)
  };

  // Bounds check and return default if out of range
  if (font_index > MAX_FONT_INDEX)
  {
    return &frixos_8; // Default fallback
  }

  return font_array[font_index];
}

uint8_t get_selected_font_height(uint8_t font_index)
{
  const lv_font_t *font = get_selected_font(font_index);
  if (!font)
    return 8;
  return (uint8_t)lv_font_get_line_height(font);
}

static bool is_glucose_on()
{
  return (wifi_connected && (integration_active[INTEGRATION_DEXCOM] || integration_active[INTEGRATION_FREESTYLE] || integration_active[INTEGRATION_NIGHTSCOUT]));
}

static bool is_glucose_fresh()
{
  // Guard against division by zero and invalid timestamp
  time_t now = time(NULL);
  time_t timestamp = glucose_data.timestamp;
  bool is_fresh = false;

  // ESP_LOG_WEB(ESP_LOG_INFO, TAG, "is_glucose_fresh: timestamp: %ld, now: %ld, diff %ld, duration: %ld", (long)timestamp, (long)now, (long)now - timestamp, glucose_validity_duration);
  // Only calculate if timestamp is valid (non-zero)
  if (timestamp > 0 && glucose_validity_duration > 0)
  {
    is_fresh = ((now - timestamp) <= (time_t)(glucose_validity_duration * 60));
  }

  return is_fresh;
}

/* Return cached HA value string for the given slot entity, or NULL if not available.
 * The slot entity may end in a ".N" decimals suffix (sensor.temp.1). If decimals is not
 * NULL it receives the decimals for the digits: the slot's suffix, else the matching
 * message token's suffix, else 0 (whole number). */
static const char *get_ha_slot_value(const char *slot_entity, int *decimals)
{
  if (decimals) *decimals = 0;
  if (!slot_entity || slot_entity[0] == '\0') return NULL;
  char entity[SLOT_ENTITY_LEN];
  snprintf(entity, sizeof(entity), "%s", slot_entity);
  const int slot_decimals = take_decimals_suffix(entity, true);
  for (int i = 0; i < integration_active_tokens_count[INTEGRATION_HA]; i++)
  {
    integration_token_t *tok = &integration_active_tokens[INTEGRATION_HA][i];
    if (tok->entity && strcmp(tok->entity, entity) == 0)
    {
      if (decimals)
        *decimals = slot_decimals >= 0 ? slot_decimals : (tok->decimals > 0 ? tok->decimals : 0);
      return (strcmp(tok->value, "-") != 0 && tok->value[0] != '\0') ? tok->value : NULL;
    }
  }
  return NULL;
}

/* Return true if the given slot currently has data available to display. */
static bool slot_is_available(const display_slot_t *s)
{
  switch (s->type)
  {
    case SLOT_TYPE_TIME:         return true;
    case SLOT_TYPE_CGM:          return is_glucose_on() && is_glucose_fresh();
    case SLOT_TYPE_WEATHER_TEMP: return last_weather_update > 0;
    case SLOT_TYPE_HA:           return get_ha_slot_value(s->entity, NULL) != NULL;
    default:                     return false;
  }
}

static bool layout_widget_enabled(const screen_layout_profile_t *layout, screen_element_id_t elem)
{
  return layout->widget[elem].enabled != 0;
}

static bool layout_show_weather_on_digits(const screen_layout_profile_t *layout,
                                          const schedule_runner_t *runner,
                                          screen_element_id_t elem)
{
  return layout_widget_enabled(layout, elem) && time_valid && runner->alternate_active &&
         runner->showing_weather && last_weather_update > 0;
}

static bool layout_show_ha_on_digits(const screen_layout_profile_t *layout,
                                     const schedule_runner_t *runner,
                                     screen_element_id_t elem)
{
  if (!layout_widget_enabled(layout, elem) || !time_valid || !runner->alternate_active || !runner->showing_ha)
    return false;
  if (runner->count == 0)
    return false;
  return get_ha_slot_value(runner->schedule[runner->current_idx].entity, NULL) != NULL;
}

static bool layout_show_time_digits(const screen_layout_profile_t *layout,
                                    const schedule_runner_t *runner,
                                    screen_element_id_t elem)
{
  if (!layout_widget_enabled(layout, elem) || !time_valid)
    return false;
  if (runner->alternate_active && (runner->showing_weather || runner->showing_ha || runner->showing_glucose))
    return false;
  return true;
}

static bool layout_show_glucose_on_digits(const screen_layout_profile_t *layout,
                                          const schedule_runner_t *runner,
                                          screen_element_id_t elem)
{
  return layout_widget_enabled(layout, elem) && time_valid && runner->alternate_active &&
         runner->showing_glucose && is_glucose_on() && is_glucose_fresh() &&
         glucose_data.current_gl_mgdl > 0;
}

typedef struct
{
  int digit[4];
  bool show_dots;
  bool is_mmol;
  bool decimal; /* weather/HA value shown with one decimal: dot sits between digit[2] and digit[3] */
} digit_display_t;

static void fill_glucose_digits(digit_display_t *out, bool time_slot)
{
  out->show_dots = false;
  out->is_mmol = false;
  for (int i = 0; i < 4; i++)
    out->digit[i] = -1;

  if (!is_glucose_on() || glucose_data.current_gl_mgdl <= 0)
    return;

  if (eeprom_glucose_unit == 1)
  {
    float glucose_mmol = glucose_data.current_gl_mgdl / 18.0182f;
    if (glucose_mmol > 22.0f)
      glucose_mmol = 22.0f;
    if (glucose_mmol < 0.0f)
      glucose_mmol = 0.0f;
    int whole_part = (int)glucose_mmol;
    int decimal_part = (int)((glucose_mmol - whole_part) * 10.0f + 0.5f);
    if (decimal_part >= 10)
    {
      whole_part++;
      decimal_part = 0;
    }
    if (time_slot)
    {
      out->digit[0] = -1;
      if (whole_part >= 10)
      {
        out->digit[1] = whole_part / 10;
        out->digit[2] = whole_part % 10;
        out->digit[3] = decimal_part;
      }
      else
      {
        out->digit[1] = -1;
        out->digit[2] = whole_part;
        out->digit[3] = decimal_part;
      }
    }
    else if (whole_part >= 10)
    {
      out->digit[0] = whole_part / 10;
      out->digit[1] = whole_part % 10;
      out->digit[2] = decimal_part;
    }
    else
    {
      out->digit[1] = whole_part;
      out->digit[2] = decimal_part;
    }
    out->show_dots = true;
    out->is_mmol = true;
  }
  else
  {
    int glucose_value = (int)glucose_data.current_gl_mgdl;
    if (glucose_value > 999)
      glucose_value = 999;
    if (glucose_value < 0)
      glucose_value = 0;
    if (time_slot)
    {
      out->digit[0] = -1;
      if (glucose_value >= 100)
      {
        out->digit[1] = glucose_value / 100;
        out->digit[2] = (glucose_value / 10) % 10;
        out->digit[3] = glucose_value % 10;
      }
      else
      {
        out->digit[1] = -1;
        out->digit[2] = glucose_value / 10;
        out->digit[3] = glucose_value % 10;
      }
    }
    else if (glucose_value >= 100)
    {
      out->digit[0] = glucose_value / 100;
      out->digit[1] = (glucose_value / 10) % 10;
      out->digit[2] = glucose_value % 10;
    }
    else
    {
      out->digit[1] = glucose_value / 10;
      out->digit[2] = glucose_value % 10;
    }
  }
}

static void fill_time_digits(digit_display_t *out, struct tm *ti)
{
  out->show_dots = true;
  out->is_mmol = false;
  bool is_pm = false;
  struct tm local = *ti;

  if (eeprom_12hour)
  {
    if (local.tm_hour == 0)
      local.tm_hour = 12;
    else if (local.tm_hour > 12)
    {
      local.tm_hour -= 12;
      is_pm = true;
    }
  }

  out->digit[0] = local.tm_hour / 10;
  out->digit[1] = local.tm_hour % 10;
  out->digit[2] = local.tm_min / 10;
  out->digit[3] = local.tm_min % 10;
  if (!eeprom_show_leading_zero && out->digit[0] == 0)
    out->digit[0] = -1;
  (void)is_pm;
}

/* Fill a digit_display_t with an integer value (0..999), right-aligned into digit[1..3],
 * leaving digit[0] blank. Used for weather temperature and HA entity readouts. */
static void fill_integer_digits(digit_display_t *out, int value)
{
  out->show_dots = false;
  out->is_mmol = false;
  out->decimal = false;
  for (int i = 0; i < 4; i++)
    out->digit[i] = -1;

  if (value < 0) value = 0;
  if (value > 999) value = 999;

  if (value >= 100)
  {
    out->digit[1] = value / 100;
    out->digit[2] = (value / 10) % 10;
    out->digit[3] = value % 10;
  }
  else if (value >= 10)
  {
    out->digit[2] = value / 10;
    out->digit[3] = value % 10;
  }
  else
  {
    out->digit[3] = value;
  }
}

/* Put a minus in the blank slot just left of the first digit. Callers leave that slot
 * free for negative values. */
static void prepend_minus(digit_display_t *out)
{
  int first = 0;
  while (first < NUM_DIGITS - 1 && out->digit[first] < 0)
    first++;
  if (first > 0)
    out->digit[first - 1] = DIGIT_MINUS;
}

/* True when every shown digit is 0, so a rounded-to-zero negative value gets no minus. */
static bool digits_all_zero(const digit_display_t *out)
{
  for (int i = 0; i < NUM_DIGITS; i++)
    if (out->digit[i] > 0)
      return false;
  return true;
}

static void fill_weather_digits(digit_display_t *out)
{
  double display_temp = eeprom_fahrenheit ? ((weather_temp * 9.0 / 5.0) + 32.0) : weather_temp;
  int temp_val = (int)round(display_temp < 0 ? -display_temp : display_temp);
  fill_integer_digits(out, temp_val);
  if (display_temp < 0 && !digits_all_zero(out))
    prepend_minus(out);
}

/* Split an HA state string into rounded integer and tenths parts. Returns true when the
 * value should be shown with one decimal: a ".N" suffix asked for decimals (N >= 1; the
 * digits have room for one) and the result still fits the 4 digit slots (up to 999.9).
 * Otherwise *int_part is the value rounded to a whole number, as without a suffix. */
static bool ha_value_parts(const char *s, int decimals, int *int_part, int *tenth)
{
  *int_part = 0;
  *tenth = 0;
  if (!s)
    return false;

  const double raw = atof(s);
  double v = fabs(raw);
  if (v > VALUE_PARSE_CAP)
    v = VALUE_PARSE_CAP;
  const int tenths = (int)round(v * TENTHS_PER_UNIT);
  const int max_whole = raw < 0 ? VALUE_MAX_WHOLE_NEG : VALUE_MAX_WHOLE;
  if (decimals >= 1 && tenths / TENTHS_PER_UNIT <= max_whole)
  {
    *int_part = tenths / TENTHS_PER_UNIT;
    *tenth = tenths % TENTHS_PER_UNIT;
    return true;
  }
  *int_part = (int)round(v);
  return false;
}

static void fill_ha_digits(digit_display_t *out, const char *ha_val, int decimals)
{
  int ip, tenth;
  const bool negative = ha_val && atof(ha_val) < 0;
  if (!ha_value_parts(ha_val, decimals, &ip, &tenth))
  {
    fill_integer_digits(out, ip);
    if (negative && !digits_all_zero(out))
      prepend_minus(out);
    return;
  }

  /* Integer digits right-aligned into digit[0..2], the tenth in digit[3]. */
  out->show_dots = false;
  out->is_mmol = false;
  out->decimal = true;
  for (int i = 0; i < 4; i++)
    out->digit[i] = -1;
  if (ip >= 100)
  {
    out->digit[0] = ip / 100;
    out->digit[1] = (ip / 10) % 10;
    out->digit[2] = ip % 10;
  }
  else if (ip >= 10)
  {
    out->digit[1] = ip / 10;
    out->digit[2] = ip % 10;
  }
  else
  {
    out->digit[2] = ip;
  }
  out->digit[3] = tenth;
  if (negative && !digits_all_zero(out))
    prepend_minus(out);
}

static void set_digit_sprite(lv_obj_t *objs[NUM_DIGITS], int position, int digit)
{
  if (digit < -1 || digit > DIGIT_MINUS)
    return;
  if (lv_image_get_offset_x(objs[position]) != -digit * DIGIT_WIDTH)
    lv_image_set_offset_x(objs[position], -digit * DIGIT_WIDTH);
}

static void align_time_style_digits(lv_obj_t *objs[NUM_DIGITS], lv_obj_t *dot_objs[2],
                                    int ox, int y, const digit_display_t *dd, bool show_dots)
{
  lv_obj_align(objs[0], LV_ALIGN_TOP_LEFT, ox + 0, y);
  lv_obj_align(objs[1], LV_ALIGN_TOP_LEFT, ox + 1 * 18, y);
  lv_obj_align(objs[2], LV_ALIGN_TOP_LEFT, ox + 2 * 18 + 6, y);
  lv_obj_align(objs[3], LV_ALIGN_TOP_LEFT, ox + 3 * 18 + 6, y);
  show_object(dot_objs[0], show_dots);
  show_object(dot_objs[1], show_dots);
  lv_obj_align(dot_objs[0], LV_ALIGN_TOP_LEFT, ox + 2 * 18 + 1, y + 10);
  lv_obj_align(dot_objs[1], LV_ALIGN_TOP_LEFT, ox + 2 * 18 + 1, y + 26);
}

static void align_glucose_mgdl_digits(lv_obj_t *objs[NUM_DIGITS], lv_obj_t *dot_objs[2],
                                      int ox, int y, const digit_display_t *dd)
{
  const int r = ox + GLUCOSE_VALUE_RIGHT_PX;
  const int x3 = r - DIGIT_WIDTH;
  const int x2 = x3 - DIGIT_WIDTH;
  const int x1 = x2 - DIGIT_WIDTH;
  lv_obj_align(objs[0], LV_ALIGN_TOP_LEFT, x1 - DIGIT_WIDTH - 6, y);
  lv_obj_align(objs[1], LV_ALIGN_TOP_LEFT, x1, y);
  lv_obj_align(objs[2], LV_ALIGN_TOP_LEFT, x2, y);
  lv_obj_align(objs[3], LV_ALIGN_TOP_LEFT, x3, y);
  show_object(dot_objs[0], false);
  show_object(dot_objs[1], false);
}

static void align_glucose_mmol_digits(lv_obj_t *objs[NUM_DIGITS], lv_obj_t *dot_objs[2],
                                      int ox, int y, const digit_display_t *dd)
{
  int dot_w = lv_obj_get_width(dot_objs[0]);
  if (dot_w <= 0)
    dot_w = MMOL_DOT_WIDTH_FALLBACK_PX;

  const int g = MMOL_DECIMAL_SIDE_GAP_PX;
  const int r = ox + GLUCOSE_VALUE_RIGHT_PX;
  const int x3 = r - DIGIT_WIDTH;
  const int x2 = x3 - DIGIT_WIDTH - 2 * g - dot_w;
  const int x1 = x2 - DIGIT_WIDTH;
  const int x0 = x1 - DIGIT_WIDTH - 6;

  lv_obj_align(objs[0], LV_ALIGN_TOP_LEFT, x0, y);
  lv_obj_align(objs[1], LV_ALIGN_TOP_LEFT, x1, y);
  lv_obj_align(objs[2], LV_ALIGN_TOP_LEFT, x2, y);
  lv_obj_align(objs[3], LV_ALIGN_TOP_LEFT, x3, y);
  show_object(dot_objs[0], true);
  show_object(dot_objs[1], false);
  lv_obj_align(dot_objs[0], LV_ALIGN_TOP_LEFT, x2 + DIGIT_WIDTH + g, y + 30);
}

static void align_glucose_digits(lv_obj_t *objs[NUM_DIGITS], lv_obj_t *dot_objs[2],
                                 int ox, int y, const digit_display_t *dd)
{
  if (dd->is_mmol)
    align_glucose_mmol_digits(objs, dot_objs, ox, y, dd);
  else
    align_glucose_mgdl_digits(objs, dot_objs, ox, y, dd);
}

/* Lay out the significant digits of a weather/HA value followed by an optional unit
 * label (degree symbol or HA unit), centered horizontally within the time digits' span
 * (TIME_SLOT_RIGHT_PX wide, starting at the time widget's x) so a 1-2 digit value does
 * not sit against the left edge. Anchored to the time widget so it follows the user's
 * layout. */
static void align_value_with_label_digits(lv_obj_t *objs[NUM_DIGITS], lv_obj_t *dot_objs[2],
                                          int ox, int y, const digit_display_t *dd,
                                          const char *unit, lv_obj_t *unit_label,
                                          lv_obj_t *unit_img)
{
  int first = 0; /* index of first significant digit (digit[3] is never blank) */
  while (first < NUM_DIGITS - 1 && dd->digit[first] < 0)
    first++;
  const int n_sig = NUM_DIGITS - first;
  const bool has_unit = unit_label && unit && unit[0] != '\0';

  /* One-decimal values: the dot sits between digit[2] and digit[3], same geometry as
   * the mmol/L glucose display. */
  int dec_extra = 0;
  if (dd->decimal)
  {
    int dot_w = lv_obj_get_width(dot_objs[0]);
    if (dot_w <= 0)
      dot_w = MMOL_DOT_WIDTH_FALLBACK_PX;
    dec_extra = 2 * MMOL_DECIMAL_SIDE_GAP_PX + dot_w;
  }

  /* Width of unit (plus its 1px gap); measured after the text is set so it follows
   * whatever label the user configured. */
  int unit_w = 0;
  if (has_unit)
  {
    lv_label_set_text(unit_label, unit);
    lv_obj_update_layout(unit_label);
    unit_w = 1 + lv_obj_get_width(unit_label);
  }
  if (unit_img)
    unit_w += DIGIT_WIDTH;

  int content_w = n_sig * DIGIT_WIDTH + dec_extra + unit_w;
  int start = (TIME_SLOT_RIGHT_PX - content_w) / 2;
  if (start < 0)
    start = 0; /* never push content left of the widget */
  const int x0 = ox + start;

  for (int i = 0; i < NUM_DIGITS; i++)
  {
    int rel = i - first;
    int x = x0 + (rel > 0 ? rel : 0) * DIGIT_WIDTH;
    if (dd->decimal && i == NUM_DIGITS - 1)
      x += dec_extra; /* the tenths digit sits after the dot */
    lv_obj_align(objs[i], LV_ALIGN_TOP_LEFT, x, y);
  }

  show_object(dot_objs[1], false);
  if (dd->decimal)
  {
    lv_obj_align(dot_objs[0], LV_ALIGN_TOP_LEFT,
                 x0 + (NUM_DIGITS - 1 - first) * DIGIT_WIDTH + MMOL_DECIMAL_SIDE_GAP_PX,
                 y + VALUE_DECIMAL_DOT_Y_PX);
    show_object(dot_objs[0], true);
  }
  else
  {
    show_object(dot_objs[0], false);
  }

  if (unit_label)
  {
    if (has_unit)
    {
      lv_obj_align(unit_label, LV_ALIGN_TOP_LEFT, x0 + n_sig * DIGIT_WIDTH + dec_extra + 1, y);
      show_object(unit_label, true);
    }
    else
    {
      show_object(unit_label, false);
    }
  }
  if (unit_img)
    lv_obj_align(unit_img, LV_ALIGN_TOP_LEFT, x0 + n_sig * DIGIT_WIDTH + dec_extra, y);
}

/* The group's degree glyph image, or NULL when its strip has no °C/°F glyphs (an older or
 * user font), in which case the text degree sign is used. */
static lv_obj_t *degree_glyph(lv_obj_t *digits[NUM_DIGITS], lv_obj_t *unit_img)
{
  return lv_image_get_src_width(digits[0]) >= DIGIT_UNIT_GLYPHS * DIGIT_WIDTH ? unit_img : NULL;
}

static void render_digit_group(lv_obj_t *objs[NUM_DIGITS], const digit_display_t *dd)
{
  for (int i = 0; i < 4; i++)
    set_digit_sprite(objs, i, dd->digit[i]);
}

static void update_cgm_dots_visibility(lv_obj_t *dot_objs[2], bool show_slot, const digit_display_t *dd)
{
  // Only adjust the dots when showing glucose: dot[0] becomes the mmol decimal
  // point, dot[1] is unused. For time (or weather/HA) leave them exactly as the
  // caller set them, otherwise the time colon gets hidden and isn't restored
  // when switching back from glucose.
  if (!show_slot)
    return;
  const bool is_mmol = (dd && dd->is_mmol) || eeprom_glucose_unit == 1;
  show_object(dot_objs[1], false);
  show_object(dot_objs[0], is_mmol);
}

static void apply_digit_display_visibility(lv_obj_t *digits[NUM_DIGITS], lv_obj_t *dot_objs[2],
                                           lv_obj_t *mgdl_img, lv_obj_t *unit_label,
                                           lv_obj_t *unit_img,
                                           const screen_layout_profile_t *layout,
                                           const schedule_runner_t *runner,
                                           screen_element_id_t elem)
{
  const bool show_time = layout_show_time_digits(layout, runner, elem);
  const bool show_glucose = layout_show_glucose_on_digits(layout, runner, elem);
  const bool show_weather = layout_show_weather_on_digits(layout, runner, elem);
  const bool show_ha = layout_show_ha_on_digits(layout, runner, elem);
  const bool show_slot_digits = show_time || show_glucose || show_weather || show_ha;

  for (int i = 0; i < 4; i++)
    show_object(digits[i], show_slot_digits);
  bool ha_decimal = false;
  if (show_ha && runner->count > 0)
  {
    int ip, tenth, decimals;
    const char *ha_val = get_ha_slot_value(runner->schedule[runner->current_idx].entity, &decimals);
    ha_decimal = ha_value_parts(ha_val, decimals, &ip, &tenth);
  }
  show_object(dot_objs[0], show_time || show_glucose || ha_decimal);
  show_object(dot_objs[1], show_time || show_glucose);
  update_cgm_dots_visibility(dot_objs, show_glucose, NULL);
  show_object(mgdl_img, show_glucose);
  const bool glyph = show_weather && degree_glyph(digits, unit_img) != NULL;
  bool degree_visible = (show_weather && !glyph) ||
                        (show_ha && runner->count > 0 &&
                         runner->schedule[runner->current_idx].label[0] != '\0');
  show_object(unit_label, degree_visible);
  show_object(unit_img, glyph);
}

static void apply_widget_visibility(const screen_layout_profile_t *layout)
{
  // Boot splash: until the clock is synced, keep only the frixos logo and the
  // boot message (Starting.../IP/etc.) on screen. Everything else was hidden at
  // startup and is revealed here only once we have a valid time. (This runs at
  // boot via display_changed(), before the first NTP sync.)
  if (!time_valid)
  {
    show_object(label_msg_clip, true);
    return;
  }

  const screen_widget_t *w_weather = &layout->widget[SCREEN_ELEM_WEATHER];
  const screen_widget_t *w_moon = &layout->widget[SCREEN_ELEM_MOON];
  const screen_widget_t *w_msg = &layout->widget[SCREEN_ELEM_MESSAGE];

  const bool show_time_digits = layout_show_time_digits(layout, &primary_runner, SCREEN_ELEM_TIME);

  apply_digit_display_visibility(digit_objs, dots, img_mgdl, label_degree, img_unit, layout, &primary_runner,
                                 SCREEN_ELEM_TIME);
  apply_digit_display_visibility(aux_digit_objs, aux_dots, img_mgdl_aux, label_degree_aux, img_unit_aux,
                                 layout, &aux_runner, SCREEN_ELEM_TIME_AUX);
  show_object(img_ampm, show_time_digits && eeprom_12hour);

  show_object(img_weather, w_weather->enabled && weather_valid && time_valid);
  show_object(img_moon, w_moon->enabled && time_valid);
  const bool msg_visible = w_msg->enabled || !time_valid;
  show_object(label_msg_clip, msg_visible);
  if (!msg_visible)
    show_object(label_msg_loop, false); // hide the seamless-scroll copy too (#190)

  if (wifi_disabled_by_active_hours)
  {
    show_object(img_wifi, layout->widget[SCREEN_ELEM_WIFI_OFF].enabled);
    show_object(img_glucose, false);
    show_object(img_glucose_trend, false);
  }
  else
  {
    show_object(img_wifi, false);
    show_object(img_glucose, layout->widget[SCREEN_ELEM_GLUCOSE_LEVEL].enabled && is_glucose_on());
    show_object(img_glucose_trend, layout->widget[SCREEN_ELEM_GLUCOSE_TREND].enabled && is_glucose_on() && is_glucose_fresh());
  }

  // User icons: shown when enabled and the JPG exists (icon_src_ok cached by
  // update_icon_srcs). Hidden during the boot splash via the !time_valid return.
  for (int i = 0; i < SCREEN_ICON_COUNT; i++)
    show_object(img_icon[i], icon_src_ok[i] && layout->widget[SCREEN_ELEM_ICON_1 + i].enabled);
}

#define SCREEN_LAYER_MAX 4

static uint8_t screen_widget_layer(const screen_widget_t *w)
{
  if (!w)
    return 0;
  return w->z <= SCREEN_LAYER_MAX ? w->z : SCREEN_LAYER_MAX;
}

static void screen_layout_push_obj(lv_obj_t *obj, lv_obj_t **objs, int *count, int max_count)
{
  if (obj && *count < max_count)
    objs[(*count)++] = obj;
}

static void screen_layout_collect_elem_objects(screen_element_id_t id, lv_obj_t **objs, int *count)
{
  switch (id)
  {
  case SCREEN_ELEM_GLUCOSE_LEVEL:
    screen_layout_push_obj(img_glucose, objs, count, 12);
    break;
  case SCREEN_ELEM_GLUCOSE_TREND:
    screen_layout_push_obj(img_glucose_trend, objs, count, 12);
    break;
  case SCREEN_ELEM_WIFI_OFF:
    screen_layout_push_obj(img_wifi, objs, count, 12);
    break;
  case SCREEN_ELEM_WEATHER:
    screen_layout_push_obj(img_weather, objs, count, 12);
    break;
  case SCREEN_ELEM_MOON:
    screen_layout_push_obj(img_moon, objs, count, 12);
    break;
  case SCREEN_ELEM_TIME:
    for (int i = 0; i < NUM_DIGITS; i++)
      screen_layout_push_obj(digit_objs[i], objs, count, 12);
    screen_layout_push_obj(dots[0], objs, count, 12);
    screen_layout_push_obj(dots[1], objs, count, 12);
    screen_layout_push_obj(img_mgdl, objs, count, 12);
    screen_layout_push_obj(label_degree, objs, count, 12);
    screen_layout_push_obj(img_unit, objs, count, 12);
    break;
  case SCREEN_ELEM_TIME_AUX:
    for (int i = 0; i < NUM_DIGITS; i++)
      screen_layout_push_obj(aux_digit_objs[i], objs, count, 12);
    screen_layout_push_obj(aux_dots[0], objs, count, 12);
    screen_layout_push_obj(aux_dots[1], objs, count, 12);
    screen_layout_push_obj(img_mgdl_aux, objs, count, 12);
    screen_layout_push_obj(label_degree_aux, objs, count, 12);
    screen_layout_push_obj(img_unit_aux, objs, count, 12);
    break;
  case SCREEN_ELEM_AMPM:
    screen_layout_push_obj(img_ampm, objs, count, 12);
    break;
  case SCREEN_ELEM_MESSAGE:
    screen_layout_push_obj(label_msg_clip, objs, count, 12);
    break;
  case SCREEN_ELEM_DIGIT_LABEL:
    screen_layout_push_obj(label_digit, objs, count, 12);
    break;
  case SCREEN_ELEM_DIGIT_LABEL_AUX:
    screen_layout_push_obj(label_digit_aux, objs, count, 12);
    break;
  case SCREEN_ELEM_GRAPH:
    screen_layout_push_obj(graph_canvas, objs, count, 12);
    break;
  default:
    if (screen_elem_is_static_text(id))
      screen_layout_push_obj(label_static[screen_static_text_index(id)], objs, count, 12);
    else if (screen_elem_is_icon(id))
      screen_layout_push_obj(img_icon[screen_icon_index(id)], objs, count, 12);
    break;
  }
}

static void apply_screen_layout_z_order(const screen_layout_profile_t *layout)
{
  int order[SCREEN_ELEM_COUNT];
  for (int i = 0; i < SCREEN_ELEM_COUNT; i++)
    order[i] = i;

  for (int i = 0; i < SCREEN_ELEM_COUNT - 1; i++)
  {
    for (int j = 0; j < SCREEN_ELEM_COUNT - i - 1; j++)
    {
      uint8_t zj = screen_widget_layer(&layout->widget[order[j]]);
      uint8_t zjp1 = screen_widget_layer(&layout->widget[order[j + 1]]);
      if (zj > zjp1 || (zj == zjp1 && order[j] > order[j + 1]))
      {
        int tmp = order[j];
        order[j] = order[j + 1];
        order[j + 1] = tmp;
      }
    }
  }

  static lv_obj_t *wanted[SCREEN_ELEM_COUNT * 12];
  int n = 0;
  for (int i = 0; i < SCREEN_ELEM_COUNT; i++)
  {
    lv_obj_t *objs[12];
    int count = 0;
    screen_layout_collect_elem_objects((screen_element_id_t)order[i], objs, &count);
    for (int j = 0; j < count; j++)
      wanted[n++] = objs[j];
  }

  // Each move invalidates the whole screen, so skip them when the stacking
  // is already right (the usual case on a font or settings refresh).
  lv_obj_t *scr = lv_scr_act();
  const int32_t first = (int32_t)lv_obj_get_child_count(scr) - n;
  bool in_order = first >= 0;
  for (int k = 0; in_order && k < n; k++)
    in_order = lv_obj_get_child(scr, first + k) == wanted[k];
  if (!in_order)
  {
    for (int k = 0; k < n; k++)
      lv_obj_move_foreground(wanted[k]);
  }

  raise_grid_foreground();
}

static void apply_screen_layout_positions(void)
{
  if (!screen_layout_positions_live)
    return;

  const screen_layout_profile_t *layout = &eeprom_screen_layout.profile[font_index];
  const screen_widget_t *w_weather = &layout->widget[SCREEN_ELEM_WEATHER];
  const screen_widget_t *w_moon = &layout->widget[SCREEN_ELEM_MOON];
  const screen_widget_t *w_glucose_level = &layout->widget[SCREEN_ELEM_GLUCOSE_LEVEL];
  const screen_widget_t *w_wifi = &layout->widget[SCREEN_ELEM_WIFI_OFF];
  const screen_widget_t *w_glucose_trend = &layout->widget[SCREEN_ELEM_GLUCOSE_TREND];
  const screen_widget_t *w_time = &layout->widget[SCREEN_ELEM_TIME];
  const screen_widget_t *w_time_aux = &layout->widget[SCREEN_ELEM_TIME_AUX];
  const screen_widget_t *w_ampm = &layout->widget[SCREEN_ELEM_AMPM];
  const screen_widget_t *w_msg = &layout->widget[SCREEN_ELEM_MESSAGE];

  lvgl_port_lock(0);
  lv_obj_align(img_weather, LV_ALIGN_TOP_LEFT, layout_abs_x(w_weather), layout_abs_y(w_weather));
  lv_obj_align(img_moon, LV_ALIGN_TOP_LEFT, layout_abs_x(w_moon), layout_abs_y(w_moon));
  lv_obj_align(img_glucose, LV_ALIGN_TOP_LEFT, layout_abs_x(w_glucose_level), layout_abs_y(w_glucose_level));
  lv_obj_align(img_wifi, LV_ALIGN_TOP_LEFT, layout_abs_x(w_wifi), layout_abs_y(w_wifi));
  lv_obj_align(img_glucose_trend, LV_ALIGN_TOP_LEFT, layout_abs_x(w_glucose_trend), layout_abs_y(w_glucose_trend));
  lv_obj_align(img_mgdl, LV_ALIGN_TOP_LEFT, layout_abs_x(w_time) + GLUCOSE_UNIT_X_PX, layout_abs_y(w_time) + 5);
  lv_obj_align(img_mgdl_aux, LV_ALIGN_TOP_LEFT, layout_abs_x(w_time_aux) + GLUCOSE_UNIT_X_PX, layout_abs_y(w_time_aux) + 5);

  for (int i = 0; i < 4; i++)
    lv_obj_align(digit_objs[i], LV_ALIGN_TOP_LEFT, layout_abs_x(w_time) + i * 18 + (i > 1 ? 6 : 0), layout_abs_y(w_time));
  for (int i = 0; i < 4; i++)
    lv_obj_align(aux_digit_objs[i], LV_ALIGN_TOP_LEFT, layout_abs_x(w_time_aux) + i * 18 + (i > 1 ? 6 : 0), layout_abs_y(w_time_aux));
  lv_obj_align(img_ampm, LV_ALIGN_TOP_LEFT, layout_abs_x(w_ampm), layout_abs_y(w_ampm));
  lv_obj_align(dots[0], LV_ALIGN_TOP_LEFT, layout_abs_x(w_time) + 2 * 18 + 1, layout_abs_y(w_time) + 10);
  lv_obj_align(dots[1], LV_ALIGN_TOP_LEFT, layout_abs_x(w_time) + 2 * 18 + 1, layout_abs_y(w_time) + 26);
  lv_obj_align(aux_dots[0], LV_ALIGN_TOP_LEFT, layout_abs_x(w_time_aux) + 2 * 18 + 1, layout_abs_y(w_time_aux) + 10);
  lv_obj_align(aux_dots[1], LV_ALIGN_TOP_LEFT, layout_abs_x(w_time_aux) + 2 * 18 + 1, layout_abs_y(w_time_aux) + 26);
  place_message_clip(layout_abs_x(w_msg), layout_abs_y(w_msg));
  if (graph_canvas)
  {
    const screen_widget_t *w_graph = &layout->widget[SCREEN_ELEM_GRAPH];
    lv_obj_align(graph_canvas, LV_ALIGN_TOP_LEFT, layout_abs_x(w_graph), layout_abs_y(w_graph));
  }
  for (int i = 0; i < SCREEN_ICON_COUNT; i++)
  {
    const screen_widget_t *w_icon = &layout->widget[SCREEN_ELEM_ICON_1 + i];
    lv_obj_align(img_icon[i], LV_ALIGN_TOP_LEFT, layout_abs_x(w_icon), layout_abs_y(w_icon));
  }
  lvgl_port_unlock();

  update_static_text_labels();
  update_digit_label_widgets();

  lvgl_port_lock(0);
  apply_screen_layout_z_order(layout);
  lvgl_port_unlock();
}

// Render the generic graph widget into its RGB565 canvas. Snapshots the ring
// under the graph mutex, then draws under the LVGL lock (the two locks are
// never held together). Skips the redraw when nothing changed to avoid
// per-minute flicker.
//
// The canvas drawing approach (band/axis markers) is derived from the CGM
// glucose graph contributed by Benoit Poirier in PR #180.

// Draw a crisp line into the canvas buffer with Bresenham + direct pixel
// writes. lv_draw_line does not render thin diagonal lines visibly on this
// RGB565 canvas (anti-aliased coverage fades out), so the trend line is drawn
// by hand. thick=true gives a 2px line, else 1px. Pixels clamped to bounds.
// Format a ring value (x10) for display. One decimal when the visible range is
// small (e.g. temperature), whole numbers otherwise (e.g. glucose/power).
static void graph_fmt(char *buf, size_t sz, float ring_val, bool dec)
{
  if (dec)
    snprintf(buf, sz, "%.1f", ring_val / 10.0f);
  else
    snprintf(buf, sz, "%d", (int)lroundf(ring_val / 10.0f));
}

static void graph_px_line(lv_obj_t *cv, int x0, int y0, int x1, int y1, int w, int h, lv_color_t c, bool thick)
{
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  int omax = thick ? 1 : 0;
  for (;;)
  {
    for (int ox = 0; ox <= omax; ox++)
      for (int oy = 0; oy <= omax; oy++)
      {
        int px = x0 + ox, py = y0 + oy;
        if (px >= 0 && px < w && py >= 0 && py < h)
          lv_canvas_set_px(cv, px, py, c, LV_OPA_COVER);
      }
    if (x0 == x1 && y0 == y1)
      break;
    int e2 = 2 * err;
    if (e2 >= dy) { err += dy; x0 += sx; }
    if (e2 <= dx) { err += dx; y0 += sy; }
  }
}

void update_graph(void)
{
  if (!graph_canvas)
    return;

  // The graph is part of the layout: during the boot splash (no time yet) it
  // stays hidden, like everything except the logo and the boot message.
  if (!time_valid)
    return;

  const screen_layout_profile_t *layout_p = &eeprom_screen_layout.profile[font_index];
  const screen_widget_t *w = &layout_p->widget[SCREEN_ELEM_GRAPH];
  const screen_graph_cfg_t *g = &layout_p->graph;

  static time_t last_render_sample = -1;
  static bool last_render_shown = false;

  if (!w->enabled || g->token[0] == '\0')
  {
    if (last_render_shown || graph_canvas_buf)
    {
      lvgl_port_lock(0);
      lv_obj_add_flag(graph_canvas, LV_OBJ_FLAG_HIDDEN);
      if (graph_canvas_buf) // hidden -> not drawn, safe to release the buffer
      {
        free(graph_canvas_buf);
        graph_canvas_buf = NULL;
      }
      lvgl_port_unlock();
      last_render_shown = false;
      last_render_sample = -1;
    }
    return;
  }

  int32_t samp[GRAPH_MAX_POINTS];
  time_t last_sample = 0;
  uint16_t interval_min = g->interval_min ? g->interval_min : 1;
  int n = graph_snapshot(samp, GRAPH_MAX_POINTS, &last_sample, &interval_min);

  // Nothing new since last render and already shown -> skip (no flicker),
  // unless a config edit asked for an immediate redraw.
  if (!graph_force_redraw && last_render_shown && last_sample == last_render_sample)
    return;
  graph_force_redraw = false;

  int gw = (int)g->width;
  if (gw < GRAPH_MIN_W) gw = GRAPH_MIN_W;
  if (gw > GRAPH_MAX_W) gw = GRAPH_MAX_W;
  int gh = (int)g->height;
  if (gh < GRAPH_MIN_H) gh = GRAPH_MIN_H;
  if (gh > GRAPH_MAX_H) gh = GRAPH_MAX_H;

  const bool show_yaxis = (g->flags & GRAPH_FLAG_SHOW_AXIS) != 0;  // value (Y) axis + labels
  const bool show_xaxis = (g->flags & GRAPH_FLAG_SHOW_XAXIS) != 0; // time (X) axis + labels
  const bool show_value = (g->flags & GRAPH_FLAG_SHOW_VALUE) != 0;
  const bool band_on = (g->flags & GRAPH_FLAG_BAND) != 0;
  const bool boolean = (g->flags & GRAPH_FLAG_BOOLEAN) != 0;
  const bool autoscale = (g->flags & GRAPH_FLAG_AUTOSCALE) != 0;
  const bool thick = (g->flags & GRAPH_FLAG_THICK) != 0;

  // Band thresholds are order-independent: the lower value is the low edge and
  // the higher is the high edge, so entering them inverted still draws a correct
  // band (#192). Used in place of g->band_low / g->band_high below.
  int16_t band_lo = g->band_low, band_hi = g->band_high;
  if (band_lo != GRAPH_VAL_UNSET && band_hi != GRAPH_VAL_UNSET && band_lo > band_hi)
  {
    int16_t bt = band_lo; band_lo = band_hi; band_hi = bt;
  }

  lv_color_t col_line = lv_color_make(w->color_r, w->color_g, w->color_b);
  lv_color_t col_bg = lv_color_make(w->bg_r, w->bg_g, w->bg_b);
  lv_color_t col_band = lv_color_make(g->band_r, g->band_g, g->band_b);
  lv_color_t col_warn = lv_color_make(g->warn_r, g->warn_g, g->warn_b);
  lv_color_t col_axis = lv_color_make(g->axis_r, g->axis_g, g->axis_b);

  int left_m = show_yaxis ? 17 : 1; // 16px fits 4 Tiny5 digits (4px adv) exactly
  int top_m = 1;
  int right_m = 1;
  int bot_m = show_xaxis ? 8 : 1;
  int px1 = left_m, px2 = gw - right_m - 1;
  int py1 = top_m, py2 = gh - bot_m - 1;
  int pw = px2 - px1 + 1, ph = py2 - py1 + 1;
  if (pw < 2 || ph < 2)
    return;

  // Data range over valid samples.
  float dmin = 1e9f, dmax = -1e9f;
  int valid = 0;
  int32_t last_valid = GRAPH_SAMPLE_UNSET;
  for (int i = 0; i < n; i++)
  {
    if (samp[i] == GRAPH_SAMPLE_UNSET)
      continue;
    valid++;
    last_valid = samp[i];
    float v = samp[i];
    if (v < dmin) dmin = v;
    if (v > dmax) dmax = v;
  }

  // ymin/ymax are in ring units (value x10), matching samp[]. Config values
  // (y_min/y_max, band) are real units, so they are x10 where used.
  float ymin, ymax;
  const bool manual_range = (!autoscale && g->y_min != GRAPH_VAL_UNSET &&
                             g->y_max != GRAPH_VAL_UNSET && g->y_max > g->y_min);
  if (boolean)
  {
    ymin = 0.0f;
    ymax = 10.0f; // 1 x10
  }
  else if (manual_range)
  {
    ymin = (float)g->y_min * 10.0f;
    ymax = (float)g->y_max * 10.0f;
  }
  else if (valid > 0)
  {
    ymin = dmin;
    ymax = dmax;
    if (ymax <= ymin) // single / flat value -> pad +-1 real unit so it's centred
    {
      ymin -= 10.0f;
      ymax += 10.0f;
    }
  }
  else
  {
    ymin = 0.0f;
    ymax = 10.0f;
  }
  // Keep the high/low bands on screen: when bands are enabled and the scale is
  // auto (not an explicit fixed y_min/y_max), widen the range to include both
  // thresholds so they never fall off the top or bottom of the plot.
  if (band_on && !boolean && !manual_range &&
      band_lo != GRAPH_VAL_UNSET && band_hi != GRAPH_VAL_UNSET &&
      band_hi > band_lo)
  {
    const float bl = (float)band_lo * 10.0f;
    const float bh = (float)band_hi * 10.0f;
    if (bl < ymin) ymin = bl;
    if (bh > ymax) ymax = bh;
  }

  // Snap the Y bounds to whole units: ceil the top, floor the bottom, so the
  // axis labels are clean integers and the scale matches them.
  ymax = ceilf(ymax / 10.0f) * 10.0f;
  ymin = floorf(ymin / 10.0f) * 10.0f;
  if (ymax <= ymin) ymax = ymin + 10.0f;
  float yrange = ymax - ymin;
  if (yrange < 1e-6f) yrange = 1.0f;

  // Fixed window: newest sample at px2, one slot left per older sample.
  int slots = (g->points > 1) ? (g->points - 1) : 1;
  float px_per_slot = (float)(pw - 1) / (float)slots;

  // Inset the curve/band a couple of px from the top/bottom plot edges so the
  // trend isn't drawn flush against (and partly clipped at) the boundary when a
  // data extreme lands exactly on the snapped ymin/ymax. (#188)
  int cmargin = (ph > 10) ? 2 : 0;
  int cy1 = py1 + cmargin, cy2 = py2 - cmargin;
  int cph = cy2 - cy1 + 1;

#define V2Y(v) (cy2 - (int)(((float)(v) - ymin) / yrange * (float)(cph - 1)))
#define CY(y) ((y) < py1 ? py1 : ((y) > py2 ? py2 : (y)))
#define I2X(i) (px2 - (int)((float)((n - 1) - (i)) * px_per_slot))

  lvgl_port_lock(0);
  lv_obj_add_flag(graph_canvas, LV_OBJ_FLAG_HIDDEN);
  // Allocated once at max size: resizing on every layout/profile change
  // fragmented the heap and the realloc then failed on each render.
  if (graph_canvas_buf == NULL)
  {
    size_t need = (size_t)GRAPH_MAX_W * GRAPH_MAX_H * 2;
    graph_canvas_buf = malloc(need);
    if (!graph_canvas_buf)
    {
      ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "graph_canvas_buf alloc %u failed", (unsigned)need);
      lvgl_port_unlock();
      return;
    }
  }
  lv_canvas_set_buffer(graph_canvas, graph_canvas_buf, gw, gh, LV_COLOR_FORMAT_RGB565);
  lv_canvas_fill_bg(graph_canvas, col_bg, LV_OPA_COVER);
  lv_layer_t layer;
  lv_canvas_init_layer(graph_canvas, &layer);

  // 1. Low/high band: shade the in-range zone, then draw a crisp horizontal
  //    line at each threshold (axis colour) so the band levels are unmistakable.
  if (band_on && band_lo != GRAPH_VAL_UNSET && band_hi != GRAPH_VAL_UNSET && band_hi > band_lo)
  {
    int yh = CY(V2Y(band_hi * 10));
    int yl = CY(V2Y(band_lo * 10));
    if (yl > yh)
    {
      lv_draw_rect_dsc_t bd;
      lv_draw_rect_dsc_init(&bd);
      bd.bg_color = col_band;
      bd.bg_opa = LV_OPA_COVER;
      bd.border_width = 0;
      lv_area_t ba = {px1, yh, px2, yl};
      lv_draw_rect(&layer, &bd, &ba);
    }
    lv_draw_line_dsc_t bl;
    lv_draw_line_dsc_init(&bl);
    bl.width = 1;
    bl.color = col_axis;
    bl.opa = LV_OPA_COVER;
    bl.p1.x = px1; bl.p1.y = yh; bl.p2.x = px2; bl.p2.y = yh; // high threshold
    lv_draw_line(&layer, &bl);
    bl.p1.x = px1; bl.p1.y = yl; bl.p2.x = px2; bl.p2.y = yl; // low threshold
    lv_draw_line(&layer, &bl);
  }

  // (The trend polyline is drawn after finish_layer with direct pixels — see
  // graph_px_line — because lv_draw_line doesn't render thin diagonals here.)

  // 3. Axis + labels. The value (Y) axis and time (X) axis are independent so a
  //    user can hide either to reclaim space (#189): hiding Y frees the left
  //    margin, hiding X frees the bottom margin (handled via left_m/bot_m).
  if (show_yaxis || show_xaxis)
  {
    lv_draw_line_dsc_t al;
    lv_draw_line_dsc_init(&al);
    al.width = 1;
    al.color = col_axis;

    lv_draw_label_dsc_t lb;
    lv_draw_label_dsc_init(&lb);
    lb.font = &graph_tiny5; // compact 5px font for the x/y axis labels
    lb.color = col_axis;
    lb.opa = LV_OPA_COVER;
    lb.text_local = 1; // deferred draw: strdup the stack strings

    if (show_yaxis)
    {
      al.p1.x = px1 - 1; al.p1.y = py1; al.p2.x = px1 - 1; al.p2.y = py2 + 1;
      lv_draw_line(&layer, &al); // vertical axis line

      // Y bounds are whole units (ceil/floor) -> integer labels.
      char ymax_s[8], ymin_s[8];
      graph_fmt(ymax_s, sizeof(ymax_s), ymax, false);
      graph_fmt(ymin_s, sizeof(ymin_s), ymin, false);
      lb.align = LV_TEXT_ALIGN_RIGHT;
      lb.text = ymax_s;
      lv_area_t yat = {0, py1, px1 - 2, py1 + 8};
      lv_draw_label(&layer, &lb, &yat);
      lb.text = ymin_s;
      lv_area_t yab = {0, py2, px1 - 2, py2 + 8};
      lv_draw_label(&layer, &lb, &yab);
    }

    if (show_xaxis)
    {
      al.p1.x = px1 - 1; al.p1.y = py2 + 1; al.p2.x = px2; al.p2.y = py2 + 1;
      lv_draw_line(&layer, &al); // horizontal axis line

      char xnow[6] = "now";
      lb.align = LV_TEXT_ALIGN_RIGHT;
      lb.text = xnow;
      // Wide enough that "now" never overflows, right edge 6px in; raised 1px.
      lv_area_t xar = {px2 - 24, py2 + 1, px2 - 2, gh - 1};
      lv_draw_label(&layer, &lb, &xar);

      // Window duration label, e.g. 60 points x 1 min -> "-1h", x 5 min -> "-5h".
      long span_min = (long)g->points * (long)interval_min;
      char xleft[10];
      if (span_min >= 60)
        snprintf(xleft, sizeof(xleft), "-%ldh", span_min / 60);
      else
        snprintf(xleft, sizeof(xleft), "-%ldm", span_min);
      lb.align = LV_TEXT_ALIGN_LEFT;
      lb.text = xleft;
      lv_area_t xal = {px1, py2 + 2, px1 + 22, gh - 1};
      lv_draw_label(&layer, &lb, &xal);
    }
  }

  // 4. Current value readout, anchored to the emptier half of the plot so it
  //    doesn't sit on the curve: when the latest point is high (upper half) put
  //    the value at the bottom, when it's low put it at the top. (#193)
  if (show_value && last_valid != GRAPH_SAMPLE_UNSET)
  {
    lv_draw_label_dsc_t vb;
    lv_draw_label_dsc_init(&vb);
    vb.font = &graph_tiny5; // compact 5px font, matching the axis labels
    vb.color = col_line;
    vb.opa = LV_OPA_COVER;
    vb.text_local = 1;
    vb.align = LV_TEXT_ALIGN_RIGHT;
    char vt[12];
    graph_fmt(vt, sizeof(vt), (float)last_valid, (yrange < 200.0f));
    vb.text = vt;
    int vy = CY(V2Y((float)last_valid));
    int vtop = ((vy - py1) < (py2 - py1) / 2) ? (py2 - 8) : py1;
    if (vtop < py1) vtop = py1;
    if (vtop + 8 > py2) vtop = py2 - 8;
    lv_area_t va = {px1, vtop, px2, vtop + 8};
    lv_draw_label(&layer, &vb, &va);
  }

  lv_canvas_finish_layer(graph_canvas, &layer);

  // 5. Trend polyline (direct pixels, on top of the band/axes). Connect each
  // valid sample to the PREVIOUS valid one, skipping empty bins between them
  // (CGM history is sparser than the bin interval); break only across a long
  // gap so a real outage isn't bridged with a straight line.
  if (valid >= 2)
  {
    int max_gap = g->points / 2;
    if (max_gap < 4)
      max_gap = 4;
    int prev = -1;
    for (int i = 0; i < n; i++)
    {
      if (samp[i] == GRAPH_SAMPLE_UNSET)
        continue;
      if (prev >= 0 && (i - prev) <= max_gap)
      {
        float v1 = samp[prev], v2 = samp[i];
        int x1 = I2X(prev), x2 = I2X(i);
        int y1 = CY(V2Y(v1)), y2 = CY(V2Y(v2));
        const bool have_band = band_on && band_lo != GRAPH_VAL_UNSET && band_hi != GRAPH_VAL_UNSET;
        if (boolean)
        {
          lv_color_t c = col_line;
          if (have_band)
          {
            float avg = (v1 + v2) * 0.5f; // ring units (x10); band is real -> x10
            if (avg < (float)band_lo * 10.0f || avg > (float)band_hi * 10.0f)
              c = col_warn;
          }
          graph_px_line(graph_canvas, x1, y1, x2, y1, gw, gh, c, thick); // hold
          graph_px_line(graph_canvas, x2, y1, x2, y2, gw, gh, c, thick); // step
        }
        else if (have_band)
        {
          // Split the segment at each band-threshold crossing so the warn colour
          // covers exactly the out-of-band part: colouring by the segment average
          // flipped the whole segment up to half a step before the real crossing.
          const float lo10 = (float)band_lo * 10.0f;
          const float hi10 = (float)band_hi * 10.0f;
          const float dv = v2 - v1;
          float ts[2];
          int nts = 0;
          if (fabsf(dv) > 1e-6f)
          {
            const float cand[2] = {lo10, hi10};
            for (int k = 0; k < 2; k++)
            {
              float t = (cand[k] - v1) / dv;
              if (t > 0.0f && t < 1.0f) ts[nts++] = t;
            }
            if (nts == 2 && ts[0] > ts[1]) { float tmp = ts[0]; ts[0] = ts[1]; ts[1] = tmp; }
          }
          float prevT = 0.0f;
          int ax = x1, ay = y1;
          for (int s = 0; s <= nts; s++)
          {
            float curT = (s < nts) ? ts[s] : 1.0f;
            float midV = v1 + dv * ((prevT + curT) * 0.5f);
            lv_color_t c = (midV < lo10 || midV > hi10) ? col_warn : col_line;
            int bx = x1 + (int)lroundf((float)(x2 - x1) * curT);
            int by = y1 + (int)lroundf((float)(y2 - y1) * curT);
            graph_px_line(graph_canvas, ax, ay, bx, by, gw, gh, c, thick);
            ax = bx;
            ay = by;
            prevT = curT;
          }
        }
        else
        {
          graph_px_line(graph_canvas, x1, y1, x2, y2, gw, gh, col_line, thick);
        }
      }
      prev = i;
    }
  }
  else if (valid == 1)
  {
    // A single reading can't form a line -> draw a 3x3 marker so it's visible.
    for (int i = 0; i < n; i++)
    {
      if (samp[i] == GRAPH_SAMPLE_UNSET)
        continue;
      int mx = I2X(i), my = CY(V2Y(samp[i]));
      for (int ox = -1; ox <= 1; ox++)
        for (int oy = -1; oy <= 1; oy++)
        {
          int px = mx + ox, py = my + oy;
          if (px >= 0 && px < gw && py >= 0 && py < gh)
            lv_canvas_set_px(graph_canvas, px, py, col_line, LV_OPA_COVER);
        }
      break;
    }
  }

  lv_obj_clear_flag(graph_canvas, LV_OBJ_FLAG_HIDDEN);
  lvgl_port_unlock();

  last_render_sample = last_sample;
  last_render_shown = true;

#undef V2Y
#undef CY
#undef I2X
}

static void handle_screen_layout_on_wifi(void)
{
  static bool latched = false;

  if (latched || !wifi_connected)
    return;

  latched = true;
  screen_layout_positions_live = true;
  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi connected, applying screen layout positions");
  display_changed();
}

static void display_apply(bool restart_schedule);

// this is the initialization needed when stuff about the display has changed
void display_changed(void)
{
  display_apply(true);
}

// restart_schedule: start the clock/glucose/weather alternation from its first slot. A day/night
// switch keeps it running, since both profiles share one schedule; restarting it on every switch
// left the clock stuck on the first slot while the light hovered around the threshold.
static void display_apply(bool restart_schedule)
{
  lv_obj_t *scr = lv_scr_act();
  char buf[128];
  /* Task lock */

  sync_schedule_runners();
  if (restart_schedule)
  {
    primary_runner.slot_start = 0;
    primary_runner.current_idx = 0;
    primary_runner.showing_glucose = false;
    primary_runner.showing_weather = false;
    primary_runner.showing_ha = false;
    aux_runner.slot_start = 0;
    aux_runner.current_idx = 0;
    aux_runner.showing_glucose = false;
    aux_runner.showing_weather = false;
    aux_runner.showing_ha = false;
  }

  lvgl_port_lock(0);
  lv_image_header_cache_drop(NULL); // files may have been uploaded or renamed under the same name
  st7735_set_rotation_and_mirror(eeprom_rotation, eeprom_mirroring);
  lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

  show_grid(eeprom_show_grid);
  find_file(buf, sizeof(buf), eeprom_font[font_index], "font");
  lv_image_set_src(img_digits_sprite, buf);
  lv_obj_align(img_digits_sprite, LV_ALIGN_TOP_LEFT, 0, 0);
  find_file(buf, sizeof(buf), eeprom_aux_font[font_index], "font");
  lv_image_set_src(img_digits_sprite_aux, buf);
  lv_obj_align(img_digits_sprite_aux, LV_ALIGN_TOP_LEFT, 0, 0);
  lvgl_port_unlock();

  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Display change: lx %.1f idx %i flt %i fnt %s",
              lux, font_index, eeprom_color_filter[font_index], buf);

  lvgl_port_lock(0);

  find_file(buf, sizeof(buf), eeprom_font[font_index], "weather");
  lv_image_set_src(img_weather, buf);
  lv_image_set_inner_align(img_weather, LV_ALIGN_TOP_LEFT);
  lv_obj_set_size(img_weather, 32, 22);
  const screen_layout_profile_t *layout = &eeprom_screen_layout.profile[font_index];

  find_file(buf, sizeof(buf), eeprom_font[font_index], "moon");
  lv_image_set_src(img_moon, buf);
  lv_image_set_inner_align(img_moon, LV_ALIGN_TOP_LEFT);
  lv_obj_set_size(img_moon, 14, 14);

  // Load glucose icon
  find_file(buf, sizeof(buf), eeprom_font[font_index], "glucose");
  lv_image_set_src(img_glucose, buf);
  lv_image_set_inner_align(img_glucose, LV_ALIGN_TOP_LEFT);
  lv_obj_set_size(img_glucose, 14, 20);

  // Load WiFi disabled icon
  find_file(buf, sizeof(buf), eeprom_font[font_index], "wifi-off");
  lv_image_set_src(img_wifi, buf);
  lv_image_set_inner_align(img_wifi, LV_ALIGN_TOP_LEFT);
  lv_obj_set_size(img_wifi, 20, 20);

  find_file(buf, sizeof(buf), eeprom_font[font_index], "trend");
  lv_image_set_src(img_glucose_trend, buf);
  lv_image_set_inner_align(img_glucose_trend, LV_ALIGN_TOP_LEFT);
  lv_obj_set_size(img_glucose_trend, 12, 14);

  // Load mgdl image
  find_file(buf, sizeof(buf), eeprom_font[font_index], "units");
  lv_image_set_src(img_mgdl, buf);
  lv_image_set_inner_align(img_mgdl, LV_ALIGN_TOP_LEFT);
  lv_obj_set_size(img_mgdl, 12, 24);
  lv_image_set_src(img_mgdl_aux, buf);
  lv_image_set_inner_align(img_mgdl_aux, LV_ALIGN_TOP_LEFT);
  lv_obj_set_size(img_mgdl_aux, 12, 24);

  // The AM/PM widget's font byte picks the image: 0 = <theme>-ampm (sun/moon), 1 = <theme>-ampmtext (AM/PM text).
  find_file(buf, sizeof(buf), eeprom_font[font_index], layout->widget[SCREEN_ELEM_AMPM].font ? "ampmtext" : "ampm");
  lv_image_set_src(img_ampm, buf);
  lv_image_set_inner_align(img_ampm, LV_ALIGN_TOP_LEFT);
  lv_obj_set_size(img_ampm, 10, 24); // one 10x24 frame of the 20x24 AM|PM sheet

  lvgl_port_unlock(); // Unlock LVGL

  lvgl_port_lock(0);
  // now setup the 4 visible digits
  for (int i = 0; i < 4; i++)
  {
    lv_image_set_src(digit_objs[i], lv_image_get_src(img_digits_sprite));
    lv_image_set_inner_align(digit_objs[i], LV_ALIGN_TOP_LEFT);
    lv_obj_set_size(digit_objs[i], DIGIT_WIDTH, DIGIT_HEIGHT);
    lv_image_set_src(aux_digit_objs[i], lv_image_get_src(img_digits_sprite_aux));
    lv_image_set_inner_align(aux_digit_objs[i], LV_ALIGN_TOP_LEFT);
    lv_obj_set_size(aux_digit_objs[i], DIGIT_WIDTH, DIGIT_HEIGHT);
  }
  lv_image_set_src(img_unit, lv_image_get_src(img_digits_sprite));
  lv_image_set_inner_align(img_unit, LV_ALIGN_TOP_LEFT);
  lv_obj_set_size(img_unit, DIGIT_WIDTH, DIGIT_HEIGHT);
  lv_image_set_src(img_unit_aux, lv_image_get_src(img_digits_sprite_aux));
  lv_image_set_inner_align(img_unit_aux, LV_ALIGN_TOP_LEFT);
  lv_obj_set_size(img_unit_aux, DIGIT_WIDTH, DIGIT_HEIGHT);

  find_file(buf, sizeof(buf), eeprom_font[font_index], "dot");
  char aux_dot_buf[128];
  find_file(aux_dot_buf, sizeof(aux_dot_buf), eeprom_aux_font[font_index], "dot");
  for (int i = 0; i < 2; i++)
  {
    lv_image_set_src(dots[i], buf);
    lv_image_set_src(aux_dots[i], aux_dot_buf);
  }

  const screen_widget_t *w_msg = &layout->widget[SCREEN_ELEM_MESSAGE];
  lv_obj_set_style_text_font(label_msg, get_selected_font(active_message_font_index()), 0);
  lv_obj_set_style_text_font(label_msg_loop, get_selected_font(active_message_font_index()), 0);
  apply_message_widget_styles(w_msg);
  // Invalidate character width cache when font changes
  invalidate_char_width_cache();

  update_icon_srcs(); // (re)point icon images at S:/icon<N>.jpg before visibility
  apply_widget_visibility(layout);
  lvgl_port_unlock(); // Unlock LVGL

  if (!screen_layout_positions_live)
  {
    update_static_text_labels();
    update_digit_label_widgets();
  }

  apply_screen_layout_positions();

  // Apply gamma curve based on eeprom_color_filter, after we get on wifi
  if (wifi_connected)
  {
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Color filter: %u (font %u, wifi %s)",
                eeprom_color_filter[font_index], font_index, wifi_connected ? "true" : "false");
    set_display_color_filter(eeprom_color_filter[font_index]);
  }

  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Display changed");

  // Font or layout changed; remeasure message width for scroll vs centered mode.
  if (last_scroll_msg[0] != '\0')
  {
    set_scroll_message(last_scroll_msg);
  }

  // (Re)configure the generic graph sampler from the active profile. Keeps the
  // ring/history when token+interval+points are unchanged (e.g. day<->night).
  {
    const screen_layout_profile_t *gp = &eeprom_screen_layout.profile[font_index];
    graph_configure(&gp->graph, gp->widget[SCREEN_ELEM_GRAPH].enabled != 0);
  }
  graph_force_redraw = true; // a layout/config edit just landed -> redraw now
  update_graph();
}

// allow -1 to display nothing
void display_digit(int position, int digit)
{
  if (digit < -1 || digit > 9)
    return;

  if (lv_image_get_offset_x(digit_objs[position]) != -digit * DIGIT_WIDTH)
    lv_image_set_offset_x(digit_objs[position], -digit * DIGIT_WIDTH);
  // ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Displayed digit %d at position %d (x=%d)", digit, position, digit * DIGIT_WIDTH);
}

float ease_in_quad(float t)
{
  return t * t; // Starts slow, accelerates
}

float ease_in_out_quad(float t)
{
  if (t < 0.5f) return 2.0f * t * t;
  float f = -2.0f * t + 2.0f;
  return 1.0f - (f * f) / 2.0f;
}

// Fade effect callback
static void fade_timer_cb(void *arg)
{
  // Calculate opacity (0 to 255)
  float t = (float)fade_step / FADE_STEPS;    // Normalize 0-1
  float opacity_factor = ease_in_out_quad(t); // Apply easing
  int opacity = (int)(opacity_factor * 255);  // Convert to LVGL opacity

  // Store the opacity values for the display task to apply
  static int last_opacity = -1;
  if (opacity != last_opacity)
  {
    last_opacity = opacity;
    fade_update_needed = true;
  }

  if (fading_in)
  {
    fade_step++;
    if (fade_step > FADE_STEPS)
    {
      fading_in = false;
      fade_step = FADE_STEPS - 1;
    }
  }
  else
  {
    fade_step--;
    if (fade_step < 0)
    {
      fading_in = true;
      fade_step = 0;
    }
  }
}

void update_weather_msg(void)
{
  lvgl_port_lock(0);
  integration_tokens_updated = true; // signal that tokens have been updated
  const bool weather_enabled = eeprom_screen_layout.profile[font_index].widget[SCREEN_ELEM_WEATHER].enabled;
  show_object(img_weather, weather_enabled && weather_valid && time_valid);
  lvgl_port_unlock();
}

void show_qr_code(void)
{
  lvgl_port_lock(0);
  lv_image_set_src(img_logo, "S:/wifi-qr.jpg");
  lv_obj_align(img_logo, LV_ALIGN_TOP_LEFT, 37, 32);
  lvgl_port_unlock();
  set_scroll_message(" Scan QR code to connect to your Frixos ");
}

// Watchdog mechanism for display task hang detection
static volatile uint32_t display_task_heartbeat = 0;
static uint32_t last_display_task_heartbeat = 0xFFFFFFFF;
static uint8_t watchdog_missed_count = 0;

// Restart after this many consecutive 30s windows with a frozen heartbeat.
// 2 windows ≈ 60s, long enough to ride out legitimately slow operations
// without leaving the device permanently bricked when the display task
// deadlocks (e.g. on the LVGL port lock).
#define WATCHDOG_MISS_LIMIT 2

// Hang diagnostics: log each task's state and saved backtrace to the web log
// (no serial on deployed boards). Decode with addr2line -e build/frixos.elf.
// Runs as a high-priority task on core 1 so a task spinning there (LVGL,
// display_task, wifi_task) is switched out and its saved frame is current.
static const char *const hang_task_names[] = {
    "taskLVGL", "display_task", "wifi_task", "integration_upd", "int_reparse", "web_start",
    "esp_timer", "sys_evt", "httpd", "tiT", "wifi", "mdns", "main", "IDLE0", "IDLE1"};

static void hang_dump_task(void *arg)
{
  static const char state_chars[] = "RrBSDI"; // running, ready, blocked, suspended, deleted, invalid
  for (size_t i = 0; i < sizeof(hang_task_names) / sizeof(hang_task_names[0]); i++)
  {
    TaskHandle_t h = xTaskGetHandle(hang_task_names[i]);
    if (h == NULL)
      continue;
    eTaskState st = eTaskGetState(h);
    char line[160];
    int n = snprintf(line, sizeof(line), "Hang %s %c", hang_task_names[i],
                     st < sizeof(state_chars) - 1 ? state_chars[st] : '?');
    // pxTopOfStack is the TCB's first member; it points at the saved frame.
    const uint32_t *f = *(const uint32_t *const *)h;
    if (st != eRunning && esp_ptr_in_dram(f))
    {
      // Solicited frame (exit == 0): pc, ps, threadptr, a0, a1. Interrupt frame: pc, ps, a0, a1.
      esp_backtrace_frame_t fr = {
          .pc = esp_cpu_process_stack_pc(f[1]),
          .next_pc = f[0] == 0 ? f[4] : f[3],
          .sp = f[0] == 0 ? f[5] : f[4],
      };
      for (int d = 0; d < 8 && n < (int)sizeof(line) - 12; d++)
      {
        n += snprintf(line + n, sizeof(line) - n, " %08lx", (unsigned long)fr.pc);
        if (fr.next_pc == 0 || !esp_stack_ptr_is_sane(fr.sp) || !esp_backtrace_get_next_frame(&fr))
          break;
      }
    }
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "%s", line);
  }
  vTaskDelete(NULL);
}

static void watchdog_callback(void *arg)
{
  f_reboot_tick();
  if (display_task_heartbeat == last_display_task_heartbeat)
  {
    watchdog_missed_count++;
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Watchdog: display task hung (heartbeat %lu, miss %u/%u)",
                display_task_heartbeat, watchdog_missed_count, WATCHDOG_MISS_LIMIT);
    if (watchdog_missed_count == 1)
      xTaskCreatePinnedToCore(hang_dump_task, "hang_dump", 3072, NULL, configMAX_PRIORITIES - 2, NULL, 1);
    if (watchdog_missed_count >= WATCHDOG_MISS_LIMIT)
    {
      ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Restarting now (display hang)");
      f_reboot_restart("display_hang", NULL);
    }
  }
  else
  {
    last_display_task_heartbeat = display_task_heartbeat;
    watchdog_missed_count = 0;
  }
}

static int last_integration_update_hour = -1; // Track last hour we updated integration message
static time_t lastrun = 0;

static bool is_time_of_day_bright(void)
{
  time_t now;
  struct tm timeinfo;

  time(&now);
  localtime_r(&now, &timeinfo);
  if (timeinfo.tm_year + 1900 <= 2025)
    return true;

  return is_time_in_range(eeprom_dim_start, eeprom_dim_end, timeinfo.tm_hour * 60 + timeinfo.tm_min);
}

static void handle_als_and_brightness(uint32_t loop_counter)
{
  (void)loop_counter; // cadence is now time-based, independent of loop rate
  static int64_t als_last_read_us = 0;
  uint8_t old_font_index = font_index;

  bool als_read = false;

  // Read the ALS every 5 s in brightness mode (time-based, independent of loop period)
  // and every 60 s in the other modes, only for the light history.
  if (!manufacturer_mode &&
      (esp_timer_get_time() - als_last_read_us) >= (eeprom_dim_mode == DIM_MODE_BRIGHTNESS ? 5000000 : 60000000))
  {
    als_last_read_us = esp_timer_get_time();
    int64_t t_als = esp_timer_get_time();
    lux = ltr303_get_frixos_lux();
    stall_note("als", esp_timer_get_time() - t_als);
    als_read = true;
    if (time_valid)
      luxlog_add(lux, time(NULL));
  }

  if (manufacturer_mode || eeprom_dim_mode == DIM_MODE_FULL)
  {
    font_index = 0;
  }
  else if (eeprom_dim_mode == DIM_MODE_TIME)
  {
    font_index = is_time_of_day_bright() ? 0 : 1;
  }
  else if (als_read)
  {
    if (lux > eeprom_lux_threshold + eeprom_lux_sensitivity)
      font_index = 0;
    else if (lux < eeprom_lux_threshold - eeprom_lux_sensitivity)
      font_index = 1;
  }

  if (font_index != old_font_index)
  {
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Font %u->%u (mode %u lux %.1f thres %.1f)",
                old_font_index, font_index, eeprom_dim_mode, lux, eeprom_lux_threshold);
    set_led_brightness_profile(font_index);
    display_apply(false);
    // The schedule did not restart, so nothing else redraws the digits for the new profile now.
    time_t now;
    time(&now);
    if (time_valid)
      update_display_content(now);
  }
}

static void handle_wifi_status_icon(void)
{
  static bool last_wifi_disabled_state = false;
  if (wifi_disabled_by_active_hours != last_wifi_disabled_state)
  {
    last_wifi_disabled_state = wifi_disabled_by_active_hours;
    lvgl_port_lock(0);
    if (wifi_disabled_by_active_hours)
    {
      const bool wifi_enabled = eeprom_screen_layout.profile[font_index].widget[SCREEN_ELEM_WIFI_OFF].enabled;
      show_object(img_wifi, wifi_enabled);
      show_object(img_glucose, false);
      show_object(img_glucose_trend, false);
      ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi disabled (active hours)");
    }
    else
    {
      apply_widget_visibility(&eeprom_screen_layout.profile[font_index]);
      ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi enabled");
    }
    lvgl_port_unlock();
  }
}

static void handle_integration_and_messages(void)
{
  if (integration_tokens_updated || (timeinfo.tm_min == 0 && timeinfo.tm_hour != last_integration_update_hour) || (!ota_update_in_progress && ota_updating_message) || (ota_update_in_progress && !ota_updating_message) || (show_ip_on_boot && !ip_message_set))
  {
    // Glucose icon handling
    if (is_glucose_on())
    {
      int glucose_index = 1; // green
      if (glucose_data.current_gl_mgdl > eeprom_glucose_high)
        glucose_index = 2; // purple
      else if (glucose_data.current_gl_mgdl < eeprom_glucose_low)
        glucose_index = 0; // red
      if (!is_glucose_fresh())
        glucose_index = 3; // gray

      lvgl_port_lock(0);
      lv_image_set_offset_x(img_glucose, -glucose_index * 14);
      lv_image_set_offset_x(img_glucose_trend, -glucose_data.trend_arrow * 12);
      const screen_layout_profile_t *layout = &eeprom_screen_layout.profile[font_index];
      // Gated on time_valid so the glucose icons stay hidden during the boot
      // splash (this block can run pre-sync via the boot-IP path).
      show_object(img_glucose, time_valid && layout->widget[SCREEN_ELEM_GLUCOSE_LEVEL].enabled && is_glucose_on());
      show_object(img_glucose_trend, time_valid && layout->widget[SCREEN_ELEM_GLUCOSE_TREND].enabled && is_glucose_fresh());
      lvgl_port_unlock();
    }
    else
    {
      lvgl_port_lock(0);
      show_object(img_glucose, false);
      show_object(img_glucose_trend, false);
      lvgl_port_unlock();
    }

    // OTA "updating..." / IP address / normal message display handling.
    // OTA wins over the boot IP window: while files or firmware are
    // downloading (full update, self-heal repopulation, quiet refresh) the
    // user should see "Updating...", not the IP address.
    if (ota_update_in_progress)
    {
      if (!ota_updating_message)
      {
        set_scroll_message(ota_reinstall_in_progress ? "Reinstalling..." : "Updating...");
        ota_updating_message = true;
      }
      if (ota_start_time == 0)
        ota_start_time = time(NULL);
      if (time(NULL) - ota_start_time > 300)
      {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "OTA timeout, restoring message");
        ota_update_in_progress = false;
        ota_reinstall_in_progress = false;
        ota_updating_message = false;
        ota_start_time = 0;
      }
    }
    else if (show_ip_on_boot && !ip_message_set)
    {
      char ip_message[64];
      snprintf(ip_message, sizeof(ip_message), "%s ", boot_ip_address);
      set_scroll_message(ip_message);
      ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Displaying IP address: %s for %d seconds", ip_message, IP_DISPLAY_DURATION_SEC);
      ip_message_set = true;
      ip_display_start_time = esp_timer_get_time();
    }
    else if (!show_ip_on_boot)
    {
      const screen_layout_profile_t *layout = &eeprom_screen_layout.profile[font_index];
      // Only render the scroll message when it's enabled (or during the boot
      // splash, !time_valid). When disabled, hide both the message and its
      // seamless-scroll copy so set_scroll_message can't re-show the belt. (#190)
      // Placeholder expansion stays outside the LVGL lock; set_scroll_message
      // and the static labels take it only while they touch objects.
      if (layout->widget[SCREEN_ELEM_MESSAGE].enabled || !time_valid)
      {
        int64_t t_txt = esp_timer_get_time();
        replace_placeholders(layout->scroll_text, msg_scrolling, sizeof(msg_scrolling));
        stall_note("scroll_txt", esp_timer_get_time() - t_txt);
        scroll_service();
        set_scroll_message(msg_scrolling);
      }
      else
      {
        lvgl_port_lock(0);
        show_object(label_msg_clip, false);
        show_object(label_msg_loop, false);
        lvgl_port_unlock();
      }
      scroll_service();
      update_static_text_labels();
      // One-shot restore after an update ended: without this the
      // "(!in_progress && updating_message)" refresh gate stays armed and
      // re-runs this block every tick.
      ota_updating_message = false;
      ota_start_time = 0;
    }

    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Scroll message: %s", msg_scrolling);

    // lv_mem_monitor walks the TLSF pool without LVGL's allocator mutex, so it
    // must hold the port lock or it can fault on a block the LVGL task is changing.
    lv_mem_monitor_t mon;
    lvgl_port_lock(0);
    lv_mem_monitor(&mon);
    lvgl_port_unlock();
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Mem: total %d free %d used %d%% frag %d%% largest %d",
                mon.total_size, mon.free_size, mon.used_pct, mon.frag_pct, mon.free_biggest_size);

    if (mon.free_size < 1024)
      ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Low memory: %d bytes", mon.free_size);

    integration_tokens_updated = false;
    if (timeinfo.tm_min == 0)
      last_integration_update_hour = timeinfo.tm_hour;
  }
}

// LVGL draws from its own fixed pool (CONFIG_LV_MEM_SIZE); a failed allocation there
// ends in lv_assert. Sampled once a second by the display task for /api/status.
static lv_mem_monitor_t lv_pool_mon;
static size_t lv_pool_min_biggest = SIZE_MAX;

static void sample_lv_pool(void)
{
  static int64_t sampled_us = 0;
  const int64_t now_us = esp_timer_get_time();
  if (now_us - sampled_us < 1000000)
    return;
  sampled_us = now_us;
  lvgl_port_lock(0);
  lv_mem_monitor(&lv_pool_mon);
  lvgl_port_unlock();
  if (lv_pool_mon.free_biggest_size < lv_pool_min_biggest)
    lv_pool_min_biggest = lv_pool_mon.free_biggest_size;
}

void display_lv_pool_json(cJSON *root)
{
  cJSON *o = cJSON_AddObjectToObject(root, "lvgl_pool");
  if (!o)
    return;
  cJSON_AddNumberToObject(o, "total", lv_pool_mon.total_size);
  cJSON_AddNumberToObject(o, "free", lv_pool_mon.free_size);
  cJSON_AddNumberToObject(o, "biggest", lv_pool_mon.free_biggest_size);
  cJSON_AddNumberToObject(o, "frag_pct", lv_pool_mon.frag_pct);
  cJSON_AddNumberToObject(o, "max_used", lv_pool_mon.max_used);
  cJSON_AddNumberToObject(o, "min_biggest", lv_pool_min_biggest == SIZE_MAX ? 0 : lv_pool_min_biggest);
}

static void sync_schedule_runners(void)
{
  primary_runner.schedule = display_schedule;
  primary_runner.count = display_schedule_count;
  aux_runner.schedule = display_schedule_aux;
  aux_runner.count = display_schedule_aux_count;
}

static void advance_schedule_runner(schedule_runner_t *runner, time_t now, bool *mode_changed)
{
  /* A single slot (e.g. only the outside temperature) is shown too, as long as its data
   * exists; otherwise the digits fall back to the time. */
  const bool active = runner->count > 1 ||
                      (runner->count == 1 && slot_is_available(&runner->schedule[0]));
  if (active != runner->alternate_active)
    *mode_changed = true;
  runner->alternate_active = active;

  if (!time_valid || runner->count == 0)
  {
    if (runner->showing_glucose || runner->showing_weather || runner->showing_ha)
      *mode_changed = true;
    runner->showing_glucose = false;
    runner->showing_weather = false;
    runner->showing_ha = false;
    runner->current_idx = 0;
    runner->slot_start = 0;
    return;
  }

  if (runner->slot_start == 0)
  {
    runner->current_idx = 0;
    runner->slot_start = now;
    *mode_changed = true;
  }
  else if (runner->count > 1)
  {
    const display_slot_t *cur = &runner->schedule[runner->current_idx];
    if ((now - runner->slot_start) >= cur->duration)
    {
      int next = (runner->current_idx + 1) % runner->count;
      int tries = runner->count;
      while (tries-- > 0)
      {
        if (slot_is_available(&runner->schedule[next]))
        {
          runner->current_idx = next;
          runner->slot_start = now;
          *mode_changed = true;
          break;
        }
        next = (next + 1) % runner->count;
      }
    }
  }

  slot_type_t st = runner->schedule[runner->current_idx].type;
  bool new_glucose = (st == SLOT_TYPE_CGM);
  bool new_weather = (st == SLOT_TYPE_WEATHER_TEMP);
  bool new_ha = (st == SLOT_TYPE_HA);
  if (new_glucose != runner->showing_glucose || new_weather != runner->showing_weather || new_ha != runner->showing_ha)
    *mode_changed = true;
  runner->showing_glucose = new_glucose;
  runner->showing_weather = new_weather;
  runner->showing_ha = new_ha;
}

static void handle_alternate_mode_switching(time_t now, uint32_t loop_counter, bool *should_update_display)
{
  (void)loop_counter; // cadence is now time-based, independent of loop rate
  static int64_t alt_last_us = 0;
  int64_t alt_now_us = esp_timer_get_time();
  if ((alt_now_us - alt_last_us) < 1000000) return; // ~1s cadence
  alt_last_us = alt_now_us;

  static bool last_primary_glucose = false;
  static bool last_primary_weather = false;
  static bool last_primary_ha = false;
  static time_t last_minute_slot = 0;
  time_t current_minute_slot = now / 60;
  bool minute_changed = (current_minute_slot != last_minute_slot);
  bool mode_changed = false;

  sync_schedule_runners();
  advance_schedule_runner(&primary_runner, now, &mode_changed);
  advance_schedule_runner(&aux_runner, now, &mode_changed);

  if (mode_changed
      || primary_runner.showing_glucose != last_primary_glucose
      || primary_runner.showing_weather != last_primary_weather
      || primary_runner.showing_ha != last_primary_ha)
  {
    *should_update_display = true;
    last_primary_glucose = primary_runner.showing_glucose;
    last_primary_weather = primary_runner.showing_weather;
    last_primary_ha = primary_runner.showing_ha;

    if (mode_changed)
      update_weather_msg();
  }
  else if (!primary_runner.showing_glucose && !primary_runner.showing_weather && !primary_runner.showing_ha)
  {
    *should_update_display = ((minute_changed || (time_just_validated == 1) || weather_has_updated) && time_valid && (now - lastrun > 3));
    last_minute_slot = current_minute_slot;
  }
}

static void update_one_digit_display(const screen_layout_profile_t *layout,
                                     const schedule_runner_t *runner,
                                     screen_element_id_t elem,
                                     lv_obj_t *digits[NUM_DIGITS],
                                     lv_obj_t *dot_objs[2],
                                     lv_obj_t *mgdl_img,
                                     lv_obj_t *unit_label,
                                     lv_obj_t *unit_img,
                                     bool *show_ampm_out)
{
  const bool show_time = layout_show_time_digits(layout, runner, elem);
  const bool show_glucose = layout_show_glucose_on_digits(layout, runner, elem);
  const bool show_weather = layout_show_weather_on_digits(layout, runner, elem);
  const bool show_ha = layout_show_ha_on_digits(layout, runner, elem);
  const bool show_slot_digits = show_time || show_glucose || show_weather || show_ha;

  digit_display_t digits_data = {0};
  digit_display_t value_digits = {0};
  const char *value_unit = "";
  lv_obj_t *deg_img = NULL; /* °C/°F glyph shown after the temperature */

  if (show_glucose)
    fill_glucose_digits(&digits_data, true);
  else if (show_weather)
  {
    fill_weather_digits(&value_digits);
    deg_img = degree_glyph(digits, unit_img);
    if (deg_img)
      lv_image_set_offset_x(deg_img, -(eeprom_fahrenheit ? DIGIT_DEG_F : DIGIT_DEG_C) * DIGIT_WIDTH);
    else
      value_unit = "\xc2\xb0";
    digits_data = value_digits;
  }
  else if (show_ha)
  {
    int ha_decimals;
    const char *ha_val = get_ha_slot_value(runner->schedule[runner->current_idx].entity, &ha_decimals);
    fill_ha_digits(&value_digits, ha_val, ha_decimals);
    value_unit = runner->schedule[runner->current_idx].label;
    digits_data = value_digits;
  }
  else if (show_time)
  {
    struct tm local = timeinfo;
    bool is_pm = false;
    if (eeprom_12hour)
    {
      if (local.tm_hour == 0)
        local.tm_hour = 12;
      else if (local.tm_hour > 12)
      {
        local.tm_hour -= 12;
        is_pm = true;
      }
    }
    fill_time_digits(&digits_data, &local);
    if (show_ampm_out && elem == SCREEN_ELEM_TIME)
      *show_ampm_out = eeprom_12hour && is_pm;
  }

  if (show_glucose)
    render_digit_group(digits, &digits_data);
  else if (show_weather || show_ha)
    render_digit_group(digits, &value_digits);
  else if (show_time)
    render_digit_group(digits, &digits_data);

  if (screen_layout_positions_live)
  {
    const screen_widget_t *w = &layout->widget[elem];
    const int ox = layout_abs_x(w);
    const int y_digits = layout_abs_y(w);

    if (show_glucose)
      align_glucose_digits(digits, dot_objs, ox, y_digits, &digits_data);
    else if (show_weather || show_ha)
      align_value_with_label_digits(digits, dot_objs, ox, y_digits, &value_digits, value_unit, unit_label,
                                    deg_img);
    else if (show_time)
      align_time_style_digits(digits, dot_objs, ox, y_digits, &digits_data, true);
  }

  for (int i = 0; i < 4; i++)
    show_object(digits[i], show_slot_digits);
  show_object(dot_objs[0], show_time || show_glucose || (show_ha && value_digits.decimal));
  show_object(dot_objs[1], show_time || show_glucose);
  update_cgm_dots_visibility(dot_objs, show_glucose, show_glucose ? &digits_data : NULL);
  show_object(mgdl_img, show_glucose);
  lv_image_set_offset_x(mgdl_img, -eeprom_glucose_unit * 12);
  show_object(unit_label, (show_weather || show_ha) && value_unit[0] != '\0');
  show_object(unit_img, deg_img != NULL);
}

static void update_display_content(time_t now)
{
  localtime_r(&now, &timeinfo);

  // if (timeinfo.tm_min % 10 == 1)
  // {
  //   char buf[128];
  //   snprintf(buf, sizeof(buf), "Tck %li", (int32_t)(now - lastrun));
  //   ESP_LOGI_STACK(TAG, buf);
  // }

  sync_schedule_runners();
  const screen_layout_profile_t *layout = &eeprom_screen_layout.profile[font_index];
  if (weather_has_updated || (timeinfo.tm_min == 1))
  {
    update_weather_msg();
    weather_has_updated = false;
  }

  bool show_ampm = false;

  lvgl_port_lock(0);
  update_one_digit_display(layout, &primary_runner, SCREEN_ELEM_TIME,
                           digit_objs, dots, img_mgdl, label_degree, img_unit, &show_ampm);
  update_one_digit_display(layout, &aux_runner, SCREEN_ELEM_TIME_AUX,
                           aux_digit_objs, aux_dots, img_mgdl_aux, label_degree_aux, img_unit_aux, NULL);
  show_object(img_ampm, layout_show_time_digits(layout, &primary_runner, SCREEN_ELEM_TIME) && eeprom_12hour);

  lv_image_set_offset_x(img_weather, -weather_icon_index * 32);
  lv_image_set_offset_x(img_moon, -moon_icon_index * 14);
  lv_image_set_offset_x(img_ampm, show_ampm ? -10 : 0);
  lvgl_port_unlock();

  update_digit_label_widgets();

  last_minute = timeinfo.tm_min;

  if (time_just_validated == 1)
  {
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Time validated, showing clock");
    time_just_validated = 0;
    lvgl_port_lock(0);
    if (img_logo) lv_obj_add_flag(img_logo, LV_OBJ_FLAG_HIDDEN);
    apply_widget_visibility(layout);
    lvgl_port_unlock();
    update_static_text_labels();
    update_digit_label_widgets();
  }
  lastrun = now;
}

void display_task(void *pvParameters)
{
  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "display_task started");
  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Display state: font %u, day_flt %u, night_flt %u",
              font_index, eeprom_color_filter[0], eeprom_color_filter[1]);

  esp_timer_create_args_t fade_args = {.callback = fade_timer_cb, .name = "fade_timer"};
  esp_timer_create(&fade_args, &fade_timer);
  esp_timer_start_periodic(fade_timer, FADE_INTERVAL * 1000);

  esp_timer_handle_t watchdog_timer = NULL;
  esp_timer_create_args_t watchdog_args = {.callback = watchdog_callback, .name = "display_watchdog"};
  esp_timer_create(&watchdog_args, &watchdog_timer);
  // Start the watchdog timer periodically (every 30 seconds).
  // The display_task will increment a heartbeat counter, and this timer's callback
  // will verify that the counter is still advancing.
  esp_timer_start_periodic(watchdog_timer, 30000000);

  TickType_t lastrun_tick = xTaskGetTickCount();
  time_t now;
  static uint32_t loop_counter = 0;

  while (1)
  {
    loop_counter++;
    if (loop_counter % 1000 == 1)
    {
      size_t stack_free_bytes = uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
      ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Display loop %lu, stack %u bytes", loop_counter, (unsigned)stack_free_bytes);
      if (stack_free_bytes < 1024) ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Low stack: %u bytes", (unsigned)stack_free_bytes);
    }

    time(&now);
    if (time_valid)
      stall_live = true;

    sample_lv_pool();

    if (settings_updated)
    {
      ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Settings updated");
      int64_t t0 = esp_timer_get_time();
      display_changed();
      stall_note("settings", esp_timer_get_time() - t0);
      scroll_service();
      update_display_content(now);
      scroll_service();
      settings_updated = false;
      // Engine (and any other message setting) applies on the next message
      // rebuild. Re-feed the current line now so the switch is immediate,
      // including when the text itself did not change.
      if (last_scroll_msg[0] != '\0')
        set_scroll_message(last_scroll_msg);
      scroll_service();
    }

    const bool scroll_step = message_scroll_step_due();
    const bool scroll_busy = message_scroll_busy(scroll_step);

    // Skip other LVGL-locking work on a belt step and on the 10 ms pass just
    // before one, so the 1 s schedule poll cannot share a frame with a blit.
    // Between the calls that do run, paint one owed pixel. A slow section
    // holds the belt for that step; it does not skip ahead.
    // When belt steps take longer than their interval (a scroll area over slow-to-draw
    // images) the loop is busy on every pass; still run this work once a second, or the
    // clock, the light sensor and the icons stop updating.
    static int64_t last_housekeeping_us = 0;
    const int64_t loop_now_us = esp_timer_get_time();
    if (!scroll_busy || loop_now_us - last_housekeeping_us > 1000000)
    {
      last_housekeeping_us = loop_now_us;
      int64_t t0 = esp_timer_get_time();
      handle_screen_layout_on_wifi();
      stall_note("layout", esp_timer_get_time() - t0);
      scroll_service();

      t0 = esp_timer_get_time();
      handle_wifi_status_icon();
      stall_note("wifi", esp_timer_get_time() - t0);
      scroll_service();

      t0 = esp_timer_get_time();
      handle_integration_and_messages();
      stall_note("integr", esp_timer_get_time() - t0);
      scroll_service();

      t0 = esp_timer_get_time();
      handle_als_and_brightness(loop_counter);
      stall_note("bright", esp_timer_get_time() - t0);
      scroll_service();

      t0 = esp_timer_get_time();
      update_graph(); // self-guards: only redraws when a new sample arrived
      stall_note("graph", esp_timer_get_time() - t0);
      scroll_service();

      bool should_update_display = false;
      t0 = esp_timer_get_time();
      handle_alternate_mode_switching(now, loop_counter, &should_update_display);
      stall_note("alt", esp_timer_get_time() - t0);
      scroll_service();

      if (should_update_display)
      {
        t0 = esp_timer_get_time();
        update_display_content(now);
        stall_note("digits", esp_timer_get_time() - t0);
        scroll_service();
      }

      // Handle fade updates
      if (fade_update_needed)
      {
        int64_t t_fade = esp_timer_get_time();
        fade_update_needed = false;
        // Calculate current opacity
        float t = (float)fade_step / FADE_STEPS;
        float opacity_factor = ease_in_out_quad(t);
        int opacity = (int)(opacity_factor * 255);

        // Bolt Optimization: Guard against redundant LVGL style updates and port locks.
        // Breathing is often disabled, yet the fade timer continues to trigger every 200ms.
        static int last_op = -1;
        static bool last_disabled = false;
        bool currently_disabled = (eeprom_dots_breathe == 1 || primary_runner.showing_glucose);

        if (currently_disabled)
        {
          if (!last_disabled)
          {
            // Breathing newly disabled - show dots at full brightness once
            lvgl_port_lock(0);
            lv_obj_set_style_opa(dots[0], 255, LV_PART_MAIN);
            lv_obj_set_style_opa(dots[1], 255, LV_PART_MAIN);
            lvgl_port_unlock();
            last_disabled = true;
            last_op = 255;
          }
        }
        else
        {
          // Breathing enabled - update only if opacity changed or if we were previously disabled
          if (opacity != last_op || last_disabled)
          {
            lvgl_port_lock(0);
            lv_obj_set_style_opa(dots[0], opacity, LV_PART_MAIN);
            lv_obj_set_style_opa(dots[1], 255 - opacity, LV_PART_MAIN);
            lvgl_port_unlock();
            last_op = opacity;
            last_disabled = false;
          }
        }
        stall_note("fade", esp_timer_get_time() - t_fade);
        scroll_service();
      }
    }

    // Check if IP display timer has expired
    if (show_ip_on_boot && ip_display_start_time > 0)
    {
      int64_t elapsed_us = esp_timer_get_time() - ip_display_start_time;
      int64_t elapsed_sec = elapsed_us / 1000000; // Convert microseconds to seconds
      if (elapsed_sec >= IP_DISPLAY_DURATION_SEC)
      {
        // Done showing IP, return to normal message
        show_ip_on_boot = false;
        ip_message_set = false;
        ip_display_start_time = 0;
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "IP display done (%lld s)", (long long)elapsed_sec);
        integration_tokens_updated = true; // Force message update
      }
    }

    scroll_service();

    // NOTE: Do NOT call lv_task_handler() here! The esp_lvgl_port creates its own
    // task that runs lv_timer_handler. Calling it from display_task causes two tasks
    // to run the LVGL timer handler, corrupting the event list and crashing in
    // lv_event_mark_deleted when objects are deleted. See LVGL issue #6677.

    // Bolt Optimization: Feed the watchdog using a lightweight heartbeat counter.
    // This replaces the overhead-heavy esp_timer_stop/start_periodic calls
    // which were executing every ~65ms in the high-frequency display loop.
    display_task_heartbeat++;

    // Fixed 10 ms period, decoupled from scroll speed. Speed is the belt
    // clock above, so only the per-pixel duration changes with the setting.
    xTaskDelayUntil(&lastrun_tick, pdMS_TO_TICKS(SCROLL_LOOP_MS));
  } // end of while (1) loop

  ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Display task exit (unexpected)");

  // Cleanup timers (should never reach here)
  if (watchdog_timer)
  {
    esp_timer_stop(watchdog_timer);
    esp_timer_delete(watchdog_timer);
  }
  if (fade_timer)
  {
    esp_timer_stop(fade_timer);
    esp_timer_delete(fade_timer);
  }
}

// Define token types
typedef enum
{
  TOKEN_TYPE_BASE = 0, // Base tokens like [device], [greeting], etc.
  TOKEN_TYPE_HA,       // Home Assistant tokens
  TOKEN_TYPE_STOCK,    // Stock tokens
  TOKEN_TYPE_GLUCOSE,  // Any CGM Meter (Dexcom, Freestyle, etc.)
  TOKEN_TYPE_WEATHER,  // Weather tokens
  TOKEN_TYPE_WU,       // Weather Underground PWS tokens
  TOKEN_TYPE_TIME,     // Time-related tokens
                       // Add new token types here
} token_type_t;

// Define token structure
typedef struct
{
  const char *token;
  char *value;
  int id;
  token_type_t type;
  size_t len; // Optimization: store token length to avoid repeated strlen calls
} token_t;

// Define base tokens array
static const token_t base_tokens[] = {
    {"[device]", NULL, 1, TOKEN_TYPE_BASE, 8},
    {"[greeting]", NULL, 2, TOKEN_TYPE_BASE, 10},
    {"[day]", NULL, 3, TOKEN_TYPE_TIME, 5},
    {"[date]", NULL, 4, TOKEN_TYPE_TIME, 6},
    {"[mon]", NULL, 5, TOKEN_TYPE_TIME, 5},
    {"[temp]", NULL, 6, TOKEN_TYPE_WEATHER, 6},
    {"[hum]", NULL, 7, TOKEN_TYPE_WEATHER, 5},
    {"[high]", NULL, 8, TOKEN_TYPE_WEATHER, 6},
    {"[low]", NULL, 9, TOKEN_TYPE_WEATHER, 5},
    {"[rise]", NULL, 10, TOKEN_TYPE_WEATHER, 6},
    {"[set]", NULL, 11, TOKEN_TYPE_WEATHER, 5},
    {"[wind]", NULL, 12, TOKEN_TYPE_WEATHER, 6},
    {"[gust]", NULL, 13, TOKEN_TYPE_WEATHER, 6},
    {"[precip]", NULL, 14, TOKEN_TYPE_WEATHER, 8},
    {"[uv]", NULL, 15, TOKEN_TYPE_WEATHER, 4},
    {"[pressure]", NULL, 16, TOKEN_TYPE_WEATHER, 10},
    {"[3high]", NULL, 17, TOKEN_TYPE_WEATHER, 7},
    {"[3low]", NULL, 18, TOKEN_TYPE_WEATHER, 6},
    {"[time]", NULL, 19, TOKEN_TYPE_TIME, 6},
    {"[hour12]", NULL, 20, TOKEN_TYPE_TIME, 8},
    {"[hour24]", NULL, 21, TOKEN_TYPE_TIME, 8},
    {"[min]", NULL, 22, TOKEN_TYPE_TIME, 5},
    {"[ampm]", NULL, 23, TOKEN_TYPE_TIME, 6},
    {NULL, NULL, 0, TOKEN_TYPE_BASE, 0} // End marker
};

// Global token list that persists between calls
static const token_t *prepared_tokens = NULL;
static int prepared_tokens_count = 0;

// Case-insensitive equality for short literals (boolean token mapping).
static bool ci_eq(const char *a, const char *b)
{
  for (; *a && *b; a++, b++)
  {
    char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
    char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
    if (ca != cb)
      return false;
  }
  return *a == '\0' && *b == '\0';
}

// Parse an HA/stock string value to a number. Booleans -> 1/0. Numeric strings
// (optionally with a trailing unit, e.g. "21.3 °C") parse via strtof.
static bool parse_string_value(const char *s, float *out)
{
  if (!s || !s[0])
    return false;
  if (ci_eq(s, "on") || ci_eq(s, "true") || ci_eq(s, "open") || ci_eq(s, "yes") || ci_eq(s, "home"))
  {
    *out = 1.0f;
    return true;
  }
  if (ci_eq(s, "off") || ci_eq(s, "false") || ci_eq(s, "closed") || ci_eq(s, "no") || ci_eq(s, "away"))
  {
    *out = 0.0f;
    return true;
  }
  char *end = NULL;
  float v = strtof(s, &end);
  if (end == s)
    return false; // no leading number
  *out = v;
  return true;
}

// Resolve a token string to its current numeric value, for the graph widget.
// Returns false if the token is unknown or has no numeric value right now.
bool token_numeric_value(const char *tok, float *out)
{
  if (!tok || !out || !prepared_tokens)
    return false;
  for (int i = 0; i < prepared_tokens_count; i++)
  {
    const token_t *t = &prepared_tokens[i];
    if (!t->token || strcmp(t->token, tok) != 0)
      continue;
    switch (t->type)
    {
    case TOKEN_TYPE_WEATHER:
    {
      double v;
      switch (t->id)
      {
      case 6: v = eeprom_fahrenheit ? (weather_temp * 9.0 / 5.0) + 32 : weather_temp; break;       // [temp]
      case 7: v = weather_humidity; break;                                                          // [hum]
      case 8: v = eeprom_fahrenheit ? (weather_high * 9.0 / 5.0) + 32 : weather_high; break;        // [high]
      case 9: v = eeprom_fahrenheit ? (weather_low * 9.0 / 5.0) + 32 : weather_low; break;          // [low]
      case 12: v = weather_wind_speed_mps; break;                                                   // [wind]
      case 13: if (weather_gust_mps < 0) return false; v = weather_gust_mps; break;                // [gust], none outside the Nordics
      case 14: v = weather_precip_mm; break;                                                        // [precip]
      case 15: v = weather_uv; break;                                                               // [uv]
      case 16: v = weather_pressure_hpa; break;                                                     // [pressure]
      case 17: v = eeprom_fahrenheit ? (weather_3day_high * 9.0 / 5.0) + 32 : weather_3day_high; break; // [3high]
      case 18: v = eeprom_fahrenheit ? (weather_3day_low * 9.0 / 5.0) + 32 : weather_3day_low; break;   // [3low]
      default: return false;                                                                        // rise/set are times
      }
      *out = (float)v;
      return true;
    }
    case TOKEN_TYPE_GLUCOSE:
      if (glucose_data.current_gl_mgdl > 0)
      {
        *out = glucose_data.current_gl_mgdl;
        return true;
      }
      return false;
    case TOKEN_TYPE_HA:
    case TOKEN_TYPE_STOCK:
      return parse_string_value(t->value, out);
    case TOKEN_TYPE_WU:
    {
      if (!wu_obs.valid)
        return false;
      double v;
      if (strcmp(tok, "[wu:temp]") == 0 && wu_obs.has_temp)
        v = eeprom_fahrenheit ? (wu_obs.temp_c * 9.0 / 5.0) + 32 : wu_obs.temp_c;
      else if (strcmp(tok, "[wu:hum]") == 0 && wu_obs.has_hum)
        v = wu_obs.humidity;
      else if (strcmp(tok, "[wu:dew]") == 0 && wu_obs.has_dew)
        v = eeprom_fahrenheit ? (wu_obs.dew_c * 9.0 / 5.0) + 32 : wu_obs.dew_c;
      else if (strcmp(tok, "[wu:wind]") == 0 && wu_obs.has_wind)
        v = wu_obs.wind_mps;
      else if (strcmp(tok, "[wu:gust]") == 0 && wu_obs.has_gust)
        v = wu_obs.gust_mps;
      else if (strcmp(tok, "[wu:pressure]") == 0 && wu_obs.has_pressure)
        v = wu_obs.pressure_hpa;
      else if (strcmp(tok, "[wu:rain]") == 0 && wu_obs.has_rain)
        v = wu_obs.rain_mm;
      else if (strcmp(tok, "[wu:uv]") == 0 && wu_obs.has_uv)
        v = wu_obs.uv;
      else
        return false;
      *out = (float)v;
      return true;
    }
    default:
      return false; // BASE / TIME tokens are not graphable
    }
  }
  return false;
}

// Function to prepare tokens - called when tokens change
void prepare_tokens(void)
{
  // Free existing tokens if any
  if (prepared_tokens != NULL && prepared_tokens != base_tokens)
  {
    // don't free any of the strings, they are pointers to the integration_active_tokens strings (which are dynamically allocated)
    free((void *)prepared_tokens);
    prepared_tokens = NULL;
    prepared_tokens_count = 0;
  }

  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Prepare tokens");

  // Start with base tokens
  prepared_tokens = base_tokens;
  prepared_tokens_count = 23; // Base tokens count (incl. time tokens and met.no extended weather)

  // Allocate space for all tokens
  int tokencount = 0;
  for (int i = 0; i < AVAILABLE_INTEGRATIONS; i++)
  {
    if (integration_active_tokens[i] != NULL && integration_active_tokens_count[i] > 0)
      tokencount += integration_active_tokens_count[i];
  }

  // Add space for CGM tokens (3 per active CGM integration: [CGM:glucose], [CGM:reading], [CGM:time])
  // These tokens are always added when integration is active, regardless of token array
  if (integration_active[INTEGRATION_DEXCOM] || integration_active[INTEGRATION_FREESTYLE] || integration_active[INTEGRATION_NIGHTSCOUT])
  {
    tokencount += 3;
  }

  if (integration_active[INTEGRATION_WU])
    tokencount += 8;

  // Add safety check for reasonable token count
  if (tokencount > MAX_TOKEN_COUNT)
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Token count %d, limit %d", tokencount, MAX_TOKEN_COUNT);
    tokencount = MAX_TOKEN_COUNT;
  }

  token_t *all_tokens = calloc(prepared_tokens_count + tokencount + 1, sizeof(token_t));
  if (all_tokens == NULL)
  {
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Token alloc failed, free heap %u",
                (unsigned)esp_get_free_heap_size());
    prepared_tokens = base_tokens;
    prepared_tokens_count = 23;
    return;
  }

  // Copy existing base tokens
  memcpy(all_tokens, base_tokens, prepared_tokens_count * sizeof(token_t));

  // Check if we have any active HA tokens
  if (integration_active_tokens[INTEGRATION_HA] != NULL && integration_active_tokens_count[INTEGRATION_HA] > 0)
  {

    // Add HA tokens with bounds checking
    for (int i = 0; i < integration_active_tokens_count[INTEGRATION_HA]; i++)
    {
      all_tokens[prepared_tokens_count].token = integration_active_tokens[INTEGRATION_HA][i].name;
      all_tokens[prepared_tokens_count].id = prepared_tokens_count + i + 1;
      all_tokens[prepared_tokens_count].type = TOKEN_TYPE_HA;
      all_tokens[prepared_tokens_count].value = integration_active_tokens[INTEGRATION_HA][i].value;
      all_tokens[prepared_tokens_count].len = strlen(all_tokens[prepared_tokens_count].token);
      prepared_tokens_count++;
    }
  }

  if (integration_active_tokens[INTEGRATION_STOCK] != NULL && integration_active_tokens_count[INTEGRATION_STOCK] > 0)
  {
    // Add stock tokens with bounds checking
    for (int i = 0; i < integration_active_tokens_count[INTEGRATION_STOCK]; i++)
    {
      all_tokens[prepared_tokens_count].token = (integration_active_tokens[INTEGRATION_STOCK][i].name);
      all_tokens[prepared_tokens_count].id = prepared_tokens_count + i + 1;
      all_tokens[prepared_tokens_count].type = TOKEN_TYPE_STOCK;
      all_tokens[prepared_tokens_count].value = integration_active_tokens[INTEGRATION_STOCK][i].value;
      all_tokens[prepared_tokens_count].len = strlen(all_tokens[prepared_tokens_count].token);
      prepared_tokens_count++;
    }
  }

  // Add CGM tokens - Dexcom and Freestyle use glucose_data directly (no token arrays)
  // Always add tokens if integration is active (regardless of current glucose data)
  // The actual value check happens in replace_placeholders() when replacing
  if (integration_active[INTEGRATION_DEXCOM])
  {
    // Add [CGM:glucose] token
    all_tokens[prepared_tokens_count].token = "[CGM:glucose]";
    all_tokens[prepared_tokens_count].id = prepared_tokens_count + 1;
    all_tokens[prepared_tokens_count].type = TOKEN_TYPE_GLUCOSE;
    all_tokens[prepared_tokens_count].value = NULL; // Will be formatted on-demand in replace_placeholders
    all_tokens[prepared_tokens_count].len = strlen(all_tokens[prepared_tokens_count].token);
    prepared_tokens_count++;
    
    // Add [CGM:reading] token (will be formatted differently in replacement)
    all_tokens[prepared_tokens_count].token = "[CGM:reading]";
    all_tokens[prepared_tokens_count].id = prepared_tokens_count + 1;
    all_tokens[prepared_tokens_count].type = TOKEN_TYPE_GLUCOSE;
    all_tokens[prepared_tokens_count].value = NULL; // Will be formatted on-demand in replace_placeholders
    all_tokens[prepared_tokens_count].len = strlen(all_tokens[prepared_tokens_count].token);
    prepared_tokens_count++;

    // Add [CGM:time] token
    all_tokens[prepared_tokens_count].token = "[CGM:time]";
    all_tokens[prepared_tokens_count].id = prepared_tokens_count + 1;
    all_tokens[prepared_tokens_count].type = TOKEN_TYPE_GLUCOSE;
    all_tokens[prepared_tokens_count].value = NULL;
    all_tokens[prepared_tokens_count].len = strlen(all_tokens[prepared_tokens_count].token);
    prepared_tokens_count++;
  }
  // Check if Freestyle Libre is active
  else if (integration_active[INTEGRATION_FREESTYLE])
  {
    // Add [CGM:glucose] token
    all_tokens[prepared_tokens_count].token = "[CGM:glucose]";
    all_tokens[prepared_tokens_count].id = prepared_tokens_count + 1;
    all_tokens[prepared_tokens_count].type = TOKEN_TYPE_GLUCOSE;
    all_tokens[prepared_tokens_count].value = NULL; // Will be formatted on-demand in replace_placeholders
    all_tokens[prepared_tokens_count].len = strlen(all_tokens[prepared_tokens_count].token);
    prepared_tokens_count++;
    
    // Add [CGM:reading] token (will be formatted differently in replacement)
    all_tokens[prepared_tokens_count].token = "[CGM:reading]";
    all_tokens[prepared_tokens_count].id = prepared_tokens_count + 1;
    all_tokens[prepared_tokens_count].type = TOKEN_TYPE_GLUCOSE;
    all_tokens[prepared_tokens_count].value = NULL; // Will be formatted on-demand in replace_placeholders
    all_tokens[prepared_tokens_count].len = strlen(all_tokens[prepared_tokens_count].token);
    prepared_tokens_count++;

    // Add [CGM:time] token
    all_tokens[prepared_tokens_count].token = "[CGM:time]";
    all_tokens[prepared_tokens_count].id = prepared_tokens_count + 1;
    all_tokens[prepared_tokens_count].type = TOKEN_TYPE_GLUCOSE;
    all_tokens[prepared_tokens_count].value = NULL;
    all_tokens[prepared_tokens_count].len = strlen(all_tokens[prepared_tokens_count].token);
    prepared_tokens_count++;
  }
  else if (integration_active[INTEGRATION_NIGHTSCOUT])
  {
    // Add [CGM:glucose] token
    all_tokens[prepared_tokens_count].token = "[CGM:glucose]";
    all_tokens[prepared_tokens_count].id = prepared_tokens_count + 1;
    all_tokens[prepared_tokens_count].type = TOKEN_TYPE_GLUCOSE;
    all_tokens[prepared_tokens_count].value = NULL; // Will be formatted on-demand in replace_placeholders
    all_tokens[prepared_tokens_count].len = strlen(all_tokens[prepared_tokens_count].token);
    prepared_tokens_count++;
    
    // Add [CGM:reading] token (will be formatted differently in replacement)
    all_tokens[prepared_tokens_count].token = "[CGM:reading]";
    all_tokens[prepared_tokens_count].id = prepared_tokens_count + 1;
    all_tokens[prepared_tokens_count].type = TOKEN_TYPE_GLUCOSE;
    all_tokens[prepared_tokens_count].value = NULL; // Will be formatted on-demand in replace_placeholders
    all_tokens[prepared_tokens_count].len = strlen(all_tokens[prepared_tokens_count].token);
    prepared_tokens_count++;

    // Add [CGM:time] token
    all_tokens[prepared_tokens_count].token = "[CGM:time]";
    all_tokens[prepared_tokens_count].id = prepared_tokens_count + 1;
    all_tokens[prepared_tokens_count].type = TOKEN_TYPE_GLUCOSE;
    all_tokens[prepared_tokens_count].value = NULL;
    all_tokens[prepared_tokens_count].len = strlen(all_tokens[prepared_tokens_count].token);
    prepared_tokens_count++;
  }

  if (integration_active[INTEGRATION_WU])
  {
    static const char *wu_names[] = {
        "[wu:temp]", "[wu:hum]", "[wu:dew]", "[wu:wind]",
        "[wu:gust]", "[wu:pressure]", "[wu:rain]", "[wu:uv]"};
    for (int i = 0; i < 8; i++)
    {
      all_tokens[prepared_tokens_count].token = wu_names[i];
      all_tokens[prepared_tokens_count].id = prepared_tokens_count + 1;
      all_tokens[prepared_tokens_count].type = TOKEN_TYPE_WU;
      all_tokens[prepared_tokens_count].value = NULL;
      all_tokens[prepared_tokens_count].len = strlen(wu_names[i]);
      prepared_tokens_count++;
    }
  }

  // Add end marker
  all_tokens[prepared_tokens_count].token = NULL;
  all_tokens[prepared_tokens_count].id = 0;
  all_tokens[prepared_tokens_count].type = TOKEN_TYPE_BASE;
  all_tokens[prepared_tokens_count].len = 0;

  // Update prepared tokens
  prepared_tokens = (const token_t *)all_tokens;
}

// Function to replace tokens in a string
// Optimization: Direct iteration over input, pre-calculated token lengths, and O(N) lookup for dynamic values.
void replace_placeholders(const char *input, char *output, size_t output_size)
{
  // Add null pointer and size checks
  if (input == NULL || output == NULL || output_size == 0)
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "replace_placeholders: invalid params");
    if (output != NULL && output_size > 0)
    {
      output[0] = '\0';
    }
    return;
  }

  // Ensure tokens are prepared
  if (prepared_tokens == NULL)
  {
    prepare_tokens();
  }

  const char *src = input;
  char *dst = output;
  char *end = output + output_size - 1;

  // Get current local time for greeting calculation
  time_t now_time;
  struct tm current_timeinfo;
  time(&now_time);
  localtime_r(&now_time, &current_timeinfo);

  // replace greeting with good morning, good afternoon, good evening, or good night.
  // Use language-specific greetings based on eeprom_language
  uint8_t lang_index = eeprom_language;
  if (lang_index >= 9)
  {
    lang_index = 0; // Default to English if invalid language index
  }

  int greeting_index;
  if (current_timeinfo.tm_hour < 5)
  {
    greeting_index = 3; // good night
  }
  else if (current_timeinfo.tm_hour < 12)
  {
    greeting_index = 0; // good morning
  }
  else if (current_timeinfo.tm_hour < 18)
  {
    greeting_index = 1; // good afternoon
  }
  else if (current_timeinfo.tm_hour < 21)
  {
    greeting_index = 2; // good evening
  }
  else
  {
    greeting_index = 3; // good night
  }

  strcpy(greeting, greetings[lang_index][greeting_index]);

  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Greeting hour %d: %s", current_timeinfo.tm_hour, greeting);

  // Initialize output buffer
  output[0] = '\0';

  while (*src && dst < end)
  {
    if (*src == '[')
    {
      // Check if we have a matching token
      const token_t *token = prepared_tokens;
      while (token->token)
      {
        if (strncmp(src, token->token, token->len) == 0)
        {
          // Found a match, handle it in switch
          char replacement[64];
          replacement[0] = '-';
          replacement[1] = '\0';

          switch (token->type)
          {
          case TOKEN_TYPE_BASE:
            switch (token->id)
            {
            case 1: // [device]
              strlcpy(replacement, eeprom_hostname, sizeof(replacement));
              break;
            case 2: // [greeting]
              strlcpy(replacement, greeting, sizeof(replacement));
              break;
            }
            break;

          case TOKEN_TYPE_TIME:
            switch (token->id)
            {
            case 3: // [day]
              strlcpy(replacement, day_names[lang_index][timeinfo.tm_wday], sizeof(replacement));
              break;
            case 4: // [date]
              snprintf(replacement, sizeof(replacement), "%d", timeinfo.tm_mday);
              break;
            case 5: // [mon]
              strlcpy(replacement, month_names[lang_index][timeinfo.tm_mon], sizeof(replacement));
              break;
            case 19: // [time]
              format_local_time(replacement, sizeof(replacement), &timeinfo);
              break;
            case 20: // [hour12]
              snprintf(replacement, sizeof(replacement), "%d", time_hour12(&timeinfo));
              break;
            case 21: // [hour24]
              snprintf(replacement, sizeof(replacement), "%02d", timeinfo.tm_hour);
              break;
            case 22: // [min]
              snprintf(replacement, sizeof(replacement), "%02d", timeinfo.tm_min);
              break;
            case 23: // [ampm]
              strlcpy(replacement, time_localized_ampm(&timeinfo), sizeof(replacement));
              break;
            }
            break;

          case TOKEN_TYPE_WEATHER:
            if (!weather_valid)
            {
              break;
            }
            switch (token->id)
            {
            case 6: // [temp]
              if (eeprom_fahrenheit)
              {
                snprintf(replacement, sizeof(replacement), "%.0f°F", (weather_temp * 9.0 / 5.0) + 32);
              }
              else
              {
                snprintf(replacement, sizeof(replacement), "%.0f°C", weather_temp);
              }
              break;
            case 7: // [hum]
              snprintf(replacement, sizeof(replacement), "%.0f%%", weather_humidity);
              break;
            case 8: // [high]
              if (eeprom_fahrenheit)
              {
                snprintf(replacement, sizeof(replacement), "%.0f°F", (weather_high * 9.0 / 5.0) + 32);
              }
              else
              {
                snprintf(replacement, sizeof(replacement), "%.0f°C", weather_high);
              }
              break;
            case 9: // [low]
              if (eeprom_fahrenheit)
              {
                snprintf(replacement, sizeof(replacement), "%.0f°F", (weather_low * 9.0 / 5.0) + 32);
              }
              else
              {
                snprintf(replacement, sizeof(replacement), "%.0f°C", weather_low);
              }
              break;
            case 10: // [rise]
            {
              struct tm sunrise_tm;
              localtime_r(&sunrise, &sunrise_tm);
              if (eeprom_12hour)
              {
                bool is_pm = sunrise_tm.tm_hour >= 12;
                int hour = sunrise_tm.tm_hour;
                if (hour == 0)
                  hour = 12;
                else if (hour > 12)
                  hour -= 12;
                snprintf(replacement, sizeof(replacement), "%d:%02i%s", hour, sunrise_tm.tm_min, is_pm ? "pm" : "am");
              }
              else
              {
                snprintf(replacement, sizeof(replacement), "%02i:%02i", sunrise_tm.tm_hour, sunrise_tm.tm_min);
              }
            }
            break;
            case 12: // [wind] — speed + cardinal direction
            {
              static const char *cardinals[] = {"N","NE","E","SE","S","SW","W","NW"};
              const char *dir = cardinals[((weather_wind_dir_deg + 22) / 45) & 7];
              if (eeprom_fahrenheit)
              {
                // m/s -> mph (1 m/s = 2.236936 mph)
                snprintf(replacement, sizeof(replacement), "%.1f mph %s",
                         weather_wind_speed_mps * 2.236936, dir);
              }
              else
              {
                snprintf(replacement, sizeof(replacement), "%.1f m/s %s",
                         weather_wind_speed_mps, dir);
              }
            }
            break;
            case 13: // [gust] — gust speed + same direction
            {
              static const char *cardinals[] = {"N","NE","E","SE","S","SW","W","NW"};
              const char *dir = cardinals[((weather_wind_dir_deg + 22) / 45) & 7];
              if (weather_gust_mps < 0)
              {
                // met.no gives no gust for this location
                strlcpy(replacement, "-", sizeof(replacement));
              }
              else if (eeprom_fahrenheit)
              {
                snprintf(replacement, sizeof(replacement), "%.1f mph %s",
                         weather_gust_mps * 2.236936, dir);
              }
              else
              {
                snprintf(replacement, sizeof(replacement), "%.1f m/s %s",
                         weather_gust_mps, dir);
              }
            }
            break;
            case 14: // [precip] — next-hour amount + probability
              if (eeprom_fahrenheit)
              {
                // mm -> inches (1 mm = 0.0393701 in)
                snprintf(replacement, sizeof(replacement), "%.2f in. (%.0f%%)",
                         weather_precip_mm * 0.0393701, weather_precip_prob);
              }
              else
              {
                snprintf(replacement, sizeof(replacement), "%.1f mm (%.0f%%)",
                         weather_precip_mm, weather_precip_prob);
              }
              break;
            case 15: // [uv]
              snprintf(replacement, sizeof(replacement), "%.1f", weather_uv);
              break;
            case 16: // [pressure] — integer hPa or inHg + trend arrow
            {
              const char *arrow = (weather_pressure_trend > 0) ? " ↑" :
                                  (weather_pressure_trend < 0) ? " ↓" : " →";
              if (eeprom_fahrenheit)
              {
                // hPa -> inHg (1 hPa = 0.02953 inHg). Two decimals are conventional.
                snprintf(replacement, sizeof(replacement), "%.2f inHg%s",
                         weather_pressure_hpa * 0.02953, arrow);
              }
              else
              {
                snprintf(replacement, sizeof(replacement), "%.0f hPa%s",
                         weather_pressure_hpa, arrow);
              }
            }
            break;
            case 17: // [3high] — max temp across today + 2 days
              if (eeprom_fahrenheit)
                snprintf(replacement, sizeof(replacement), "%.0f°F", (weather_3day_high * 9.0 / 5.0) + 32);
              else
                snprintf(replacement, sizeof(replacement), "%.0f°C", weather_3day_high);
              break;
            case 18: // [3low] — min temp across today + 2 days
              if (eeprom_fahrenheit)
                snprintf(replacement, sizeof(replacement), "%.0f°F", (weather_3day_low * 9.0 / 5.0) + 32);
              else
                snprintf(replacement, sizeof(replacement), "%.0f°C", weather_3day_low);
              break;
            case 11: // [set]
            {
              struct tm sunset_tm;
              localtime_r(&sunset, &sunset_tm);
              if (eeprom_12hour)
              {
                bool is_pm = sunset_tm.tm_hour >= 12;
                int hour = sunset_tm.tm_hour;
                if (hour == 0)
                  hour = 12;
                else if (hour > 12)
                  hour -= 12;
                snprintf(replacement, sizeof(replacement), "%d:%02i%s", hour, sunset_tm.tm_min, is_pm ? "pm" : "am");
              }
              else
              {
                snprintf(replacement, sizeof(replacement), "%02i:%02i", sunset_tm.tm_hour, sunset_tm.tm_min);
              }
            }
            break;
            }
            break;

          case TOKEN_TYPE_WU:
            wu_format_token(token->token, replacement, sizeof(replacement), eeprom_fahrenheit);
            break;

          case TOKEN_TYPE_HA:
          case TOKEN_TYPE_STOCK:
            // Optimization: dynamic values are already linked in prepare_tokens
            if (token->value && token->value[0] != '\0')
            {
              strlcpy(replacement, token->value, sizeof(replacement));
            }
            break;

          case TOKEN_TYPE_GLUCOSE:
            // [CGM:reading] (plain), [CGM:time], or [CGM:glucose] (formatted)
            // Format directly from glucose_data (no token arrays for Dexcom/Freestyle/Nightscout)
            if (integration_active[INTEGRATION_DEXCOM] || integration_active[INTEGRATION_FREESTYLE] || integration_active[INTEGRATION_NIGHTSCOUT])
            {
              if (glucose_data.current_gl_mgdl > 0)
              {
                if (strcmp(token->token, "[CGM:reading]") == 0)
                {
                  get_glucose_reading_plain(replacement, sizeof(replacement));
                }
                else if (strcmp(token->token, "[CGM:time]") == 0)
                {
                  format_glucose_time_token(replacement, sizeof(replacement));
                }
                else
                {
                  format_glucose_token(replacement, sizeof(replacement));
                }
              }
            }
            break;
          }

          // Copy the replacement to output with bounds checking
          size_t rem = end - dst + 1;
          size_t rlen = strlen(replacement);
          if (rlen < rem)
          {
            memcpy(dst, replacement, rlen);
            dst += rlen;
          }
          else if (rem > 1)
          {
            memcpy(dst, replacement, rem - 1);
            dst += rem - 1;
          }
          src += token->len;
          goto next_char;
        }
        token++;
      }
    }
    // If no token match, copy the character
    if (dst < end)
    {
      *dst++ = *src++;
    }
    else
    {
      src++; // Skip character if no space
    }
  next_char:
    continue;
  }

  // Ensure null termination
  if (dst <= end)
  {
    *dst = '\0';
  }
  else
  {
    output[output_size - 1] = '\0';
  }
}

// Function to cleanup tokens when no longer needed
void cleanup_tokens(void)
{
  if (prepared_tokens != NULL && prepared_tokens != base_tokens)
  {
    free((void *)prepared_tokens);
    prepared_tokens = NULL;
    prepared_tokens_count = 0;
  }
}

// Character width cache for Unicode code points
// Using a simple hash table approach for Unicode characters
#define CACHE_SIZE 128
static struct
{
  uint32_t code_point;
  uint8_t width;
} char_width_cache[CACHE_SIZE] = {0};
static const lv_font_t *cached_font = NULL;
static bool cache_valid = false;

// Function to initialize the character width cache
void init_char_width_cache(const lv_font_t *font)
{
  if (font == NULL)
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "init_char_width_cache: null font");
    return;
  }

  // Check if cache is already valid for this font
  if (cache_valid && cached_font == font)
  {
    return; // Cache is already valid
  }

  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Char width cache init");

  // Clear the cache (initialize with -1 to indicate empty, as 0 is a valid code point but not really used for widths)
  // Actually code_point 0 is space in many mappings, so let's use 0xFFFFFFFF for empty
  for (int i = 0; i < CACHE_SIZE; i++) {
    char_width_cache[i].code_point = 0xFFFFFFFF;
    char_width_cache[i].width = 0;
  }

  // Pre-calculate width for ASCII characters (0-127)
  for (int i = 0; i < 128; i++)
  {
    int cache_index = i % CACHE_SIZE;
    char_width_cache[cache_index].code_point = i;
    // We ignore kerning (letter_next) to keep cache hits consistent.
    // Frixos fonts currently don't use kerning tables.
    char_width_cache[cache_index].width = (uint8_t)lv_font_get_glyph_width(font, i, '\0');
  }

  // Cache common Unicode characters
  uint32_t common_chars[] = {0xB0, 0x00A0, 0x00A1, 0x00A2, 0x00A3, 0x00A4, 0x00A5, 0x00A6, 0x00A7, 0x00A8, 0x00A9, 0x00AA, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x00AF};
  for (int i = 0; i < sizeof(common_chars) / sizeof(common_chars[0]); i++)
  {
    int cache_index = common_chars[i] % CACHE_SIZE;
    char_width_cache[cache_index].code_point = common_chars[i];
    char_width_cache[cache_index].width = (uint8_t)lv_font_get_glyph_width(font, common_chars[i], '\0');
  }

  cached_font = font;
  cache_valid = true;

  ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Char width cache ready");
}

// Function to get cached character width for Unicode code points
// Optimized with O(1) hash-style lookup to reduce CPU usage during scrolling message measurement.
static uint8_t get_cached_char_width(uint32_t code_point, const lv_font_t *font, const char *text, int text_pos)
{
  (void)text;
  (void)text_pos;

  if (!cache_valid)
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "get_cached_char_width: not init");
    return 0;
  }

  // O(1) Lookup: Use modulo for direct indexing. Handle collisions by simple replacement.
  int cache_index = code_point % CACHE_SIZE;

  if (char_width_cache[cache_index].code_point == code_point)
  {
    return char_width_cache[cache_index].width;
  }

  // Cache miss: calculate, store and return.
  // We ignore kerning (letter_next) to keep cache hits consistent and avoid O(L^2) complexity from strlen/scans.
  // Frixos fonts currently don't use kerning tables.
  uint8_t width = (uint8_t)lv_font_get_glyph_width(font, code_point, '\0');

  char_width_cache[cache_index].code_point = code_point;
  char_width_cache[cache_index].width = width;

  return width;
}

// Function to invalidate the cache (call when font changes)
void invalidate_char_width_cache(void)
{
  cache_valid = false;
  cached_font = NULL;
  ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Char width cache invalidated");
}

// UTF-8 decoder function
// Returns the Unicode code point and sets bytes_consumed to the number of bytes read
static uint32_t decode_utf8(const char *text, int text_len, int pos, int *bytes_consumed)
{
  if (pos >= text_len)
  {
    *bytes_consumed = 0;
    return 0;
  }

  uint8_t first_byte = (uint8_t)text[pos];

  if (first_byte < 0x80)
  {
    // ASCII character (1 byte)
    *bytes_consumed = 1;
    return first_byte;
  }
  else if ((first_byte & 0xE0) == 0xC0)
  {
    // 2-byte UTF-8 sequence
    if (pos + 1 < text_len && ((uint8_t)text[pos + 1] & 0xC0) == 0x80)
    {
      *bytes_consumed = 2;
      uint32_t code_point = ((first_byte & 0x1F) << 6) | (text[pos + 1] & 0x3F);
      // Validate range (0x80 to 0x7FF)
      if (code_point >= 0x80 && code_point <= 0x7FF)
      {
        return code_point;
      }
    }
  }
  else if ((first_byte & 0xF0) == 0xE0)
  {
    // 3-byte UTF-8 sequence
    if (pos + 2 < text_len &&
        ((uint8_t)text[pos + 1] & 0xC0) == 0x80 &&
        ((uint8_t)text[pos + 2] & 0xC0) == 0x80)
    {
      *bytes_consumed = 3;
      uint32_t code_point = ((first_byte & 0x0F) << 12) |
                            (((uint8_t)text[pos + 1] & 0x3F) << 6) |
                            (text[pos + 2] & 0x3F);
      // Validate range (0x800 to 0xFFFF, excluding surrogates)
      if (code_point >= 0x800 && code_point <= 0xFFFF &&
          (code_point < 0xD800 || code_point > 0xDFFF))
      {
        return code_point;
      }
    }
  }
  else if ((first_byte & 0xF8) == 0xF0)
  {
    // 4-byte UTF-8 sequence
    if (pos + 3 < text_len &&
        ((uint8_t)text[pos + 1] & 0xC0) == 0x80 &&
        ((uint8_t)text[pos + 2] & 0xC0) == 0x80 &&
        ((uint8_t)text[pos + 3] & 0xC0) == 0x80)
    {
      *bytes_consumed = 4;
      uint32_t code_point = ((first_byte & 0x07) << 18) |
                            (((uint8_t)text[pos + 1] & 0x3F) << 12) |
                            (((uint8_t)text[pos + 2] & 0x3F) << 6) |
                            (text[pos + 3] & 0x3F);
      // Validate range (0x10000 to 0x10FFFF)
      if (code_point >= 0x10000 && code_point <= 0x10FFFF)
      {
        return code_point;
      }
    }
  }

  // Invalid UTF-8 sequence - return replacement character
  *bytes_consumed = 1;

  return 0xFFFD; // Unicode replacement character
}

/* Caller must hold the LVGL port lock. Puts only the visible slice of `text`
 * on `label_obj` (width_pixels of the clip) so a step does not layout the
 * full ticker string. */
void display_string_substring(const char *text, int32_t x, int32_t y,
                              int32_t start_pixel, int32_t width_pixels,
                              lv_obj_t *label_obj, const lv_font_t *font)
{
  if (text == NULL || label_obj == NULL || font == NULL)
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "display_string_substring: null ptr");
    return;
  }

  if (width_pixels <= 0)
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "display_string_substring: invalid width");
    return;
  }

  // Initialize cache if needed
  init_char_width_cache(font);

  if (lv_obj_get_style_text_font(label_obj, 0) != font)
    lv_obj_set_style_text_font(label_obj, font, 0);

  int32_t text_len = strlen(text);

  // Early exit if text is empty
  if (text_len == 0)
  {
    lv_label_set_text(label_obj, "");
    lv_obj_set_pos(label_obj, x, y);
    return;
  }

  // Handle negative start_pixel by adding padding
  int32_t effective_start_pixel = start_pixel;
  int32_t padding_offset = 0;
  if (start_pixel < 0)
  {
    effective_start_pixel = 0;
    padding_offset = -start_pixel;
  }

  // Calculate which characters to display based on pixel positions
  // Optimized: Single pass to find both start and end character indices,
  // reducing redundant UTF-8 decoding and character width lookups.
  int32_t current_pixel = 0;
  int32_t start_char_index = 0;
  int32_t end_char_index = text_len;
  int32_t char_offset = 0;
  int32_t end_pixel = effective_start_pixel + width_pixels;
  bool start_found = false;

  for (int i = 0; i < text_len; )
  {
    int bytes_consumed;
    uint32_t code_point = decode_utf8(text, text_len, i, &bytes_consumed);

    if (bytes_consumed == 0)
    {
      break; // End of string
    }

    uint8_t char_width = get_cached_char_width(code_point, font, text, i);

    // Find the starting character (first character that contains effective_start_pixel)
    if (!start_found && current_pixel + char_width > effective_start_pixel)
    {
      start_char_index = i;
      char_offset = effective_start_pixel - current_pixel;
      start_found = true;
    }

    // Find the ending character (last character that contains effective_start_pixel + width_pixels)
    if (current_pixel + char_width > end_pixel)
    {
      end_char_index = i;
      break; // Found both indices, can stop scanning
    }

    current_pixel += char_width;
    i += bytes_consumed;
  }

  // Create substring with only the characters that will be visible
  // Guard against start_pixel beyond text end (gap phase of infinite loop)
  int32_t substring_len = end_char_index - start_char_index;
  if (substring_len <= 0 || !start_found)
  {
    // No characters to display
    lv_label_set_text(label_obj, "");
    lv_obj_set_pos(label_obj, x, y);
    return;
  }

  // Use static buffer (128 characters max)
  static char substring_buffer[128];
  if (substring_len >= sizeof(substring_buffer))
  {
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "display_string_substring: truncated");
    substring_len = sizeof(substring_buffer) - 1;
  }

  // Copy only the characters that will be visible
  if (substring_len > 0)
  {
    memcpy(substring_buffer, text + start_char_index, substring_len);
    substring_buffer[substring_len] = '\0';
  }

  // Set only the substring text (this is a key optimization!)
  // Bolt Optimization: Only call lv_label_set_text if the content actually changed.
  // This avoids expensive internal LVGL re-parsing and layout during scrolling.
  if (strcmp(lv_label_get_text(label_obj), substring_buffer) != 0)
  {
    lv_label_set_text(label_obj, substring_buffer);
  }

  // Position changes every frame during scrolling; set directly
  int32_t new_x = x - char_offset + padding_offset;
  lv_obj_set_pos(label_obj, new_x, y);
  lv_obj_set_width(label_obj, width_pixels);
}
