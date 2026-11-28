#include "voice.h"
#include "root_ca.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef VOICE_SENSORS
#include "sensors/sensors.h"
#endif

static bool playback_done;
static int socket_open_result;
static enum { MIC_IDLE, MIC_ACTIVE, MIC_SAVED, MIC_FAILED } mic_state;
static uint32_t mic_began, mic_limit;
static void mic_poll(void);
#ifdef VOICE_XZ_MQTT
void mic_service(void) { mic_poll(); }
static int udp_open_result;
static bool udp_closed;
#endif
static bool saw_open_result(const char *line) {
#ifdef VOICE_XZ_MQTT
    if (!strncmp(line, "+QIOPEN: 9,", 11)) {
        udp_open_result = !strcmp(line + 11, "0") ? 1 : -1;
        return true;
    }
    if (!strcmp(line, "+QIURC: \"closed\",9"))
        udp_closed = true;
#endif
    const char prefix[]="+QSSLOPEN: 10,";
    if (strncmp(line,prefix,sizeof prefix-1)) return false;
    socket_open_result=!strcmp(line+sizeof prefix-1,"0") ? 1 : -1;
    return true;
}
static uint32_t play_ended;
uint32_t playback_end_ms(void) { return play_ended; }
static bool socket_closed, rx_hint;
static bool send_buffer_full;
#ifdef VOICE_XIAOZHI
#define ROOT_FILE "UFS:xz_root.pem"
static uint8_t socket_buffer[4096];
#else
#define ROOT_FILE "UFS:va_root.pem"
static uint8_t socket_buffer[32768];
#endif
static size_t socket_pos, socket_end;

