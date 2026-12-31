/*
 * Legal Notice
 * This software is for educational and personal backup purposes only.
 * Ensure you comply with local laws and only use it with tags and data you own.
 */

#include <furi.h>
#include <furi_hal.h>

#include <gui/gui.h>
#include <gui/elements.h>
#include <input/input.h>
#include <storage/storage.h>

#include <nfc/nfc.h>
#include <nfc/nfc_device.h>
#include <nfc/nfc_listener.h>

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define TAG "NfcRoller"

#define NFC_ROLLER_ROOT_DIR     STORAGE_EXT_PATH_PREFIX
#define NFC_ROLLER_DEFAULT_DIR  EXT_PATH("nfc")
#define NFC_ROLLER_EXT          ".nfc"
#define NFC_ROLLER_NAME_MAX_LEN 256

#define NFC_ROLLER_DELAY_MIN_MS     500U
#define NFC_ROLLER_DELAY_MAX_MS     5000U
#define NFC_ROLLER_DELAY_STEP_MS    500U
#define NFC_ROLLER_DELAY_DEFAULT_MS 3000U

#define NFC_ROLLER_GAP_MIN_MS     0U
#define NFC_ROLLER_GAP_MAX_MS     2000U
#define NFC_ROLLER_GAP_STEP_MS    200U
#define NFC_ROLLER_GAP_DEFAULT_MS 200U

#define NFC_ROLLER_LIST_VISIBLE_ROWS  4U
#define NFC_ROLLER_SELECT_ACTION_ROWS 4U /* Row 0: Dir, Row 1: Gap, Row 2: Select All, Row 3: Select None */

typedef enum {
    AppViewMain,
    AppViewSelect,
    AppViewFolder,
} AppView;

typedef enum {
    AppEventTypeInput,
    AppEventTypeTick,
} AppEventType;

typedef struct {
    AppEventType type;
    InputEvent input;
} AppEvent;

typedef struct {
    FuriString* name;
    bool selected;
} NfcRollerFile;

typedef struct {
    Gui* gui;
    ViewPort* view_port;
    FuriMessageQueue* event_queue;
    FuriMutex* mutex;
    FuriTimer* timer;

    Nfc* nfc;
    NfcDevice* nfc_device;
    NfcListener* listener;

    FuriString* current_dir;
    NfcRollerFile* files;
    size_t file_count;
    size_t file_capacity;

    /* Index within currently selected files (0 .. selected_count - 1) */
    size_t selected_pos;

    /* Selection view state */
    AppView view;
    size_t select_cursor;
    size_t select_scroll;

    /* Folder browser state */
    FuriString* browse_dir;
    FuriString** subdirs;
    size_t subdir_count;
    size_t subdir_capacity;
    size_t folder_cursor;
    size_t folder_scroll;

    uint32_t delay_ms;
    uint32_t gap_ms;
    bool is_rolling;
    bool is_in_gap;
    bool load_error;
} NfcRollerApp;

static bool nfc_roller_has_nfc_extension(const char* name) {
    if(!name) return false;
    size_t len = strlen(name);
    size_t ext_len = strlen(NFC_ROLLER_EXT);
    if(len <= ext_len) return false;

    const char* ext = name + (len - ext_len);
    for(size_t i = 0; i < ext_len; i++) {
        if(tolower((unsigned char)ext[i]) != tolower((unsigned char)NFC_ROLLER_EXT[i])) {
            return false;
        }
    }
    return true;
}

static void nfc_roller_sort_files(NfcRollerApp* app) {
    for(size_t i = 1; i < app->file_count; i++) {
        NfcRollerFile key = app->files[i];
        size_t j = i;
        while(j > 0 && strcmp(furi_string_get_cstr(app->files[j - 1].name), furi_string_get_cstr(key.name)) > 0) {
            app->files[j] = app->files[j - 1];
            j--;
        }
        app->files[j] = key;
    }
}

static void nfc_roller_sort_subdirs(NfcRollerApp* app) {
    for(size_t i = 1; i < app->subdir_count; i++) {
        FuriString* key = app->subdirs[i];
        size_t j = i;
        while(j > 0 && strcmp(furi_string_get_cstr(app->subdirs[j - 1]), furi_string_get_cstr(key)) > 0) {
            app->subdirs[j] = app->subdirs[j - 1];
            j--;
        }
        app->subdirs[j] = key;
    }
}

static void nfc_roller_free_files(NfcRollerApp* app) {
    if(app->files) {
        for(size_t i = 0; i < app->file_count; i++) {
            if(app->files[i].name) {
                furi_string_free(app->files[i].name);
            }
        }
        free(app->files);
        app->files = NULL;
    }
    app->file_count = 0;
    app->file_capacity = 0;
    app->selected_pos = 0;
    app->select_cursor = 0;
    app->select_scroll = 0;
}

static void nfc_roller_free_subdirs(NfcRollerApp* app) {
    if(app->subdirs) {
        for(size_t i = 0; i < app->subdir_count; i++) {
            if(app->subdirs[i]) {
                furi_string_free(app->subdirs[i]);
            }
        }
        free(app->subdirs);
        app->subdirs = NULL;
    }
    app->subdir_count = 0;
    app->subdir_capacity = 0;
    app->folder_cursor = 0;
    app->folder_scroll = 0;
}

