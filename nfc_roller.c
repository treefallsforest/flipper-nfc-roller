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

#define NFC_ROLLER_DIR          EXT_PATH("nfc")
#define NFC_ROLLER_EXT          ".nfc"
#define NFC_ROLLER_NAME_MAX_LEN 256

#define NFC_ROLLER_DELAY_MIN_MS     500U
#define NFC_ROLLER_DELAY_MAX_MS     5000U
#define NFC_ROLLER_DELAY_STEP_MS    500U
#define NFC_ROLLER_DELAY_DEFAULT_MS 1000U

typedef enum {
    AppEventTypeInput,
    AppEventTypeTick,
} AppEventType;

typedef struct {
    AppEventType type;
    InputEvent input;
} AppEvent;

typedef struct {
    Gui* gui;
    ViewPort* view_port;
    FuriMessageQueue* event_queue;
    FuriMutex* mutex;
    FuriTimer* timer;

    Nfc* nfc;
    NfcDevice* nfc_device;
    NfcListener* listener;

    FuriString** files;
    size_t file_count;
    size_t file_capacity;
    size_t current_index;

    uint32_t delay_ms;
    bool is_rolling;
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
        FuriString* key = app->files[i];
        size_t j = i;
        while(j > 0 && strcmp(furi_string_get_cstr(app->files[j - 1]), furi_string_get_cstr(key)) > 0) {
            app->files[j] = app->files[j - 1];
            j--;
        }
        app->files[j] = key;
    }
}

static void nfc_roller_free_files(NfcRollerApp* app) {
    if(app->files) {
        for(size_t i = 0; i < app->file_count; i++) {
            if(app->files[i]) {
                furi_string_free(app->files[i]);
            }
        }
        free(app->files);
        app->files = NULL;
    }
    app->file_count = 0;
    app->file_capacity = 0;
    app->current_index = 0;
}

