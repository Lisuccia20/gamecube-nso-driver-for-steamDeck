#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <linux/uinput.h>
#include <linux/input.h>
#include <bluetooth/bluetooth.h>
#include <bluetooth/l2cap.h>
#include <bluetooth/hci.h>
#include <bluetooth/hci_lib.h>
#include <math.h>
#include <ctype.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ATT Opcodes
#define ATT_OP_ERROR_RESP           0x01
#define ATT_OP_MTU_REQ              0x02
#define ATT_OP_MTU_RESP             0x03
#define ATT_OP_FIND_INFO_REQ        0x04
#define ATT_OP_FIND_INFO_RESP       0x05
#define ATT_OP_READ_BY_TYPE_REQ     0x08
#define ATT_OP_READ_BY_TYPE_RESP    0x09
#define ATT_OP_READ_REQ             0x0A
#define ATT_OP_READ_RESP             0x0B
#define ATT_OP_READ_BY_GROUP_REQ     0x10
#define ATT_OP_READ_BY_GROUP_RESP   0x11
#define ATT_OP_WRITE_REQ            0x12
#define ATT_OP_WRITE_RESP           0x13
#define ATT_OP_WRITE_CMD            0x52
#define ATT_OP_HANDLE_VAL_NOT       0x1B
#define COMMAND_LEDS               0x09
#define SUBCOMMAND_SET_PLAYER_LEDS 0x07
#define COMMAND_VIBRATION          0x0A
#define SUBCOMMAND_PLAY_VIBRATION_PRESET 0x02

#ifndef EVIOCGFF
#define EVIOCGFF_IOCTL_BASE 0x80
#define EVIOCGFF(effect_id) _IOR('E', 0x80 + effect_id, struct ff_effect)
#endif

// UUID Nintendo Service
static const uint8_t NINTENDO_SERVICE_UUID[16] = {
    0xd0, 0x7f, 0xdf, 0x09, 0x8f, 0x11, 0x8f, 0x82,
    0xad, 0x49, 0xfe, 0x89, 0xbe, 0xe9, 0x7d, 0xab
};

// UUID Nintendo Input Characteristic
static const uint8_t NINTENDO_INPUT_UUID[16] = {
    0xd2, 0x7f, 0xdf, 0x09, 0x8f, 0x11, 0x8f, 0x82,
    0xad, 0x49, 0xfe, 0x89, 0xbe, 0xe9, 0x7d, 0xab
};

#define HID_SERVICE_UUID "1812"  // UUID corto per HID Service

static char output_characteristic_uuid[37] = {0};  // UUID in formato stringa
static char input_characteristic_uuid[37] = {0};   // UUID in formato stringa

#define MAX_WRITE_HANDLES 32

typedef struct {
    uint16_t handle;
    uint8_t properties;
} write_handle_t;

typedef struct {
    uint8_t amplitude;
    uint8_t freq;
    uint16_t duration_ms;
} gc_rumble_t;


typedef struct {
    int sock;
    int uinput_fd;
    uint16_t mtu;
    uint16_t nintendo_service_start;
    uint16_t nintendo_service_end;
    uint16_t input_handle;
    uint16_t input_cccd_handle;
    uint16_t led_handle;
    uint8_t player_id;
    int connected;
    uint16_t command_handle;  // Handle per i comandi WRITE
    write_handle_t write_handles[MAX_WRITE_HANDLES];
    int num_write_handles;
    uint16_t input_handle_auto;        // Handle trovato automaticamente
    uint16_t output_handle_auto;       // Handle trovato automaticamente
    int auto_discovery_complete;       // Flag se l'auto-discovery è completa

    // Vibrazione
    pthread_t vib_thread;
    int vib_running;
    uint8_t last_vibration_intensity;

     pthread_t simple_vib_thread;
    int simple_vib_running;
    uint8_t pending_vibration_intensity;

    // Timer vibrazione
    time_t vibration_off_time;
    int vibration_active;
    int ff_fd
} gc_controller_t;

typedef struct {
    char mac_address[18];  // "XX:XX:XX:XX:XX:XX"
    uint8_t player_id;
    int reconnect_delay_sec;
    int check_interval_sec;
} reconnect_config_t;

typedef struct {
    struct ff_effect effects[16];
    int effect_count;
} ff_state_t;

static ff_state_t ff_state = {0};


static gc_controller_t controller = {0};
static volatile int running = 1;
static int debug_mode = 1;
volatile uint64_t last_ff_time = 0;     // Timestamp ultimo FF ricevuto

// Prototipi di funzione
void signal_handler(int sig);
void gui_print(const char* message);
int create_virtual_gamepad(void);
void emit_event(int fd, int type, int code, int value);
void sync_gamepad(int fd);
int att_send(int sock, uint8_t *data, size_t len);
int att_recv(int sock, uint8_t *buf, size_t buf_size);
int exchange_mtu(int sock);
void uuid_to_string(const uint8_t *uuid, int len, char *str);
int auto_discover_characteristics(int sock);
int uuid_cmp(const char *uuid1, const char *uuid2);
int discover_nintendo_service(int sock);
int discover_all_characteristics_with_uuids(int sock);
int discover_all_characteristics(int sock);
int is_connection_alive(int sock);
int reconnect_controller(const char *mac_address, uint8_t player_id);
int default_reconnect_handler(int sock, uint8_t player_id);
void maintain_connection_loop(reconnect_config_t *config, int (*handler)(int, uint8_t));
void maintain_connection_with_input_loop(reconnect_config_t *config, int (*handler)(int, uint8_t));
int send_led_command(int sock, uint16_t handle, uint8_t player_id);
int play_vibration_preset(int sock, uint16_t handle, uint8_t preset_id);
int enable_notifications(int sock);
int discover_output_characteristic(int sock);
int test_all_write_handles(int sock, uint8_t player_id);
void flush_input(int sock);
void process_gc_stick(uint16_t x_raw, uint16_t y_raw, int *out_x, int *out_y, int debug);
void parse_and_emit_input(uint8_t *data, size_t len, int uinput_fd);
void input_loop(int sock, int uinput_fd);
int find_characteristics_optimized(int sock);
int send_vibration_command(int sock, uint16_t handle, uint8_t preset_id, uint8_t intensity);
int send_vibration_amplitude(int sock, uint16_t handle, uint8_t left_amp, uint8_t right_amp);
void* vibration_interceptor_thread(void* arg);
int start_vibration_interceptor(void);
void stop_vibration_interceptor(void);
int find_write_with_response_handles(int sock);
void analyze_write_handles(void);
int set_leds(int sock, uint16_t handle, uint8_t player_num);
int write_command(int sock, uint16_t handle, uint8_t command_id, uint8_t subcommand_id, const uint8_t *buffer, size_t buffer_len);
void* vibration_off_thread(void* arg);
int handle_vibration_request(int sock, uint16_t handle, uint8_t intensity);
void* simple_vibration_monitor(void* arg);
static uint64_t now_ms(void);
gc_rumble_t map_ff_to_gc(int intensity);
int send_vibration_command(int sock, uint16_t handle, uint8_t preset_id, uint8_t intensity);


// Pattern LED per player ID
static const uint8_t led_patterns[] = {
    0x00, 0x01, 0x02, 0x04, 0x08, 0x03, 0x06, 0x0C, 0x0F
};

static const uint8_t BT_HID_LED_DEV_ID_MAP[] = {
    0x01,  // Player 1: LED 1
    0x03,  // Player 2: LED 1+2
    0x07,  // Player 3: LED 1+2+3
    0x0F,  // Player 4: Tutti i LED
    0x09,  // Player 5: LED 1+4
    0x05,  // Player 6: LED 1+3
    0x0D,  // Player 7: LED 1+3+4
    0x06,  // Player 8: LED 2+3
};

// Vibrazione: Pattern per diversi tipi di vibrazione
static const uint8_t vibration_presets[][8] = {
    {0x50, 0x50, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00},  // On forte
    {0x50, 0x51, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00},  // On medio
    {0x50, 0x52, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00},  // On leggero
    {0x50, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},  // Off
};

struct vibration_off_args {
    int sock;
    uint16_t handle;
};

static uint8_t rumble_counter = 0;

void signal_handler(int sig) {
    (void)sig;
    printf("\nInterruzione ricevuta, chiudo...\n");
    running = 0;
    stop_vibration_interceptor();
}

void gui_print(const char* message) {
    printf("%s", message);
    fflush(stdout);
}