static bool nfc_roller_append_file(NfcRollerApp* app, const char* name) {
    if(app->file_count >= app->file_capacity) {
        size_t new_capacity = (app->file_capacity == 0) ? 16 : (app->file_capacity * 2);
        NfcRollerFile* new_files = realloc(app->files, new_capacity * sizeof(NfcRollerFile));
        if(!new_files) {
            FURI_LOG_E(TAG, "Failed to grow file list");
            return false;
        }
        app->files = new_files;
        app->file_capacity = new_capacity;
    }

    FuriString* entry = furi_string_alloc_set_str(name);
    if(!entry) {
        return false;
    }

    app->files[app->file_count].name = entry;
    app->files[app->file_count].selected = true; /* All keys selected by default */
    app->file_count++;
    return true;
}

static bool nfc_roller_append_subdir(NfcRollerApp* app, const char* name) {
    if(app->subdir_count >= app->subdir_capacity) {
        size_t new_capacity = (app->subdir_capacity == 0) ? 16 : (app->subdir_capacity * 2);
        FuriString** new_dirs = realloc(app->subdirs, new_capacity * sizeof(FuriString*));
        if(!new_dirs) {
            FURI_LOG_E(TAG, "Failed to grow subdir list");
            return false;
        }
        app->subdirs = new_dirs;
        app->subdir_capacity = new_capacity;
    }

    FuriString* entry = furi_string_alloc_set_str(name);
    if(!entry) {
        return false;
    }

    app->subdirs[app->subdir_count++] = entry;
    return true;
}

static size_t nfc_roller_selected_count(const NfcRollerApp* app) {
    size_t count = 0;
    for(size_t i = 0; i < app->file_count; i++) {
        if(app->files[i].selected) {
            count++;
        }
    }
    return count;
}

static bool nfc_roller_get_selected_file_index(
    const NfcRollerApp* app,
    size_t selected_pos,
    size_t* out_index) {
    size_t seen = 0;
    for(size_t i = 0; i < app->file_count; i++) {
        if(app->files[i].selected) {
            if(seen == selected_pos) {
                *out_index = i;
                return true;
            }
            seen++;
        }
    }
    return false;
}

static void nfc_roller_scan_files(NfcRollerApp* app) {
    nfc_roller_free_files(app);

    const char* dir_path = furi_string_get_cstr(app->current_dir);
    Storage* storage = furi_record_open(RECORD_STORAGE);
    File* dir = storage_file_alloc(storage);

    if(storage_dir_open(dir, dir_path)) {
        FileInfo fileinfo;
        char* name_buf = malloc(NFC_ROLLER_NAME_MAX_LEN);
        if(name_buf) {
            while(storage_dir_read(dir, &fileinfo, name_buf, NFC_ROLLER_NAME_MAX_LEN)) {
                /* Skip subdirectories (e.g. assets) */
                if(file_info_is_dir(&fileinfo)) {
                    continue;
                }
                /* Skip hidden files starting with '.' */
                if(name_buf[0] == '.') {
                    continue;
                }
                /* Include only .nfc files */
                if(!nfc_roller_has_nfc_extension(name_buf)) {
                    continue;
                }
                if(!nfc_roller_append_file(app, name_buf)) {
                    break;
                }
            }
            free(name_buf);
        }
    } else {
        FURI_LOG_W(TAG, "Failed to open directory: %s", dir_path);
    }

    /* storage_dir_close must always be called even if open failed */
    storage_dir_close(dir);
    storage_file_free(dir);
    furi_record_close(RECORD_STORAGE);

    if(app->file_count > 1) {
        nfc_roller_sort_files(app);
    }

    FURI_LOG_I(TAG, "Found %zu .nfc files in %s", app->file_count, dir_path);
}

static void nfc_roller_scan_subdirs(NfcRollerApp* app) {
    nfc_roller_free_subdirs(app);

    const char* dir_path = furi_string_get_cstr(app->browse_dir);
    Storage* storage = furi_record_open(RECORD_STORAGE);
    File* dir = storage_file_alloc(storage);

    if(storage_dir_open(dir, dir_path)) {
        FileInfo fileinfo;
        char* name_buf = malloc(NFC_ROLLER_NAME_MAX_LEN);
        if(name_buf) {
            while(storage_dir_read(dir, &fileinfo, name_buf, NFC_ROLLER_NAME_MAX_LEN)) {
                if(!file_info_is_dir(&fileinfo)) {
                    continue;
                }
                if(name_buf[0] == '.') {
                    continue;
                }
                if(!nfc_roller_append_subdir(app, name_buf)) {
                    break;
                }
            }
            free(name_buf);
        }
    } else {
        FURI_LOG_W(TAG, "Failed to open folder for browsing: %s", dir_path);
    }

    storage_dir_close(dir);
    storage_file_free(dir);
    furi_record_close(RECORD_STORAGE);

    if(app->subdir_count > 1) {
        nfc_roller_sort_subdirs(app);
    }
}

