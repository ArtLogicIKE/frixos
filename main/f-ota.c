#include "frixos.h"
#include "f-reboot.h"
#include "f-ota.h"
#include "f-display.h"
#include "f-wifi.h"
#include "f-membuffer.h"
#include "f-integrations.h"
#include "config.h"

#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_task_wdt.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_http_client.h"
#include <sys/stat.h>
#include "esp_task_wdt.h"
#include "esp_app_format.h"
#include "esp_attr.h"

#include "cJSON.h"
#include <dirent.h>
#include <sys/stat.h>

#include "f-manifest.h"

static const char *TAG = "f-ota";
static update_progress_callback_t progress_callback = NULL;
// Monotonic us since boot. Wall-clock time() is still epoch until NTP, so
// using it as a throttle skipped the first GOT_IP check and then allowed
// every reconnect after NTP (last_check was still 0). 0 = never attempted.
static int64_t last_check_us = 0;
// Survives esp_restart(); set by ota_handle_failure, read once by f_ota_verify.
#define OTA_FAILED_RESTART_MAGIC 0x0FA1EDu
static RTC_NOINIT_ATTR uint32_t ota_failed_restart;

// OTA update thread control
TaskHandle_t ota_update_task_handle = NULL;
static portMUX_TYPE ota_task_lock = portMUX_INITIALIZER_UNLOCKED;
static bool ota_thread_enabled = false;
static bool ota_task_running = false;
static bool ota_run_pending = false;
static bool ota_reinstall_mode = false;
// Lowest free stack seen by any OTA run (the task is gone between runs).
static size_t ota_stack_free_min = SIZE_MAX;
// Set when the user switches automatic updates on or off; the OTA task sends
// one report so the server can tell "updates off" from "unplugged".
static volatile bool update_setting_report_pending = false;

// Internal function declarations
static esp_err_t download_file(const char *url, const char *dest_path, int *progress,
                               const uint8_t *expected_sha256, uint32_t expected_size);
static void update_progress(int progress, const char *message);
static void ota_update_task(void *pvParameters);
static void log_partition_info(const esp_partition_t *partition, const char *prefix);
static void ota_handle_failure(const char *error_msg, update_status_t status, bool release_mutex);
static void ota_handle_failure_with_cleanup(const char *error_msg, update_status_t status, esp_http_client_handle_t client, esp_ota_handle_t ota_handle, bool release_mutex);
static void cleanup_update_files(void);
static void f_ota_do_update(int version);
static esp_err_t ota_fetch_manifest(int version, manifest_t *m, bool install);
static void ota_prune_old_files(int version);
static esp_err_t ota_reconcile_files(const manifest_t *m, int progress_lo, int progress_hi, bool show_progress,
                                     char *failed_out, size_t failed_len,
                                     int *downloaded_out, int *skipped_out, bool *assets_out);
static void ota_self_heal(void);
static void ota_self_heal_if_needed(void);
static bool ota_query_latest(int *new_version);
static void ota_quiet_refresh(void);

// Add this function before f_ota_init
static void log_partition_info(const esp_partition_t *partition, const char *prefix)
{
    if (partition == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "%s: NULL partition", prefix);
        return;
    }
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "%s: label=%s, type=%d, subtype=%d, address=0x%lx, size=0x%lx",
                prefix, partition->label, partition->type, partition->subtype,
                partition->address, partition->size);
}

void f_ota_verify(void)
{
    last_check_us = 0;
    if (ota_failed_restart == OTA_FAILED_RESTART_MAGIC)
    {
        // Restarted after a failed update: retry in half the usual interval,
        // not right after boot (a deterministic failure would loop otherwise).
        ota_failed_restart = 0;
        last_check_us = esp_timer_get_time() - (int64_t)(UPDATE_CHECK_INTERVAL / 2) * 1000000LL;
    }
    ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "Initializing OTA, checking partitions");

    // Get all relevant partitions
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);

    // Log detailed partition information
    log_partition_info(running, "Running");
    log_partition_info(boot, "Boot");
    log_partition_info(next, "Next");

    // Get otadata partition
    const esp_partition_t *otadata = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                              ESP_PARTITION_SUBTYPE_DATA_OTA,
                                                              NULL);
    log_partition_info(otadata, "OTAData");

    esp_ota_img_states_t ota_state;
    esp_ota_get_state_partition(running, &ota_state);

    if (ota_state == ESP_OTA_IMG_PENDING_VERIFY)
    {
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "OTA image is pending verification");
        // Confirm the app is okay
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "OTA image verified");
    }
    else
    {
        ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "OTA image already verified");
    }
}

void f_ota_set_progress_callback(update_progress_callback_t callback)
{
    progress_callback = callback;
}

static void update_progress(int progress, const char *message)
{
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Update progress: %d%%, message: %s", progress, message);
    if (progress_callback)
    {
        progress_callback(progress, message);
    }
}

// Unified failure handling function
static void ota_handle_failure(const char *error_msg, update_status_t status, bool release_mutex)
{
    ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "OTA update failed: %s", error_msg);
    update_progress(100, "Update failed"); // Signal completion to restore normal message
    ota_update_in_progress = false;
    ota_reinstall_in_progress = false;
    ota_updating_message = false;
    ota_start_time = 0;

    // SPIFFS writes are over; restore the normal boot-loop rescue threshold.
    manifest_set_ota_in_progress(false);

    // Clean up any leftover .update files
    cleanup_update_files();

    // Give the HTTP mutex back only if we actually took it
    if (release_mutex)
    {
        xSemaphoreGive(http_mutex);
    }

    f_ota_report_status(status, error_msg);

    // A failed update leaves the heap too fragmented for TLS (seen on FW74:
    // Dexcom skipped for good after two failed reinstalls), so start clean.
    // The flag makes the boot check wait half the interval, as before.
    ota_failed_restart = OTA_FAILED_RESTART_MAGIC;
    vTaskDelay(pdMS_TO_TICKS(100));
    f_reboot_restart("ota_failed", error_msg);
}

// Unified failure handling function with cleanup
static void cleanup_update_files(void)
{
    DIR *dir;
    struct dirent *ent;

    dir = opendir("/spiffs");
    if (dir == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to open SPIFFS directory for cleanup");
        return;
    }

    while ((ent = readdir(dir)) != NULL)
    {
        if (strstr(ent->d_name, ".update") != NULL || strstr(ent->d_name, ".part") != NULL)
        {
            char filepath[256];
            snprintf(filepath, sizeof(filepath), "/spiffs/%.200s", ent->d_name);
            if (remove(filepath) == 0)
            {
                ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Cleaned up update file: %s", ent->d_name);
            }
            else
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to remove update file: %s", ent->d_name);
            }
        }
    }

    closedir(dir);
}

static void ota_handle_failure_with_cleanup(const char *error_msg, update_status_t status, esp_http_client_handle_t client, esp_ota_handle_t ota_handle, bool release_mutex)
{
    if (client != NULL)
    {
        esp_http_client_cleanup(client);
    }
    if (ota_handle != 0)
    {
        esp_ota_abort(ota_handle);
    }

    // Clean up any leftover .update files
    cleanup_update_files();

    ota_handle_failure(error_msg, status, release_mutex);
}

/* Download url into dest_path via a temporary "<dest>.part" file.
 *
 * When expected_sha256 is non-NULL the payload is SHA-256-hashed while it
 * streams in and the temp file only replaces dest_path if size AND hash
 * match the manifest. Every write is checked: a failed fwrite/fclose (the
 * silent-corruption bug that produced truncated files in the field, 2026-07)
 * fails the download instead of installing a short file.
 *
 * The in-progress scratch uses a ".part" suffix (not ".update") so that when
 * the manifest is downloaded to its own "<manifest>.update" temp the suffix
 * only ever appears once, rather than stacking into ".update.update". */

