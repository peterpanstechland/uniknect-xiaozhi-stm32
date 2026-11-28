#include "opus.h"
#include "wire.h"
#ifdef VOICE_OFFICIAL_LCD
#include "../oracle.h"
static bool app_draw_served;
#endif
#ifdef VOICE_WAKE
#include "wake.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef VOICE_SENSORS
#include "sensors/sensors.h"
#endif
#ifdef VOICE_XZ_MQTT
#include "mqtt_udp.h"
#define XZ_TRANSPORT "udp"
#else
#define XZ_TRANSPORT "websocket"
#endif

static bool online, played;
static bool fixture;
static unsigned version;
static uint32_t turn_ms, commit_ms, poll_ms;
#ifndef VOICE_XZ_MQTT
static bool waiting_pong;
static uint32_t last_event, ping_ms, ping_value;
static Message msg;
#endif
static char session[96];
static union {
    uint64_t align;
    unsigned char bytes[48000];
#ifdef VOICE_WAKE
    WakeMemory wake;
#endif
} codec;
#ifdef VOICE_WAKE
_Static_assert(sizeof(WakeMemory) <= 48000, "Wake model must fit in the idle Opus workspace");
WakeMemory *wake_memory(void) { return &codec.wake; }
#endif
static uint8_t payload[4096];
static unsigned filled, kind;