int create_virtual_gamepad() {
    int fd = open("/dev/uinput", O_RDWR); // ← RDWR non O_WRONLY!
    if (fd < 0) {
        perror("open /dev/uinput");
        return -1;
    }

    // Configura supporto eventi base
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_ABS);
    ioctl(fd, UI_SET_EVBIT, EV_FF);  // Force feedback
    ioctl(fd, UI_SET_EVBIT, EV_UINPUT);
    // Supporto force feedback
    ioctl(fd, UI_SET_FFBIT, FF_RUMBLE);

    // Pulsanti
    ioctl(fd, UI_SET_KEYBIT, BTN_A);
    ioctl(fd, UI_SET_KEYBIT, BTN_B);
    ioctl(fd, UI_SET_KEYBIT, BTN_X);
    ioctl(fd, UI_SET_KEYBIT, BTN_Y);
    ioctl(fd, UI_SET_KEYBIT, BTN_TL);
    ioctl(fd, UI_SET_KEYBIT, BTN_TR);
    ioctl(fd, UI_SET_KEYBIT, BTN_SELECT);
    ioctl(fd, UI_SET_KEYBIT, BTN_START);
    ioctl(fd, UI_SET_KEYBIT, BTN_MODE);
    ioctl(fd, UI_SET_KEYBIT, BTN_THUMBL);
    ioctl(fd, UI_SET_KEYBIT, BTN_THUMBR);
    ioctl(fd, UI_SET_KEYBIT, BTN_DPAD_UP);
    ioctl(fd, UI_SET_KEYBIT, BTN_DPAD_DOWN);
    ioctl(fd, UI_SET_KEYBIT, BTN_DPAD_LEFT);
    ioctl(fd, UI_SET_KEYBIT, BTN_DPAD_RIGHT);

    // Assi analogici
    struct uinput_abs_setup abs_setup;
    memset(&abs_setup, 0, sizeof(abs_setup));

    // Stick sinistro
    abs_setup.code = ABS_X;
    abs_setup.absinfo.minimum = -32768;
    abs_setup.absinfo.maximum = 32767;
    abs_setup.absinfo.fuzz = 16;
    abs_setup.absinfo.flat = 128;
    ioctl(fd, UI_ABS_SETUP, &abs_setup);

    abs_setup.code = ABS_Y;
    ioctl(fd, UI_ABS_SETUP, &abs_setup);

    // Stick destro
    abs_setup.code = ABS_RX;
    ioctl(fd, UI_ABS_SETUP, &abs_setup);

    abs_setup.code = ABS_RY;
    ioctl(fd, UI_ABS_SETUP, &abs_setup);

    // Trigger
    abs_setup.code = ABS_Z;
    abs_setup.absinfo.minimum = 0;
    abs_setup.absinfo.maximum = 255;
    abs_setup.absinfo.fuzz = 0;
    abs_setup.absinfo.flat = 15;
    ioctl(fd, UI_ABS_SETUP, &abs_setup);

    abs_setup.code = ABS_RZ;
    ioctl(fd, UI_ABS_SETUP, &abs_setup);

    // D-pad (hat switch)
    abs_setup.code = ABS_HAT0X;
    abs_setup.absinfo.minimum = -1;
    abs_setup.absinfo.maximum = 1;
    abs_setup.absinfo.fuzz = 0;
    abs_setup.absinfo.flat = 0;
    ioctl(fd, UI_ABS_SETUP, &abs_setup);

    abs_setup.code = ABS_HAT0Y;
    ioctl(fd, UI_ABS_SETUP, &abs_setup);

    // Configura dispositivo
    struct uinput_setup setup;
    memset(&setup, 0, sizeof(setup));

    // Usa un nome univoco e riconoscibile
    strcpy(setup.name, "Nintendo GameCube Controller (NSO)");

    // ID del dispositivo
    setup.id.bustype = BUS_USB;
    setup.id.vendor = 0x057e;    // Nintendo
    setup.id.product = 0x2009;   // GameCube Controller
    setup.id.version = 1;

    // IMPORTANTE: Configura il numero massimo di effetti FF
    setup.ff_effects_max = 16;  // Permette fino a 16 effetti force feedback simultanei

    if (ioctl(fd, UI_DEV_SETUP, &setup) < 0) {
        perror("UI_DEV_SETUP");
        close(fd);
        return -1;
    }

    if (ioctl(fd, UI_DEV_CREATE) < 0) {
        perror("UI_DEV_CREATE");
        close(fd);
        return -1;
    }

    printf("✅ Virtual gamepad creato\n");

    // Attendi che il dispositivo sia effettivamente creato
    sleep(1);

    // Verifica che il dispositivo sia stato creato
    printf("🔍 Verifica dispositivo creato...\n");
    int found = 0;
    for (int i = 0; i < 32; i++) {
        char sys_path[256];
        char name[256] = "Unknown";

        sprintf(sys_path, "/sys/class/input/event%d/device/name", i);
        int sys_fd = open(sys_path, O_RDONLY);
        if (sys_fd >= 0) {
            ssize_t len = read(sys_fd, name, sizeof(name) - 1);
            close(sys_fd);

            if (len > 0) {
                name[len] = '\0';
                // Rimuovi newline
                char* newline = strchr(name, '\n');
                if (newline) *newline = '\0';

                if (strstr(name, "Nintendo GameCube Controller") != NULL) {
                    printf("✅ Dispositivo trovato: event%d = %s\n", i, name);
                    found = 1;
                    break;
                }
            }
        }
    }

    if (!found) {
        printf("⚠️  Dispositivo non trovato nei sysfs\n");
        printf("   Potrebbe apparire con un nome diverso\n");
    }

    return fd;
}



void* ff_handler_thread(void* arg) {
    int uinput_fd = controller.uinput_fd;
    struct input_event ev;

    while (running) {
        // Leggi eventi dal dispositivo uinput
        ssize_t n = read(uinput_fd, &ev, sizeof(ev));

        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                usleep(10000);
                continue;
            }
            break;
        }

        if (n != sizeof(ev)) continue;

        // Gestisci upload effetti
        if (ev.type == EV_UINPUT) {
            if (ev.code == UI_FF_UPLOAD) {
                struct uinput_ff_upload upload;
                memset(&upload, 0, sizeof(upload));
                upload.request_id = ev.value;

                // Leggi richiesta upload
                if (ioctl(uinput_fd, UI_BEGIN_FF_UPLOAD, &upload) == 0) {
                    printf("[FF] Upload effetto ID %d\n", upload.effect.id);

                    // Salva effetto
                    if (upload.effect.id >= 0 && upload.effect.id < 16) {
                        memcpy(&ff_state.effects[upload.effect.id],
                               &upload.effect,
                               sizeof(struct ff_effect));
                    }

                    // Conferma upload (IMPORTANTE!)
                    upload.retval = 0;
                    ioctl(uinput_fd, UI_END_FF_UPLOAD, &upload);
                }
            }
            else if (ev.code == UI_FF_ERASE) {
                struct uinput_ff_erase erase;
                memset(&erase, 0, sizeof(erase));
                erase.request_id = ev.value;

                // Leggi richiesta cancellazione
                if (ioctl(uinput_fd, UI_BEGIN_FF_ERASE, &erase) == 0) {
                    printf("[FF] Erase effetto ID %d\n", erase.effect_id);

                    // Conferma cancellazione
                    erase.retval = 0;
                    ioctl(uinput_fd, UI_END_FF_ERASE, &erase);
                }
            }
        }
        // Gestisci play/stop effetti
        else if (ev.type == EV_FF) {
            int effect_id = ev.code;
            int value = ev.value;

            printf("[FF] Play effetto %d, value=%d\n", effect_id, value);

            if (effect_id >= 0 && effect_id < 16) {
                struct ff_effect *effect = &ff_state.effects[effect_id];

                if (effect->type == FF_RUMBLE) {
                    // Converti in intensità
                    uint16_t strong = effect->u.rumble.strong_magnitude;
                    uint16_t weak = effect->u.rumble.weak_magnitude;

                    uint8_t intensity = 0;
                    if (value > 0) {
                        intensity = ((strong > weak ? strong : weak) >> 8);
                        if (intensity < 20) intensity = 20;
                    }

                    printf("[FF] Rumble: strong=%d, weak=%d -> intensity=%d\n",
                           strong, weak, intensity);

                    // Invia al controller
                    if (controller.command_handle != 0) {
                        send_vibration_command(controller.sock,
                                             controller.command_handle,
                                             intensity > 0 ? 0 : 3,
                                             intensity);
                    }
                }
            }
        }
    }

    return NULL;
}


void emit_event(int fd, int type, int code, int value) {
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.code = code;
    ev.value = value;
    write(fd, &ev, sizeof(ev));
}

void sync_gamepad(int fd) {
    emit_event(fd, EV_SYN, SYN_REPORT, 0);
}

int att_send(int sock, uint8_t *data, size_t len) {
    ssize_t ret = send(sock, data, len, 0);
    if (ret < 0) {
        perror("send");
        return -1;
    }
    return 0;
}

int att_recv(int sock, uint8_t *buf, size_t buf_size) {
    ssize_t ret = recv(sock, buf, buf_size, 0);
    if (ret < 0) {
        perror("recv");
        return -1;
    }
    return ret;
}

int exchange_mtu(int sock) {
    uint8_t req[3] = {ATT_OP_MTU_REQ, 0x00, 0x02};
    req[1] = 512 & 0xFF;
    req[2] = (512 >> 8) & 0xFF;

    printf("Invio MTU request...\n");
    if (att_send(sock, req, 3) < 0)
        return -1;

    uint8_t resp[256];
    int len = att_recv(sock, resp, sizeof(resp));
    if (len < 0)
        return -1;

    if (resp[0] == ATT_OP_MTU_RESP) {
        uint16_t mtu = resp[1] | (resp[2] << 8);
        printf("MTU: %d bytes\n", mtu);
        return mtu;
    }
    return 23;
}

void uuid_to_string(const uint8_t *uuid, int len, char *str) {
    if (len == 2) {
        // UUID 16-bit
        snprintf(str, 37, "0000%02x%02x-0000-1000-8000-00805f9b34fb",
                uuid[1], uuid[0]);  // Little-endian
    } else if (len == 16) {
        // UUID 128-bit
        snprintf(str, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                uuid[15], uuid[14], uuid[13], uuid[12],
                uuid[11], uuid[10], uuid[9], uuid[8],
                uuid[7], uuid[6], uuid[5], uuid[4],
                uuid[3], uuid[2], uuid[1], uuid[0]);  // Little-endian
    } else {
        str[0] = '\0';
    }
}

int uuid_cmp(const char *uuid1, const char *uuid2) {
    char u1[37], u2[37];
    strcpy(u1, uuid1);
    strcpy(u2, uuid2);

    for (int i = 0; u1[i]; i++) u1[i] = tolower(u1[i]);
    for (int i = 0; u2[i]; i++) u2[i] = tolower(u2[i]);

    return strcmp(u1, u2) == 0;
}

