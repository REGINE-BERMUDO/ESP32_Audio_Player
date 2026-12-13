#include "cloud_library.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define CLOUD_TREE_URL "https://api.github.com/repos/xavieryyyyyy/pocket-player-demo/git/trees/main"
#define CLOUD_RAW_BASE "https://raw.githubusercontent.com/xavieryyyyyy/pocket-player-demo/main/"
#define CLOUD_RESPONSE_BYTES (16 * 1024)
#define CLOUD_EXTRA_TRACKS (PLAYER_TRACK_LIMIT - PLAYER_NUMBERED_TRACKS)
#define CLOUD_NAME_BYTES 256

typedef char filename_t[CLOUD_NAME_BYTES];

static filename_t s_files[CLOUD_EXTRA_TRACKS];
static uint32_t s_tracks;
static bool s_have_catalog;
static atomic_bool s_refreshing;
static portMUX_TYPE s_catalog_lock = portMUX_INITIALIZER_UNLOCKED;

static bool filename_url(char url[CLOUD_URL_BYTES], const char *base, const char *name)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t used = strlen(base);
    memcpy(url, base, used);
    for (const unsigned char *byte = (const unsigned char *)name; *byte; ++byte) {
        if (used + 3 >= CLOUD_URL_BYTES) {
            return false;
        }
        if ((*byte >= '0' && *byte <= '9') || (*byte >= 'a' && *byte <= 'z') ||
            (*byte >= 'A' && *byte <= 'Z') || strchr("-._~", *byte)) {
            url[used++] = (char)*byte;
        } else {
            url[used++] = '%';
            url[used++] = hex[*byte >> 4];
            url[used++] = hex[*byte & 15];
        }
    }
    url[used] = '\0';
    return true;
}

static size_t known_track(const char *name)
{
    char url[CLOUD_URL_BYTES];
    if (!filename_url(url, CLOUD_PAGES_BASE, name)) {
        return SIZE_MAX;
    }
    for (size_t index = 0; index < player_playlist_count(); ++index) {
        const char *known = player_playlist_track(index)->url;
        if (known && strcmp(url, known) == 0) {
            return index;
        }
    }
    return SIZE_MAX;
}

static bool apply_catalog(const char *body)
{
    cJSON *root = cJSON_ParseWithOpts(body, NULL, true);
    cJSON *tree = cJSON_GetObjectItemCaseSensitive(root, "tree");
    const cJSON *truncated = cJSON_GetObjectItemCaseSensitive(root, "truncated");
    if (!cJSON_IsArray(tree) || !cJSON_IsFalse(truncated)) {
        cJSON_Delete(root);
        return false;
    }

    filename_t next[CLOUD_EXTRA_TRACKS] = {0};
    const char *unmapped[CLOUD_EXTRA_TRACKS] = {0};
    size_t unmapped_count = 0;
    uint32_t tracks = 0;
    const cJSON *entry;
    cJSON_ArrayForEach(entry, tree) {
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "path"));
        const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "type"));
        double bytes = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(entry, "size"));
        size_t length = name ? strlen(name) : 0;
        if (!type || strcmp(type, "blob") || !(bytes > 0) || length <= 4 ||
            length >= CLOUD_NAME_BYTES || strchr(name, '/') || strcasecmp(name + length - 4, ".mp3")) {
            continue;
        }
        size_t known = known_track(name);
        if (known != SIZE_MAX) {
            tracks |= UINT32_C(1) << known;
            continue;
        }
        size_t slot = 0;
        while (slot < CLOUD_EXTRA_TRACKS && strcmp(name, s_files[slot])) {
            ++slot;
        }
        if (slot < CLOUD_EXTRA_TRACKS) {
            strcpy(next[slot], name);
        } else if (unmapped_count < CLOUD_EXTRA_TRACKS) {
            unmapped[unmapped_count++] = name;
        }
    }
    size_t pending = 0;
    for (size_t slot = 0; slot < CLOUD_EXTRA_TRACKS; ++slot) {
        if (!next[slot][0] && pending < unmapped_count) {
            strcpy(next[slot], unmapped[pending++]);
        }
        if (next[slot][0]) {
            tracks |= UINT32_C(1) << (slot + PLAYER_NUMBERED_TRACKS);
        }
    }
    portENTER_CRITICAL(&s_catalog_lock);
    memcpy(s_files, next, sizeof(next));
    s_tracks = tracks;
    s_have_catalog = true;
    portEXIT_CRITICAL(&s_catalog_lock);
    cJSON_Delete(root);
    return true;
}