static bool nfc_roller_can_go_up(const FuriString* path) {
    return furi_string_cmp_str(path, NFC_ROLLER_ROOT_DIR) != 0;
}

static void nfc_roller_go_up_dir(FuriString* path) {
    if(!nfc_roller_can_go_up(path)) {
        return;
    }
    size_t slash = furi_string_search_rchar(path, '/');
    if(slash != FURI_STRING_FAILURE && slash >= strlen(NFC_ROLLER_ROOT_DIR)) {
        furi_string_left(path, slash);
    } else {
        furi_string_set_str(path, NFC_ROLLER_ROOT_DIR);
    }
}

static NfcCommand nfc_roller_listener_callback(NfcGenericEvent event, void* context) {
    UNUSED(event);
    UNUSED(context);
    return NfcCommandContinue;
}

static void nfc_roller_stop_emulation(NfcRollerApp* app) {
    if(app->listener) {
        nfc_listener_stop(app->listener);
        nfc_listener_free(app->listener);
        app->listener = NULL;
    }
    if(app->nfc_device) {
        nfc_device_free(app->nfc_device);
        app->nfc_device = NULL;
    }
}

static bool nfc_roller_is_listener_supported(NfcProtocol protocol) {
    switch(protocol) {
    case NfcProtocolIso14443_3a:
    case NfcProtocolIso14443_4a:
    case NfcProtocolMfUltralight:
    case NfcProtocolMfClassic:
    case NfcProtocolFelica:
        return true;
    default:
        return false;
    }
}

static NfcProtocol nfc_roller_resolve_emulation_protocol(NfcProtocol protocol) {
    while(protocol != NfcProtocolInvalid && protocol < NfcProtocolNum) {
        if(nfc_roller_is_listener_supported(protocol)) {
            return protocol;
        }
        protocol = nfc_protocol_get_parent(protocol);
    }
    return NfcProtocolInvalid;
}

static bool nfc_roller_emulate_current(NfcRollerApp* app) {
    nfc_roller_stop_emulation(app);

    size_t file_index = 0;
    size_t sel_count = nfc_roller_selected_count(app);
    if(sel_count == 0 || !nfc_roller_get_selected_file_index(app, app->selected_pos, &file_index)) {
        return false;
    }

    const char* dir_path = furi_string_get_cstr(app->current_dir);
    const char* filename = furi_string_get_cstr(app->files[file_index].name);
    FuriString* full_path = furi_string_alloc_printf("%s/%s", dir_path, filename);

    app->nfc_device = nfc_device_alloc();
    bool loaded = nfc_device_load(app->nfc_device, furi_string_get_cstr(full_path));
    furi_string_free(full_path);

    if(!loaded) {
        FURI_LOG_W(TAG, "Failed to load %s", filename);
        nfc_device_free(app->nfc_device);
        app->nfc_device = NULL;
        return false;
    }

    NfcProtocol raw_protocol = nfc_device_get_protocol(app->nfc_device);
    NfcProtocol emu_protocol = nfc_roller_resolve_emulation_protocol(raw_protocol);
    if(emu_protocol == NfcProtocolInvalid) {
        FURI_LOG_W(TAG, "Emulation not supported for protocol %d in %s", (int)raw_protocol, filename);
        nfc_device_free(app->nfc_device);
        app->nfc_device = NULL;
        return false;
    }

    const NfcDeviceData* data = nfc_device_get_data(app->nfc_device, emu_protocol);
    if(!data) {
        FURI_LOG_W(TAG, "Missing protocol data in %s", filename);
        nfc_device_free(app->nfc_device);
        app->nfc_device = NULL;
        return false;
    }

    app->listener = nfc_listener_alloc(app->nfc, emu_protocol, data);
    if(!app->listener) {
        FURI_LOG_W(TAG, "Failed to allocate listener for %s", filename);
        nfc_device_free(app->nfc_device);
        app->nfc_device = NULL;
        return false;
    }

    nfc_listener_start(app->listener, nfc_roller_listener_callback, app);
    if(emu_protocol != raw_protocol) {
        FURI_LOG_I(
            TAG,
            "Emulating [%zu/%zu] %s via parent protocol %d",
            app->selected_pos + 1,
            sel_count,
            filename,
            (int)emu_protocol);
    } else {
        FURI_LOG_I(TAG, "Emulating [%zu/%zu] %s", app->selected_pos + 1, sel_count, filename);
    }
    return true;
}

static bool nfc_roller_emulate_from_current(NfcRollerApp* app) {
    size_t sel_count = nfc_roller_selected_count(app);
    if(sel_count == 0) {
        return false;
    }

    /* Try current key; if unsupported or unreadable, automatically skip to next valid key */
    for(size_t attempt = 0; attempt < sel_count; attempt++) {
        if(nfc_roller_emulate_current(app)) {
            return true;
        }
        if(sel_count == 1) {
            break;
        }
        furi_mutex_acquire(app->mutex, FuriWaitForever);
        app->selected_pos = (app->selected_pos + 1) % sel_count;
        furi_mutex_release(app->mutex);
    }

    return false;
}