/* Create every missing parent directory of path. LittleFS has real
 * directories - unlike SPIFFS, whose flat namespace treated "css/x.css" as
 * a single filename with a slash in it - so fopen of a nested path fails
 * with ENOENT until the directories exist (first hit: the post-format
 * self-heal, which could write prune.txt but no css/js/i18n file). */
static void ensure_parent_dirs(const char *path)
{
    char buf[512];
    strlcpy(buf, path, sizeof(buf));
    char *p = strchr(buf + 1, '/'); // '/' after the mount point ("/spiffs")
    while (p != NULL && (p = strchr(p + 1, '/')) != NULL)
    {
        *p = '\0';
        mkdir(buf, 0775); // EEXIST is fine
        *p = '/';
    }
}

static esp_err_t download_file(const char *url, const char *dest_path, int *progress,
                               const uint8_t *expected_sha256, uint32_t expected_size)
{
    // Create scratch path with .part extension
    char update_path[512];
    snprintf(update_path, sizeof(update_path), "%s.part", dest_path);
    ensure_parent_dirs(update_path);

    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = UPDATE_TIMEOUT_MS,
        // Small buffers: we read in 1 KB chunks; large rx/tx buffers only
        // inflate peak heap and made client init fail in the low-heap boot
        // window (observed at 21 KB free on first-boot quiet refresh).
        .buffer_size = 2048,
        .buffer_size_tx = 512,
        .transport_type = HTTP_TRANSPORT_OVER_TCP,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to initialize HTTP client");
        return ESP_FAIL;
    }

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to open HTTP connection: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        return err;
    }

    int content_length = esp_http_client_fetch_headers(client);
    if (content_length < 0)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "HTTP client fetch headers failed");
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    if (expected_size > 0 && (uint32_t)content_length != expected_size)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "%s: server sends %d bytes, manifest says %lu",
                    url, content_length, (unsigned long)expected_size);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    FILE *file = fopen(update_path, "wb");
    if (file == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to open update file for writing: %s", update_path);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    manifest_hash_t sha_ctx;
    if (expected_sha256 && manifest_hash_begin(&sha_ctx) != ESP_OK)
    {
        fclose(file);
        remove(update_path);
        esp_http_client_cleanup(client);
        return ESP_FAIL;
    }

    int total_read = 0;
    char *buffer = get_shared_buffer(HTTP_BUFFER_SIZE, "download_file");
    int read_len;
    bool write_failed = false;

    while (total_read < content_length && (read_len = esp_http_client_read(client, buffer, 1024)) > 0)
    {
        if (fwrite(buffer, 1, read_len, file) != (size_t)read_len)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Filesystem write failed at %d/%d bytes of %s",
                        total_read, content_length, update_path);
            size_t fs_total = 0, fs_used = 0;
            if (esp_littlefs_info("spiffs", &fs_total, &fs_used) == ESP_OK)
            {
                ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "LittleFS at failure: %u used / %u total, %u free",
                            (unsigned)fs_used, (unsigned)fs_total, (unsigned)(fs_total - fs_used));
            }
            write_failed = true;
            break;
        }
        if (expected_sha256)
        {
            manifest_hash_update(&sha_ctx, buffer, read_len);
        }
        total_read += read_len;
        taskYIELD();
        if (progress)
        {
            *progress = (total_read * 100) / content_length;
        }
    }
    release_shared_buffer(buffer);
    if (fclose(file) != 0)
    {
        // Buffered data may not have reached flash - the file cannot be trusted.
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "SPIFFS close failed for %s", update_path);
        write_failed = true;
    }
    esp_http_client_cleanup(client);

    uint8_t actual_sha[MANIFEST_SHA256_LEN];
    bool sha_ok = true;
    if (expected_sha256)
    {
        sha_ok = (manifest_hash_end(&sha_ctx, actual_sha) == ESP_OK) &&
                 (memcmp(actual_sha, expected_sha256, MANIFEST_SHA256_LEN) == 0);
    }

    bool download_success = false;
    if (write_failed || total_read != content_length)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Download incomplete: %d of %d bytes", total_read, content_length);
        remove(update_path);
        sha_ok = false; // hash context result is meaningless for a partial payload
    }
    else if (!sha_ok)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Hash mismatch for %s - discarding download", dest_path);
        remove(update_path);
    }
    else
    {
        remove(dest_path); // Remove the original file
        // Download successful and verified, replace original file with update file
        if (rename(update_path, dest_path) == 0)
        {
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Successfully updated file: %s", dest_path);
            download_success = true;
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to replace file %s with update", dest_path);
            // Clean up the update file
            remove(update_path);
        }
    }

    return download_success ? ESP_OK : ESP_FAIL;
}

/* Defer (don't fail) OTA work while heap is critically low - the boot storm
 * (weather + CGM TLS + geolocation) can leave <10 KB free for the first
 * minute, which starves HTTP client allocs and socket reads. The internal
 * esp_http_client rx/tx buffers cannot come from the f-membuffer pool (the
 * IDF API only takes sizes), so waiting is the reliable fix. */
static void ota_wait_for_heap(const char *who)
{
    const uint32_t needed = 35 * 1024;
    for (int i = 0; i < 18; i++) // up to 90 s
    {
        uint32_t free_heap = esp_get_free_heap_size();
        if (free_heap >= needed)
        {
            return;
        }
        if (i == 0)
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "%s: heap low (%lu), waiting for boot tasks to settle",
                        who, (unsigned long)free_heap);
        }
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
    ESP_LOG_WEB(ESP_LOG_WARN, TAG, "%s: proceeding despite low heap", who);
}

/* Check free space on the filesystem before writing `needed` bytes.
 *
 * Under SPIFFS this ran an explicit GC pass (SPIFFS deadlocked at high
 * utilization - "free" bytes were unwritable dead pages, which wedged field
 * devices out of their own updates, 2026-07; the reason fw 70 moved to
 * LittleFS). LittleFS reclaims blocks as part of every allocation, so there
 * is no GC to run and no dead-page lie in the free count - this is now just
 * an early low-space warning so a failing reconcile is explainable. */
static void ota_prepare_space(uint32_t needed)
{
    size_t total = 0, used = 0;
    if (esp_littlefs_info("spiffs", &total, &used) != ESP_OK)
    {
        return;
    }
    // The download needs room for the .part scratch copy; keep generous headroom.
    uint32_t want = needed + 64 * 1024;
    uint32_t free_bytes = (uint32_t)(total - used);
    if (free_bytes < want)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "LittleFS space low: %u free, next write wants %lu",
                    (unsigned)free_bytes, (unsigned long)want);
    }
}

/* Fetch <base>/<version>/manifest.txt, verify its signature and downgrade
 * stamp, and install it as MANIFEST_PATH. Fills *m from the accepted file.
 * With install false the file is only checked and then removed (the firmware
 * step of an update needs the image hash, not the file list).
 * ESP_ERR_INVALID_RESPONSE = authenticity problem (report as SIGNATURE). */