int find_characteristics_optimized(int sock) {
    if (debug_mode) {
        gui_print("[DEBUG] Inizio auto-discovery caratteristiche\n");
    }

    // Reset
    output_characteristic_uuid[0] = '\0';
    input_characteristic_uuid[0] = '\0';
    controller.input_handle_auto = 0;
    controller.output_handle_auto = 0;
    controller.auto_discovery_complete = 0;

    uint16_t start_handle = 0x0001;
    uint16_t end_handle = 0xFFFF;
    int found_service = 0;

    // Converti UUID Nintendo a stringa per confronto
    char nintendo_service_uuid_str[37];
    uuid_to_string(NINTENDO_SERVICE_UUID, 16, nintendo_service_uuid_str);

    if (debug_mode) {
        gui_print("[DEBUG] Cerco servizio Nintendo: ");
        gui_print(nintendo_service_uuid_str);
        gui_print("\n");
    }

    // Primo passaggio: cerca il servizio Nintendo
    while (start_handle < end_handle) {
        uint8_t req[7] = {
            ATT_OP_READ_BY_GROUP_REQ,
            start_handle & 0xFF, (start_handle >> 8) & 0xFF,
            0xFF, 0xFF,  // end_handle provvisorio
            0x00, 0x28   // Primary Service UUID
        };

        if (att_send(sock, req, 7) < 0) {
            if (debug_mode) gui_print("[DEBUG] Errore invio richiesta\n");
            break;
        }

        uint8_t resp[512];
        int len = att_recv(sock, resp, sizeof(resp));

        if (len < 0 || resp[0] == ATT_OP_ERROR_RESP) {
            if (debug_mode) gui_print("[DEBUG] Errore ricezione risposta\n");
            break;
        }
        if (resp[0] != ATT_OP_READ_BY_GROUP_RESP) {
            break;
        }

        int pair_len = resp[1];
        int num_pairs = (len - 2) / pair_len;

        for (int i = 0; i < num_pairs; i++) {
            uint8_t *data = &resp[2 + i * pair_len];
            uint16_t svc_start = data[0] | (data[1] << 8);
            uint16_t svc_end = data[2] | (data[3] << 8);

            if (pair_len == 20) {  // UUID 128-bit
                char service_uuid[37];
                uuid_to_string(&data[4], 16, service_uuid);

                if (debug_mode) {
                    printf("[DEBUG] Servizio trovato: %s (0x%04x-0x%04x)\n",
                           service_uuid, svc_start, svc_end);
                }

                // Confronta con UUID Nintendo Service
                if (uuid_cmp(service_uuid, nintendo_service_uuid_str)) {
                    found_service = 1;
                    start_handle = svc_start;
                    end_handle = svc_end;

                    if (debug_mode) {
                        printf("[DEBUG] ✅ Servizio Nintendo trovato: 0x%04x-0x%04x\n",
                               svc_start, svc_end);
                    }
                    break;
                }
            } else if (pair_len == 6) {  // UUID 16-bit
                // Può essere HID Service (0x1812)
                if (data[4] == 0x12 && data[5] == 0x18) {
                    if (debug_mode) {
                        printf("[DEBUG] Servizio HID trovato: 0x%04x-0x%04x\n",
                               svc_start, svc_end);
                    }
                }
            }
        }

        if (found_service) {
            break;
        }

        if (num_pairs > 0) {
            uint8_t *last_data = &resp[2 + (num_pairs - 1) * pair_len];
            start_handle = (last_data[0] | (last_data[1] << 8)) + 1;
        } else {
            break;
        }
    }

    if (!found_service) {
        if (debug_mode) gui_print("[DEBUG] ❌ Servizio Nintendo non trovato\n");
        return 0;
    }

    // Secondo passaggio: esplora le caratteristiche nel servizio trovato
    if (debug_mode) {
        gui_print("[DEBUG] Esploro caratteristiche nel servizio...\n");
    }

    uint16_t current_handle = start_handle;

    while (current_handle <= end_handle) {
        uint8_t req[7] = {
            ATT_OP_READ_BY_TYPE_REQ,
            current_handle & 0xFF, (current_handle >> 8) & 0xFF,
            end_handle & 0xFF, (end_handle >> 8) & 0xFF,
            0x03, 0x28  // Characteristic UUID
        };

        if (att_send(sock, req, 7) < 0) {
            break;
        }

        uint8_t resp[512];
        int len = att_recv(sock, resp, sizeof(resp));

        if (len <= 0 || resp[0] == ATT_OP_ERROR_RESP) {
            break;
        }
        if (resp[0] != ATT_OP_READ_BY_TYPE_RESP) {
            break;
        }

        int pair_len = resp[1];
        int num_pairs = (len - 2) / pair_len;

        for (int i = 0; i < num_pairs; i++) {
            uint8_t *data = &resp[2 + i * pair_len];
            uint16_t char_handle = data[0] | (data[1] << 8);
            uint8_t properties = data[2];
            uint16_t value_handle = data[3] | (data[4] << 8);

            if (pair_len > 5) {
                char char_uuid[37];
                uuid_to_string(&data[5], pair_len - 5, char_uuid);

                if (debug_mode) {
                    printf("[DEBUG] Caratteristica: handle=0x%04x, prop=0x%02x, UUID=%s\n",
                           value_handle, properties, char_uuid);
                }

                // Cerca caratteristica NOTIFY (input)
                if ((properties & 0x10) && strlen(input_characteristic_uuid) == 0) {
                    strcpy(input_characteristic_uuid, char_uuid);
                    controller.input_handle_auto = value_handle;
                    if (debug_mode) {
                        printf("[DEBUG] ✅ Input characteristic: %s (handle: 0x%04x)\n",
                               char_uuid, value_handle);
                    }
                }

                // Cerca caratteristica WRITE (output)
                if ((properties & 0x08 || properties & 0x04) &&
                    strlen(output_characteristic_uuid) == 0) {
                    strcpy(output_characteristic_uuid, char_uuid);
                    controller.output_handle_auto = value_handle;
                    if (debug_mode) {
                        printf("[DEBUG] ✅ Output characteristic: %s (handle: 0x%04x)\n",
                               char_uuid, value_handle);
                    }
                }
            }
        }

        if (num_pairs > 0) {
            uint8_t *last_data = &resp[2 + (num_pairs - 1) * pair_len];
            current_handle = (last_data[0] | (last_data[1] << 8)) + 1;
        } else {
            break;
        }

        // Controlla se abbiamo trovato entrambe le caratteristiche
        if (strlen(input_characteristic_uuid) > 0 &&
            strlen(output_characteristic_uuid) > 0) {
            if (debug_mode) {
                gui_print("[DEBUG] ✅ Trovate entrambe le caratteristiche!\n");
            }
            break;
        }
    }

    controller.auto_discovery_complete = 1;

    if (debug_mode) {
        printf("[DEBUG] Risultati auto-discovery:\n");
        printf("[DEBUG]   Input:  %s (handle: 0x%04x)\n",
               input_characteristic_uuid, controller.input_handle_auto);
        printf("[DEBUG]   Output: %s (handle: 0x%04x)\n",
               output_characteristic_uuid, controller.output_handle_auto);
    }

    return (controller.input_handle_auto != 0 &&
            controller.output_handle_auto != 0);
}


typedef struct {
    int running;
    int active;
    pthread_t thread;
    uint16_t handle;
    int sock;
    uint8_t intensity;
} rumble_manager_t;

static rumble_manager_t rumble_manager = {0};

// 2. Thread per gestire sequenze di vibrazione
void* rumble_sequence_thread(void* arg) {
    rumble_manager_t* manager = (rumble_manager_t*)arg;

    while (manager->running) {
        if (manager->active) {
            // Invia comando rumble ON
            send_vibration_command(manager->sock, manager->handle, 0, manager->intensity);

            // Attendi breve periodo (es: 0.2 secondi)
            usleep(200000);

            // Spegni vibrazione
            send_vibration_command(manager->sock, manager->handle, 3, 0);

            manager->active = 0;
        }
        usleep(10000); // 10ms
    }

    return NULL;
}

// 3. Handler per chiamate esterne (simile a vgamepad_notification_callback)
void handle_external_rumble(uint8_t intensity) {
    if (!rumble_manager.running || rumble_manager.active) {
        return;
    }

    rumble_manager.intensity = intensity;
    rumble_manager.active = 1;

    if (debug_mode) {
        printf("[RUMBLE] Attivato con intensità %d\n", intensity);
    }
}

// 4. Inizializzazione
int init_rumble_manager(int sock, uint16_t handle) {
    rumble_manager.sock = sock;
    rumble_manager.handle = handle;
    rumble_manager.running = 1;
    rumble_manager.active = 0;
    rumble_manager.intensity = 150;

    if (pthread_create(&rumble_manager.thread, NULL, rumble_sequence_thread, &rumble_manager) != 0) {
        perror("pthread_create rumble");
        return -1;
    }

    printf("[RUMBLE] Manager inizializzato\n");
    return 0;
}

// 5. Pulizia
void cleanup_rumble_manager() {
    rumble_manager.running = 0;
    if (rumble_manager.thread) {
        pthread_join(rumble_manager.thread, NULL);
    }

    // Spegni eventuale vibrazione attiva
    if (rumble_manager.sock > 0 && rumble_manager.handle != 0) {
        send_vibration_command(rumble_manager.sock, rumble_manager.handle, 3, 0);
    }

    printf("[RUMBLE] Manager terminato\n");
}


volatile int pending_intensity = 0;

void* simple_vibration_monitor(void* arg) {
    (void)arg;

    int event_fd = -1;

    // Trova dispositivo
    for (int i = 0; i < 32; i++) {
        char path[256];
        snprintf(path, sizeof(path), "/sys/class/input/event%d/device/name", i);

        FILE *f = fopen(path, "r");
        if (f) {
            char name[256];
            if (fgets(name, sizeof(name), f)) {
                if (strstr(name, "Nintendo GameCube Controller")) {
                    char event_path[64];
                    snprintf(event_path, sizeof(event_path), "/dev/input/event%d", i);
                    event_fd = open(event_path, O_RDONLY | O_NONBLOCK);
                    fclose(f);
                    break;
                }
            }
            fclose(f);
        }
    }

    if (event_fd < 0) return NULL;

    struct input_event ev;

    while (running) {
        ssize_t n = read(event_fd, &ev, sizeof(ev));

        if (n < 0) {
            if (errno == EAGAIN) {
                usleep(10000);
                continue;
            }
            break;
        }

        if (n != sizeof(ev)) continue;

        // SOLO eventi FF_RUMBLE
        if (ev.type == EV_FF && ev.code == FF_RUMBLE) {
            int intensity = (ev.value >> 8) & 0xFF;
            pending_intensity = intensity;
            last_ff_time = now_ms();

            printf("[VIB] Rumble: %d\n", intensity);
        }
    }

    close(event_fd);
    return NULL;
}


void* ble_rumble_worker(void* arg) {
    (void)arg;
    int last_sent = -1;

    while (running) {
        uint64_t t = now_ms();

        // auto-stop se Dolphin smette
        if (pending_intensity > 0 && (t - last_ff_time) > 150) pending_intensity = 0;

        if (pending_intensity != last_sent) {
            last_sent = pending_intensity;

            gc_rumble_t r = map_ff_to_gc(last_sent);

            send_vibration_command(
                controller.sock,
                controller.command_handle,
                r.freq,
                r.amplitude
            );
        }

        usleep(5000); // rate limit
    }

    return NULL;
}


void start_vibration_threads() {
    pthread_t ff_thread, ble_thread;

    pthread_create(&ff_thread, NULL, simple_vibration_monitor, NULL);
    pthread_create(&ble_thread, NULL, ble_rumble_worker, NULL);

    // Se vuoi joinarlo più tardi
    // pthread_join(ff_thread, NULL);
    // pthread_join(ble_thread, NULL);
}




int auto_discover_characteristics(int sock) {
    printf("\n🤖 AVVIO AUTO-DISCOVERY (Python-style)...\n");

    int result = find_characteristics_optimized(sock);

    if (result) {
        printf("✅ AUTO-DISCOVERY COMPLETATO:\n");
        printf("   Input:  0x%04x (%s)\n",
               controller.input_handle_auto, input_characteristic_uuid);
        printf("   Output: 0x%04x (%s)\n",
               controller.output_handle_auto, output_characteristic_uuid);

        // Usa gli handle trovati automaticamente
        if (controller.input_handle_auto != 0) {
            controller.input_handle = controller.input_handle_auto;
            controller.input_cccd_handle = controller.input_handle_auto + 1;
        }

        if (controller.output_handle_auto != 0) {
            controller.command_handle = controller.output_handle_auto;
        }

        return 1;
    } else {
        printf("❌ Auto-discovery fallita\n");
        return 0;
    }
}