static void nfc_roller_start_rolling(NfcRollerApp* app) {
    size_t sel_count = nfc_roller_selected_count(app);
    if(sel_count == 0) {
        return;
    }

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    if(app->selected_pos >= sel_count) {
        app->selected_pos = 0;
    }
    uint32_t delay_ms = app->delay_ms;
    furi_mutex_release(app->mutex);

    bool ok = nfc_roller_emulate_from_current(app);

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    app->is_rolling = true;
    app->is_in_gap = false;
    app->load_error = !ok;
    furi_mutex_release(app->mutex);

    furi_timer_start(app->timer, furi_ms_to_ticks(delay_ms));
}

static void nfc_roller_stop_rolling(NfcRollerApp* app) {
    furi_timer_stop(app->timer);
    nfc_roller_stop_emulation(app);

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    app->is_rolling = false;
    app->is_in_gap = false;
    app->load_error = false;
    furi_mutex_release(app->mutex);
}

static void nfc_roller_timer_callback(void* context) {
    NfcRollerApp* app = context;
    AppEvent event = {.type = AppEventTypeTick};
    /* Do not block inside timer service thread */
    furi_message_queue_put(app->event_queue, &event, 0);
}

static void nfc_roller_input_callback(InputEvent* input_event, void* context) {
    NfcRollerApp* app = context;
    AppEvent event = {
        .type = AppEventTypeInput,
        .input = *input_event,
    };
    furi_message_queue_put(app->event_queue, &event, FuriWaitForever);
}

static void nfc_roller_draw_main(Canvas* canvas, NfcRollerApp* app) {
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    size_t file_count = app->file_count;
    size_t sel_count = nfc_roller_selected_count(app);
    size_t selected_pos = app->selected_pos;
    uint32_t delay_ms = app->delay_ms;
    uint32_t gap_ms = app->gap_ms;
    bool is_rolling = app->is_rolling;
    bool is_in_gap = app->is_in_gap;
    bool load_error = app->load_error;

    FuriString* display_name = furi_string_alloc();
    size_t file_index = 0;
    if(file_count == 0) {
        furi_string_set_str(display_name, "No .nfc files");
    } else if(sel_count == 0) {
        furi_string_set_str(display_name, "No keys selected");
    } else if(nfc_roller_get_selected_file_index(app, selected_pos, &file_index)) {
        furi_string_set(display_name, app->files[file_index].name);
    }

    furi_mutex_release(app->mutex);

    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);

    /* Header bar: App title and Rolling / Stopped status */
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 2, 10, "NFC Roller");

    canvas_set_font(canvas, FontSecondary);
    if(is_rolling) {
        canvas_draw_rbox(canvas, 84, 1, 42, 11, 2);
        canvas_set_color(canvas, ColorWhite);
        canvas_draw_str_aligned(
            canvas, 105, 6, AlignCenter, AlignCenter, is_in_gap ? "Gap" : "Rolling");
        canvas_set_color(canvas, ColorBlack);
    } else {
        canvas_draw_rframe(canvas, 84, 1, 42, 11, 2);
        canvas_draw_str_aligned(canvas, 105, 6, AlignCenter, AlignCenter, "Stopped");
    }

    canvas_draw_line(canvas, 0, 13, 127, 13);

    /* Active filename */
    canvas_set_font(canvas, FontPrimary);
    elements_string_fit_width(canvas, display_name, 124);
    canvas_draw_str_aligned(
        canvas, 64, 22, AlignCenter, AlignCenter, furi_string_get_cstr(display_name));

    furi_string_free(display_name);

    /* Index (e.g. 1/10), Delay and Gap in seconds */
    canvas_set_font(canvas, FontSecondary);
    char info_buf[32];

    if(sel_count > 0) {
        snprintf(info_buf, sizeof(info_buf), "%zu/%zu", selected_pos + 1, sel_count);
    } else {
        snprintf(info_buf, sizeof(info_buf), "0/0");
    }
    canvas_draw_str(canvas, 4, 36, info_buf);

    uint32_t delay_sec = delay_ms / 1000U;
    uint32_t delay_tenths = (delay_ms % 1000U) / 100U;
    snprintf(
        info_buf,
        sizeof(info_buf),
        "Delay: %lu.%lu s",
        (unsigned long)delay_sec,
        (unsigned long)delay_tenths);
    canvas_draw_str_aligned(canvas, 124, 36, AlignRight, AlignBottom, info_buf);

    uint32_t gap_sec = gap_ms / 1000U;
    uint32_t gap_tenths = (gap_ms % 1000U) / 100U;
    snprintf(
        info_buf,
        sizeof(info_buf),
        "Gap: %lu.%lu s",
        (unsigned long)gap_sec,
        (unsigned long)gap_tenths);
    canvas_draw_str(canvas, 4, 46, info_buf);

    if(load_error) {
        canvas_draw_str_aligned(canvas, 124, 46, AlignRight, AlignBottom, "Unsupported");
    }

    /* Bottom controls */
    if(sel_count > 0) {
        elements_button_center(canvas, is_rolling ? "Stop" : "Start");
    }
    elements_button_right(canvas, "Keys");
}