static esp_err_t ota_fetch_manifest(int version, manifest_t *m, bool install)
{
    char url[512];
    char temp_path[64];
    // The fw= marker tells the server this requester runs LittleFS-era
    // firmware and can absorb the FULL manifest. Legacy (<70) firmwares never
    // send it, so the server hands them the tiny firmware-only bootstrap
    // instead - the only manifest a wedged SPIFFS device can still write.
    snprintf(url, sizeof(url), "%s/%d/manifest.txt?fw=%d", UPDATE_SERVER_BASE, version, fwversion);
    snprintf(temp_path, sizeof(temp_path), "%s.update", MANIFEST_PATH);

    ota_prepare_space(16 * 1024);

    if (download_file(url, temp_path, NULL, NULL, 0) != ESP_OK)
    {
        // download_file only renames onto temp_path on success, so nothing to clean
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Manifest download failed: %s", url);
        return ESP_FAIL;
    }

    esp_err_t err = manifest_load_and_verify(temp_path, m);
    if (err != ESP_OK)
    {
        remove(temp_path);
        // Only an actual signature/format verdict is "rejected"; transient
        // failures (alloc, I/O) must stay retryable, not read as tampering.
        return (err == ESP_ERR_INVALID_RESPONSE) ? ESP_ERR_INVALID_RESPONSE : ESP_FAIL;
    }

    uint32_t applied = manifest_get_applied_generation();
    if (m->generated < applied)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Manifest generation %lu older than applied %lu - replay rejected",
                    (unsigned long)m->generated, (unsigned long)applied);
        remove(temp_path);
        return ESP_ERR_INVALID_RESPONSE;
    }

    if (!install)
    {
        remove(temp_path);
        return ESP_OK;
    }

    remove(MANIFEST_PATH);
    if (rename(temp_path, MANIFEST_PATH) != 0)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to install verified manifest");
        remove(temp_path);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* Curated cleanup of files left behind by older firmware, run after the
 * manifest is verified and before the new file set is downloaded.
 *
 * OTA reconcile only adds/updates the files a manifest lists - it never
 * removes files that dropped out of the build across UI restructurings - so
 * they accumulate and can wedge a near-full SPIFFS (the failure that stopped
 * the manifest write itself from succeeding, 2026-07). The release ships a
 * prune list (spiffs/prune.txt); because that file is an ordinary manifest
 * entry, its hash is covered by the signed manifest, so a prune list fetched
 * over plain HTTP is still trustworthy. We verify it against that hash and
 * delete only the paths it names.
 *
 * Best-effort by design: a missing prune list (older releases) or a failed
 * download never fails the update - the device just stays fuller. */
#define PRUNE_LIST_REL "prune.txt"
#define PRUNE_LIST_PATH "/spiffs/" PRUNE_LIST_REL

typedef struct
{
    const char *want;
    bool found;
    uint8_t sha256[MANIFEST_SHA256_LEN];
    uint32_t size;
} manifest_lookup_t;

/* Stops the walk (returns non-ESP_OK) once the wanted path is found. */
static esp_err_t manifest_lookup_cb(const manifest_entry_t *e, int index, void *arg)
{
    (void)index;
    manifest_lookup_t *l = (manifest_lookup_t *)arg;
    if (strcmp(e->path, l->want) == 0)
    {
        l->found = true;
        memcpy(l->sha256, e->sha256, MANIFEST_SHA256_LEN);
        l->size = e->size;
        return ESP_FAIL; // found it - stop iterating
    }
    return ESP_OK;
}

static void ota_prune_old_files(int version)
{
    // Look the prune list up in the already-verified manifest so we can check
    // the download against its signed hash. No entry => nothing to prune.
    manifest_lookup_t l = {.want = PRUNE_LIST_REL};
    manifest_for_each_entry(MANIFEST_PATH, manifest_lookup_cb, &l);
    if (!l.found)
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "No prune list in manifest; skipping prune");
        return;
    }

    char url[512];
    snprintf(url, sizeof(url), "%s/%d/%s", UPDATE_SERVER_BASE, version, PRUNE_LIST_REL);
    ota_prepare_space(l.size);
    if (download_file(url, PRUNE_LIST_PATH, NULL, l.sha256, l.size) != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Prune list download failed; skipping prune");
        return;
    }

    FILE *f = fopen(PRUNE_LIST_PATH, "r");
    if (f == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Prune list unreadable; skipping prune");
        return;
    }

    char line[MANIFEST_MAX_PATH + 16];
    int pruned = 0;
    while (fgets(line, sizeof(line), f) != NULL)
    {
        // Trim leading and trailing whitespace / line endings.
        char *s = line;
        while (*s == ' ' || *s == '\t')
            s++;
        char *end = s + strlen(s);
        while (end > s && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ' || end[-1] == '\t'))
            *--end = '\0';

        if (*s == '\0' || *s == '#')
            continue; // blank line or comment

        // Accept only plain relative paths under /spiffs - never absolute
        // paths or "..", so a malformed list can't reach outside the mount.
        if (s[0] == '/' || strstr(s, "..") != NULL)
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Ignoring unsafe prune entry: %s", s);
            continue;
        }
        // Never delete live OTA state or the prune list itself.
        if (strcmp(s, "manifest.txt") == 0 || strcmp(s, PRUNE_LIST_REL) == 0)
            continue;

        char path[160];
        snprintf(path, sizeof(path), "/spiffs/%s", s);
        struct stat st;
        if (stat(path, &st) != 0)
            continue; // already gone

        if (remove(path) == 0)
        {
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Pruned old file: %s (%u bytes)", s, (unsigned)st.st_size);
            pruned++;
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Failed to prune %s", s);
        }
    }
    fclose(f);
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Prune complete: %d old file(s) removed", pruned);
}

/* Bring SPIFFS in line with a verified manifest: hash every listed file
 * locally, skip the ones that already match, download the rest (verified,
 * up to 3 attempts each). Only changed files are ever written, which keeps
 * both flash wear and crash exposure minimal. Entries stream from the
 * manifest file on disk - nothing sizeable is held in RAM. */
typedef struct
{
    int version;
    int entry_count;
    int progress_lo, progress_hi;
    bool show_progress;
    int downloaded, skipped;
    bool assets_changed; // a display image (.jpg/.bmp) was replaced: the running UI holds the old one
    char failed_path[MANIFEST_MAX_PATH]; // set to the entry we gave up on (empty = none)
} reconcile_ctx_t;

static bool path_ends_with(const char *path, const char *ext)
{
    size_t n = strlen(path), k = strlen(ext);
    return n >= k && strcmp(path + n - k, ext) == 0;
}