uint32_t cloud_library_scan(void)
{
    portENTER_CRITICAL(&s_catalog_lock);
    bool have_catalog = s_have_catalog;
    uint32_t tracks = s_tracks;
    portEXIT_CRITICAL(&s_catalog_lock);
    if (have_catalog) {
        return tracks;
    }
    for (size_t index = 0; index < player_playlist_count(); ++index) {
        if (player_playlist_track(index)->url) {
            tracks |= UINT32_C(1) << index;
        }
    }
    return tracks;
}

static void refresh_task(void *arg)
{
    (void)arg;
    char *body = malloc(CLOUD_RESPONSE_BYTES);
    const esp_http_client_config_t config = {
        .url = CLOUD_TREE_URL,
        .user_agent = "PocketPlayer/1.0",
        .timeout_ms = 2200,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t http = body ? esp_http_client_init(&config) : NULL;
    bool applied = false;
    if (http && esp_http_client_open(http, 0) == ESP_OK) {
        esp_http_client_fetch_headers(http);
        if (esp_http_client_get_status_code(http) == 200) {
            int size = esp_http_client_read_response(http, body, CLOUD_RESPONSE_BYTES - 1);
            if (size > 0 && esp_http_client_is_complete_data_received(http)) {
                body[size] = '\0';
                applied = apply_catalog(body);
            }
        }
    }
    if (http) {
        esp_http_client_cleanup(http);
    }
    free(body);
    uint32_t tracks = cloud_library_scan();
    if (applied) {
        ESP_LOGI("CloudLibrary", "%u track(s) in GitHub catalog", (unsigned)__builtin_popcount(tracks));
    } else {
        ESP_LOGW("CloudLibrary", "Catalog unavailable, retaining current tracks");
    }
    s_refreshing = false;
    vTaskDelete(NULL);
}

bool cloud_library_request_refresh(void)
{
    if (atomic_exchange(&s_refreshing, true)) {
        return true;
    }
    if (xTaskCreate(refresh_task, "cloud_catalog", 8192, NULL, 1, NULL) != pdPASS) {
        s_refreshing = false;
        return false;
    }
    return true;
}

void cloud_library_copy_title(size_t index, char *title, size_t size)
{
    if (index < PLAYER_NUMBERED_TRACKS || index >= PLAYER_TRACK_LIMIT || !size) {
        return;
    }
    portENTER_CRITICAL(&s_catalog_lock);
    const char *name = s_files[index - PLAYER_NUMBERED_TRACKS];
    size_t length = strlen(name);
    size_t count = length > 4 ? length - 4 : 0;
    count = count < size ? count : size - 1;
    while (((unsigned char)name[count] & 0xc0u) == 0x80u) {
        --count;
    }
    memcpy(title, name, count);
    portEXIT_CRITICAL(&s_catalog_lock);
    title[count] = '\0';
}

bool cloud_library_copy_url(size_t index, char url[CLOUD_URL_BYTES])
{
    if (index < PLAYER_NUMBERED_TRACKS || index >= PLAYER_TRACK_LIMIT) {
        return false;
    }
    char name[CLOUD_NAME_BYTES];
    portENTER_CRITICAL(&s_catalog_lock);
    memcpy(name, s_files[index - PLAYER_NUMBERED_TRACKS], sizeof(name));
    portEXIT_CRITICAL(&s_catalog_lock);
    return *name && filename_url(url, CLOUD_RAW_BASE, name);
}