static int get_byte(uint32_t until) {
    do {
        int b = modem_byte();
        if (b >= 0)
            return b;
        pause_ms(1);
    } while ((int32_t)(until - now_ms()) > 0);
    return -1;
}
static bool get_line(char *dst, size_t cap, uint32_t until) {
    size_t len = 0;
    while (true) {
        int b = get_byte(until);
        if (b < 0)
            return false;
        if (b == '\n') {
            dst[len] = 0;
            return true;
        }
        if (b != '\r') {
            if (len + 1 >= cap)
                return false;
            dst[len++] = (char)b;
        }
    }
}
static void send_cmd(const char *s) {
    modem_write(s, strlen(s));
    modem_write("\r", 1);
}
static void observe_urc(const char *line) {
        saw_open_result(line);
        if (!strcmp(line, "+QAUDPLAY: 0")) {
            playback_done = true;
            play_ended = now_ms();
        }
        if (!strcmp(line, "+QSSLURC: \"closed\",10"))
            socket_closed = true;
        if (!strncmp(line, "+QSSLURC: \"recv\",10", sizeof("+QSSLURC: \"recv\",10") - 1))
            rx_hint = true;
}
static bool wait_line(const char *prefix, char *out, size_t cap, unsigned ms) {
    uint32_t until = now_ms() + ms;
    char line[320];
    while (get_line(line, sizeof line, until)) {
        observe_urc(line);
        if (!strcmp(line, "SEND FAIL")) {
            send_buffer_full = true;
            return false;
        }
        if (!strcmp(line, "ERROR") || !strncmp(line, "+CME ERROR", 10))
            return false;
        if (!strncmp(line, prefix, strlen(prefix))) {
            if (out) {
                if (strlen(line) >= cap)
                    return false;
                strcpy(out, line);
            }
            return true;
        }
        if ((int32_t)(until - now_ms()) <= 0)
            break;
    }
    return false;
}
bool at_ok(const char *cmd, unsigned ms) {
    send_cmd(cmd);
    return wait_line("OK", NULL, 0, ms);
}
#ifdef VOICE_SENSORS
/* Called only by the voice task between complete modem transactions. */
int sensor_at_query(const char *cmd,const char *prefix,void (*row)(char *,void *),void *ctx) {
    char line[320];
    size_t len=strlen(prefix);
    send_cmd(cmd);
    uint32_t until=now_ms()+1000;
    while (get_line(line,sizeof line,until)) {
        observe_urc(line);
        if (!strcmp(line,"OK")) return 0;
        if (!strcmp(line,"ERROR")) return -1;
        if (!strncmp(line,"+CME ERROR:",11)) {
            int code=atoi(line+11);
            return code>0?code:-1;
        }
        if (row && !strncmp(line,prefix,len)) row(line+len,ctx);
        else if (row && line[0]=='$' && !strcmp(prefix,"+QGPSGNMEA: ")) row(line,ctx);
        if ((int32_t)(until-now_ms())<=0) break;
    }
    return -1;
}
#endif
static bool prefixed(const char *cmd, const char *prefix, char *line, size_t cap, unsigned ms) {
    send_cmd(cmd);
    return wait_line(prefix, line, cap, ms) && wait_line("OK", NULL, 0, ms);
}
#ifdef VOICE_WAKE
static int speaker_level = -1, speaker_max;
static uint32_t probe_at;
static bool read_volume(void) {
    char line[48];
    if (!prefixed("AT+CLVL?", "+CLVL:", line, sizeof line, 500)) return false;
    char *end;
    int value = (int)strtol(line + 6, &end, 10);
    if (end == line + 6 || *end || value < 0 || value > speaker_max) return false;
    speaker_level = value;
    display_volume((100 * value + speaker_max/2) / speaker_max);
    snprintf(line, sizeof line, "SPEAKER VOLUME %d/%d", value, speaker_max);
    log_line(line);
    return true;
}
static bool set_level(int level) {
    if (speaker_level < 0) return false;
    if (level == speaker_level) return true;
    char cmd[32];
    snprintf(cmd, sizeof cmd, "AT+CLVL=%d", level);
    bool accepted = at_ok(cmd, 500);
    bool confirmed = read_volume();
    if (!confirmed) speaker_level = -1;
    if (accepted && confirmed && speaker_level == level) return true;
    log_line("SPEAKER VOLUME WRITE FAILED");
    return false;
}
int speaker_set_percent(int percent) {
    if (percent < 0 || percent > 100 || !set_level((percent * speaker_max + 50) / 100)) return -1;
    return (100 * speaker_level + speaker_max/2) / speaker_max;
}
void speaker_service(void) {
#ifdef VOICE_OFFICIAL_LCD
    display_service();
#endif
    if (speaker_level < 0) {
        if (probe_at && now_ms() - probe_at < 5000) return;
        probe_at = now_ms();
        char line[80];
        if (!prefixed("AT+CLVL=?", "+CLVL:", line, sizeof line, 500)) return;
        speaker_max = 0;
        for (char *p = line + 6; *p;) {
            if (*p >= '0' && *p <= '9') {
                int n = (int)strtol(p, &p, 10);
                if (n > speaker_max) speaker_max = n;
            } else ++p;
        }
        if (!speaker_max || speaker_max > 100 || !read_volume()) return;
    }
    int steps = take_volume_steps();
    if (steps) {
        int level = speaker_level + steps;
        if (level < 0) level = 0;
        if (level > speaker_max) level = speaker_max;
        set_level(level);
    }
}
#endif
#ifdef VOICE_XIAOZHI
static unsigned audio_rate;
static bool rate_initialized;
static bool fast_uart;