static esp_err_t reconcile_entry_cb(const manifest_entry_t *e, int index, void *arg)
{
    reconcile_ctx_t *ctx = (reconcile_ctx_t *)arg;
    char url[512];
    char dest_path[128 + 8];
    uint8_t local_sha[MANIFEST_SHA256_LEN];

    snprintf(dest_path, sizeof(dest_path), "/spiffs/%s", e->path);

    struct stat st;
    bool matches = (stat(dest_path, &st) == 0 && (uint32_t)st.st_size == e->size &&
                    manifest_sha256_file(dest_path, local_sha) == ESP_OK &&
                    memcmp(local_sha, e->sha256, MANIFEST_SHA256_LEN) == 0);
    if (matches)
    {
        ctx->skipped++;
    }
    else
    {
        // The download goes to a .part copy, so the old file and the new one
        // must fit side by side. On a full filesystem they don't (2026-11-08:
        // 139 KB free, screen-editor.js is 156 KB), and every retry fails the
        // same way. The old copy is stale and the release can always supply it
        // again, so drop it first when space is short.
        size_t fs_total = 0, fs_used = 0;
        if (stat(dest_path, &st) == 0 &&
            esp_littlefs_info("spiffs", &fs_total, &fs_used) == ESP_OK &&
            fs_total - fs_used < (size_t)e->size + 8 * 1024)
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Low space (%u free): removing stale %s before download",
                        (unsigned)(fs_total - fs_used), e->path);
            remove(dest_path);
        }

        snprintf(url, sizeof(url), "%s/%d/%s", UPDATE_SERVER_BASE, ctx->version, e->path);
        esp_err_t err = ESP_FAIL;
        for (int attempt = 1; attempt <= 3 && err != ESP_OK; attempt++)
        {
            if (attempt > 1)
            {
                ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Retrying %s (attempt %d/3)", e->path, attempt);
                vTaskDelay(pdMS_TO_TICKS(1000 * attempt));
            }
            ota_prepare_space(e->size);
            err = download_file(url, dest_path, NULL, e->sha256, e->size);
        }
        if (err != ESP_OK)
        {
            ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Giving up on %s after 3 attempts", e->path);
            strncpy(ctx->failed_path, e->path, sizeof(ctx->failed_path) - 1);
            ctx->failed_path[sizeof(ctx->failed_path) - 1] = '\0';
            return ESP_FAIL;
        }
        ctx->downloaded++;
        if (path_ends_with(e->path, ".jpg") || path_ends_with(e->path, ".bmp"))
            ctx->assets_changed = true;
        // Breather between writes: let httpd/WiFi/display drain their queues.
        vTaskDelay(pdMS_TO_TICKS(250));
    }

    // A release that ships foo.js.gz replaces foo.js: the web server prefers the
    // plain file, so it must go once the gzipped copy is in place. One file at a
    // time, so the filesystem never holds both sets.
    if (path_ends_with(e->path, ".gz"))
    {
        dest_path[strlen(dest_path) - 3] = '\0';
        if (stat(dest_path, &st) == 0 && remove(dest_path) == 0)
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Replaced %s with its gzipped copy", dest_path + 8);
    }

    if (ctx->show_progress && ctx->entry_count > 0)
    {
        int p = ctx->progress_lo +
                ((index + 1) * (ctx->progress_hi - ctx->progress_lo)) / ctx->entry_count;
        update_progress(p, "Updating files...");
    }
    taskYIELD();
    return ESP_OK;
}

static esp_err_t ota_reconcile_files(const manifest_t *m, int progress_lo, int progress_hi, bool show_progress,
                                     char *failed_out, size_t failed_len,
                                     int *downloaded_out, int *skipped_out, bool *assets_out)
{
    reconcile_ctx_t ctx = {
        .version = m->version,
        .entry_count = m->entry_count,
        .progress_lo = progress_lo,
        .progress_hi = progress_hi,
        .show_progress = show_progress,
    };
    esp_err_t err = manifest_for_each_entry(MANIFEST_PATH, reconcile_entry_cb, &ctx);
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Reconcile done: %d downloaded, %d already current",
                ctx.downloaded, ctx.skipped);
    // Surface the file we gave up on (if any) so callers can name it in the
    // failure report; empty when the walk itself failed for another reason.
    if (failed_out && failed_len)
    {
        strncpy(failed_out, ctx.failed_path, failed_len - 1);
        failed_out[failed_len - 1] = '\0';
    }
    if (downloaded_out)
        *downloaded_out = ctx.downloaded;
    if (skipped_out)
        *skipped_out = ctx.skipped;
    if (assets_out)
        *assets_out = ctx.assets_changed;
    return err;
}

/* First boot after an OTA (or first boot of the first signed firmware, whose
 * files arrived through the legacy unverified downloader): check every
 * SPIFFS file against the stored, signature-checked manifest and re-download
 * whatever does not match. Heals interrupted updates and any file corrupted
 * in transit. Clears the raised boot-rescue threshold once the set is clean. */
static void ota_self_heal(void)
{
    manifest_t m;
    char failed[MANIFEST_MAX_PATH] = {0};
    // Latched for the whole boot (not per call): if an attempt discovers the
    // filesystem was reformatted but fails partway, the retry hours later
    // must still know a restart is owed once the heal finally succeeds.
    static bool fs_was_fresh = false;
    esp_err_t err = manifest_load_and_verify(MANIFEST_PATH, &m);
    if (err == ESP_FAIL)
    {
        // Transient: the manifest could not be cryptographically evaluated at
        // all (PSA crypto init / hash setup failed - typically heap pressure in
        // the boot window), NOT a verdict that the manifest is bad. Never
        // delete a manifest we could not judge; keep it and let the next boot /
        // update check retry. Mirrors ota_fetch_manifest's transient handling.
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Self-heal: manifest verify unavailable (transient), will retry");
        f_ota_report_status(UPDATE_ERROR_VERIFY, "Self-heal: manifest verify deferred (transient)");
        manifest_set_ota_in_progress(false);
        return; // leave self_heal_pending set so it retries next boot
    }
    // Fetch this firmware's own manifest even when the stored one is valid.
    // Since fw 75 an update flashes the firmware first and the files follow
    // here, so the stored manifest may describe the previous release; and the
    // server picks the file set by the requester's version (75+ gets the
    // gzipped web files), so only this firmware can ask for the right one.
    bool stored_ok = (err == ESP_OK);
    if (!stored_ok)
    {
        // NOT_FOUND: fresh/empty filesystem. The first boot on LittleFS-era
        // firmware formats the old SPIFFS partition (deliberately - that wipe
        // is what frees devices whose SPIFFS was too full to update), so the
        // whole file set, manifest included, must be rebuilt from the server.
        // INVALID_RESPONSE: the stored manifest is genuinely bad (the legacy
        // <=66 downloader could silently install a truncated one). Neither is
        // a security event; the remedy is the same - fetch a fresh signed
        // manifest now and heal the whole file set this cycle.
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, err == ESP_ERR_NOT_FOUND
                        ? "Self-heal: no stored manifest (fresh filesystem), fetching"
                        : "Self-heal: stored manifest invalid, re-fetching a fresh copy");
        if (err == ESP_ERR_NOT_FOUND)
            fs_was_fresh = true;
        remove(MANIFEST_PATH); // no-op when already missing
    }
    ota_update_in_progress = true;
    ota_updating_message = false;
    xSemaphoreTake(http_mutex, portMAX_DELAY);
    // A few spaced attempts: a fresh filesystem has no web UI (or fonts)
    // until files arrive, and the first try lands in the boot congestion
    // window where transient alloc/connect failures are likely.
    for (int attempt = 1; attempt <= 3; attempt++)
    {
        if (attempt > 1)
        {
            vTaskDelay(pdMS_TO_TICKS(60 * 1000));
        }
        err = ota_fetch_manifest(fwversion, &m, true);
        if (err != ESP_FAIL) // OK or a definitive signature/downgrade verdict
        {
            break;
        }
    }
    xSemaphoreGive(http_mutex);
    if (err == ESP_ERR_INVALID_RESPONSE && stored_ok)
    {
        // The server's copy was rejected (e.g. older than the applied
        // one); the stored manifest is still signed and valid, so heal
        // against it as before.
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Self-heal: server manifest rejected, using the stored one");
        err = manifest_load_and_verify(MANIFEST_PATH, &m);
    }
    if (err != ESP_OK)
    {
        // No good manifest available right now. Keep self_heal_pending
        // set: an empty filesystem stays broken until this succeeds, so
        // retry at every boot and every 8h check rather than giving up.
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Self-heal: manifest fetch failed (%s), will retry",
                    esp_err_to_name(err));
        f_ota_report_status(UPDATE_ERROR_DOWNLOAD, "Self-heal: manifest re-fetch failed");
        ota_update_in_progress = false;
        manifest_set_ota_in_progress(false);
        return;
    }
    // A verified manifest for this firmware is installed; reconcile against it.

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Self-heal: verifying %d files against release %d",
                m.entry_count, m.version);
    // Show "Updating..." on the display (and pause integrations) while the
    // file set downloads - after a filesystem reformat this is a ~1-2 minute
    // full re-download, and the boot IP message must not mask it.
    ota_update_in_progress = true;
    ota_updating_message = false;
    xSemaphoreTake(http_mutex, portMAX_DELAY);
    // Prune stale files first, same order as the full-update and quiet-refresh
    // paths, so a near-full filesystem has room to re-download a mismatched file.
    // Without this a full disk makes self-heal fail the same way every boot.
    ota_prune_old_files(m.version);
    int downloaded = 0, skipped = 0;
    bool assets_changed = false;
    err = ota_reconcile_files(&m, 0, 0, false, failed, sizeof(failed), &downloaded, &skipped, &assets_changed);
    xSemaphoreGive(http_mutex);
    ota_update_in_progress = false; // display restores the normal message

    if (err == ESP_OK)
    {
        manifest_set_applied_generation(m.generated);
        manifest_set_self_heal_pending(false);
        manifest_set_ota_in_progress(false);
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Self-heal complete");
        // A reformatted filesystem means this boot ran without fonts, images
        // and web files, so the display stays almost empty even after the
        // full set is re-downloaded - only a restart reloads the UI assets.
        // skipped == 0 catches the reformat-with-manifest-only case the
        // fs_was_fresh latch misses (manifest fetched, then power-cycled).
        // A routine heal of a few files on a populated filesystem (skipped
        // is large) keeps the device running.
        if (fs_was_fresh || (downloaded > 0 && skipped == 0))
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG,
                        "Filesystem was repopulated from scratch (%d files) - restarting to load UI assets",
                        downloaded);
            vTaskDelay(pdMS_TO_TICKS(1000)); // let the log lines drain
            char detail[24];
            snprintf(detail, sizeof(detail), "%d files", downloaded);
            f_reboot_restart("self_heal", detail);
        }
        // The display loaded its images at boot; after an update replaced
        // some, restart once so it shows the new ones.
        if (assets_changed)
        {
            ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Display images updated - restarting to load them");
            vTaskDelay(pdMS_TO_TICKS(1000)); // let the log lines drain
            f_reboot_restart("ota_files", "images");
        }
    }
    else
    {
        // Keep the pending flag; retried on the next update check.
        char msg[MANIFEST_MAX_PATH + 40];
        if (failed[0])
            snprintf(msg, sizeof(msg), "Self-heal: reconcile failed on %s", failed);
        else
            snprintf(msg, sizeof(msg), "Self-heal: reconcile failed");
        f_ota_report_status(UPDATE_ERROR_VERIFY, msg);
    }
}