static void nfc_roller_draw_select(Canvas* canvas, NfcRollerApp* app) {
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    size_t file_count = app->file_count;
    size_t sel_count = nfc_roller_selected_count(app);
    size_t total_rows = file_count + NFC_ROLLER_SELECT_ACTION_ROWS;
    size_t cursor = app->select_cursor;
    size_t scroll = app->select_scroll;

    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);

    /* Header bar */
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 2, 10, "Select Keys");

    canvas_set_font(canvas, FontSecondary);
    char count_buf[24];
    snprintf(count_buf, sizeof(count_buf), "%zu/%zu", sel_count, file_count);
    canvas_draw_str_aligned(canvas, 125, 10, AlignRight, AlignBottom, count_buf);
    canvas_draw_line(canvas, 0, 12, 127, 12);

    /* List rows */
    FuriString* row_text = furi_string_alloc();
    for(size_t i = 0; i < NFC_ROLLER_LIST_VISIBLE_ROWS; i++) {
        size_t row = scroll + i;
        if(row >= total_rows) {
            break;
        }

        int32_t y = 14 + (int32_t)(i * 12);
        bool highlighted = (row == cursor);

        if(highlighted) {
            canvas_set_color(canvas, ColorBlack);
            canvas_draw_box(canvas, 0, y, 123, 12);
            canvas_set_color(canvas, ColorWhite);
        } else {
            canvas_set_color(canvas, ColorBlack);
        }

        if(row == 0) {
            furi_string_printf(row_text, "Dir: %s", furi_string_get_cstr(app->current_dir));
            elements_string_fit_width(canvas, row_text, 118);
            canvas_draw_str(canvas, 3, y + 9, furi_string_get_cstr(row_text));
        } else if(row == 1) {
            uint32_t gap_sec = app->gap_ms / 1000U;
            uint32_t gap_tenths = (app->gap_ms % 1000U) / 100U;
            furi_string_printf(
                row_text,
                "Gap: < %lu.%lu s >",
                (unsigned long)gap_sec,
                (unsigned long)gap_tenths);
            canvas_draw_str(canvas, 4, y + 9, furi_string_get_cstr(row_text));
        } else if(row == 2) {
            canvas_draw_str(canvas, 4, y + 9, "Select All");
        } else if(row == 3) {
            canvas_draw_str(canvas, 4, y + 9, "Select None");
        } else {
            size_t file_idx = row - NFC_ROLLER_SELECT_ACTION_ROWS;
            const char* mark = app->files[file_idx].selected ? "[x] " : "[ ] ";
            furi_string_set_str(row_text, mark);
            furi_string_cat(row_text, app->files[file_idx].name);
            elements_string_fit_width(canvas, row_text, 118);
            canvas_draw_str(canvas, 3, y + 9, furi_string_get_cstr(row_text));
        }
    }
    furi_string_free(row_text);

    canvas_set_color(canvas, ColorBlack);
    if(total_rows > NFC_ROLLER_LIST_VISIBLE_ROWS) {
        elements_scrollbar_pos(canvas, 125, 14, 49, cursor, total_rows);
    }

    furi_mutex_release(app->mutex);
}

static void nfc_roller_draw_folder(Canvas* canvas, NfcRollerApp* app) {
    furi_mutex_acquire(app->mutex, FuriWaitForever);

    bool can_up = nfc_roller_can_go_up(app->browse_dir);
    size_t action_rows = can_up ? 2 : 1; /* Row 0: [Use this folder], optional Row 1: .. */
    size_t total_rows = action_rows + app->subdir_count;
    size_t cursor = app->folder_cursor;
    size_t scroll = app->folder_scroll;

    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);

    /* Header bar: current browsed path */
    canvas_set_font(canvas, FontPrimary);
    FuriString* header = furi_string_alloc_set(app->browse_dir);
    elements_string_fit_width(canvas, header, 124);
    canvas_draw_str(canvas, 2, 10, furi_string_get_cstr(header));
    furi_string_free(header);

    canvas_draw_line(canvas, 0, 12, 127, 12);

    canvas_set_font(canvas, FontSecondary);
    FuriString* row_text = furi_string_alloc();

    for(size_t i = 0; i < NFC_ROLLER_LIST_VISIBLE_ROWS; i++) {
        size_t row = scroll + i;
        if(row >= total_rows) {
            break;
        }

        int32_t y = 14 + (int32_t)(i * 12);
        bool highlighted = (row == cursor);

        if(highlighted) {
            canvas_set_color(canvas, ColorBlack);
            canvas_draw_box(canvas, 0, y, 123, 12);
            canvas_set_color(canvas, ColorWhite);
        } else {
            canvas_set_color(canvas, ColorBlack);
        }

        if(row == 0) {
            canvas_draw_str(canvas, 4, y + 9, "[Use this folder]");
        } else if(can_up && row == 1) {
            canvas_draw_str(canvas, 4, y + 9, ".. (Up)");
        } else {
            size_t dir_idx = row - action_rows;
            furi_string_printf(row_text, "%s/", furi_string_get_cstr(app->subdirs[dir_idx]));
            elements_string_fit_width(canvas, row_text, 118);
            canvas_draw_str(canvas, 4, y + 9, furi_string_get_cstr(row_text));
        }
    }
    furi_string_free(row_text);

    canvas_set_color(canvas, ColorBlack);
    if(total_rows > NFC_ROLLER_LIST_VISIBLE_ROWS) {
        elements_scrollbar_pos(canvas, 125, 14, 49, cursor, total_rows);
    }

    furi_mutex_release(app->mutex);
}