#ifdef VOICE_XZ_MQTT
#ifdef VOICE_WAKE
static bool speaker_rpc(const char *json) {
    int id = json_number(json, "payload", "id", -1);
    char method[40], value[420], reply[1250];
    if (id < 0 || json_field(json, "payload", "method", method, sizeof method) < 0)
        return true; /* notifications need no JSON-RPC response */
    const char *result;
    if (!strcmp(method,"initialize")) {
        result = "\"result\":{\"protocolVersion\":\"2024-11-05\",\"capabilities\":{\"tools\":{}},"
                 "\"serverInfo\":{\"name\":\"uniknect\",\"version\":\"1\"}}";
    } else if (!strcmp(method,"tools/list")) {
        result = "\"result\":{\"tools\":[{\"name\":\"self.audio_speaker.set_volume\","
                 "\"description\":\"Set the device speaker volume in percent\","
                 "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"volume\":{\"type\":\"integer\","
                 "\"minimum\":0,\"maximum\":100}},\"required\":[\"volume\"]}}"
#ifdef VOICE_OFFICIAL_LCD
                 ",{\"name\":\"self.divination.get_draw\",\"description\":\"抽签结果工具。读取设备屏幕当前摇签、塔罗、星座或掷筊的实际结果及解读提示。\","
                 "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}}"
#endif
#ifdef VOICE_SENSORS
                 ",{\"name\":\"self.board.get_readings\",\"description\":\"Read current physical device data. Use for ambient temperature, humidity, light, movement, shaking, GPS signal or position. Report unavailable values honestly. Request location only for a position question.\","
                 "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"view\":{\"type\":\"string\",\"enum\":[\"environment\",\"motion\",\"gnss\",\"location\"]}},\"required\":[\"view\"]}}"
#endif
                 "]}";
#ifdef VOICE_SENSORS
        log_line("XZ MCP BOARD TOOLS LISTED");
#endif
        log_line("XZ MCP VOLUME TOOL LISTED");
    } else if (!strcmp(method,"tools/call")) {
        char tool[40];
        char desc[260]="";
        if (json_field(json,"payload.params","name",tool,sizeof tool)<0) tool[0]=0;
        if (!strcmp(tool,"self.audio_speaker.set_volume")) {
            int actual=speaker_set_percent(json_number(json,"payload.params.arguments","volume",-1));
            if (actual>=0) snprintf(desc,sizeof desc,"%d%%",actual);
        }
#ifdef VOICE_OFFICIAL_LCD
        if (!strcmp(tool,"self.divination.get_draw") && oracle_page_now()==APP_READING) {
            int n=snprintf(desc,sizeof desc,"%s。%s先复述结果，再按娱乐和自我反思来讲，限两句话。",
                           oracle_result(),oracle_instruction());
            if (n<0 || (size_t)n>=sizeof desc) return false;
            app_draw_served=true;
            log_line("APP DRAW TOOL CALLED");
        }
#endif
#ifdef VOICE_SENSORS
        if (!strcmp(tool,"self.board.get_readings")) {
            char view[20];
            if (json_field(json,"payload.params.arguments","view",view,sizeof view)>0) {
                if (!strcmp(view,"environment") || !strcmp(view,"motion")) sensors_describe(view,desc,sizeof desc);
                else if (!strcmp(view,"gnss") || !strcmp(view,"location")) gnss_describe(!strcmp(view,"location"),desc,sizeof desc);
                if (*desc) { char event[60]; snprintf(event,sizeof event,"XZ MCP SENSOR CALL %s",view); log_line(event); }
            }
        }
#endif
        if (*desc) {
            snprintf(value,sizeof value,"\"result\":{\"content\":[{\"type\":\"text\",\"text\":\"%s\"}]}",desc);
            result=value;
        } else result="\"error\":{\"code\":-32602,\"message\":\"Unknown tool, invalid argument or device unavailable\"}";
    } else if (!strcmp(method,"ping")) result = "\"result\":{}";
    else result = "\"error\":{\"code\":-32601,\"message\":\"Method not found\"}";
    int n = snprintf(reply,sizeof reply,
        "{\"session_id\":\"%s\",\"type\":\"mcp\",\"payload\":{\"jsonrpc\":\"2.0\",\"id\":%d,%s}}",
        session,id,result);
    return n > 0 && (size_t)n < sizeof reply && xz_mqtt_publish(reply);
}
#endif
static bool control_for_session(void) {
    char id[sizeof session];
    return json_field((char *)payload, NULL, "session_id", id, sizeof id) < 0 ||
           !strcmp(id, session);
}
#ifdef VOICE_OFFICIAL_LCD
static int hex_quad(const char *s) {
    int code = 0;
    for (int i=0; i<4; ++i) {
        char c=s[i];
        int n=c>='0' && c<='9' ? c-'0' : (c|32)-'a'+10;
        if (!((c>='0' && c<='9') || ((c|32)>='a' && (c|32)<='f'))) return -1;
        code=code*16+n;
    }
    return code;
}
/* jsmn returns the escaped JSON string. Decode it in place for LVGL. */
static bool unescape_caption(char *text) {
    char *src=text, *dst=text;
    while (*src) {
        if (*src!='\\') { *dst++=*src++; continue; }
        char ch=*++src;
        if (!ch) return false;
        ++src;
        if (ch=='u') {
            int cp=hex_quad(src);
            if (cp<0) return false;
            src+=4;
            if (cp>=0xd800 && cp<=0xdbff) {
                if (strncmp(src,"\\u",2)) return false;
                int low=hex_quad(src+2);
                if (low<0xdc00 || low>0xdfff) return false;
                cp=0x10000+((cp-0xd800)<<10)+low-0xdc00;
                src+=6;
            } else if (cp>=0xdc00 && cp<=0xdfff) return false;
            if (cp<128) *dst++=cp ? cp : ' ';
            else if (cp<2048) { *dst++=0xc0|(cp>>6); *dst++=0x80|(cp&63); }
            else {
                if (cp>=65536) { *dst++=0xf0|(cp>>18); *dst++=0x80|((cp>>12)&63); }
                else *dst++=0xe0|(cp>>12);
                *dst++=0x80|((cp>>6)&63);
                *dst++=0x80|(cp&63);
            }
        } else if (ch=='"' || ch=='\\' || ch=='/') *dst++=ch;
        else if (strchr("bfnrt",ch)) *dst++=' ';
        else return false;
    }
    *dst=0;
    return true;
}
static void update_caption(const char *type) {
    const char *role="user";
    if (strcmp(type,"stt")) {
        char state[24];
        if (strcmp(type,"tts") || json_field((char *)payload,NULL,"state",state,sizeof state)<=0 ||
            strcmp(state,"sentence_start")) return;
        role="assistant";
    }
    char text[sizeof payload];
    if (json_field((char *)payload,NULL,"text",text,sizeof text)>0 && unescape_caption(text)) {
        display_chat(role,text);
        if (*role=='a' && oracle_page_now()==APP_READING) {
            oracle_caption(text);
            log_line("APP INTERPRETATION");
            log_line(text);
        }
        log_line(*role=='u' ? "LCD STT SUBTITLE" : "LCD TTS SUBTITLE");
    }
}
#endif
static int mqtt_packet(bool audio, bool finishing_reply) {
    int r = xz_mqtt_event(payload, sizeof payload, &kind, &filled, audio);
    if (r == 1 && kind == 1) {
        char type[24], id[sizeof session];
        if (json_field((char *)payload, NULL, "type", type, sizeof type) < 0) return 0;
        if (online && !control_for_session()) return 0;
#ifdef VOICE_WAKE
        /* Broker-level initialization can arrive before the UDP hello. */
        if (!strcmp(type, "mcp")) return speaker_rpc((char *)payload) ? 0 : -1;
#endif
        if (!online) return r;
#ifdef VOICE_OFFICIAL_LCD
        update_caption(type);
#endif
#ifdef VOICE_WAKE
        if (!strcmp(type, "llm")) {
            char emotion[24];
            if (json_field((char *)payload, NULL, "emotion", emotion, sizeof emotion) > 0) {
                display_emotion(emotion);
            }
            return 0;
        }
#endif
        if (!strcmp(type, "goodbye")) {
            if (json_field((char *)payload, NULL, "session_id", id, sizeof id) <= 0 ||
                strcmp(id, session)) return 0;
            if (finishing_reply) return 1;
            xz_end_session(false);
            return -1;
        }
    }
    return r;
}
bool xz_idle_control(void) {
    if (!xz_mqtt_connected()) return true;
#ifdef VOICE_WAKE
    static uint32_t last_idle_poll;
    if (!tls_announced() && now_ms() - last_idle_poll < 500) return true;
    last_idle_poll = now_ms();
#endif
    if (mqtt_packet(false, false) >= 0) return true;
    ws_close();
    return false;
}
void xz_end_session(bool notify_peer) {
    bool sent = true;
    if (notify_peer && online) {
        char event[160];
        snprintf(event, sizeof event, "{\"type\":\"goodbye\",\"session_id\":\"%s\"}", session);
        sent = xz_mqtt_publish(event);
    }
    online = false;
    session[0] = 0;
    if (sent) xz_udp_close();
    else xz_mqtt_close();
    log_line(sent ? "XZ UDP SESSION ENDED" : "XZ MQTT GOODBYE FAILED");
}
static bool send_control(const char *s) { return xz_mqtt_publish(s); }
#else
static bool send_control(const char *s) { return send_json(s); }
/* Return 1 for a whole message, 0 for no complete message, -1 on disconnect. */
static int packet(bool block) {
    for (;;) {
        int c = message_byte(&msg, block);
        if (c == WOULD_BLOCK)
            return 0;
        if (c == END_MESSAGE || c == CONTROL_FRAME) {
            kind = msg.kind;
            memset(&msg, 0, sizeof msg);
            last_event = now_ms();
            if (c == CONTROL_FRAME)
                continue;
            payload[filled] = 0;
            return 1;
        }
        if (c < 0 || filled >= sizeof payload - 1)
            return -1;
        payload[filled++] = (uint8_t)c;
    }
}
#endif
static void elapsed(const char *name) {
    char s[64];
    snprintf(s, sizeof s, "%s %lu ms", name, (unsigned long)(now_ms() - turn_ms));
    log_line(s);
}
bool xz_hello(unsigned v) {
    version = v;
    char hello[196];
    snprintf(hello, sizeof hello,
             "{\"type\":\"hello\",\"version\":%u,\"transport\":\"" XZ_TRANSPORT "\","
#ifdef VOICE_WAKE
             "\"features\":{\"mcp\":true},"
#endif
             "\"audio_params\":{\"format\":\"opus\",\"sample_rate\":16000,\"channels\":1,\"frame_"
             "duration\":60}}",
             v);
    filled = 0;
#ifdef VOICE_XZ_MQTT
    if (!send_control(hello)) return false;
    uint32_t started = now_ms();
    for (;;) {
        mic_service();
        int result = mqtt_packet(false, false);
        if (result < 0 || now_ms() - started > 10000) {
            log_line("XZ MQTT HELLO TIMEOUT");
            return false;
        }
        char event[16];
        if (result && json_field((char *)payload, NULL, "type", event, sizeof event) > 0 &&
            !strcmp(event, "hello")) break;
        pause_ms(5);
    }
#else
    memset(&msg, 0, sizeof msg);
    if (!send_control(hello) || packet(true) != 1 || kind != 1)
        return false;
#endif
    char type[24], transport[24], format[24];
    const char *s = (char *)payload;
    bool ok = json_field(s, NULL, "type", type, sizeof type) > 0 && !strcmp(type, "hello") &&
              json_field(s, NULL, "transport", transport, sizeof transport) > 0 &&
              !strcmp(transport, XZ_TRANSPORT) &&
              json_field(s, NULL, "session_id", session, sizeof session) > 0 &&
              strspn(session, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-") ==
                  strlen(session) &&
              json_field(s, "audio_params", "format", format, sizeof format) > 0 &&
              !strcmp(format, "opus");
#ifdef VOICE_XZ_MQTT
    if (ok) ok = xz_udp_negotiate(s);
#endif
    if (ok) {
        snprintf(hello, sizeof hello, "XZ HELLO OK / OPUS %d Hz / v%u",
                 json_number(s, "audio_params", "sample_rate", 0), v);
        log_line(hello);
    } else
        log_line("XZ HELLO INVALID");
    memset(payload, 0, filled);
    filled = 0;
    online = ok;
#ifndef VOICE_XZ_MQTT
    waiting_pong = false;
    last_event = now_ms();
#endif
    poll_ms = now_ms();
    return ok;
}
bool ws_is_open(void) { return online; }
void ws_close(void) {
    online = false;
#ifdef VOICE_XZ_MQTT
    xz_mqtt_close();
#else
    tls_close();
#endif
}
#ifndef VOICE_XZ_MQTT
void ws_pong(const uint8_t *data, unsigned n) {
    if (waiting_pong && n == 4 && !memcmp(data, &ping_value, 4)) {
        waiting_pong = false;
        log_line("WS PONG");
    }
}
#endif
bool ws_service(void) {
    if (!online)
        return false;
    if (now_ms() - poll_ms < 200)
        return true;
    poll_ms = now_ms();
#ifdef VOICE_XZ_MQTT
    int r = mqtt_packet(false, false);
    if (!online) return false;
    char event[24];
    if (r >= 0 && !(r && json_field((char *)payload, NULL, "type", event, sizeof event) > 0 &&
                    (!strcmp(event, "goodbye") || !strcmp(event, "error")))) return true;
    log_line("XZ MQTT SESSION CLOSED");
    ws_close();
    return false;
#else
    int available = tls_poll();
    if (available < 0)
        goto lost;
    if (available) {
        int r;
        while ((r = packet(false)) > 0) {
            char type[24];
            if (kind == 1 && json_field((char *)payload, NULL, "type", type, sizeof type) > 0 &&
                !strcmp(type, "goodbye"))
                goto lost;
            filled = 0;
        }
        if (r < 0)
            goto lost;
    }
    if (waiting_pong && now_ms() - ping_ms > 15000)
        goto lost;
    if (!waiting_pong && now_ms() - last_event > 25000) {
        ping_value = random_word();
        ping_ms = now_ms();
        waiting_pong = true;
        if (!frame(9, (const uint8_t *)&ping_value, 4))
            goto lost;
    }
    return true;
lost:
    log_line("XZ WS LOST");
    ws_close();
    return false;
#endif
}
bool ws_output_audio(bool enable) {
    (void)enable;
    return online;
}
static bool listen_event(const char *state, const char *mode) {
    char event[190];
    snprintf(event, sizeof event,
             "{\"session_id\":\"%s\",\"type\":\"listen\",\"state\":\"%s\",\"mode\":\"%s\"}",
             session, state, mode);
    return send_control(event);
}
static unsigned u32le(const uint8_t *p) {
    return p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}
static void put32(uint8_t *p, unsigned v) {
    for (unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}
static bool init_encoder(int rate) {
    OpusEncoder *enc = (OpusEncoder *)codec.bytes;
    if (opus_encoder_get_size(1) > (int)sizeof codec ||
        opus_encoder_init(enc, rate, 1, OPUS_APPLICATION_VOIP) != OPUS_OK ||
        opus_encoder_ctl(enc, OPUS_SET_BITRATE(16000)) != OPUS_OK ||
        opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(0)) != OPUS_OK) {
        log_line("XZ ENCODER FAILED");
        return false;
    }
    return true;
}

#define BLOCK_SAMPLES 2880u
/* File upload, live I2S capture, and loudspeaker playback are mutually exclusive. */
static union {
    int16_t pcm[2][BLOCK_SAMPLES];
    struct { uint8_t samples[3840], batch[2048]; } upload;
#ifdef VOICE_WAKE
    WakeCapture capture;
#endif
} output_work;
#define pcm_blocks output_work.pcm
#ifdef VOICE_WAKE
WakeCapture *wake_capture(void) { return &output_work.capture; }
#endif

static unsigned wav_samples_bytes(int fd) {
    uint8_t h[44];
    bool ok = file_read(fd, h, 44) == 44 && !memcmp(h, "RIFF", 4) &&
              !memcmp(h + 8, "WAVEfmt ", 8) && u32le(h + 16) == 16 && u32le(h + 20) == 65537 &&
              u32le(h + 24) == 8000 && u32le(h + 32) == 0x00100002 && !memcmp(h + 36, "data", 4);
    unsigned length = ok ? u32le(h + 40) : 0;
    return length <= 200000 && !(length & 1) ? length : 0;
}
bool send_input(const char *file) {
    turn_ms = now_ms();
    played = false;
    fixture = !strcmp(file, TEST_WAV) || !strcmp(file, LONG_TEST_WAV);
    if (!init_encoder(8000)) return false;
    OpusEncoder *enc = (OpusEncoder *)codec.bytes;
    int fd = file_open(file, 2);
    if (fd < 0) return false;
    uint8_t *samples = output_work.upload.samples, *batch = output_work.upload.batch;
    uint8_t encoded[480];
    int16_t pcm[480];
    unsigned left = wav_samples_bytes(fd), frames = 0, bytes = 0;
    bool ok = left && listen_event("start", "manual");
#ifdef VOICE_XZ_MQTT
    const unsigned head = 0;
#else
    unsigned head = version == 2 ? 16 : version == 3 ? 4 : 0;
#endif
    const unsigned block_size = sizeof output_work.upload.samples;
    unsigned available = left > block_size ? block_size : left;
    unsigned read_ms = 0, encode_ms = 0, send_ms = 0;
    uint32_t t = now_ms();
    if (ok)
        ok = file_read(fd, samples, available) == (int)available;
    read_ms = now_ms() - t;
    while (ok && left) {
        /* DMA receives the next file block while the CPU encodes this one.
           Finish that AT transaction before sending anything to the socket. */
        unsigned next = left - available;
        if (next > block_size)
            next = block_size;
        t = now_ms();
        int pending = next ? file_read_begin(fd, next) : 0;
        read_ms += now_ms() - t;
        if (pending < 0) {
            ok = false;
            break;
        }
        unsigned pos = 0, used = 0;
        while (ok && pos < available) {
            unsigned n = available - pos > 960 ? 960 : available - pos;
            const uint8_t *raw = samples + pos;
            memset(pcm, 0, sizeof pcm);
            for (unsigned i = 0; i < n; i += 2) {
                int v = (int16_t)(raw[i] | (raw[i + 1] << 8));
                pcm[i / 2] = (int16_t)v;
            }
            t = now_ms();
            int len = opus_encode(enc, pcm, 480, encoded + head, sizeof encoded - head);
            encode_ms += now_ms() - t;
            if (len <= 0) {
                ok = false;
                break;
            }
            if (head) {
                memset(encoded, 0, head);
                if (version == 2)
                    encoded[1] = 2;
                encoded[head - 2] = (unsigned)len >> 8;
                encoded[head - 1] = (uint8_t)len;
            }
#ifdef VOICE_XZ_MQTT
            unsigned packed = (unsigned)len + 2;
            if (packed > sizeof output_work.upload.batch - used) { ok = false; break; }
            batch[used] = (unsigned)len >> 8;
            batch[used + 1] = len;
            memcpy(batch + used + 2, encoded, len);
#else
            unsigned packed =
                pack_frame(batch + used, sizeof output_work.upload.batch - used, 2, true, encoded, len + head);
            if (!packed) {
                ok = false;
                break;
            }
#endif
            used += packed;
            frames++;
            bytes += len;
            left -= n;
            pos += n;
        }
        t = now_ms();
        if (next && (file_read_finish(samples, (unsigned)pending) != (int)next))
            ok = false;
        read_ms += now_ms() - t;
        if (ok) {
            t = now_ms();
#ifdef VOICE_XZ_MQTT
            unsigned frame_index = frames - (available + 959) / 960;
            for (unsigned at = 0; ok && at < used; frame_index++) {
                unsigned length = ((unsigned)batch[at] << 8) | batch[at + 1];
                ok = xz_udp_voice(batch + at + 2, length, frame_index * 60);
                at += length + 2;
            }
#else
            ok = tls_send(batch, used);
#endif
            send_ms += now_ms() - t;
        }
        available = next;
    }
    file_close(fd);
    if (!ok || !listen_event("stop", "manual"))
        return false;
    commit_ms = now_ms();
    if (!strcmp(file, MIC_WAV))
        at_ok("AT+QFDEL=\"" MIC_WAV "\"", 1500);
    char line[80];
    snprintf(line, sizeof line, "XZ UPLOAD %u OPUS FRAMES %u bytes", frames, bytes);
    log_line(line);
    snprintf(line, sizeof line, "XZ FILE WAIT %u / ENCODE %u / SEND %u ms", read_ms, encode_ms,
             send_ms);
    log_line(line);
    elapsed("XZ LISTEN STOP");
    return true;
}

/* Decode the next Opus batch while DMA sends the previous PCM block to UFS.
   The modem receives one AT command at a time; both buffers live in DMA-accessible SRAM. */
#define SPEECH_FILE "UFS:xz_voice.wav"
#define TAIL_FILE "UFS:xz_tail.wav"
#define PCM_RATE 8000u
#define MAX_SAMPLES (PCM_RATE * 180)
#define START_BLOCK_SAMPLES 1440u  /* three normal 60 ms packets */
#define START_BUFFER_MS 1080u
#define RESUME_BUFFER_MS 1800u
#define MAX_PACKETS (BLOCK_SAMPLES / 20u) /* shortest Opus frame at 8 kHz: 2.5 ms */
static uint8_t packets[4096];
static uint16_t packet_sizes[MAX_PACKETS];

typedef struct {
    int fd;
    unsigned count, packed, queued_samples;
    unsigned page, pending, written, total, previous_samples, limit, starts;
    unsigned rate_base, min_lead, submit_ms;
    unsigned last_write_ms, last_write_samples;
    uint32_t first_packet, rate_at, play_at, first_play, last_play_poll;
    bool alternate, previous, playing, slow, finished;
} Playback;

static const char *wav_name(bool alternate) { return alternate ? TAIL_FILE : SPEECH_FILE; }
static void remove_wav(bool alternate) {
    at_ok(alternate ? "AT+QFDEL=\"" TAIL_FILE "\"" : "AT+QFDEL=\"" SPEECH_FILE "\"", 1500);
}
static bool wav_header(int fd, unsigned n) {
    uint8_t h[44] = "RIFF\0\0\0\0WAVEfmt \x10\0\0\0\1\0\1\0\x40\x1f\0\0\x80\x3e\0\0\2\0\x10\0data";
    put32(h + 4, n + 36);
    put32(h + 40, n);
    return file_write(fd, h, 44);
}
static bool update_space(Playback *p) {
    unsigned free = audio_ufs_free();
    /* Leave filesystem allocation overhead and room to prefill the next file
       while this one is still audible. Reclaim each file on its completion URC. */
    unsigned reserve = p->previous ? 0 : free / 4;
    if (reserve > 64000) reserve = 64000;
    if (free < reserve + 16384 + 2 * BLOCK_SAMPLES) {
        log_line("XZ UFS LOW SPACE");
        return false;
    }
    p->limit = p->written + (free - reserve - 16384) / 2;
    return true;
}
static bool open_wav(Playback *p) {
    p->fd = file_open(wav_name(p->alternate), 1);
    return p->fd >= 0 && wav_header(p->fd, MAX_SAMPLES * 2) && update_space(p);
}
static bool seal_wav(Playback *p) {
    bool ok = file_seek_start(p->fd) && wav_header(p->fd, p->written * 2);
    file_close(p->fd);
    p->fd = -1;
    return ok;
}
static bool start_reply(Playback *p) {
    if (!start_wav(wav_name(p->alternate)))
        return false;
    p->play_at = now_ms();
    p->playing = true;
    p->starts++;
    if (p->starts == 1) {
        p->first_play = p->play_at;
        elapsed("XZ PLAY START");
        status("SPEAKING");
    }
    char line[64];
    if (p->starts > 1) {
        snprintf(line, sizeof line, "XZ NEXT PLAY gap=%lu ms",
                 (unsigned long)(p->play_at - playback_end_ms()));
        log_line(line);
    }
    snprintf(line, sizeof line, "XZ PLAY BUFFER %u ms / %s", p->written / 8,
             p->finished ? "TTS ENDED" : "STREAMING");
    log_line(line);
    return true;
}

/* After a genuine shortage give the producer extra headroom for the next
   five seconds. Ignore pipeline fill time when estimating sustained throughput. */
static bool consider_start(Playback *p) {
    unsigned ready = p->written / 8;
    if (!p->rate_base) {
        p->rate_base = ready;
        p->rate_at = now_ms();
    }
    if (p->previous || p->playing || p->finished)
        return true;
    if (!p->slow)
        return ready < START_BUFFER_MS || start_reply(p);
    unsigned span = now_ms() - p->rate_at;
    unsigned added = ready - p->rate_base;
    unsigned reserve = RESUME_BUFFER_MS;
    if (span > added)
        reserve += (unsigned)((uint64_t)(span - added) * 5000 / span);
    return ready < reserve || start_reply(p);
}
static unsigned play_lead_ms(const Playback *p) {
    unsigned ready = p->written / 8;
    unsigned used = now_ms() - p->play_at;
    return ready > used ? ready - used : 0;
}
static bool finish_segment(Playback *p, unsigned samples) {
    unsigned duration = samples / 8;
    if (!wait_local_play(duration + 3000)) {
        log_line("XZ PLAY COMPLETION TIMEOUT");
        return false;
    }
    if (playback_end_ms() - p->play_at + 100 < duration) {
        log_line("XZ PLAY ENDED EARLY");
        return false;
    }
    return true;
}
static bool release_previous(Playback *p) {
    if (!finish_segment(p, p->previous_samples)) return false;
    p->previous = false;
    /* The next file is already open and buffered. Start it before paying the
       filesystem cost of unlinking the previous segment. */
    bool ready = p->finished || p->written / 8 >= (p->slow ? RESUME_BUFFER_MS : START_BUFFER_MS);
    bool ok = !p->written || !ready || start_reply(p);
    remove_wav(!p->alternate);
    return ok;
}
static bool previous_finished(Playback *p) {
    if (local_play_done()) return true;
    uint32_t now = now_ms();
    if (now - p->play_at < p->previous_samples / 8 || now - p->last_play_poll < 80)
        return false;
    p->last_play_poll = now;
    return poll_local_play();
}
static bool prepare_write(Playback *p) {
    if (p->previous) {
        if (previous_finished(p) || p->written + p->pending > p->limit) {
            if (!release_previous(p) || !update_space(p)) return false;
        }
    }
    bool rollover = p->written + p->pending > p->limit;
    if (p->playing) {
        unsigned lead = play_lead_ms(p);
        if (lead < p->min_lead)
            p->min_lead = lead;
        /* A stalled network can exhaust any startup buffer. Seal the exact
           acknowledged prefix before issuing another write to this file. */
        unsigned write_budget = p->last_write_samples
            ? p->last_write_ms * p->pending / p->last_write_samples : 0;
        /* A short write pays a fixed UFS commit cost. Scaling that entire cost
           by the size of the next batch spuriously predicted half-second
           writes while the measured maximum for the turn was only 316 ms. */
        if (write_budget > p->submit_ms) write_budget = p->submit_ms;
        if (lead < 100 + write_budget) {
            log_line("XZ REBUFFER / PRESERVE TAIL");
            p->slow = true;
            rollover = true;
        }
    }
    if (rollover) {
        if (p->written + p->pending > p->limit) log_line("XZ UFS ROTATE");
        if (!seal_wav(p) || (!p->playing && !start_reply(p))) return false;
        p->previous_samples = p->written;
        p->previous = true;
        p->playing = false;
        p->alternate = !p->alternate;
        p->written = p->rate_base = 0;
        if (!open_wav(p)) return false;
    }
    return file_write_begin(p->fd, pcm_blocks[p->page], p->pending * 2);
}
static bool pump(Playback *p, OpusDecoder *dec) {
    unsigned pending = p->pending;
    if (pending && !prepare_write(p)) {
        log_line("XZ PCM WRITE SETUP FAILED");
        return false;
    }
    uint32_t t = now_ms(); /* Exclude any wait for the previous segment to finish. */
    unsigned next_page = p->page ^ 1u;
    unsigned consumed = 0, samples = 0;
    bool ok = true;
    for (unsigned i = 0; i < p->count; i++) {
        int n = opus_decode(dec, packets + consumed, packet_sizes[i],
                            pcm_blocks[next_page] + samples, BLOCK_SAMPLES - samples, 0);
        if (n <= 0) { ok = false; break; }
        samples += (unsigned)n;
        consumed += packet_sizes[i];
    }
    if (pending) {
        /* Finish the transaction even if a malformed packet failed decoding. */
        if (!file_write_finish(pending * 2)) {
            log_line("XZ PCM WRITE ACK FAILED");
            return false;
        }
        unsigned time = now_ms() - t;
        p->last_write_ms = time;
        p->last_write_samples = pending;
        if (time > p->submit_ms) p->submit_ms = time;
        p->written += pending;
        if (ok) ok = consider_start(p);
    }
    p->page = next_page;
    p->pending = samples;
    ok = ok && samples == p->queued_samples;
    p->packed = p->count = p->queued_samples = 0;
    return ok;
}
static bool audio(Playback *p, OpusDecoder *dec) {
#ifdef VOICE_XZ_MQTT
    const unsigned off = 0;
#else
    unsigned off = version == 2 ? 16 : version == 3 ? 4 : 0;
#endif
    if (filled <= off ||
        (off && (((unsigned)payload[off - 2] << 8) | payload[off - 1]) != filled - off))
        return false;
    unsigned len = filled - off;
    int n = opus_packet_get_nb_samples(payload + off, len, PCM_RATE);
    if (n <= 0 || n > 960 || p->total + (unsigned)n > MAX_SAMPLES)
        return false;
    if (p->fd < 0) {
        remove_wav(true);
        if (!open_wav(p)) return false;
    }
    if (p->count && (p->queued_samples + (unsigned)n > BLOCK_SAMPLES ||
                     p->packed + len > sizeof packets || p->count == MAX_PACKETS)) {
        if (!pump(p, dec)) return false;
    }
    memcpy(packets + p->packed, payload + off, len);
    packet_sizes[p->count++] = len;
    p->packed += len;
    p->queued_samples += n;
    p->total += n;
    unsigned target = !p->starts ? START_BLOCK_SAMPLES : BLOCK_SAMPLES;
    return p->queued_samples < target || pump(p, dec);
}
/* When the receive buffer runs dry, service the speaker before waiting for
   more network bytes. The partially received WebSocket message stays in msg
   and payload. pump() only consumes complete packets from the Opus batch. */
static int next_reply_packet(Playback *p, OpusDecoder *dec, unsigned timeout) {
    uint32_t start = now_ms();
    for (;;) {
#ifdef VOICE_OFFICIAL_LCD
        if (oracle_page_now()==APP_READING) {
            enum action key=next_action(0);
            if (key==NAV_BACK || key==END_SESSION) {
                oracle_input(NAV_BACK,false,true);
                log_line("APP READING CANCELLED");
                return -1;
            }
        }
#endif
#ifdef VOICE_WAKE
        speaker_service();
#endif
#ifdef VOICE_XZ_MQTT
        int result = mqtt_packet(true, true);
#else
        int result = packet(false);
#endif
        if (result) return result;
        if (p->previous && previous_finished(p)) {
            if (!release_previous(p) || !update_space(p)) return -1;
        }
        bool needs_audio = (p->playing && play_lead_ms(p) < 700) ||
                           (p->previous && p->written / 8 < START_BUFFER_MS);
        if (needs_audio && (p->count || p->pending)) {
            if (p->count && !pump(p, dec)) return -1;
            if (p->pending && !pump(p, dec)) return -1;
        }
        if (now_ms() - start >= timeout) return 0;
#ifdef VOICE_XZ_MQTT
        pause_ms(3);
#else
        int available = tls_poll();
        if (available < 0) return -1;
        if (!available) pause_ms(12);
#endif
    }
}
static enum reply_result receive_packets(bool queued) {
    const bool live_turn = queued;
    OpusDecoder *dec = (OpusDecoder *)codec.bytes;
    if (opus_decoder_get_size(1) > (int)sizeof codec || opus_decoder_init(dec, 8000, 1) != OPUS_OK)
        return REPLY_BROKEN;
    Playback p = {.fd = -1, .min_lead = UINT32_MAX};
    bool ok = true, done = false, first = true;
#ifdef VOICE_XZ_MQTT
    bool stop_seen = false, peer_closed = false;
#endif
    while (ok && !done && now_ms() - turn_ms < 180000) {
        unsigned timeout = 45000;
#ifdef VOICE_XZ_MQTT
        if (stop_seen) timeout = first ? 1200 : 350;
#endif
        int result = queued ? 1 : next_reply_packet(&p, dec, timeout);
        queued = false;
#ifdef VOICE_XZ_MQTT
        if (!result && stop_seen) { done = true; break; }
#endif
        if (result != 1) {
            log_line("XZ REPLY PACKET LOST");
            ok = false;
            break;
        }
        if (kind == 2) {
            if (first) {
                p.first_packet = now_ms();
                elapsed("XZ FIRST OPUS");
                first = false;
            }
            ok = audio(&p, dec);
        } else {
            char type[32], state[32];
            if (json_field((char *)payload, NULL, "type", type, sizeof type) > 0) {
                if (!strcmp(type, "stt"))
                    log_line("XZ STT RECEIVED");
                if (!strcmp(type, "goodbye")) {
#ifdef VOICE_XZ_MQTT
                    peer_closed = stop_seen = true;
                    log_line("XZ PEER GOODBYE / DRAIN AUDIO");
#else
                    ok = false;
#endif
                }
                if (!strcmp(type, "error"))
                    ok = false;
                if (!strcmp(type, "tts") &&
                    json_field((char *)payload, NULL, "state", state, sizeof state) > 0) {
                    if (!strcmp(state, "start"))
                        elapsed("XZ TTS START");
                    if (!strcmp(state, "stop"))
#ifdef VOICE_XZ_MQTT
                        stop_seen = true; /* MQTT can overtake the last UDP frames. */
#else
                        done = true;
#endif
                    if (fixture && !strcmp(state, "sentence_start")) {
                        char text[256];
                        if (json_field((char *)payload, NULL, "text", text, sizeof text) > 0 &&
                            (strstr(text, "七") || strchr(text, '7') || strstr(text, "\\u4e03")))
                            log_line("XZ FIXTURE ANSWER SEVEN");
                    }
                }
            }
        }
        filled = 0;
    }
    ok = ok && done && !first;
#ifdef VOICE_XZ_MQTT
    xz_udp_stats();
#endif
    p.finished = true;
    if (ok && !p.previous && !p.playing && p.written / 8 >= 1000)
        ok = start_reply(&p);
    if (ok && p.count) ok = pump(&p, dec);
    if (ok && p.pending) ok = pump(&p, dec);
    if (p.fd >= 0) ok = seal_wav(&p) && ok;
    if (p.previous) ok = release_previous(&p) && ok;
    if (ok && !p.playing) ok = start_reply(&p);
    if (p.playing) ok = finish_segment(&p, p.written) && ok;
    if (ok) {
        char line[120];
        snprintf(line, sizeof line, "XZ PLAY CHECK starts=%u audio=%u elapsed=%lu ms", p.starts,
                 p.total / 8, (unsigned long)(playback_end_ms() - p.first_play));
        log_line(line);
        if (live_turn) {
            snprintf(line, sizeof line, "XZ AUTO response_event_to_play=%lu first_opus_to_play=%lu ms",
                     (unsigned long)(p.first_play - turn_ms), (unsigned long)(p.first_play - p.first_packet));
        } else snprintf(line, sizeof line, "XZ LATENCY upload=%lu cloud=%lu buffer=%lu to_play=%lu ms",
                 (unsigned long)(commit_ms - turn_ms), (unsigned long)(p.first_packet - commit_ms),
                 (unsigned long)(p.first_play - p.first_packet), (unsigned long)(p.first_play - turn_ms));
        log_line(line);
        if (p.min_lead != UINT32_MAX) {
            snprintf(line, sizeof line, "XZ STREAM min_lead=%u max_write=%u ms", p.min_lead, p.submit_ms);
            log_line(line);
        }
    } else {
        char line[100];
        snprintf(line, sizeof line, "XZ REPLY INCOMPLETE stop=%u audio=%u file=%u starts=%u",
                 (unsigned)done, p.total / 8, p.written / 8, p.starts);
        log_line(line);
    }
    remove_wav(p.alternate);
#ifdef VOICE_XZ_MQTT
    if (peer_closed) xz_end_session(false);
#endif
    played = ok;
    return ok ? REPLY_READY : REPLY_BROKEN;
}
enum reply_result receive_answer(void) { return receive_packets(false); }
#ifdef VOICE_OFFICIAL_LCD
bool xz_interpret_result(const char *result,const char *instruction) {
    /* The platform accepts spoken turns and requests the exact local draw via MCP. */
    extern const uint8_t app_audio[], app_audio_end[];
    if (strpbrk(result,"\"\\\r\n") || strpbrk(instruction,"\"\\\r\n") ||
        !online || !audio_link_begin()) return false;
    turn_ms=commit_ms=now_ms();
    fixture=played=app_draw_served=false;
    bool ok=listen_event("start","manual");
    unsigned stamp=0;
    for (const uint8_t *p=app_audio; ok && p<app_audio_end; p+=90,stamp+=60)
        ok=xz_udp_voice(p,90,stamp);
    if (ok) ok=listen_event("stop","manual");
    if (ok) {
        commit_ms=now_ms();
        log_line("APP PROMPT SENT");
        ok=receive_answer()==REPLY_READY && app_draw_served;
    }
    return audio_link_end() && ok;
}
#endif
bool xiaozhi_played(void) { return played; }

#ifdef VOICE_WAKE
enum live_result { LIVE_REPLY, LIVE_END, LIVE_ERROR };

/* The first reply event is left in payload for the decoder. MQTT and UDP can
   arrive in either order. Never use the idle service to consume these events. */
static enum live_result stream_mic(void) {
    enum { FRAME = 960 };  /* 60 ms at the negotiated 16 kHz */
    int16_t pcm[FRAME];
    uint8_t opus[480];
    OpusEncoder *enc = (OpusEncoder *)codec.bytes;
    uint32_t pos = 0, skipped = 0, frames = 0, poll_at = now_ms();
    uint32_t last_voice = now_ms(), listen_at = last_voice;
    unsigned voiced_run = 0, peak = 0;
    uint32_t reported_at = listen_at;
    int test_fd = -1;
    unsigned test_left = 0;
    enum live_result result = LIVE_ERROR;
    if (!init_encoder(16000) || opus_encoder_ctl(enc, OPUS_SET_DTX(1)) != OPUS_OK ||
        !listen_event("start", "auto") || !inmp441_start()) return LIVE_ERROR;
    status("LISTENING");
    for (;;) {
        speaker_service();
        enum action a = next_action(0);
        if (a == FIXTURE && !fixture) {
            /* Clock a known question and its silent tail through the live encoder.
               The bench can check server endpointing without relying on room acoustics. */
            test_fd = file_open(TEST_WAV, 2);
            if (test_fd < 0 || !(test_left = wav_samples_bytes(test_fd))) break;
            fixture = true;
            log_line("XZ LIVE FIXTURE START");
        }
        if (a == END_SESSION || a == BUTTON_TALK || a == TALK) {
            log_line("XZ AUTO END REQUEST");
            result = LIVE_END;
            break;
        }
        if (tls_announced() || now_ms() - poll_at >= 180) {
            poll_at = now_ms();
            int r = mqtt_packet(true, false);
            if (r < 0) break;
            if (r == 1) {
                char type[24] = {0};
                if (kind == 2 || (json_field((char *)payload, NULL, "type", type, sizeof type) > 0 &&
                                  (!strcmp(type, "tts") || !strcmp(type, "stt")))) {
                    turn_ms = now_ms();
                    result = LIVE_REPLY;
                    break;
                }
                if (kind == 1 && !strcmp(type, "error")) break;
            }
        }
        uint32_t count = inmp441_count();
        uint32_t available = count - pos;
        if (available < FRAME) { pause_ms(2); continue; }
        if (available > WAKE_RING - WAKE_HALF) {
            uint32_t lost = ((available - (WAKE_RING - WAKE_HALF) + FRAME - 1) / FRAME) * FRAME;
            skipped += lost;
            pos += lost;
        }
        if (fixture) {
            unsigned bytes = test_left < FRAME ? test_left : FRAME;
            memset(pcm, 0, sizeof pcm);
            if (bytes && file_read(test_fd, pcm, bytes) != (int)bytes) break;
            test_left -= bytes;
            for (int i = FRAME / 2 - 1; i >= 0; --i) {
                int16_t v = pcm[i];
                pcm[2*i] = pcm[2*i+1] = v;
            }
        } else {
            for (unsigned i = 0; i < FRAME; ++i) {
                pcm[i] = wake_capture()->samples[(pos+i) % WAKE_RING];
                unsigned v = (unsigned)abs(pcm[i]);
                if (v > peak) peak = v;
            }
        }
        int n = opus_encode(enc, pcm, FRAME, opus, sizeof opus);
        if (n <= 0 || !xz_udp_voice(opus, n, pos / 16)) break;
        ++frames;
        pos += FRAME;
        opus_int32 quiet = 0;
        if (opus_encoder_ctl(enc, OPUS_GET_IN_DTX(&quiet)) != OPUS_OK) break;
        if (quiet) voiced_run = 0;
        else if (voiced_run < 3) ++voiced_run;
        if (voiced_run >= 3) last_voice = now_ms();
        if (!fixture && now_ms() - reported_at >= 5000) {
            char line[96];
            snprintf(line, sizeof line, "XZ MIC peak=%u frames=%lu dropped_samples=%lu", peak,
                     (unsigned long)frames, (unsigned long)skipped);
            log_line(line);
            peak = 0;
            reported_at = now_ms();
        }
        if (now_ms() - last_voice >= 30000 || now_ms() - listen_at >= 120000) {
            log_line("XZ AUTO LISTEN TIMEOUT");
            result = LIVE_END;
            break;
        }
    }
    inmp441_stop();
    if (test_fd >= 0) file_close(test_fd);
    char line[88];
    snprintf(line, sizeof line, "XZ LIVE OPUS frames=%lu dropped_samples=%lu",
             (unsigned long)frames, (unsigned long)skipped);
    log_line(line);
    return result;
}

void xz_auto_conversation(unsigned number) {
    bool ok = audio_link_begin();
    unsigned turn = 0;
    while (ok && online) {
        char line[80];
        snprintf(line, sizeof line, "XZ AUTO SESSION %u LISTEN %u", number, ++turn);
        log_line(line);
        fixture = played = false;
        enum live_result result = stream_mic();
        if (result != LIVE_REPLY) { ok = result == LIVE_END; break; }
        status("RECEIVING");
        ok = receive_packets(true) == REPLY_READY;
        if (ok) log_line("XZ AUTO PLAYBACK DRAINED");
#ifdef VOICE_SENSORS
        if (ok && sensors_take_shake(15000)) shake_feedback();
#endif
    }
    if (!audio_link_end()) ok = false;
    if (online) {
        if (ok) xz_end_session(true);
        else ws_close();
    }
}
#endif