int discover_nintendo_service(int sock) {
    uint16_t start_handle = 0x0001;
    uint16_t end_handle = 0xFFFF;

    printf("🔍 Ricerca servizio Nintendo...\n");

    while (start_handle < end_handle) {
        uint8_t req[7] = {
            ATT_OP_READ_BY_GROUP_REQ,
            start_handle & 0xFF, (start_handle >> 8) & 0xFF,
            0xFF, 0xFF, 0x00, 0x28
        };

        if (att_send(sock, req, 7) < 0)
            return -1;

        uint8_t resp[512];
        int len = att_recv(sock, resp, sizeof(resp));

        if (len < 0 || resp[0] == ATT_OP_ERROR_RESP)
            break;
        if (resp[0] != ATT_OP_READ_BY_GROUP_RESP)
            break;

        int pair_len = resp[1];
        int num_pairs = (len - 2) / pair_len;
        uint16_t last_handle = 0;

        for (int i = 0; i < num_pairs; i++) {
            uint8_t *data = &resp[2 + i * pair_len];
            uint16_t svc_start = data[0] | (data[1] << 8);
            uint16_t svc_end = data[2] | (data[3] << 8);
            last_handle = svc_end;

            if (pair_len == 20) {
                uint8_t *uuid = &data[4];
                if (memcmp(uuid, NINTENDO_SERVICE_UUID, 16) == 0) {
                    controller.nintendo_service_start = svc_start;
                    controller.nintendo_service_end = svc_end;
                    printf("✅ Servizio Nintendo: 0x%04x-0x%04x\n", svc_start, svc_end);
                    return 0;
                }
            }
        }

        if (last_handle >= 0xFFFF)
            break;
        start_handle = last_handle + 1;
    }

    printf("❌ Servizio Nintendo non trovato\n");
    return -1;
}


static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000ULL + ts.tv_nsec / 1000000ULL;
}



gc_rumble_t map_ff_to_gc(int intensity) {
    gc_rumble_t r = {0};
    r.amplitude = intensity;

    if (intensity == 0) {
        r.freq = 0;
        r.duration_ms = 0;
        return r;
    }

    if (intensity < 40) {
        r.freq = 1;          // low
        r.duration_ms = 35;
    } else if (intensity < 120) {
        r.freq = 2;          // mid
        r.duration_ms = 65;
    } else {
        r.freq = 3;          // high
        r.duration_ms = 100;
    }

    return r;
}

int discover_all_characteristics_with_uuids(int sock) {
    printf("🔍 Scansione TUTTE le caratteristiche con UUID...\n");

    uint16_t start = controller.nintendo_service_start;
    uint16_t end = controller.nintendo_service_end;
    int found_input = 0;
    int found_any_write = 0;

    while (start <= end) {
        uint8_t req[7] = {
            ATT_OP_READ_BY_TYPE_REQ,
            start & 0xFF, (start >> 8) & 0xFF,
            end & 0xFF, (end >> 8) & 0xFF,
            0x03, 0x28  // Characteristic UUID
        };

        if (att_send(sock, req, 7) < 0)
            break;

        uint8_t resp[512];
        int len = att_recv(sock, resp, sizeof(resp));

        if (len <= 0 || resp[0] == ATT_OP_ERROR_RESP)
            break;
        if (resp[0] != ATT_OP_READ_BY_TYPE_RESP)
            break;

        int pair_len = resp[1];
        int num_pairs = (len - 2) / pair_len;

        for (int i = 0; i < num_pairs; i++) {
            uint8_t *data = &resp[2 + i * pair_len];
            uint16_t char_handle = data[0] | (data[1] << 8);
            uint8_t properties = data[2];
            uint16_t value_handle = data[3] | (data[4] << 8);

            printf("\nHandle: 0x%04x, Prop: 0x%02x, Value: 0x%04x\n",
                   char_handle, properties, value_handle);

            // Decodifica proprietà
            printf("  Proprietà: ");
            if (properties & 0x01) printf("BROADCAST ");
            if (properties & 0x02) printf("READ ");
            if (properties & 0x04) printf("WRITE_NO_RESP ");
            if (properties & 0x08) printf("WRITE ");
            if (properties & 0x10) printf("NOTIFY ");
            if (properties & 0x20) printf("INDICATE ");
            printf("\n");

            if (pair_len > 5) {
                uint8_t *uuid = &data[5];
                int uuid_len = pair_len - 5;

                printf("  UUID (%d byte): ", uuid_len);
                for (int j = 0; j < uuid_len; j++) {
                    printf("%02x", uuid[j]);
                }
                printf(" ");

                // Controlla se è INPUT
                if (uuid_len == 16 && memcmp(uuid, NINTENDO_INPUT_UUID, 16) == 0) {
                    controller.input_handle = value_handle;
                    controller.input_cccd_handle = value_handle + 1;
                    found_input = 1;
                    printf("✅ INPUT");
                }
                // Controlla se ha proprietà WRITE
                else if (properties & 0x04 || properties & 0x08) {
                    found_any_write = 1;
                    printf("💾 WRITE (UUID sconosciuto)");
                }
                printf("\n");
            }
        }

        if (num_pairs > 0) {
            uint8_t *last_data = &resp[2 + (num_pairs - 1) * pair_len];
            uint16_t last_handle = last_data[0] | (last_data[1] << 8);
            start = last_handle + 1;
        } else {
            break;
        }

        usleep(10000);
    }

    printf("\n📋 Risultati:\n");
    printf("  Input: %s (handle: 0x%04x)\n",
           found_input ? "✅" : "❌", controller.input_handle);
    printf("  Write Command trovato: %s (handle: 0x%04x)\n",
           controller.command_handle != 0 ? "✅" : "❌", controller.command_handle);
    printf("  Handle WRITE trovati: %s\n", found_any_write ? "✅" : "❌");

    if (!found_input) {
        printf("❌ INPUT non trovato\n");
        return -1;
    }

    return 0;
}

int discover_all_characteristics(int sock) {
    printf("🔍 Scansione caratteristiche...\n");

    uint16_t start = controller.nintendo_service_start;
    uint16_t end = controller.nintendo_service_end;
    int found_input = 0;
    controller.num_write_handles = 0;

    while (start <= end) {
        uint8_t req[7] = {
            ATT_OP_READ_BY_TYPE_REQ,
            start & 0xFF, (start >> 8) & 0xFF,
            end & 0xFF, (end >> 8) & 0xFF,
            0x03, 0x28
        };

        if (att_send(sock, req, 7) < 0)
            break;

        uint8_t resp[512];
        int len = att_recv(sock, resp, sizeof(resp));

        if (len <= 0 || resp[0] == ATT_OP_ERROR_RESP)
            break;
        if (resp[0] != ATT_OP_READ_BY_TYPE_RESP)
            break;

        int pair_len = resp[1];
        int num_pairs = (len - 2) / pair_len;

        for (int i = 0; i < num_pairs; i++) {
            uint8_t *data = &resp[2 + i * pair_len];
            uint8_t properties = data[2];
            uint16_t value_handle = data[3] | (data[4] << 8);

            printf("  Handle 0x%04x: prop=0x%02x ", value_handle, properties);

            if (pair_len > 5) {
                uint8_t *uuid = &data[5];
                int uuid_len = pair_len - 5;

                if (uuid_len == 16 && memcmp(uuid, NINTENDO_INPUT_UUID, 16) == 0) {
                    controller.input_handle = value_handle;
                    controller.input_cccd_handle = value_handle + 1;
                    found_input = 1;
                    printf("✅ INPUT\n");
                    continue;
                }
            }

            if ((properties & 0x04) || (properties & 0x08)) {
                if (controller.num_write_handles < MAX_WRITE_HANDLES) {
                    controller.write_handles[controller.num_write_handles].handle = value_handle;
                    controller.write_handles[controller.num_write_handles].properties = properties;
                    controller.num_write_handles++;
                    printf("💾 WRITE #%d\n", controller.num_write_handles);
                } else {
                    printf("⚠️ WRITE (buffer pieno)\n");
                }
            } else {
                printf("(read-only)\n");
            }
        }

        if (num_pairs > 0) {
            uint8_t *last_data = &resp[2 + (num_pairs - 1) * pair_len];
            uint16_t last_handle = last_data[0] | (last_data[1] << 8);
            start = last_handle + 1;
        } else {
            break;
        }

        usleep(10000);
    }

    printf("\n📋 Input: %s, Handle WRITE: %d\n",
           found_input ? "✅" : "❌", controller.num_write_handles);

    return found_input ? 0 : -1;
}

int is_connection_alive(int sock) {
    if (sock < 0) {
        return 0;
    }

    // Prova a fare un recv non-bloccante per vedere se il socket è valido
    uint8_t test_buf[1];
    int flags = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, flags | O_NONBLOCK);

    ssize_t ret = recv(sock, test_buf, sizeof(test_buf), MSG_PEEK | MSG_DONTWAIT);

    fcntl(sock, F_SETFL, flags);

    // Se recv ritorna 0, la connessione è chiusa
    if (ret == 0) {
        return 0;
    }

    // Se errno è EAGAIN/EWOULDBLOCK, il socket è ok ma non ci sono dati
    if (ret < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return 1;
    }

    // Altri errori significano connessione persa
    if (ret < 0 && errno != EINTR) {
        return 0;
    }

    return 1;
}

int reconnect_controller(const char *mac_address, uint8_t player_id) {
    int sock = socket(AF_BLUETOOTH, SOCK_SEQPACKET, BTPROTO_L2CAP);
    if (sock < 0) {
        perror("socket");
        return -1;
    }

    // Bind locale
    struct sockaddr_l2 loc_addr = {0};
    loc_addr.l2_family = AF_BLUETOOTH;
    bacpy(&loc_addr.l2_bdaddr, BDADDR_ANY);
    loc_addr.l2_bdaddr_type = BDADDR_LE_PUBLIC;
    loc_addr.l2_cid = htobs(4);

    if (bind(sock, (struct sockaddr *)&loc_addr, sizeof(loc_addr)) < 0) {
        perror("bind");
        close(sock);
        return -1;
    }

    // Connessione remota
    struct sockaddr_l2 addr = {0};
    addr.l2_family = AF_BLUETOOTH;
    str2ba(mac_address, &addr.l2_bdaddr);
    addr.l2_bdaddr_type = BDADDR_LE_PUBLIC;
    addr.l2_cid = htobs(4);

    printf("🔄 Tentativo riconnessione a %s...\n", mac_address);

    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        // Prova con RANDOM se PUBLIC fallisce
        printf("PUBLIC fallito, provo RANDOM...\n");
        close(sock);

        sock = socket(AF_BLUETOOTH, SOCK_SEQPACKET, BTPROTO_L2CAP);
        if (sock < 0) {
            perror("socket");
            return -1;
        }

        if (bind(sock, (struct sockaddr *)&loc_addr, sizeof(loc_addr)) < 0) {
            perror("bind");
            close(sock);
            return -1;
        }

        addr.l2_bdaddr_type = BDADDR_LE_RANDOM;

        if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
            perror("connect");
            close(sock);
            return -1;
        }
    }

    printf("✅ Riconnesso!\n");
    return sock;
}