static void nfc_roller_draw_callback(Canvas* canvas, void* context) {
    NfcRollerApp* app = context;

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    AppView current_view = app->view;
    furi_mutex_release(app->mutex);

    if(current_view == AppViewFolder) {
        nfc_roller_draw_folder(canvas, app);
    } else if(current_view == AppViewSelect) {
        nfc_roller_draw_select(canvas, app);
    } else {
        nfc_roller_draw_main(canvas, app);
    }
}

static void nfc_roller_update_scroll(size_t cursor, size_t* scroll) {
    if(cursor < *scroll) {
        *scroll = cursor;
    } else if(cursor >= *scroll + NFC_ROLLER_LIST_VISIBLE_ROWS) {
        *scroll = cursor - NFC_ROLLER_LIST_VISIBLE_ROWS + 1;
    }
}

static void nfc_roller_handle_select_input(NfcRollerApp* app, InputKey key, InputType type) {
    bool open_folder_browser = false;

    furi_mutex_acquire(app->mutex, FuriWaitForever);

    size_t total_rows = app->file_count + NFC_ROLLER_SELECT_ACTION_ROWS;

    if(key == InputKeyBack && type == InputTypeShort) {
        app->view = AppViewMain;
        size_t sel_count = nfc_roller_selected_count(app);
        if(sel_count == 0 || app->selected_pos >= sel_count) {
            app->selected_pos = 0;
        }
        app->load_error = false;
    } else if(key == InputKeyLeft && (type == InputTypeShort || type == InputTypeRepeat)) {
        if(app->select_cursor == 1) {
            if(app->gap_ms >= NFC_ROLLER_GAP_MIN_MS + NFC_ROLLER_GAP_STEP_MS) {
                app->gap_ms -= NFC_ROLLER_GAP_STEP_MS;
            } else {
                app->gap_ms = NFC_ROLLER_GAP_MIN_MS;
            }
        } else if(type == InputTypeShort) {
            app->view = AppViewMain;
            size_t sel_count = nfc_roller_selected_count(app);
            if(sel_count == 0 || app->selected_pos >= sel_count) {
                app->selected_pos = 0;
            }
            app->load_error = false;
        }
    } else if(key == InputKeyRight && (type == InputTypeShort || type == InputTypeRepeat)) {
        if(app->select_cursor == 1) {
            if(app->gap_ms + NFC_ROLLER_GAP_STEP_MS <= NFC_ROLLER_GAP_MAX_MS) {
                app->gap_ms += NFC_ROLLER_GAP_STEP_MS;
            } else {
                app->gap_ms = NFC_ROLLER_GAP_MAX_MS;
            }
        }
    } else if(key == InputKeyUp && (type == InputTypeShort || type == InputTypeRepeat)) {
        if(total_rows > 0) {
            app->select_cursor = (app->select_cursor == 0) ? (total_rows - 1) : (app->select_cursor - 1);
            nfc_roller_update_scroll(app->select_cursor, &app->select_scroll);
        }
    } else if(key == InputKeyDown && (type == InputTypeShort || type == InputTypeRepeat)) {
        if(total_rows > 0) {
            app->select_cursor = (app->select_cursor + 1) % total_rows;
            nfc_roller_update_scroll(app->select_cursor, &app->select_scroll);
        }
    } else if(key == InputKeyOk && type == InputTypeShort) {
        if(app->select_cursor == 0) {
            /* Open folder browser starting from current_dir */
            furi_string_set(app->browse_dir, app->current_dir);
            open_folder_browser = true;
        } else if(app->select_cursor == 1) {
            /* Cycle inter-card emulation gap */
            if(app->gap_ms + NFC_ROLLER_GAP_STEP_MS <= NFC_ROLLER_GAP_MAX_MS) {
                app->gap_ms += NFC_ROLLER_GAP_STEP_MS;
            } else {
                app->gap_ms = NFC_ROLLER_GAP_MIN_MS;
            }
        } else if(app->select_cursor == 2) {
            /* Select All */
            for(size_t i = 0; i < app->file_count; i++) {
                app->files[i].selected = true;
            }
        } else if(app->select_cursor == 3) {
            /* Select None */
            for(size_t i = 0; i < app->file_count; i++) {
                app->files[i].selected = false;
            }
        } else {
            size_t file_idx = app->select_cursor - NFC_ROLLER_SELECT_ACTION_ROWS;
            if(file_idx < app->file_count) {
                app->files[file_idx].selected = !app->files[file_idx].selected;
            }
        }
    }

    furi_mutex_release(app->mutex);

    if(open_folder_browser) {
        nfc_roller_scan_subdirs(app);
        furi_mutex_acquire(app->mutex, FuriWaitForever);
        app->view = AppViewFolder;
        furi_mutex_release(app->mutex);
    }
}