static bool verify_rate(unsigned rate) {
    char expected[40], received[48];
    snprintf(expected,sizeof expected,"+CBAUD: %u",rate);
    return prefixed("AT+CBAUD?",expected,received,sizeof received,300) && !strcmp(received,expected);
}
static bool switch_uart(unsigned rate) {
    char cmd[40];
    snprintf(cmd,sizeof cmd,"AT+CBAUD=%u",rate);
    send_cmd(cmd);
    /* Some firmware revisions switch before the entire OK reaches the MCU. */
    wait_line("OK",NULL,0,320);
    pause_ms(25);
    modem_uart_rate(rate);
    return verify_rate(rate) || verify_rate(rate);
}
bool audio_link_end(void) {
    if (!fast_uart) return true;
    if (!switch_uart(115200)) {
        log_line("XZ UART RESTORE FAILED");
        return false;
    }
    fast_uart=false;
    log_line("XZ UART IDLE 115200");
    return true;
}
bool audio_link_begin(void) {
    if (!rate_initialized) {
        audio_rate = modem_has_reference_clock() ? 460800 : 230400;
        rate_initialized = true;
    }
    for (; audio_rate>=230400; audio_rate/=2) {
        if (switch_uart(audio_rate)) {
            char msg[48];
            snprintf(msg,sizeof msg,"XZ UART AUDIO %u",audio_rate);
            log_line(msg);
            fast_uart=true;
            return true;
        }
        fast_uart=true;
        if (!audio_link_end()) return false;
    }
    log_line("XZ UART AUDIO 115200");
    return true;
}
#endif
static bool copy_raw(void *dst, unsigned n) {
    uint8_t *p = dst;
    uint32_t until = now_ms() + 4000;
    while (n--) {
        int c = get_byte(until);
        if (c < 0)
            return false;
        *p++ = (uint8_t)c;
    }
    return true;
}
int file_open(const char *path, unsigned mode) {
    char cmd[100], line[48];
    snprintf(cmd, sizeof cmd, "AT+QFOPEN=\"%s\",%u", path, mode);
    if (!prefixed(cmd, "+QFOPEN: ", line, sizeof line, 3000))
        return -1;
    return atoi(line + 9);
}
void file_close(int fd) {
    char cmd[32];
    snprintf(cmd, sizeof cmd, "AT+QFCLOSE=%d", fd);
    at_ok(cmd, 2000);
}
int file_read_begin(int fd, unsigned n) {
    char cmd[48], line[48];
    snprintf(cmd, sizeof cmd, "AT+QFREAD=%d,%u", fd, n);
    send_cmd(cmd);
    if (!wait_line("CONNECT ", line, sizeof line, 3000))
        return -1;
    unsigned count = strtoul(line + 8, NULL, 10);
    return count <= n ? (int)count : -1;
}
int file_read_finish(void *buf, unsigned count) {
    if (!copy_raw(buf, count) || !wait_line("OK", NULL, 0, 3000))
        return -1;
    return (int)count;
}
int file_read(int fd, void *buf, unsigned n) {
    int count=file_read_begin(fd,n);
    return count<0 ? -1 : file_read_finish(buf,(unsigned)count);
}
static bool write_prompt(int fd, unsigned n) {
    char cmd[64];
    snprintf(cmd, sizeof cmd, "AT+QFWRITE=%d,%u,5", fd, n);
    send_cmd(cmd);
    return wait_line("CONNECT", NULL, 0, 2000);
}
static bool write_ack(unsigned n) {
    char line[64];
    if (!wait_line("+QFWRITE: ", line, sizeof line, 4000))
        return false;
    return wait_line("OK", NULL, 0, 1500) && strtoul(line + 10, NULL, 10) == n;
}
bool file_write(int fd, const void *buf, unsigned n) {
    if (!write_prompt(fd, n))
        return false;
    modem_write(buf, n);
    return write_ack(n);
}
#ifdef VOICE_XIAOZHI
bool file_write_begin(int fd, const void *buf, unsigned n) {
    if (!write_prompt(fd, n)) return false;
    modem_tx_begin(buf, n);
    return true;
}
bool file_write_finish(unsigned n) {
    bool sent = modem_tx_finish();
    bool acknowledged = write_ack(n);
    return sent && acknowledged;
}
#endif
bool file_seek_start(int fd) {
    char cmd[40];
    snprintf(cmd, sizeof cmd, "AT+QFSEEK=%d,0,0", fd);
    return at_ok(cmd, 1500);
}
static bool ensure_ca(void) {
    int fd = file_open(ROOT_FILE, 2);
    if (fd >= 0) {
        char listing[80];
        const char *prefix = "+QFLST: \"" ROOT_FILE "\",";
        bool correct_size =
            prefixed("AT+QFLST=\"" ROOT_FILE "\"", prefix, listing, sizeof listing, 1500) &&
            strtoul(listing + strlen(prefix), NULL, 10) == sizeof root_ca - 1;
        uint8_t buf[256];
        size_t at = 0;
        while (correct_size && at < sizeof root_ca - 1) {
            unsigned n = sizeof root_ca - 1 - at;
            if (n > sizeof buf)
                n = sizeof buf;
            if (file_read(fd, buf, n) != (int)n || memcmp(buf, root_ca + at, n))
                break;
            at += n;
        }
        file_close(fd);
        return at == sizeof root_ca - 1;
    }
    char cmd[64];
    snprintf(cmd, sizeof cmd, "AT+QFUPL=\"" ROOT_FILE "\",%u,10", (unsigned)sizeof root_ca - 1);
    send_cmd(cmd);
    if (!wait_line("CONNECT", NULL, 0, 2000))
        return false;
    modem_write(root_ca, sizeof root_ca - 1);
    return wait_line("OK", NULL, 0, 4000);
}
/* A reset of the STM32 leaves the modem running. Release only the handles
   reserved by this application, after consuming the entire listing. */