int default_reconnect_handler(int sock, uint8_t player_id) {
    printf("🔧 Configurazione controller...\n");

    // Scambia MTU
    controller.mtu = exchange_mtu(sock);
    if (controller.mtu < 0) {
        return -1;
    }

    // Scopri servizi (se non già fatto)
    if (controller.nintendo_service_start == 0) {
        if (discover_nintendo_service(sock) < 0) {
            return -1;
        }

        if (discover_all_characteristics(sock) < 0) {
            return -1;
        }
    }

    // Abilita notifiche
    if (enable_notifications(sock) < 0) {
        return -1;
    }

    // Imposta LED
    if (controller.command_handle != 0) {
        send_led_command(sock, controller.command_handle, player_id);
    }

    sleep(1);
    flush_input(sock);

    printf("✅ Controller configurato!\n");
    return 0;
}

void maintain_connection_loop(reconnect_config_t *config, int (*handler)(int, uint8_t)) {
    int consecutive_errors = 0;
    const int MAX_CONSECUTIVE_ERRORS = 3;

    printf("🔄 Avvio loop riconnessione automatica\n");
    printf("   MAC: %s\n", config->mac_address);
    printf("   Player ID: %d\n", config->player_id);
    printf("   Check interval: %d sec\n", config->check_interval_sec);
    printf("   Reconnect delay: %d sec\n\n", config->reconnect_delay_sec);

    while (running) {
        // Controlla se la connessione è attiva
        if (!is_connection_alive(controller.sock)) {
            printf("⚠️ Connessione persa! Tentativo riconnessione...\n");

            // Chiudi il socket corrente se esiste
            if (controller.sock >= 0) {
                close(controller.sock);
                controller.sock = -1;
            }

            // Attendi prima di riconnettersi
            sleep(config->reconnect_delay_sec);

            // Tentativo di riconnessione
            controller.sock = reconnect_controller(config->mac_address, config->player_id);

            if (controller.sock < 0) {
                consecutive_errors++;
                printf("❌ Riconnessione fallita (tentativo %d/%d)\n",
                       consecutive_errors, MAX_CONSECUTIVE_ERRORS);

                if (consecutive_errors >= MAX_CONSECUTIVE_ERRORS) {
                    printf("💥 Troppi errori consecutivi, esco\n");
                    break;
                }

                continue;
            }

            // Esegui l'handler di configurazione
            if (handler != NULL) {
                if (handler(controller.sock, config->player_id) < 0) {
                    printf("❌ Errore configurazione post-riconnessione\n");
                    close(controller.sock);
                    controller.sock = -1;
                    continue;
                }
            }

            consecutive_errors = 0;
            printf("✅ Riconnessione completata con successo!\n\n");
        }

        // Attendi prima del prossimo check
        sleep(config->check_interval_sec);
    }

    printf("🛑 Loop riconnessione terminato\n");
}

void maintain_connection_with_input_loop(reconnect_config_t *config,
                                         int (*handler)(int, uint8_t)) {
    printf("🔄 Avvio loop con riconnessione automatica\n\n");

    while (running) {
        // Connessione iniziale o riconnessione
        if (controller.sock < 0 || !is_connection_alive(controller.sock)) {
            if (controller.sock >= 0) {
                printf("⚠️ Connessione persa!\n");
                close(controller.sock);
                controller.sock = -1;
            }

            printf("🔄 Connessione a %s...\n", config->mac_address);
            sleep(config->reconnect_delay_sec);

            controller.sock = reconnect_controller(config->mac_address, config->player_id);

            if (controller.sock < 0) {
                printf("❌ Connessione fallita, riprovo...\n");
                sleep(config->reconnect_delay_sec);
                continue;
            }

            // Configura il controller
            if (handler != NULL) {
                if (handler(controller.sock, config->player_id) < 0) {
                    printf("❌ Configurazione fallita\n");
                    close(controller.sock);
                    controller.sock = -1;
                    continue;
                }
            }

            printf("✅ Connesso e configurato!\n\n");
        }

        // Loop di input con timeout
        uint8_t buf[512];
        struct timeval tv;
        tv.tv_sec = config->check_interval_sec;
        tv.tv_usec = 0;

        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(controller.sock, &readfds);

        int ret = select(controller.sock + 1, &readfds, NULL, NULL, &tv);

        if (ret < 0) {
            if (errno == EINTR) continue;
            perror("select");
            close(controller.sock);
            controller.sock = -1;
            continue;
        }

        if (ret == 0) {
            // Timeout - nessun dato, controlla connessione
            continue;
        }

        // Dati disponibili
        int len = recv(controller.sock, buf, sizeof(buf), 0);

        if (len <= 0) {
            if (len == 0) {
                printf("⚠️ Controller disconnesso\n");
            } else {
                perror("recv");
            }
            close(controller.sock);
            controller.sock = -1;
            continue;
        }

        // Processa i dati ricevuti
        if (buf[0] == ATT_OP_HANDLE_VAL_NOT) {
            uint16_t handle = buf[1] | (buf[2] << 8);
            if (handle == controller.input_handle) {
                parse_and_emit_input(&buf[3], len - 3, controller.uinput_fd);
            }
        }
    }

    printf("🛑 Loop terminato\n");
}

int send_led_command(int sock, uint16_t handle, uint8_t player_id) {
    if (player_id < 1 || player_id > 8) {
        player_id = 1;
    }

    uint8_t led_pattern = led_patterns[player_id];

    uint8_t led_cmd[8] = {
        0x30,                     // 0x30 per LED
        led_pattern,              // Pattern LED
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00  // Padding
    };

    // Invio come WRITE_CMD
    uint8_t att_packet[3 + 8] = {
        ATT_OP_WRITE_CMD,
        handle & 0xFF,
        (handle >> 8) & 0xFF
    };

    memcpy(&att_packet[3], led_cmd, 8);

    return att_send(sock, att_packet, sizeof(att_packet));
}

int write_command(int sock, uint16_t handle, uint8_t command_id, uint8_t subcommand_id, const uint8_t *buffer, size_t buffer_len) {
    // Pad buffer to 8 bytes minimum
    uint8_t padded_buffer[8] = {0};
    size_t copy_len = (buffer_len < 8) ? buffer_len : 8;
    memcpy(padded_buffer, buffer, copy_len);

    // Build the command: command_id + b"\x91\x01" + subcommand_id + b"\x00" + len(buffer).to_bytes() + b"\x00\x00" + buffer
    uint8_t command[17];

    command[0] = command_id;          // command_id
    command[1] = 0x91;                // b"\x91"
    command[2] = 0x01;                // b"\x01"
    command[3] = subcommand_id;       // subcommand_id
    command[4] = 0x00;                // b"\x00"
    command[5] = 8 & 0xFF;            // len(buffer) - low byte (always 8)
    command[6] = (8 >> 8) & 0xFF;     // len(buffer) - high byte
    command[7] = 0x00;                // b"\x00\x00"
    command[8] = 0x00;

    // Copy the padded buffer
    memcpy(&command[9], padded_buffer, 8);

    printf("📤 Write command: cmd=0x%02x, subcmd=0x%02x, handle=0x%04x\n",
           command_id, subcommand_id, handle);
    printf("  Buffer (%zu->8 bytes): ", buffer_len);
    for (size_t i = 0; i < 8; i++) {
        printf("%02x ", padded_buffer[i]);
    }
    printf("\n");

    // Build ATT packet
    uint8_t att_packet[3 + 17] = {  // 3 bytes ATT header + 17 bytes command
        ATT_OP_WRITE_CMD,           // Use WRITE_CMD for no response
        handle & 0xFF,
        (handle >> 8) & 0xFF
    };

    // Copy the 17-byte command
    memcpy(&att_packet[3], command, 17);

    return att_send(sock, att_packet, sizeof(att_packet));
}

void analyze_write_handles(void) {
    printf("\n📊 ANALISI HANDLE WRITE TROVATI:\n");

    for (int i = 0; i < controller.num_write_handles; i++) {
        uint16_t handle = controller.write_handles[i].handle;
        uint8_t properties = controller.write_handles[i].properties;

        printf("\nHandle 0x%04x - Proprietà: 0x%02x\n", handle, properties);
        printf("  WRITE: %s\n", (properties & 0x08) ? "✅ SÌ (WRITE_REQ)" : "❌ NO");
        printf("  WRITE_NO_RESPONSE: %s\n", (properties & 0x04) ? "✅ SÌ (WRITE_CMD)" : "❌ NO");
        printf("  NOTIFY: %s\n", (properties & 0x10) ? "✅ SÌ" : "❌ NO");

        if ((properties & 0x08) && !(properties & 0x04)) {
            printf("  ⭐ PERFETTO per LED (solo WRITE_REQ)\n");
        } else if ((properties & 0x04) && !(properties & 0x08)) {
            printf("  ⚠️ Solo per comandi senza risposta (rumble)\n");
        } else if ((properties & 0x08) && (properties & 0x04)) {
            printf("  🔄 Supporta entrambi (LED e rumble)\n");
        }
    }
}