static void nfc_roller_handle_folder_input(NfcRollerApp* app, InputKey key, InputType type) {
    bool rescan_subdirs = false;
    bool apply_folder = false;

    furi_mutex_acquire(app->mutex, FuriWaitForever);

    bool can_up = nfc_roller_can_go_up(app->browse_dir);
    size_t action_rows = can_up ? 2 : 1;
    size_t total_rows = action_rows + app->subdir_count;

    if(key == InputKeyBack && type == InputTypeShort) {
        app->view = AppViewSelect;
    } else if(key == InputKeyLeft && type == InputTypeShort) {
        if(can_up) {
            nfc_roller_go_up_dir(app->browse_dir);
            rescan_subdirs = true;
        } else {
            app->view = AppViewSelect;
        }
    } else if(key == InputKeyUp && (type == InputTypeShort || type == InputTypeRepeat)) {
        if(total_rows > 0) {
            app->folder_cursor = (app->folder_cursor == 0) ? (total_rows - 1) : (app->folder_cursor - 1);
            nfc_roller_update_scroll(app->folder_cursor, &app->folder_scroll);
        }
    } else if(key == InputKeyDown && (type == InputTypeShort || type == InputTypeRepeat)) {
        if(total_rows > 0) {
            app->folder_cursor = (app->folder_cursor + 1) % total_rows;
            nfc_roller_update_scroll(app->folder_cursor, &app->folder_scroll);
        }
    } else if(key == InputKeyOk && type == InputTypeShort) {
        if(app->folder_cursor == 0) {
            /* Use this folder */
            furi_string_set(app->current_dir, app->browse_dir);
            apply_folder = true;
        } else if(can_up && app->folder_cursor == 1) {
            nfc_roller_go_up_dir(app->browse_dir);
            rescan_subdirs = true;
        } else {
            size_t dir_idx = app->folder_cursor - action_rows;
            if(dir_idx < app->subdir_count) {
                furi_string_cat_printf(
                    app->browse_dir, "/%s", furi_string_get_cstr(app->subdirs[dir_idx]));
                rescan_subdirs = true;
            }
        }
    }

    furi_mutex_release(app->mutex);

    if(rescan_subdirs) {
        nfc_roller_scan_subdirs(app);
    } else if(apply_folder) {
        nfc_roller_scan_files(app);
        furi_mutex_acquire(app->mutex, FuriWaitForever);
        app->view = AppViewSelect;
        app->load_error = false;
        furi_mutex_release(app->mutex);
    }
}

static NfcRollerApp* nfc_roller_app_alloc(void) {
    NfcRollerApp* app = calloc(1, sizeof(NfcRollerApp));
    furi_check(app != NULL);

    app->view = AppViewMain;
    app->delay_ms = NFC_ROLLER_DELAY_DEFAULT_MS;
    app->gap_ms = NFC_ROLLER_GAP_DEFAULT_MS;
    app->current_dir = furi_string_alloc_set_str(NFC_ROLLER_DEFAULT_DIR);
    app->browse_dir = furi_string_alloc_set_str(NFC_ROLLER_DEFAULT_DIR);
    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->event_queue = furi_message_queue_alloc(16, sizeof(AppEvent));
    app->timer = furi_timer_alloc(nfc_roller_timer_callback, FuriTimerTypeOnce, app);
    app->nfc = nfc_alloc();

    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, nfc_roller_draw_callback, app);
    view_port_input_callback_set(app->view_port, nfc_roller_input_callback, app);

    app->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);

    return app;
}

static void nfc_roller_app_free(NfcRollerApp* app) {
    furi_check(app != NULL);

    /* Stop timer and active NFC emulation before freeing resources */
    furi_timer_stop(app->timer);
    nfc_roller_stop_emulation(app);

    gui_remove_view_port(app->gui, app->view_port);
    furi_record_close(RECORD_GUI);
    view_port_free(app->view_port);

    furi_timer_free(app->timer);
    nfc_free(app->nfc);
    furi_message_queue_free(app->event_queue);
    furi_mutex_free(app->mutex);

    nfc_roller_free_files(app);
    nfc_roller_free_subdirs(app);
    furi_string_free(app->current_dir);
    furi_string_free(app->browse_dir);
    free(app);
}