static bool release_stale_files(void) {
    static const char *const files[] = {MIC_WAV, REPLY_WAV, TEST_WAV, "UFS:va_delta.tmp",
#ifdef VOICE_WAKE
                                        "UFS:kw_fda8eee7.bin", "UFS:kw_sample.pcm",
#endif
#ifdef VOICE_XIAOZHI
                                        "UFS:xz_voice.wav", "UFS:xz_tail.wav", LONG_TEST_WAV, LONG_REPLY_WAV,
#endif
                                        ROOT_FILE};
    char line[192];
    int handles[12];
    unsigned count = 0;
    uint32_t until = now_ms() + 2000;
    send_cmd("AT+QFOPEN?");
    while (get_line(line, sizeof line, until)) {
        if (!strcmp(line, "OK")) {
            for (unsigned i = 0; i < count; i++)
                file_close(handles[i]);
            return true;
        }
        if (strncmp(line, "+QFOPEN: \"", 10))
            continue;
        char *name = line + 10;
        char *end = strstr(name, "\",");
        if (!end)
            continue;
        *end = 0;
        for (unsigned i = 0; i < sizeof files / sizeof files[0]; i++) {
            if (!strcmp(name, files[i]) && count < sizeof handles / sizeof handles[0]) {
                handles[count++] = atoi(end + 2);
                break;
            }
        }
    }
    return false;
}
static bool pdp_active(void) {
    char line[160];
    return prefixed("AT+QIACT?", "+QIACT: 1,1,", line, sizeof line, 2000);
}

static int registration(void) {
    char line[128];
    if (!prefixed("AT+CEREG?", "+CEREG: ", line, sizeof line, 1500))
        return -1;
    char *comma = strchr(line, ',');
    return comma ? atoi(comma + 1) : -1;
}

bool lte_online(void) {
    int reg = registration();
    return (reg == 1 || reg == 5) && pdp_active();
}