int find_write_with_response_handles(int sock) {
    printf("\n🔍 CERCO HANDLE CON WRITE (response)...\n");

    uint16_t start = controller.nintendo_service_start;
    uint16_t end = controller.nintendo_service_end;
    int found = 0;

    // Resetta la lista
    controller.num_write_handles = 0;

    while (start <= end) {
        uint8_t req[7] = {
            ATT_OP_READ_BY_TYPE_REQ,
            start & 0xFF, (start >> 8) & 0xFF,
            end & 0xFF, (end >> 8) & 0xFF,
            0x03, 0x28
        };

        if (att_send(sock, req, 7) < 0) break;

        uint8_t resp[512];
        int len = att_recv(sock, resp, sizeof(resp));

        if (len <= 0 || resp[0] == ATT_OP_ERROR_RESP) break;
        if (resp[0] != ATT_OP_READ_BY_TYPE_RESP) break;

        int pair_len = resp[1];
        int num_pairs = (len - 2) / pair_len;

        for (int i = 0; i < num_pairs; i++) {
            uint8_t *data = &resp[2 + i * pair_len];
            uint16_t char_handle = data[0] | (data[1] << 8);
            uint8_t properties = data[2];
            uint16_t value_handle = data[3] | (data[4] << 8);

            // Cerca SOLO quelli con WRITE (0x08) - con response
            if (properties & 0x08) {
                printf("✅ TROVATO: Handle 0x%04x ha WRITE (prop: 0x%02x)\n",
                       value_handle, properties);

                // Decodifica proprietà
                printf("  Decodifica: ");
                if (properties & 0x01) printf("BROADCAST ");
                if (properties & 0x02) printf("READ ");
                if (properties & 0x04) printf("WRITE_NO_RESP ");
                if (properties & 0x08) printf("WRITE ");
                if (properties & 0x10) printf("NOTIFY ");
                if (properties & 0x20) printf("INDICATE ");
                printf("\n");

                // Aggiungi alla lista
                if (controller.num_write_handles < MAX_WRITE_HANDLES) {
                    controller.write_handles[controller.num_write_handles].handle = value_handle;
                    controller.write_handles[controller.num_write_handles].properties = properties;
                    controller.num_write_handles++;
                    found++;
                }
            }
        }

        if (num_pairs > 0) {
            uint8_t *last_data = &resp[2 + (num_pairs - 1) * pair_len];
            start = (last_data[0] | (last_data[1] << 8)) + 1;
        } else {
            break;
        }

        usleep(10000);
    }

    if (found == 0) {
        printf("❌ Nessun handle con WRITE trovato\n");

        // Prova a cercare anche WRITE_NO_RESPONSE come fallback
        printf("🔍 Cerco WRITE_NO_RESPONSE come fallback...\n");
        start = controller.nintendo_service_start;

        while (start <= end) {
            uint8_t req[7] = {
                ATT_OP_READ_BY_TYPE_REQ,
                start & 0xFF, (start >> 8) & 0xFF,
                end & 0xFF, (end >> 8) & 0xFF,
                0x03, 0x28
            };

            if (att_send(sock, req, 7) < 0) break;

            uint8_t resp[512];
            int len = att_recv(sock, resp, sizeof(resp));

            if (len <= 0 || resp[0] == ATT_OP_ERROR_RESP) break;
            if (resp[0] != ATT_OP_READ_BY_TYPE_RESP) break;

            int pair_len = resp[1];
            int num_pairs = (len - 2) / pair_len;

            for (int i = 0; i < num_pairs; i++) {
                uint8_t *data = &resp[2 + i * pair_len];
                uint8_t properties = data[2];
                uint16_t value_handle = data[3] | (data[4] << 8);

                // Cerca WRITE_NO_RESPONSE (0x04)
                if (properties & 0x04) {
                    printf("⚠️ TROVATO solo WRITE_NO_RESPONSE: Handle 0x%04x (prop: 0x%02x)\n",
                           value_handle, properties);

                    if (controller.num_write_handles < MAX_WRITE_HANDLES) {
                        controller.write_handles[controller.num_write_handles].handle = value_handle;
                        controller.write_handles[controller.num_write_handles].properties = properties;
                        controller.num_write_handles++;
                        found++;
                    }
                }
            }

            if (num_pairs > 0) {
                uint8_t *last_data = &resp[2 + (num_pairs - 1) * pair_len];
                start = (last_data[0] | (last_data[1] << 8)) + 1;
            } else {
                break;
            }

            usleep(10000);
        }
    }

    return found;
}


int handle_vibration_request(int sock, uint16_t handle, uint8_t intensity) {
    if (intensity == 0) {
        // Spegni vibrazione
        return send_vibration_command(sock, handle, 3, 0);
    } else {
        // Scala l'intensità (0-255) come nel Python
        uint8_t scaled_intensity = intensity;
        if (scaled_intensity < 30) scaled_intensity = 30;

        // Attiva vibrazione
        int ret = send_vibration_command(sock, handle, 0, scaled_intensity);

        // Come nel Python, attiva per 0.2 secondi poi spegni
        if (ret == 0) {
            // Usa un thread separato per spegnere dopo 0.2s
            pthread_t off_thread;
            struct vibration_off_args {
                int sock;
                uint16_t handle;
            } *args = malloc(sizeof(struct vibration_off_args));

            if (args) {
                args->sock = sock;
                args->handle = handle;

                pthread_create(&off_thread, NULL, vibration_off_thread, args);
                pthread_detach(off_thread);
            }
        }

        return ret;
    }
}



void* vibration_off_thread(void* arg) {
    struct vibration_off_args *args = (struct vibration_off_args*)arg;

    usleep(200000); // 0.2 secondi come nel Python

    send_vibration_command(args->sock, args->handle, 3, 0);

    free(args);
    return NULL;
}


int set_leds(int sock, uint16_t handle, uint8_t player_num) {
    // LED patterns for up to 8 players
    if (player_num < 1 || player_num > 8) {
        player_num = 1;
    }

    uint8_t led_value = BT_HID_LED_DEV_ID_MAP[player_num - 1];

    // Comando di 16 byte come nel codice Python
    uint8_t led_cmd[16] = {0};

    led_cmd[0] = 0x30;    // Probabilmente report ID per LED
    led_cmd[1] = 0x01;    // Forse tipo comando
    led_cmd[2] = 0x00;    // Padding
    led_cmd[3] = 0x30;    // Forse subtype
    led_cmd[5] = 0x08;    // Lunghezza? 8 LED bits?
    led_cmd[8] = led_value; // Valore LED

    printf("💡 HID LED format - Player %d, Value 0x%02x\n", player_num, led_value);
    printf("  Command (16 bytes): ");
    for (int i = 0; i < 16; i++) {
        printf("%02x ", led_cmd[i]);
    }
    printf("\n");

    // ATT packet: 3 byte header + 16 byte command
    uint8_t att_packet[3 + 16] = {
        ATT_OP_WRITE_REQ,  // Con response=True nel Python
        handle & 0xFF,
        (handle >> 8) & 0xFF
    };

    memcpy(&att_packet[3], led_cmd, 16);

    int ret = att_send(sock, att_packet, sizeof(att_packet));

    if (ret == 0) {
        // Aspetta un po' come in Python
        usleep(100000); // 0.1 sec
    }

    return ret;
}

int send_vibration_command(int sock, uint16_t handle, uint8_t preset_id, uint8_t intensity) {
    uint8_t rumble_cmd[8] = {
        0x50,
        0x50 | (rumble_counter & 0x0F),
        (intensity > 0) ? 0x01 : 0x00,
        preset_id,
        0x00, 0x00, 0x00, 0x00
    };

    rumble_counter = (rumble_counter + 1) & 0x0F;

    // Pacchetto ATT WRITE_CMD senza risposta
    uint8_t att_packet[11] = {0x52, handle & 0xFF, (handle >> 8) & 0xFF};
    for (int i = 0; i < 8; i++) att_packet[3+i] = rumble_cmd[i];

    return att_send(sock, att_packet, sizeof(att_packet));
}


// Funzione per vibrazione con ampiezza (per forza bruta/rumble motor)
int send_vibration_amplitude(int sock, uint16_t handle, uint8_t left_amp, uint8_t right_amp) {
    // Per GameCube controller, usa un formato specifico
    // Formato: 0x10 per vibrazione + ampiezza
    uint8_t rumble_cmd[8] = {
        0x10,                    // Tipo comando vibrazione
        rumble_counter++ & 0xFF, // Contatore
        left_amp,               // Ampiezza sinistra
        right_amp,              // Ampiezza destra
        0x00, 0x00, 0x00, 0x00  // Padding
    };

    uint8_t att_packet[3 + 8] = {
        ATT_OP_WRITE_CMD,
        handle & 0xFF,
        (handle >> 8) & 0xFF
    };

    memcpy(&att_packet[3], rumble_cmd, 8);

    if (debug_mode) {
        printf("[VIB] Ampiezza: L=%d, R=%d\n", left_amp, right_amp);
    }

    return att_send(sock, att_packet, sizeof(att_packet));
}

void* vibration_interceptor_thread(void* arg) {
    printf("[VIB] Thread intercettazione vibrazione avviato\n");

    sleep(2);

    char event_path[64];
    int event_fd = -1;
    int max_attempts = 10;
    int attempt = 0;

    for (attempt = 0; attempt < max_attempts && controller.vib_running && running; attempt++) {
        for (int i = 0; i < 32; i++) {
            char sys_path[256];
            char name[256] = "Unknown";

            sprintf(sys_path, "/sys/class/input/event%d/device/name", i);
            int fd = open(sys_path, O_RDONLY);
            if (fd >= 0) {
                ssize_t len = read(fd, name, sizeof(name) - 1);
                close(fd);

                if (len > 0) {
                    name[len] = '\0';
                    char* newline = strchr(name, '\n');
                    if (newline) *newline = '\0';

                    if (strstr(name, "Nintendo GameCube Controller") != NULL) {
                        sprintf(event_path, "/dev/input/event%d", i);
                        printf("[VIB] Tentativo apertura %s (%s)\n", event_path, name);

                        // Apri in LETTURA E SCRITTURA per FF
                        event_fd = open(event_path, O_RDWR | O_NONBLOCK);
                        if (event_fd >= 0) {
                            printf("[VIB] ✅ Dispositivo aperto: %s\n", event_path);
                            break;
                        } else {
                            printf("[VIB] ❌ Errore apertura: %s\n", strerror(errno));
                        }
                    }
                }
            }
        }

        if (event_fd >= 0) break;

        printf("[VIB] Tentativo %d/%d fallito, riprovo...\n", attempt + 1, max_attempts);
        sleep(1);
    }

    if (event_fd < 0) {
        printf("[VIB] ❌ Impossibile aprire dispositivo\n");
        return NULL;
    }

    // Verifica capacità FF
    unsigned long features[4];
    memset(features, 0, sizeof(features));

    if (ioctl(event_fd, EVIOCGBIT(EV_FF, sizeof(features)), features) < 0) {
        printf("[VIB] ❌ Errore lettura capacità FF\n");
        close(event_fd);
        return NULL;
    }

    int has_rumble = 0;
    for (int i = 0; i < FF_MAX; i++) {
        if (features[i / (8 * sizeof(unsigned long))] & (1UL << (i % (8 * sizeof(unsigned long))))) {
            if (i == FF_RUMBLE) {
                has_rumble = 1;
                printf("[VIB] ✅ Supporta FF_RUMBLE\n");
            }
        }
    }

    if (!has_rumble) {
        printf("[VIB] ⚠️ FF_RUMBLE non supportato\n");
    }

    printf("[VIB] ✅ Monitoraggio attivo su %s\n", event_path);

    struct input_event ev;
    int consecutive_errors = 0;
    const int max_consecutive_errors = 10;

    while (controller.vib_running && running) {
        ssize_t n = read(event_fd, &ev, sizeof(ev));

        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                usleep(10000);
                consecutive_errors = 0;
                continue;
            }

            consecutive_errors++;
            if (consecutive_errors >= max_consecutive_errors) {
                printf("[VIB] ❌ Troppi errori consecutivi\n");
                break;
            }

            perror("[VIB] read");
            usleep(100000);
            continue;
        }

        consecutive_errors = 0;

        if (n != sizeof(ev)) continue;

        // IMPORTANTE: Filtra SOLO eventi EV_FF e EV_UINPUT
        // NON processare EV_KEY, EV_ABS, EV_REL, ecc.
        if (ev.type != EV_FF && ev.type != EV_UINPUT) {
            // Ignora tutti gli altri eventi (pulsanti, stick, trigger)
            continue;
        }

        if (debug_mode) {
            printf("[VIB] Event ricevuto: type=%d, code=%d, value=%d\n",
                   ev.type, ev.code, ev.value);
        }

        // Cattura SOLO eventi di force feedback
        if (ev.type == EV_FF) {
            printf("[VIB] ⚡ FF EVENT! code=%d, value=%d\n", ev.code, ev.value);

            uint8_t intensity = 0;

            if (ev.value > 0) {
                // Scala da 0-65535 a 0-255
                intensity = (ev.value > 32767) ? 255 : ((ev.value * 255) / 32767);
                if (intensity < 20) intensity = 20;
            }

            printf("[VIB] Intensity: %d → %d\n", ev.value, intensity);

            if (controller.command_handle != 0 && controller.sock > 0) {
                if (intensity > 0) {
                    printf("[VIB] 📤 Invio vibrazione: %d\n", intensity);
                    int ret = send_vibration_command(controller.sock,
                                                    controller.command_handle,
                                                    0, intensity);
                    if (ret < 0) {
                        printf("[VIB] ⚠️ Errore invio vibrazione\n");
                    }
                    controller.last_vibration_intensity = intensity;
                } else {
                    printf("[VIB] 📤 Spegni vibrazione\n");
                    send_vibration_command(controller.sock,
                                         controller.command_handle, 3, 0);
                    controller.last_vibration_intensity = 0;
                }
            }
        } else if (ev.type == EV_UINPUT) {
            printf("[VIB] UINPUT event: code=%d, value=%d\n", ev.code, ev.value);
        }
    }

    close(event_fd);
    printf("[VIB] Thread terminato\n");
    return NULL;
}