static bool nfc_roller_append_file(NfcRollerApp* app, const char* name) {
    if(app->file_count >= app->file_capacity) {
        size_t new_capacity = (app->file_capacity == 0) ? 16 : (app->file_capacity * 2);
        FuriString** new_files = realloc(app->files, new_capacity * sizeof(FuriString*));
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

    app->files[app->file_count++] = entry;
    return true;
}

static void nfc_roller_scan_files(NfcRollerApp* app) {
    nfc_roller_free_files(app);

    Storage* storage = furi_record_open(RECORD_STORAGE);
    File* dir = storage_file_alloc(storage);

    if(storage_dir_open(dir, NFC_ROLLER_DIR)) {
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
        FURI_LOG_W(TAG, "Failed to open directory: %s", NFC_ROLLER_DIR);
    }

    /* storage_dir_close must always be called even if open failed */
    storage_dir_close(dir);
    storage_file_free(dir);
    furi_record_close(RECORD_STORAGE);

    if(app->file_count > 1) {
        nfc_roller_sort_files(app);
    }

    FURI_LOG_I(TAG, "Found %zu .nfc files in %s", app->file_count, NFC_ROLLER_DIR);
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

static bool nfc_roller_emulate_current(NfcRollerApp* app) {
    nfc_roller_stop_emulation(app);

    if(app->file_count == 0 || app->current_index >= app->file_count) {
        return false;
    }

    const char* filename = furi_string_get_cstr(app->files[app->current_index]);
    FuriString* full_path = furi_string_alloc_printf("%s/%s", NFC_ROLLER_DIR, filename);

    app->nfc_device = nfc_device_alloc();
    bool loaded = nfc_device_load(app->nfc_device, furi_string_get_cstr(full_path));
    furi_string_free(full_path);

    if(!loaded) {
        FURI_LOG_W(TAG, "Failed to load %s", filename);
        nfc_device_free(app->nfc_device);
        app->nfc_device = NULL;
        return false;
    }

    NfcProtocol protocol = nfc_device_get_protocol(app->nfc_device);
    if(protocol == NfcProtocolInvalid) {
        FURI_LOG_W(TAG, "Invalid protocol in %s", filename);
        nfc_device_free(app->nfc_device);
        app->nfc_device = NULL;
        return false;
    }

    const NfcDeviceData* data = nfc_device_get_data(app->nfc_device, protocol);
    app->listener = nfc_listener_alloc(app->nfc, protocol, data);
    if(!app->listener) {
        FURI_LOG_W(TAG, "Emulation not supported for %s", filename);
        nfc_device_free(app->nfc_device);
        app->nfc_device = NULL;
        return false;
    }

    nfc_listener_start(app->listener, nfc_roller_listener_callback, app);
    FURI_LOG_I(TAG, "Emulating [%zu/%zu] %s", app->current_index + 1, app->file_count, filename);
    return true;
}

static void nfc_roller_start_rolling(NfcRollerApp* app) {
    if(app->file_count == 0) {
        return;
    }

    bool ok = nfc_roller_emulate_current(app);

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    app->is_rolling = true;
    app->load_error = !ok;
    uint32_t delay_ms = app->delay_ms;
    furi_mutex_release(app->mutex);

    furi_timer_start(app->timer, furi_ms_to_ticks(delay_ms));
}

static void nfc_roller_stop_rolling(NfcRollerApp* app) {
    furi_timer_stop(app->timer);
    nfc_roller_stop_emulation(app);

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    app->is_rolling = false;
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

static void nfc_roller_draw_callback(Canvas* canvas, void* context) {
    NfcRollerApp* app = context;

    furi_mutex_acquire(app->mutex, FuriWaitForever);

    size_t file_count = app->file_count;
    size_t current_index = app->current_index;
    uint32_t delay_ms = app->delay_ms;
    bool is_rolling = app->is_rolling;
    bool load_error = app->load_error;

    FuriString* display_name = furi_string_alloc();
    if(file_count > 0 && current_index < file_count) {
        furi_string_set(display_name, app->files[current_index]);
    } else {
        furi_string_set_str(display_name, "No .nfc files");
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
        canvas_draw_str_aligned(canvas, 105, 6, AlignCenter, AlignCenter, "Rolling");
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
        canvas, 64, 24, AlignCenter, AlignCenter, furi_string_get_cstr(display_name));

    furi_string_free(display_name);

    /* Index (e.g. 1/10) and Delay in seconds */
    canvas_set_font(canvas, FontSecondary);
    char info_buf[32];

    if(file_count > 0) {
        snprintf(info_buf, sizeof(info_buf), "%zu/%zu", current_index + 1, file_count);
    } else {
        snprintf(info_buf, sizeof(info_buf), "0/0");
    }
    canvas_draw_str(canvas, 4, 39, info_buf);

    uint32_t delay_sec = delay_ms / 1000U;
    uint32_t delay_tenths = (delay_ms % 1000U) / 100U;
    snprintf(
        info_buf, sizeof(info_buf), "Delay: %lu.%lu s", (unsigned long)delay_sec, (unsigned long)delay_tenths);
    canvas_draw_str_aligned(canvas, 124, 39, AlignRight, AlignBottom, info_buf);

    if(load_error) {
        canvas_draw_str_aligned(canvas, 64, 48, AlignCenter, AlignBottom, "Load/Emulate failed");
    }

    /* Bottom controls */
    if(file_count > 0) {
        elements_button_center(canvas, is_rolling ? "Stop" : "Start");
    }
}

static NfcRollerApp* nfc_roller_app_alloc(void) {
    NfcRollerApp* app = calloc(1, sizeof(NfcRollerApp));
    furi_check(app != NULL);

    app->delay_ms = NFC_ROLLER_DELAY_DEFAULT_MS;
    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->event_queue = furi_message_queue_alloc(16, sizeof(AppEvent));
    app->timer = furi_timer_alloc(nfc_roller_timer_callback, FuriTimerTypePeriodic, app);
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
            bool still_rolling = app->is_rolling && (app->file_count > 0);
            if(still_rolling) {
                app->current_index = (app->current_index + 1) % app->file_count;
            }
            furi_mutex_release(app->mutex);

            if(still_rolling) {
                bool ok = nfc_roller_emulate_current(app);
                furi_mutex_acquire(app->mutex, FuriWaitForever);
                app->load_error = !ok;
                furi_mutex_release(app->mutex);
                view_port_update(app->view_port);
            }
        } else if(event.type == AppEventTypeInput) {
            InputKey key = event.input.key;
            InputType type = event.input.type;

            if(key == InputKeyBack && type == InputTypeShort) {
                running = false;
            } else if(key == InputKeyOk && type == InputTypeShort) {
                if(app->is_rolling) {
                    nfc_roller_stop_rolling(app);
                } else {
                    nfc_roller_start_rolling(app);
                }
                view_port_update(app->view_port);
            } else if(key == InputKeyUp && (type == InputTypeShort || type == InputTypeRepeat)) {
                furi_mutex_acquire(app->mutex, FuriWaitForever);
                if(app->delay_ms + NFC_ROLLER_DELAY_STEP_MS <= NFC_ROLLER_DELAY_MAX_MS) {
                    app->delay_ms += NFC_ROLLER_DELAY_STEP_MS;
                } else {
                    app->delay_ms = NFC_ROLLER_DELAY_MAX_MS;
                }
                bool rolling = app->is_rolling;
                uint32_t delay_ms = app->delay_ms;
                furi_mutex_release(app->mutex);

                if(rolling) {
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
                uint32_t delay_ms = app->delay_ms;
                furi_mutex_release(app->mutex);

                if(rolling) {
                    furi_timer_start(app->timer, furi_ms_to_ticks(delay_ms));
                }
                view_port_update(app->view_port);
            } else if(
                (key == InputKeyLeft || key == InputKeyRight) &&
                (type == InputTypeShort || type == InputTypeRepeat)) {
                if(app->file_count > 0) {
                    furi_mutex_acquire(app->mutex, FuriWaitForever);
                    if(key == InputKeyRight) {
                        app->current_index = (app->current_index + 1) % app->file_count;
                    } else {
                        app->current_index =
                            (app->current_index == 0) ? (app->file_count - 1) : (app->current_index - 1);
                    }
                    bool rolling = app->is_rolling;
                    uint32_t delay_ms = app->delay_ms;
                    app->load_error = false;
                    furi_mutex_release(app->mutex);

                    if(rolling) {
                        bool ok = nfc_roller_emulate_current(app);
                        furi_mutex_acquire(app->mutex, FuriWaitForever);
                        app->load_error = !ok;
                        furi_mutex_release(app->mutex);
                        furi_timer_start(app->timer, furi_ms_to_ticks(delay_ms));
                    }
                    view_port_update(app->view_port);
                }
            }
        }
    }

    nfc_roller_app_free(app);
    return 0;
}