static void ota_self_heal_if_needed(void)
{
    if (manifest_get_self_heal_pending())
    {
        ota_self_heal();
        return;
    }
    if (manifest_get_applied_generation() == 0)
    {
        struct stat heal_st;
        if (stat(MANIFEST_PATH, &heal_st) == 0)
            ota_self_heal();
    }
}

/* Re-fetch the current release's manifest so web-file-only fixes published
 * with `push.py --files-only` reach the fleet without a version bump, flash
 * write, or reboot. Files are only touched when the publisher stamped a NEWER
 * generation than what this device applied - so a user's locally customized
 * files are never reverted by a mere re-check, only by actual publishes
 * (matching what full updates have always done). */
static void ota_quiet_refresh(void)
{
    uint32_t applied = manifest_get_applied_generation();

    xSemaphoreTake(http_mutex, portMAX_DELAY);
    manifest_t m;
    esp_err_t err = ESP_FAIL;
    // A few spaced attempts: the first-boot refresh lands in the boot
    // congestion window where a transient alloc/connect failure is likely.
    for (int attempt = 1; attempt <= 3; attempt++)
    {
        if (attempt > 1)
        {
            vTaskDelay(pdMS_TO_TICKS(60 * 1000));
        }
        err = ota_fetch_manifest(fwversion, &m, true);
        if (err != ESP_FAIL) // OK or a definitive signature/downgrade verdict
        {
            break;
        }
    }
    if (err != ESP_OK)
    {
        xSemaphoreGive(http_mutex);
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Quiet refresh: manifest fetch/verify failed (%s)",
                    esp_err_to_name(err));
        if (err == ESP_ERR_INVALID_RESPONSE)
        {
            f_ota_report_status(UPDATE_ERROR_SIGNATURE, "Quiet refresh: manifest rejected");
        }
        return;
    }

    if (m.generated <= applied && applied != 0)
    {
        // Nothing new published since we last applied - leave files alone.
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Quiet refresh: generation %lu already applied",
                    (unsigned long)m.generated);
        xSemaphoreGive(http_mutex);
        return;
    }

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Quiet refresh: applying generation %lu (files only)",
                (unsigned long)m.generated);
    manifest_set_ota_in_progress(true);
    // Show "Updating..." while files download (see self-heal note).
    ota_update_in_progress = true;
    ota_updating_message = false;
    // Same prune-before-reconcile order as a full update, so files-only
    // publishes reclaim stale files across the fleet without a version bump.
    ota_prune_old_files(fwversion);
    char failed[MANIFEST_MAX_PATH] = {0};
    err = ota_reconcile_files(&m, 0, 0, false, failed, sizeof(failed), NULL, NULL, NULL);
    xSemaphoreGive(http_mutex);
    ota_update_in_progress = false; // display restores the normal message

    if (err == ESP_OK)
    {
        manifest_set_applied_generation(m.generated);
        f_ota_report_status(UPDATE_SUCCESS, "Quiet file refresh applied");
    }
    else
    {
        char msg[MANIFEST_MAX_PATH + 40];
        if (failed[0])
            snprintf(msg, sizeof(msg), "Quiet refresh: reconcile failed on %s", failed);
        else
            snprintf(msg, sizeof(msg), "Quiet refresh: reconcile failed");
        f_ota_report_status(UPDATE_ERROR_VERIFY, msg);
    }
    manifest_set_ota_in_progress(false);
}

static void ota_send_update_result(const char *status_str, int code, const char *error_msg);

void f_ota_report_status(update_status_t status, const char *error_msg)
{
    ota_send_update_result(status == UPDATE_SUCCESS ? "success" : "failure", status, error_msg);
}

// The only message sent while automatic updates are off: one report at the
// moment the user turns them off (and one when they turn them back on).
void f_ota_update_setting_changed(void)
{
    update_setting_report_pending = true;
    f_ota_trigger_update();
}

static void ota_send_update_result(const char *status_str, int code, const char *error_msg)
{
    char update_result_url[512];
    char mac_str[18];
    char encoded_error_msg[256]; // Buffer for URL-encoded error message

    uint8_t mac[6];
    esp_wifi_get_mac(WIFI_IF_STA, mac);
    snprintf(mac_str, sizeof(mac_str), "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    // URL encode the error message
    url_encode_string(error_msg ? error_msg : "", encoded_error_msg);

    // Format URL with parameters
    snprintf(update_result_url, sizeof(update_result_url),
             "%s/update_result?status=%s&code=%d&fw=%d&mac=%s&reason=%s",
             UPDATE_SERVER_BASE,
             status_str,
             code,
             fwversion,
             mac_str,
             encoded_error_msg);

    // Fire-and-forget telemetry: we don't read the response, so use NO event
    // handler. (Reusing f-wifi.c's shared http_event_handler/wifi_http_buffer
    // here would race the weather fetch on wifi_task — the same shared-state
    // bug that broke the version check.)
    esp_http_client_config_t config = {
        .url = update_result_url,
        .timeout_ms = UPDATE_TIMEOUT_MS,
        .event_handler = NULL,
        .transport_type = HTTP_TRANSPORT_OVER_TCP,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "Failed to initialize HTTP client");
        return;
    }

    esp_err_t err = esp_http_client_perform(client);
    if (err != ESP_OK)
    {
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "OTA Report Status GET request failed: %s", esp_err_to_name(err));
    }
    esp_http_client_cleanup(client);
}