int start_vibration_interceptor(void) {
    if (controller.command_handle == 0) {
        printf("[VIB] ❌ Nessun handle comandi trovato, impossibile inviare vibrazione\n");
        return -1;
    }

    controller.vib_running = 1;

    if (pthread_create(&controller.vib_thread, NULL, vibration_interceptor_thread, NULL) != 0) {
        perror("pthread_create");
        controller.vib_running = 0;
        return -1;
    }

    printf("[VIB] ✅ Intercettazione vibrazione avviata\n");
    return 0;
}

void stop_vibration_interceptor(void) {
    controller.vib_running = 0;

    if (controller.vib_thread) {
        pthread_join(controller.vib_thread, NULL);
        controller.vib_thread = 0;
    }

    // Spegni la vibrazione se era attiva
    if (controller.command_handle != 0 && controller.last_vibration_intensity > 0) {
        send_vibration_command(controller.sock, controller.command_handle, 3, 0);
    }

    printf("[VIB] Intercettazione fermata\n");
}

int play_vibration_preset(int sock, uint16_t handle, uint8_t preset_id) {
    return send_vibration_command(sock, handle, preset_id, 255);
}

int enable_notifications(int sock) {
    if (controller.input_cccd_handle == 0) {
        printf("❌ CCCD non valido\n");
        return -1;
    }

    uint8_t req[5] = {
        ATT_OP_WRITE_REQ,
        controller.input_cccd_handle & 0xFF,
        (controller.input_cccd_handle >> 8) & 0xFF,
        0x01, 0x00
    };

    printf("🔔 Abilito notifiche...\n");
    if (att_send(sock, req, 5) < 0)
        return -1;

    uint8_t resp[256];
    int len = att_recv(sock, resp, sizeof(resp));
    if (len < 0)
        return -1;

    if (resp[0] == ATT_OP_WRITE_RESP) {
        printf("✅ Notifiche abilitate\n");
        return 0;
    } else if (resp[0] == ATT_OP_ERROR_RESP) {
        printf("❌ Errore: 0x%02x\n", resp[4]);
        return -1;
    }
    return -1;
}

int discover_output_characteristic(int sock) {
    printf("🔍 Ricerca caratteristica OUTPUT per comandi...\n");

    // UUID Output caratteristica Nintendo (diverso da INPUT!)
    static const uint8_t NINTENDO_OUTPUT_UUID[16] = {
        0xd3, 0x7f, 0xdf, 0x09, 0x8f, 0x11, 0x8f, 0x82,  // Nota: d3 invece di d2
        0xad, 0x49, 0xfe, 0x89, 0xbe, 0xe9, 0x7d, 0xab
    };

    uint16_t start = controller.nintendo_service_start;
    uint16_t end = controller.nintendo_service_end;

    while (start <= end) {
        uint8_t req[7] = {
            ATT_OP_READ_BY_TYPE_REQ,
            start & 0xFF, (start >> 8) & 0xFF,
            end & 0xFF, (end >> 8) & 0xFF,
            0x03, 0x28
        };

        if (att_send(sock, req, 7) < 0)
            break;

        uint8_t resp[512];
        int len = att_recv(sock, resp, sizeof(resp));

        if (len <= 0 || resp[0] == ATT_OP_ERROR_RESP)
            break;
        if (resp[0] != ATT_OP_READ_BY_TYPE_RESP)
            break;

        int pair_len = resp[1];
        int num_pairs = (len - 2) / pair_len;

        for (int i = 0; i < num_pairs; i++) {
            uint8_t *data = &resp[2 + i * pair_len];
            uint8_t properties = data[2];
            uint16_t value_handle = data[3] | (data[4] << 8);

            if (pair_len > 5) {
                uint8_t *uuid = &data[5];
                int uuid_len = pair_len - 5;

                // Stampa TUTTI gli UUID per debug
                printf("Handle 0x%04x: UUID ", value_handle);
                for (int j = 0; j < uuid_len; j++) {
                    printf("%02x", uuid[j]);
                }
                printf(" prop=0x%02x\n", properties);

                // Cerca OUTPUT UUID
                if (uuid_len == 16 && memcmp(uuid, NINTENDO_OUTPUT_UUID, 16) == 0) {
                    controller.command_handle = value_handle;
                    printf("✅ OUTPUT trovato: 0x%04x\n", value_handle);
                    return 0;
                }

                // Cerca anche caratteristiche con proprietà WRITE_NO_RESPONSE
                if ((properties & 0x04) && !(properties & 0x10)) {
                    printf("  👉 Possibile OUTPUT (WRITE_NO_RESP)\n");
                }
            }
        }

        if (num_pairs > 0) {
            uint8_t *last_data = &resp[2 + (num_pairs - 1) * pair_len];
            uint16_t last_handle = last_data[0] | (last_data[1] << 8);
            start = last_handle + 1;
        } else {
            break;
        }

        usleep(10000);
    }

    return -1;
}

int test_all_write_handles(int sock, uint8_t player_id) {
    printf("\n🔍 Test di TUTTI gli handle WRITE con comando LED...\n");

    for (int i = 0; i < controller.num_write_handles; i++) {
        uint16_t handle = controller.write_handles[i].handle;
        uint8_t props = controller.write_handles[i].properties;

        printf("\n--- Test handle #%d: 0x%04x (prop: 0x%02x) ---\n", i+1, handle, props);

        if (send_led_command(sock, handle, player_id) == 0) {
            printf("✅ Comando inviato a 0x%04x\n", handle);

            // Attendi un attimo per vedere se i LED cambiano
            sleep(2);

            // Chiedi all'utente se ha funzionato
            printf("💡 I LED hanno cambiato? (s/n): ");
            fflush(stdout);

            char response[10];
            if (fgets(response, sizeof(response), stdin)) {
                if (response[0] == 's' || response[0] == 'S') {
                    printf("🎯 TROVATO! Handle comandi: 0x%04x\n", handle);
                    controller.command_handle = handle;
                    return 0;
                }
            }
        } else {
            printf("❌ Errore invio a 0x%04x\n", handle);
        }
    }

    printf("\n❌ Nessun handle funzionante trovato\n");
    return -1;
}

void flush_input(int sock) {
    uint8_t buf[512];
    int flags = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, flags | O_NONBLOCK);
    while (recv(sock, buf, sizeof(buf), 0) > 0);
    fcntl(sock, F_SETFL, flags);
}



void process_gc_stick(uint16_t x_raw, uint16_t y_raw, int *out_x, int *out_y, int debug) {
    // Valori REALI che il tuo controller raggiunge effettivamente
    const int CENTER = 1998;
    const int MIN_VAL = 959;   // Valore minimo reale raggiunto a sinistra
    const int MAX_VAL = 3037;  // Valore massimo simmetrico (1998 + 1039)
    const int MAX_OUT = 32767;
    const float DEADZONE = 0.08f;  // 8% deadzone radiale

    // Range simmetrico dal centro
    const int RANGE = 1039;  // 1998 - 959 = 1039

    // 1. Normalizza i valori raw a [-1.0, +1.0] usando il range simmetrico
    float x, y;
    x = (float)(x_raw - CENTER) / RANGE;
    y = (float)(y_raw - CENTER) / RANGE;

    // 2. Clamp a [-1.0, +1.0]
    if (x > 1.0f) x = 1.0f;
    if (x < -1.0f) x = -1.0f;
    if (y > 1.0f) y = 1.0f;
    if (y < -1.0f) y = -1.0f;

    // 3. Inversione Y (coordinate schermo vs stick)
    y = -y;

    // DEBUG: Stampa sempre quando lo stick è spinto oltre il 50%
    float mag_before_deadzone = sqrtf(x*x + y*y);
    if (mag_before_deadzone > 0.5f || debug) {
        printf("🔍 RAW:(%4d,%4d) → NORM:(%+.3f,%+.3f) MAG:%.3f\n",
               x_raw, y_raw, x, y, mag_before_deadzone);
    }

    // 4. Calcola magnitudine (distanza dal centro)
    float mag = mag_before_deadzone;

    // 5. Applica deadzone radiale
    if (mag < DEADZONE) {
        *out_x = 0;
        *out_y = 0;
        if (debug) {
            printf("RAW:(%4d,%4d) DEADZONE → OUT:(0,0)\n", x_raw, y_raw);
        }
        return;
    }

    // 6. Rescaling oltre la deadzone
    // Trasforma [DEADZONE, 1.0] in [0.0, 1.0] mantenendo la magnitudine massima
    float mag_rescaled = (mag - DEADZONE) / (1.0f - DEADZONE);

    // Clamp per sicurezza
    if (mag_rescaled > 1.0f) {
        mag_rescaled = 1.0f;
    }

    // Applica la nuova magnitudine mantenendo la direzione originale
    float direction_x = x / mag;
    float direction_y = y / mag;

    x = direction_x * mag_rescaled;
    y = direction_y * mag_rescaled;

    // 7. Converti a coordinate intere [-32767, +32767]
    *out_x = (int)(x * MAX_OUT);
    *out_y = (int)(y * MAX_OUT);

    // 8. Clamp finale per sicurezza
    if (*out_x > MAX_OUT) *out_x = MAX_OUT;
    if (*out_x < -MAX_OUT) *out_x = -MAX_OUT;
    if (*out_y > MAX_OUT) *out_y = MAX_OUT;
    if (*out_y < -MAX_OUT) *out_y = -MAX_OUT;

    // Debug output completo
    if (debug) {
        printf("RAW:(%4d,%4d) NORM:(%+.3f,%+.3f) MAG:%.3f→%.3f OUT:(%+6d,%+6d)\n",
               x_raw, y_raw,
               direction_x, direction_y,
               mag, mag_rescaled,
               *out_x, *out_y);
    }
}