int32_t nfc_roller_app(void* p) {
    UNUSED(p);

    NfcRollerApp* app = nfc_roller_app_alloc();
    nfc_roller_scan_files(app);
    view_port_update(app->view_port);

    AppEvent event;
    bool running = true;

    while(running) {
        if(furi_message_queue_get(app->event_queue, &event, FuriWaitForever) != FuriStatusOk) {
            continue;
        }

        if(event.type == AppEventTypeTick) {
            furi_mutex_acquire(app->mutex, FuriWaitForever);
            size_t sel_count = nfc_roller_selected_count(app);
            bool still_rolling = app->is_rolling && (sel_count > 0);
            bool was_in_gap = app->is_in_gap;
            uint32_t delay_ms = app->delay_ms;
            uint32_t gap_ms = app->gap_ms;
            furi_mutex_release(app->mutex);

            if(still_rolling) {
                if(!was_in_gap && gap_ms > 0) {
                    /* Enter silent inter-card gap before switching to next key */
                    nfc_roller_stop_emulation(app);
                    furi_mutex_acquire(app->mutex, FuriWaitForever);
                    app->is_in_gap = true;
                    furi_mutex_release(app->mutex);
                    furi_timer_start(app->timer, furi_ms_to_ticks(gap_ms));
                    view_port_update(app->view_port);
                } else {
                    /* Advance and emulate next selected key (looping back to start) */
                    furi_mutex_acquire(app->mutex, FuriWaitForever);
                    app->is_in_gap = false;
                    app->selected_pos = (app->selected_pos + 1) % sel_count;
                    furi_mutex_release(app->mutex);

                    bool ok = nfc_roller_emulate_from_current(app);
                    furi_mutex_acquire(app->mutex, FuriWaitForever);
                    app->load_error = !ok;
                    furi_mutex_release(app->mutex);

                    furi_timer_start(app->timer, furi_ms_to_ticks(delay_ms));
                    view_port_update(app->view_port);
                }
            }
        } else if(event.type == AppEventTypeInput) {
            InputKey key = event.input.key;
            InputType type = event.input.type;

            if(app->view == AppViewFolder) {
                nfc_roller_handle_folder_input(app, key, type);
                view_port_update(app->view_port);
                continue;
            }

            if(app->view == AppViewSelect) {
                nfc_roller_handle_select_input(app, key, type);
                view_port_update(app->view_port);
                continue;
            }

            if(key == InputKeyBack && type == InputTypeShort) {
                running = false;
            } else if(key == InputKeyOk && type == InputTypeShort) {
                if(app->is_rolling) {
                    nfc_roller_stop_rolling(app);
                } else {
                    nfc_roller_start_rolling(app);
                }
                view_port_update(app->view_port);
            } else if(key == InputKeyRight && type == InputTypeShort) {
                if(app->is_rolling) {
                    nfc_roller_stop_rolling(app);
                }
                furi_mutex_acquire(app->mutex, FuriWaitForever);
                app->view = AppViewSelect;
                furi_mutex_release(app->mutex);
                view_port_update(app->view_port);
            } else if(key == InputKeyLeft && (type == InputTypeShort || type == InputTypeRepeat)) {
                size_t sel_count = nfc_roller_selected_count(app);
                if(sel_count > 0) {
                    furi_mutex_acquire(app->mutex, FuriWaitForever);
                    app->selected_pos = (app->selected_pos + 1) % sel_count;
                    app->is_in_gap = false;
                    bool rolling = app->is_rolling;
                    uint32_t delay_ms = app->delay_ms;
                    app->load_error = false;
                    furi_mutex_release(app->mutex);

                    if(rolling) {
                        bool ok = nfc_roller_emulate_from_current(app);
                        furi_mutex_acquire(app->mutex, FuriWaitForever);
                        app->load_error = !ok;
                        furi_mutex_release(app->mutex);
                        furi_timer_start(app->timer, furi_ms_to_ticks(delay_ms));
                    }
                    view_port_update(app->view_port);
                }
            } else if(key == InputKeyUp && (type == InputTypeShort || type == InputTypeRepeat)) {
                furi_mutex_acquire(app->mutex, FuriWaitForever);
                if(app->delay_ms + NFC_ROLLER_DELAY_STEP_MS <= NFC_ROLLER_DELAY_MAX_MS) {
                    app->delay_ms += NFC_ROLLER_DELAY_STEP_MS;
                } else {
                    app->delay_ms = NFC_ROLLER_DELAY_MAX_MS;
                }
                bool rolling = app->is_rolling;
                bool in_gap = app->is_in_gap;
                uint32_t delay_ms = app->delay_ms;
                furi_mutex_release(app->mutex);

                if(rolling && !in_gap) {
                    furi_timer_start(app->timer, furi_ms_to_ticks(delay_ms));
                }
                view_port_update(app->view_port);
            } else if(key == InputKeyDown && (type == InputTypeShort || type == InputTypeRepeat)) {
                furi_mutex_acquire(app->mutex, FuriWaitForever);
                if(app->delay_ms >= NFC_ROLLER_DELAY_MIN_MS + NFC_ROLLER_DELAY_STEP_MS) {
                    app->delay_ms -= NFC_ROLLER_DELAY_STEP_MS;
                } else {
                    app->delay_ms = NFC_ROLLER_DELAY_MIN_MS;
                }
                bool rolling = app->is_rolling;
                bool in_gap = app->is_in_gap;
                uint32_t delay_ms = app->delay_ms;
                furi_mutex_release(app->mutex);

                if(rolling && !in_gap) {
                    furi_timer_start(app->timer, furi_ms_to_ticks(delay_ms));
                }
                view_port_update(app->view_port);
            }
        }
    }

    nfc_roller_app_free(app);
    return 0;
}