// Dedicated response context for the version check. The OTA check runs on its
// own task (ota_update_task) but historically reused f-wifi.c's global
// http_event_handler + wifi_http_buffer + response_len + the met.no/forecast
// flags, which the weather fetch owns on wifi_task. When the two overlapped,
// the version check parsed met.no weather JSON (its entries are marked
// `{"time":"..."`), producing the spurious "Invalid FW:{\"time\":\"2..." error.
// Using a local buffer passed via user_data keeps the check fully isolated.
typedef struct
{
    char *buf;
    int len;
    int cap;
} ota_check_ctx_t;

static esp_err_t ota_check_event_handler(esp_http_client_event_t *evt)
{
    if (evt->event_id != HTTP_EVENT_ON_DATA)
        return ESP_OK;
    ota_check_ctx_t *ctx = (ota_check_ctx_t *)evt->user_data;
    if (!ctx || !ctx->buf || evt->data_len <= 0)
        return ESP_OK;
    int space = ctx->cap - 1 - ctx->len;
    if (space <= 0)
        return ESP_OK; // a version reply is tiny; ignore any excess
    int take = evt->data_len < space ? evt->data_len : space;
    memcpy(ctx->buf + ctx->len, evt->data, take);
    ctx->len += take;
    ctx->buf[ctx->len] = '\0';
    return ESP_OK;
}

/* Poll /latest. true and *new_version set when the body parses; false on
 * transport/HTTP/parse failure. Sets last_check_us even on failure so a
 * flapping STA does not retry every GOT_IP. */
static bool ota_query_latest(int *new_version)
{
    char url[512] = "";

    uint8_t mac[6];
    esp_wifi_get_mac(WIFI_IF_STA, mac);
    uint32_t flash_size;
    esp_flash_get_size(NULL, &flash_size);
    uint16_t flash = flash_size / 1024; // Convert to KB

    size_t total_size = 0;
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, NULL);
    while (it != NULL)
    {
        const esp_partition_t *part = esp_partition_get(it);
        total_size = part->size;
        it = esp_partition_next(it);
    }
    esp_partition_iterator_release(it);
    uint16_t app_size = total_size / 1024; // Convert to KB

    // Build integration string (A=HA, B=Stock, C=Dexcom, D=Freestyle, E=Nightscout, F=WU)
    char integrations[8] = "";
    int int_idx = 0;
    if (integration_active[INTEGRATION_HA])
    {
        integrations[int_idx++] = 'A';
    }
    if (integration_active[INTEGRATION_STOCK])
    {
        integrations[int_idx++] = 'B';
    }
    if (integration_active[INTEGRATION_DEXCOM])
    {
        integrations[int_idx++] = 'C';
    }
    if (integration_active[INTEGRATION_FREESTYLE])
    {
        integrations[int_idx++] = 'D';
    }
    if (integration_active[INTEGRATION_NIGHTSCOUT])
    {
        integrations[int_idx++] = 'E';
    }
    if (integration_active[INTEGRATION_WU])
    {
        integrations[int_idx++] = 'F';
    }
    integrations[int_idx] = '\0';

    char escaped_hostname[64];
    url_encode_string(eeprom_hostname, escaped_hostname);

    snprintf(url, 512,
             "%s/latest?host=%s&fw=%d&mac=%02X%02X%02X%02X%02X%02X&rev=%s&ver=%s&fla=%d&app=%d&poh=%lu&int=%s",
             UPDATE_SERVER_BASE, escaped_hostname, fwversion,
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], revision, version,
             flash, app_size, current_poh, integrations);

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Checking for updates at %s", url);

    // A version poll is not an update. Transient connect/timeout/heap errors
    // must not restart the webserver or report UPDATE_ERROR_DOWNLOAD — that
    // is what flooded the update-server log on FW70 (GET 7s after GOT_IP,
    // overlapping weather/CGM TLS, then every flap after NTP).
    ota_wait_for_heap("check");

    // Isolated response buffer (see ota_check_ctx_t). Not the shared
    // wifi_http_buffer — that belongs to the weather fetch on another task.
    char resp_buf[256];
    resp_buf[0] = '\0';
    ota_check_ctx_t ctx = {.buf = resp_buf, .len = 0, .cap = (int)sizeof(resp_buf)};

    bool got_ok = false;
    int status_code = -1;
    const int check_attempts = 3;
    last_check_us = esp_timer_get_time();

    for (int attempt = 1; attempt <= check_attempts; attempt++)
    {
        if (attempt > 1)
        {
            vTaskDelay(pdMS_TO_TICKS(5000));
            ctx.len = 0;
            resp_buf[0] = '\0';
        }

        if (xSemaphoreTake(http_mutex, pdMS_TO_TICKS(10000)) != pdTRUE)
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Update check: http busy, attempt %d/%d",
                        attempt, check_attempts);
            continue;
        }

        esp_http_client_config_t config = {
            .url = url,
            .timeout_ms = 10000,
            .event_handler = ota_check_event_handler,
            .user_data = &ctx,
            .transport_type = HTTP_TRANSPORT_OVER_TCP,
            .buffer_size = 512,
            .buffer_size_tx = 512,
            .keep_alive_enable = false,
        };

        esp_http_client_handle_t client = esp_http_client_init(&config);
        if (client == NULL)
        {
            xSemaphoreGive(http_mutex);
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Update check: client init failed (heap %lu), attempt %d/%d",
                        (unsigned long)esp_get_free_heap_size(), attempt, check_attempts);
            continue;
        }

        esp_http_client_set_header(client, "Accept", "application/json, text/plain");
        esp_http_client_set_header(client, "Connection", "close");

        esp_err_t err = esp_http_client_perform(client);
        status_code = (err == ESP_OK) ? esp_http_client_get_status_code(client) : -1;
        esp_http_client_cleanup(client);
        xSemaphoreGive(http_mutex);
        if (err == ESP_OK)
        {
            got_ok = true;
            break;
        }
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Update check: GET failed (%s) heap %lu, attempt %d/%d",
                    esp_err_to_name(err), (unsigned long)esp_get_free_heap_size(),
                    attempt, check_attempts);
    }

    if (!got_ok)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Update check: GET failed after retries, skipping");
        return false;
    }

    const char *resp = resp_buf;
    while (*resp == ' ' || *resp == '\t' || *resp == '\r' || *resp == '\n')
        resp++;

    if (status_code != 200 || *resp == '\0')
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Update check: status %d, %d bytes; skipping",
                    status_code, ctx.len);
        return false;
    }

    bool version_parsed = false;

    if (resp[0] >= '0' && resp[0] <= '9')
    {
        *new_version = atoi(resp);
        version_parsed = true;
    }
    else if (resp[0] == '{' || resp[0] == '[')
    {
        cJSON *root = cJSON_Parse(resp);
        if (root)
        {
            cJSON *id = cJSON_GetObjectItem(root, "id");
            if (!cJSON_IsNumber(id))
                id = cJSON_GetObjectItem(root, "version");
            if (!cJSON_IsNumber(id))
                id = cJSON_GetObjectItem(root, "latest");
            if (cJSON_IsNumber(id))
            {
                *new_version = id->valueint;
                version_parsed = true;
            }
            cJSON_Delete(root);
        }
    }

    if (!version_parsed)
    {
        char preview[20];
        size_t p = 0;
        for (size_t i = 0; resp[i] != '\0' && i < 16 && p < sizeof(preview) - 1; i++)
            preview[p++] = (resp[i] >= 32 && resp[i] < 127) ? resp[i] : '.';
        preview[p] = '\0';
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "Update check: unrecognised response '%s', skipping", preview);
        return false;
    }

    return true;
}