void parse_and_emit_input(uint8_t *data, size_t len, int uinput_fd) {
    if (len < 22) return;

    uint64_t buttons = 0;
    for (int i = 0; i < 6; i++) {
        buttons = (buttons << 8) | data[3 + i];
    }

    static int frame = 0;
    frame++;

    emit_event(uinput_fd, EV_KEY, BTN_A, (buttons & 0x000800000000ULL) ? 1 : 0);
    emit_event(uinput_fd, EV_KEY, BTN_B, (buttons & 0x000400000000ULL) ? 1 : 0);
    emit_event(uinput_fd, EV_KEY, BTN_X, (buttons & 0x000200000000ULL) ? 1 : 0);
    emit_event(uinput_fd, EV_KEY, BTN_Y, (buttons & 0x000100000000ULL) ? 1 : 0);
    emit_event(uinput_fd, EV_KEY, BTN_TR, (buttons & 0x008000000000ULL) ? 1 : 0);
    emit_event(uinput_fd, EV_KEY, BTN_TL, (buttons & 0x000000800000ULL) ? 1 : 0);
    emit_event(uinput_fd, EV_KEY, BTN_SELECT, (buttons & 0x000001000000ULL) ? 1 : 0);
    emit_event(uinput_fd, EV_KEY, BTN_START, (buttons & 0x000002000000ULL) ? 1 : 0);
    emit_event(uinput_fd, EV_KEY, BTN_MODE, (buttons & 0x000010000000ULL) ? 1 : 0);

    int zl = (buttons & 0x000000400000ULL) ? 1 : 0;
    int zr = (buttons & 0x004000000000ULL) ? 1 : 0;
    emit_event(uinput_fd, EV_KEY, BTN_THUMBL, zl);
    emit_event(uinput_fd, EV_KEY, BTN_THUMBR, zr);

    int dpad_x = 0, dpad_y = 0;
    if (buttons & 0x000000080000ULL) dpad_x = -1;
    if (buttons & 0x000000040000ULL) dpad_x = 1;
    if (buttons & 0x000000020000ULL) dpad_y = -1;
    if (buttons & 0x000000010000ULL) dpad_y = 1;
    emit_event(uinput_fd, EV_ABS, ABS_HAT0X, dpad_x);
    emit_event(uinput_fd, EV_ABS, ABS_HAT0Y, dpad_y);

    if (len >= 16) {
        uint16_t lx_raw = data[10] | ((data[11] & 0x0F) << 8);
        uint16_t ly_raw = (data[12] << 4) | ((data[11] & 0xF0) >> 4);
        uint16_t rx_raw = data[13] | ((data[14] & 0x0F) << 8);
        uint16_t ry_raw = (data[15] << 4) | ((data[14] & 0xF0) >> 4);

        int lx, ly, rx, ry;
        process_gc_stick(lx_raw, ly_raw, &lx, &ly, (frame % 60 == 0));
        process_gc_stick(rx_raw, ry_raw, &rx, &ry, 0);

        emit_event(uinput_fd, EV_ABS, ABS_X, lx);
        emit_event(uinput_fd, EV_ABS, ABS_Y, ly);
        emit_event(uinput_fd, EV_ABS, ABS_RX, rx);
        emit_event(uinput_fd, EV_ABS, ABS_RY, ry);
    }

    if (len >= 62) {
        uint8_t lt_raw = data[60];
        uint8_t rt_raw = data[61];
        int lt = (lt_raw * 255) / 235;
        int rt = (rt_raw * 255) / 235;
        if (lt < 45) lt = 0;
        if (rt < 45) rt = 0;
        if (lt > 255) lt = 255;
        if (rt > 255) rt = 255;

        float lt_norm = powf((float)lt / 255.0f, 1.3f);
        float rt_norm = powf((float)rt / 255.0f, 1.3f);
        lt = (int)(lt_norm * 255);
        rt = (int)(rt_norm * 255);

        emit_event(uinput_fd, EV_ABS, ABS_Z, lt);
        emit_event(uinput_fd, EV_ABS, ABS_RZ, rt);
    }

    sync_gamepad(uinput_fd);
}

void input_loop(int sock, int uinput_fd) {
    uint8_t buf[512];
    printf("\n🎮 Controller attivo! CTRL+C per uscire\n\n");

    while (running) {
        int len = att_recv(sock, buf, sizeof(buf));
        if (len < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (len == 0) {
            printf("Disconnesso\n");
            break;
        }
        if (buf[0] == ATT_OP_HANDLE_VAL_NOT) {
            uint16_t handle = buf[1] | (buf[2] << 8);
            if (handle == controller.input_handle) {
                parse_and_emit_input(&buf[3], len - 3, uinput_fd);
            }
        }
    }
}

int main(int argc, char *argv[]) {
    int player_id = 1;
    int vibrate_test = 0;

    if (argc < 2 || argc > 4) {
        printf("Uso: %s <MAC> [PLAYER_ID] [--vibrate]\n", argv[0]);
        printf("Es: %s 94:8E:6D:18:BB:64 1\n", argv[0]);
        printf("Es: %s 94:8E:6D:18:BB:64 1 --vibrate\n", argv[0]);
        return 1;
    }

    if (argc >= 3) {
        player_id = atoi(argv[2]);
        if (player_id < 1 || player_id > 8) {
            printf("❌ Player ID: 1-8\n");
            return 1;
        }
    }

    if (argc == 4) {
        if (strcmp(argv[3], "--vibrate") == 0) {
            vibrate_test = 1;
        }
    }

    controller.player_id = player_id;
    signal(SIGINT, signal_handler);

    printf("=== Nintendo GameCube Controller Driver ===\n");
    printf("Player ID: %d\n", player_id);

    // Crea virtual gamepad
    controller.uinput_fd = create_virtual_gamepad();
    if (controller.uinput_fd < 0) {
        return 1;
    }

    pthread_t ff_thread;
    pthread_create(&ff_thread, NULL, ff_handler_thread, NULL);

    sleep(1);

    // Connetti al controller
    controller.sock = socket(AF_BLUETOOTH, SOCK_SEQPACKET, BTPROTO_L2CAP);
    if (controller.sock < 0) {
        perror("socket");
        goto cleanup;
    }

    struct sockaddr_l2 loc_addr = {0};
    loc_addr.l2_family = AF_BLUETOOTH;
    bacpy(&loc_addr.l2_bdaddr, BDADDR_ANY);
    loc_addr.l2_bdaddr_type = BDADDR_LE_PUBLIC;
    loc_addr.l2_cid = htobs(4);

    if (bind(controller.sock, (struct sockaddr *)&loc_addr, sizeof(loc_addr)) < 0) {
        perror("bind");
        goto cleanup;
    }

    struct sockaddr_l2 addr = {0};
    addr.l2_family = AF_BLUETOOTH;
    str2ba(argv[1], &addr.l2_bdaddr);
    addr.l2_bdaddr_type = BDADDR_LE_PUBLIC;
    addr.l2_cid = htobs(4);

    printf("Connessione a %s...\n", argv[1]);
    if (connect(controller.sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        printf("PUBLIC fallito, provo RANDOM...\n");
        close(controller.sock);

        controller.sock = socket(AF_BLUETOOTH, SOCK_SEQPACKET, BTPROTO_L2CAP);
        if (controller.sock < 0) {
            perror("socket");
            goto cleanup;
        }

        if (bind(controller.sock, (struct sockaddr *)&loc_addr, sizeof(loc_addr)) < 0) {
            perror("bind");
            goto cleanup;
        }

        addr.l2_bdaddr_type = BDADDR_LE_RANDOM;

        if (connect(controller.sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
            perror("connect");
            goto cleanup;
        }
    }

    printf("✅ Connesso!\n\n");
    controller.connected = 1;

    controller.mtu = exchange_mtu(controller.sock);
    if (controller.mtu < 0)
        goto cleanup;

    // Configurazione riconnessione
    reconnect_config_t config = {
        .player_id = player_id,
        .check_interval_sec = 1,     // Controlla ogni 1 secondo
        .reconnect_delay_sec = 5     // Attendi 5 sec prima di riconnettersi
    };
    strncpy(config.mac_address, argv[1], sizeof(config.mac_address) - 1);

    printf("cerco caratteristiche\n");
    if (!auto_discover_characteristics(controller.sock)) {
        // Fallback al metodo manuale se auto-discovery fallisce
        printf("⚠️ Auto-discovery fallita, uso metodo manuale\n");
        if (discover_nintendo_service(controller.sock) < 0)
            goto cleanup;

        if (discover_all_characteristics(controller.sock) < 0)
            goto cleanup;
    }


    find_write_with_response_handles(controller.sock);

    analyze_write_handles();

    if (enable_notifications(controller.sock) < 0)
        goto cleanup;

    if (controller.num_write_handles > 0) {
        printf("\n🔍 Trovati %d handle WRITE, li testo tutti...\n",
            controller.num_write_handles);
        test_all_write_handles(controller.sock, player_id);
    }


    start_vibration_threads();

    // Test vibrazione se richiesto
    if (vibrate_test && controller.command_handle != 0) {
        printf("\n🔊 Test vibrazione...\n");
        send_vibration_command(controller.sock, controller.command_handle, 0, 255);
        sleep(2);
        send_vibration_command(controller.sock, controller.command_handle, 3, 0);
        printf("Test vibrazione completato\n");
        goto cleanup;
    }

    maintain_connection_with_input_loop(&config, default_reconnect_handler);

    sleep(1);
    flush_input(controller.sock);

    printf("\n🎮 Avvio input loop...\n\n");
    input_loop(controller.sock, controller.uinput_fd);

cleanup:
    printf("\nPulizia...\n");

    // Ferma intercettazione vibrazione
    stop_vibration_interceptor();

    // Spegni LED se trovato
    if (controller.command_handle != 0) {
        uint8_t cmd[4] = {ATT_OP_WRITE_CMD,
                         controller.command_handle & 0xFF,
                         (controller.command_handle >> 8) & 0xFF,
                         0x00};
        att_send(controller.sock, cmd, 4);
        printf("LED spenti\n");

        // Spegni vibrazione
        send_vibration_command(controller.sock, controller.command_handle, 3, 0);
    }

    if (controller.uinput_fd >= 0) {
        ioctl(controller.uinput_fd, UI_DEV_DESTROY);
        close(controller.uinput_fd);
    }
    if (controller.sock >= 0)
        close(controller.sock);

    printf("Arrivederci!\n");
    return 0;
}