bool prepare_lte(void) {
    bool responding=at_ok("AT",1000);
#ifdef VOICE_XIAOZHI
    /* An MCU-only reset during a burst can leave the modem at the burst rate. */
    if (!responding) {
        for (unsigned rate = 460800; !responding && rate >= 230400; rate /= 2) {
            modem_uart_rate(rate);
            if (verify_rate(rate)) responding=switch_uart(115200);
        }
        modem_uart_rate(115200);
    }
#endif
    if (!responding) {
        log_line("AT NO RESPONSE");
        return false;
    }
    if (!at_ok("ATE0", 1000) || !at_ok("AT+QISDE=0", 1000))
        return false;
    int reg = registration();
    char message[64];
    snprintf(message, sizeof message, "LTE CEREG stat=%d", reg);
    log_line(message);
    if (reg != 1 && reg != 5)
        return false;
    if (!pdp_active()) {
        log_line("LTE ACTIVATING PDP cid=1");
        if (!at_ok("AT+QIACT=1", 85000) || !pdp_active())
            return false;
    }
    log_line("LTE PDP ACTIVE cid=1");
    return true;
}
bool prepare_tls(void) {
    if (!release_stale_files())
        return false;
    if (!ensure_ca()) {
        log_line("CA FILE ERROR");
        return false;
    }
    static const char *const cfg[] = {"AT+QSSLCFG=\"sslversion\",4,3",
                                      "AT+QSSLCFG=\"seclevel\",4,1",
                                      "AT+QSSLCFG=\"cacert\",4,\"" ROOT_FILE "\"",
                                      "AT+QSSLCFG=\"sni\",4,1",
                                      "AT+QSSLCFG=\"ignorelocaltime\",4,0",
                                      "AT+QSSLCFG=\"ignorecertitem\",4,0",
                                      "AT+QSSLCFG=\"ignoreinvalidcertsign\",4,0",
                                      "AT+QSSLCFG=\"ignoremulticertchainverify\",4,0"};
    for (unsigned i = 0; i < sizeof cfg / sizeof cfg[0]; i++)
        if (!at_ok(cfg[i], 2000))
            return false;
    return true;
}
static bool valid_host(const char *host) {
    return host[0] && strlen(host) <= 100 &&
           strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") == strlen(host);
}
bool tls_host_port(const char *host, unsigned port) {
    char cmd[192];
    if (!valid_host(host) || !port || port > 65535) return false;
    snprintf(cmd, sizeof cmd, "AT+QSSLOPEN=1,4,10,\"%s\",%u,0", host, port);
    /* The MCU may have reset while its reserved modem socket was still open. */
    at_ok("AT+QSSLCLOSE=10,1", 3000);
    socket_pos = socket_end = 0;
    socket_closed = false;
    rx_hint = false;
    socket_open_result=0;
    if (!at_ok(cmd,3000)) return false;
    uint32_t until=now_ms()+65000;
    while (!socket_open_result && (int32_t)(until-now_ms())>0) {
        mic_poll();
        if (modem_available()) {
            char line[192];
            if (get_line(line,sizeof line,now_ms()+250)) saw_open_result(line);
        } else pause_ms(5);
    }
    return socket_open_result==1;
}
bool tls_open(void) { return tls_host("open.bigmodel.cn"); }
bool tls_host(const char *host) { return tls_host_port(host, 443); }
#ifdef VOICE_XZ_MQTT
void udp_close(void) {
    at_ok("AT+QICLOSE=9,1", 3500);
    udp_closed = true;
}
bool udp_open(const char *host, unsigned port) {
    if (!valid_host(host) || !port || port > 65535) return false;
    udp_close();
    char cmd[160], line[96];
    snprintf(cmd, sizeof cmd, "AT+QIOPEN=1,9,\"UDP\",\"%s\",%u,0,0", host, port);
    udp_open_result = 0;
    if (!at_ok(cmd, 3000)) return false;
    uint32_t start = now_ms();
    while (!udp_open_result && now_ms() - start < 30000) {
        mic_poll();
        if (modem_available() && get_line(line, sizeof line, now_ms() + 250))
            saw_open_result(line);
        else pause_ms(2);
    }
    udp_closed = udp_open_result != 1;
    return !udp_closed;
}
bool udp_send(const void *data, unsigned len) {
    if (udp_closed || !len || len > 1460) return false;
    char cmd[40];
    snprintf(cmd, sizeof cmd, "AT+QISEND=9,%u", len);
    send_cmd(cmd);
    uint32_t until = now_ms() + 3000;
    int c;
    do { c = get_byte(until); } while (c >= 0 && c != '>');
    if (c != '>') return false;
    modem_write(data, len);
    return wait_line("SEND OK", NULL, 0, 6000);
}
int udp_read(void *data, unsigned capacity) {
    char cmd[40], line[96];
    if (udp_closed || !capacity || capacity > 1500) return -1;
    snprintf(cmd, sizeof cmd, "AT+QIRD=9,%u", capacity);
    send_cmd(cmd);
    if (!wait_line("+QIRD: ", line, sizeof line, 3000)) return -1;
    char *end;
    unsigned long n = strtoul(line + 7, &end, 10);
    if (end == line + 7 || *end || n > capacity || !copy_raw(data, n) ||
        !wait_line("OK", NULL, 0, 3000)) return -1;
    return (int)n;
}
#endif
void tls_close(void) {
    at_ok("AT+QSSLCLOSE=10,1", 3000);
    socket_closed = true;
}
static int prefetch_tls(void);
bool tls_send(const void *src, size_t n) {
    const uint8_t *p = src;
    char cmd[50];
    uint32_t start = now_ms();
    bool logged_full = false;
    while (n) {
        unsigned chunk = n > 1400 ? 1400 : n;
        snprintf(cmd, sizeof cmd, "AT+QSSLSEND=10,%u", chunk);
        send_cmd(cmd);
        uint32_t until = now_ms() + 3000;
        int b;
        do {
            b = get_byte(until);
        } while (b >= 0 && b != '>' && (int32_t)(until - now_ms()) > 0);
        if (b != '>') {
            log_line("TLS SEND PROMPT FAILED");
            return false;
        }
        modem_write(p, chunk);
        send_buffer_full = false;
        if (!wait_line("SEND OK", NULL, 0, 8000)) {
            /* SEND FAIL specifically means the modem's send buffer was full.
               Drain downlink bytes without consuming any WebSocket events.
               Other errors have ambiguous delivery and cannot be replayed. */
            if (send_buffer_full && now_ms() - start < 12000) {
                if (!logged_full) {
                    log_line("TLS BACKPRESSURE");
                    logged_full = true;
                }
                if (prefetch_tls() < 0)
                    return false;
                pause_ms(100);
                continue;
            }
            log_line("TLS SEND ACK FAILED");
            return false;
        }
        n -= chunk;
        p += chunk;
    }
    return true;
}
bool tls_announced(void) { return socket_closed || rx_hint || socket_pos < socket_end; }
int tls_buffered_byte(void) { return socket_pos < socket_end ? socket_buffer[socket_pos++] : -1; }
static int prefetch_tls(void) {
    if (socket_closed)
        return -1;
    if (socket_pos) {
        memmove(socket_buffer, socket_buffer + socket_pos, socket_end - socket_pos);
        socket_end -= socket_pos;
        socket_pos = 0;
    }
    if (sizeof socket_buffer - socket_end < 1400)
        return 0;
    char line[64];
    rx_hint = false;
    send_cmd("AT+QSSLRECV=10,1400");
    if (!wait_line("+QSSLRECV: ", line, sizeof line, 3000)) {
        log_line("TLS READ HEADER FAILED");
        return -1;
    }
    unsigned count = strtoul(line + 11, NULL, 10);
    if (count > 1400 || !copy_raw(socket_buffer + socket_end, count) ||
        !wait_line("OK", NULL, 0, 3000)) {
        log_line("TLS READ BODY FAILED");
        return -1;
    }
    socket_end += count;
    if (count == 1400)
        rx_hint = true;
    if (!count && socket_closed)
        return -1;
    return (int)count;
}
int tls_poll(void) {
    if (socket_pos == socket_end && prefetch_tls() < 0)
        return -1;
    return (int)(socket_end - socket_pos);
}
int tls_recv(void *dst, unsigned n) {
    uint32_t until = now_ms() + 45000;
    int available;
    while ((available = tls_poll()) == 0) {
        mic_poll();
        if ((int32_t)(until - now_ms()) <= 0)
            return -1;
        pause_ms(12);
    }
    if (available < 0)
        return -1;
    if (n > socket_end - socket_pos)
        n = socket_end - socket_pos;
    memcpy(dst, socket_buffer + socket_pos, n);
    socket_pos += n;
    return (int)n;
}
bool mic_start(unsigned ms) {
    if (mic_state!=MIC_IDLE) return false;
    at_ok("AT+QFDEL=\"" MIC_WAV "\"",1500);
    if (!at_ok("AT+QAUDRD=1,\"" MIC_WAV "\",13,0",2500)) return false;
    mic_began=now_ms(); mic_limit=ms; mic_state=MIC_ACTIVE;
    status("LISTENING");
    return true;
}
static void mic_poll(void) {
    if (mic_state!=MIC_ACTIVE) return;
    enum action key=next_action(0);
    bool stop=(key==BUTTON_TALK || key==TALK) && now_ms()-mic_began>350;
    if (!stop && now_ms()-mic_began<mic_limit) return;
    if (stop) log_line(key==BUTTON_TALK?"MIC STOP KEY":"MIC STOP SERIAL");
    mic_state=at_ok("AT+QAUDRD=0",4000)?MIC_SAVED:MIC_FAILED;
    if (mic_state==MIC_SAVED) {
        char line[48];
        snprintf(line,sizeof line,"MIC RECORDED %lu ms",(unsigned long)(now_ms()-mic_began));
        log_line(line);
        if (!ws_is_open() && mic_limit==6000) status("CONNECTING");
    }
}
void mic_discard(void) {
    if (mic_state==MIC_IDLE) return;
    if (mic_state==MIC_ACTIVE || mic_state==MIC_FAILED) at_ok("AT+QAUDRD=0",4000);
    at_ok("AT+QFDEL=\"" MIC_WAV "\"",1500);
    mic_state=MIC_IDLE;
}
bool record_wav(unsigned ms) {
    if (mic_state==MIC_IDLE && !mic_start(ms)) return false;
    while (mic_state==MIC_ACTIVE) {
        mic_poll();
        if (ws_is_open()) ws_service();
        pause_ms(8);
    }
    bool ok=mic_state==MIC_SAVED;
    if (ok) mic_state=MIC_IDLE;
    else mic_discard();
    return ok;
}
bool start_wav(const char *file) {
    char cmd[100];
    snprintf(cmd, sizeof cmd, "AT+QAUDPLAY=\"%s\",0", file);
    playback_done = false;
    return at_ok(cmd, 2000);
}
bool finish_wav(void) {
    uint32_t start = now_ms();
    while (!playback_done && now_ms() - start < 40000) {
        if (!ws_is_open())
            return wait_line("+QAUDPLAY: 0", NULL, 0, 40000 - (now_ms() - start));
        ws_service(); /* AT replies and audio completion URCs share USART6. */
        pause_ms(15);
    }
    return playback_done;
}
#ifdef VOICE_XIAOZHI
unsigned audio_ufs_free(void) {
    char line[64];
    if (!prefixed("AT+QFLDS=\"UFS\"", "+QFLDS: ", line, sizeof line, 2000))
        return 0;
    return strtoul(line + strlen("+QFLDS: "), NULL, 10);
}
bool local_play_done(void) { return playback_done; }
bool poll_local_play(void) {
    if (playback_done) return true;
    /* The module can return to idle without emitting an end URC on this UART. */
    if (at_ok("AT+QAUDPLAY?", 500) && playback_done) {
        log_line("XZ PLAYER IDLE CONFIRMED");
        return true;
    }
    return false;
}
bool wait_local_play(unsigned timeout) {
    uint32_t start = now_ms();
    while (!playback_done && now_ms() - start < timeout) {
#ifdef VOICE_WAKE
        speaker_service();
#endif
        if (wait_line("+QAUDPLAY: 0", NULL, 0, 250) || poll_local_play()) return true;
    }
    return playback_done;
}
#endif
bool play_wav(const char *file) {
    return start_wav(file) && finish_wav();
}