void f_ota_check_update(void)
{
    ESP_LOGI_STACK(TAG, "OTA Check Update");

#if FRIXOS_DISABLE_AUTO_OTA
    // Dev build flashed with idf.py: never replace it with a published release.
    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Automatic OTA disabled in this build (DISABLE_AUTO_OTA=1)");
    return;
#endif

    if (!wifi_connected)
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi not connected, skipping OTA check");
        return;
    }

    // This task is the only writer. Boot-monotonic so NTP cannot reopen the
    // "never checked" window and turn every WiFi flap into another GET.
    int64_t now_us = esp_timer_get_time();
    if (last_check_us != 0 &&
        (now_us - last_check_us) < (int64_t)UPDATE_CHECK_INTERVAL * 1000000LL)
    {
        return;
    }

    // /latest first: a newer image reboots and heals itself, so repairing
    // this version's files would be discarded. The GET is cheap; self-heal
    // (and the firmware download) are not, so we never do both this pass.
    if (!eeprom_update_firmware)
    {
        last_check_us = now_us;
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Firmware updates are disabled");
        // An update the user started (reinstall) flashed only the firmware;
        // its files still have to follow, so finish that update.
        if (manifest_get_self_heal_pending())
            ota_self_heal();
        return;
    }

    int new_version = 0;
    bool have_latest = ota_query_latest(&new_version);
    if (have_latest && new_version > fwversion)
    {
        if (manifest_get_self_heal_pending() ||
            manifest_get_applied_generation() == 0)
        {
            ESP_LOG_WEB(ESP_LOG_INFO, TAG,
                        "Update %d available, skipping self-heal", new_version);
        }
        ota_reinstall_in_progress = false;
        f_ota_do_update(new_version);
        return;
    }

    if (have_latest && new_version <= fwversion)
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "No update available, latest %d, current %d", new_version, fwversion);
    }

    ota_self_heal_if_needed();

    if (have_latest && new_version <= fwversion)
    {
        // Every QUIET_REFRESH_EVERY_CHECKS idle checks (or right away while no
        // release has ever been applied), pick up web-file-only publishes.
        static int quiet_refresh_counter = 0;
        quiet_refresh_counter++;
        if (quiet_refresh_counter >= QUIET_REFRESH_EVERY_CHECKS ||
            manifest_get_applied_generation() == 0)
        {
            quiet_refresh_counter = 0;
            ota_quiet_refresh();
        }
    }
}

static void f_ota_do_update(int version)
{
    char url[512] = "";

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Starting update process to version %d", version);
    ota_wait_for_heap("update");
    xSemaphoreTake(http_mutex, portMAX_DELAY);
    update_progress(0, "Starting update...");
    ota_update_in_progress = true;
    ota_updating_message = false;
    ota_start_time = 0;

    // Clear any leftover *.part / *.update scratch files from a previous run that a
    // reset (watchdog/power) cut short before its failure handler ran - they
    // otherwise sit on SPIFFS consuming the space this update needs.
    cleanup_update_files();

    esp_err_t err;

    // Fetch and authenticate the release manifest FIRST - nothing is written
    // until the release provably came from our signing key.
    update_progress(2, "Verifying release...");
    manifest_t m;
    // Checked only, not installed: this update writes no files. The new
    // firmware fetches its own manifest and brings the files in line on its
    // first boot (self-heal), so a failed download leaves the old firmware
    // and the old files together, and the newest code always does the file
    // work. Firmware 74 and older still swap files first.
    err = ota_fetch_manifest(version, &m, false);
    if (err == ESP_ERR_INVALID_RESPONSE)
    {
        ota_handle_failure("Release manifest failed signature/downgrade check", UPDATE_ERROR_SIGNATURE, true);
        return;
    }
    if (err != ESP_OK)
    {
        ota_handle_failure("Failed to download release manifest", UPDATE_ERROR_DOWNLOAD, true);
        return;
    }

    // Raise the boot-loop rescue threshold through the new firmware's first
    // boot: its self-heal downloads the files and clears it, so crash-reboots
    // in that window must not factory-reset the user's settings.
    manifest_set_ota_in_progress(true);

    uint8_t fw_expected_sha[MANIFEST_SHA256_LEN];
    memcpy(fw_expected_sha, m.fw_sha256, sizeof(fw_expected_sha));
    uint32_t fw_expected_size = m.fw_size;

    // ****************
    // Download and install firmware
    // ****************
    snprintf(url, sizeof(url), "%s/revE%d.bin", UPDATE_SERVER_BASE, version);

    // Get all partitions and verify their state
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);

    if (next == NULL)
    {
        ota_handle_failure("Failed to get next update partitions", UPDATE_ERROR_INSTALL, true);
        return;
    }

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Downloading firmware %s...", url);
    update_progress(5, "Downloading firmware...");

    esp_ota_handle_t ota_handle;
    err = esp_ota_begin(next, OTA_SIZE_UNKNOWN, &ota_handle);
    if (err != ESP_OK)
    {
        ota_handle_failure("esp_ota_begin failed", UPDATE_ERROR_INSTALL, true);
        return;
    }

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "OTA update started for partition: %s", next->label);

    esp_http_client_config_t fw_config = {
        .url = url,
        .timeout_ms = UPDATE_TIMEOUT_MS,
        .buffer_size = 512,
        .buffer_size_tx = 512,
        .transport_type = HTTP_TRANSPORT_OVER_TCP,
    };

    esp_http_client_handle_t fw_client = esp_http_client_init(&fw_config);
    if (fw_client == NULL)
    {
        ota_handle_failure_with_cleanup("Failed to initialize HTTP client for firmware", UPDATE_ERROR_DOWNLOAD, NULL, ota_handle, true);
        return;
    }

    err = esp_http_client_open(fw_client, 0);
    if (err != ESP_OK)
    {
        ota_handle_failure_with_cleanup("Failed to open HTTP connection for firmware", UPDATE_ERROR_DOWNLOAD, fw_client, ota_handle, true);
        return;
    }

    int fw_content_length = esp_http_client_fetch_headers(fw_client);
    if (fw_content_length < 0)
    {
        ota_handle_failure_with_cleanup("HTTP client fetch headers failed for firmware", UPDATE_ERROR_DOWNLOAD, fw_client, ota_handle, true);
        return;
    }

    // Validate firmware size
    if (fw_content_length > next->size)
    {
        ota_handle_failure_with_cleanup("Firmware too large for partition", UPDATE_ERROR_VERIFY, fw_client, ota_handle, true);
        return;
    }
    if ((uint32_t)fw_content_length != fw_expected_size)
    {
        ota_handle_failure_with_cleanup("Firmware size disagrees with signed manifest", UPDATE_ERROR_VERIFY, fw_client, ota_handle, true);
        return;
    }

    int total_read = 0;
    char fw_buffer[1024] __attribute__((aligned(4)));
    int fw_read_len;
    int last_progress = 5;
    bool first_chunk = true;

    // Stream-hash the image; compared against the signed manifest below.
    // (esp_ota_end() checks integrity via the image's embedded digest; the
    // manifest comparison is what proves the image came from our servers.)
    manifest_hash_t fw_sha_ctx;
    if (manifest_hash_begin(&fw_sha_ctx) != ESP_OK)
    {
        ota_handle_failure_with_cleanup("Hash init failed", UPDATE_ERROR_INSTALL, fw_client, ota_handle, true);
        return;
    }

    while (total_read < fw_content_length && (fw_read_len = esp_http_client_read(fw_client, fw_buffer, sizeof(fw_buffer))) > 0)
    {
        // Verify magic byte in first chunk
        if (first_chunk)
        {
            if (fw_buffer[0] != 0xE9)
            {
                manifest_hash_abort(&fw_sha_ctx);
                ota_handle_failure_with_cleanup("Invalid firmware image: magic byte mismatch", UPDATE_ERROR_VERIFY, fw_client, ota_handle, true);
                return;
            }
            first_chunk = false;
        }

        manifest_hash_update(&fw_sha_ctx, fw_buffer, fw_read_len);

        if (esp_ota_write(ota_handle, fw_buffer, fw_read_len) != ESP_OK)
        {
            ota_handle_failure_with_cleanup("esp_ota_write failed", UPDATE_ERROR_INSTALL, fw_client, ota_handle, true);
            return;
        }
        total_read += fw_read_len;
        float progress = 5.0f + ((float)total_read / (float)fw_content_length) * 95.0f;
        taskYIELD();
        if ((int)progress - last_progress >= 5)
        {
            update_progress((int)progress, "Updating firmware...");
            last_progress = (int)progress;
        }
    }
    esp_http_client_cleanup(fw_client);
    fw_client = NULL; /* client already cleaned up; failure paths must not use it */

    uint8_t fw_actual_sha[MANIFEST_SHA256_LEN];
    esp_err_t sha_ret = manifest_hash_end(&fw_sha_ctx, fw_actual_sha);

    if (total_read != fw_content_length)
    {
        ota_handle_failure_with_cleanup("Firmware download incomplete", UPDATE_ERROR_DOWNLOAD, NULL, ota_handle, true);
        return;
    }

    // Origin check: the streamed image must be the one the signed manifest names.
    if (sha_ret != ESP_OK || memcmp(fw_actual_sha, fw_expected_sha, MANIFEST_SHA256_LEN) != 0)
    {
        ota_handle_failure_with_cleanup("Firmware hash disagrees with signed manifest", UPDATE_ERROR_SIGNATURE, NULL, ota_handle, true);
        return;
    }

    if (esp_ota_end(ota_handle) != ESP_OK)
    {
        ota_handle_failure_with_cleanup("esp_ota_end failed", UPDATE_ERROR_INSTALL, NULL, ota_handle, true);
        return;
    }

    // Set boot partition and verify
    err = esp_ota_set_boot_partition(next);
    if (err != ESP_OK)
    {
        ota_handle_failure("esp_ota_set_boot_partition failed", UPDATE_ERROR_INSTALL, true);
        return;
    }

    // Ask the new firmware to fetch its manifest and bring the files in line
    // on its first boot (self-heal); it records the applied generation once
    // they are. ota_in_progress stays set on purpose: the raised rescue
    // threshold covers the first-boot window and self-heal clears it.
    manifest_set_self_heal_pending(true);

    update_progress(100, "Update complete, rebooting...");
    f_ota_report_status(UPDATE_SUCCESS, "OK");

    // Small delay to ensure logs are written
    vTaskDelay(pdMS_TO_TICKS(100));
    char detail[16];
    snprintf(detail, sizeof(detail), "to %d", version);
    f_reboot_restart("ota_ok", detail);
}

void f_ota_reinstall_current(void)
{
    ESP_LOGI_STACK(TAG, "OTA Reinstall Current");

    if (!wifi_connected)
    {
        ESP_LOG_WEB(ESP_LOG_INFO, TAG, "WiFi not connected, skipping OTA reinstall");
        return;
    }

    if (ota_update_in_progress)
    {
        ESP_LOG_WEB(ESP_LOG_WARN, TAG, "OTA update already in progress");
        return;
    }

    ESP_LOG_WEB(ESP_LOG_INFO, TAG, "Reinstalling current firmware version %d", fwversion);
    ota_reinstall_in_progress = true;
    f_ota_do_update(fwversion);
}

// Runs on demand and deletes itself: the 10 KB stack was idle >99% of the time.
static void ota_update_task(void *pvParameters)
{
    bool reinstall = (bool)(uintptr_t)pvParameters;
    for (;;)
    {
        if (wifi_connected)
        {
            if (update_setting_report_pending)
            {
                update_setting_report_pending = false;
                ota_send_update_result(eeprom_update_firmware ? "enabled" : "disabled", 0, "");
            }
            if (eeprom_update_firmware) // reboot reports ride on automatic updates (privacy policy)
                f_reboot_report();
            size_t stack_free_bytes = uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "OTA update starting - Stack free: %u bytes", (unsigned)stack_free_bytes);
            if (reinstall)
            {
                f_ota_reinstall_current();
            }
            else
            {
                f_ota_check_update();
            }

            stack_free_bytes = uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t);
            if (stack_free_bytes < ota_stack_free_min)
                ota_stack_free_min = stack_free_bytes;
            ESP_LOG_WEB(ESP_LOG_VERBOSE, TAG, "OTA update finished - Stack free: %u bytes", (unsigned)stack_free_bytes);
        }
        else
        {
            ESP_LOG_WEB(ESP_LOG_WARN, TAG, "OTA update skipped - WiFi not connected");
        }

        taskENTER_CRITICAL(&ota_task_lock);
        bool again = ota_run_pending;
        reinstall = ota_reinstall_mode;
        ota_run_pending = false;
        ota_reinstall_mode = false;
        if (!again)
        {
            ota_update_task_handle = NULL;
            ota_task_running = false;
        }
        taskEXIT_CRITICAL(&ota_task_lock);
        if (!again)
        {
            vTaskDelete(NULL);
        }
    }
}

void f_ota_start_update_thread(void)
{
    ota_thread_enabled = true;
}

void f_ota_stop_update_thread(void)
{
    ota_thread_enabled = false;
}

static void ota_run(bool reinstall)
{
    if (!ota_thread_enabled)
    {
        return;
    }

    taskENTER_CRITICAL(&ota_task_lock);
    bool running = ota_task_running;
    if (running)
    {
        ota_run_pending = true;
        ota_reinstall_mode = ota_reinstall_mode || reinstall;
    }
    ota_task_running = true;
    taskEXIT_CRITICAL(&ota_task_lock);
    if (running)
    {
        return;
    }

    // APP_CPU, like wifi_task / integration_update_task: keep HTTP and the
    // manifest ECDSA verification (needs several KB of stack) off PRO_CPU.
    if (xTaskCreatePinnedToCore(ota_update_task, "ota_update_task", 10240,
                                (void *)(uintptr_t)reinstall, 3, &ota_update_task_handle, 1) != pdPASS)
    {
        taskENTER_CRITICAL(&ota_task_lock);
        ota_task_running = false;
        ota_run_pending = false;
        ota_reinstall_mode = false;
        taskEXIT_CRITICAL(&ota_task_lock);
        ESP_LOG_WEB(ESP_LOG_ERROR, TAG, "OTA task create failed (heap %u, largest %u), retry next interval",
                    (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                    (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    }
}

size_t f_ota_stack_free_min(void)
{
    return ota_stack_free_min;
}

void f_ota_trigger_update(void)
{
    ota_run(false);
}

void f_ota_trigger_reinstall(void)
{
    ota_run(true);
}