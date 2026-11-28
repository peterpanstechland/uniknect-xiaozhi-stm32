#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define TEST_WAV "UFS:va_test.wav"
#define LONG_TEST_WAV "UFS:xz_96frames.wav"
#define LONG_REPLY_WAV "UFS:xz_longreply.wav"
#define MIC_WAV "UFS:va_mic.wav"
#define REPLY_WAV "UFS:va_reply.wav"
#ifdef VOICE_MANDARIN
#define WAKE_PROMPT "SAY NIHAO XIAOZHI"
#else
#define WAKE_PROMPT "SAY YES"
#endif
enum action { IDLE, TALK, BUTTON_TALK, FIXTURE, MIC_TEST, LONG_FIXTURE, COLD_FIXTURE, LONG_REPLY,
              END_SESSION, WAKE_TALK, WAKE_TEST, WAKE_STATS,
              NAV_FORWARD, NAV_BACK, NAV_NEXT, NAV_PREV, APP_INTERPRET };
#ifdef VOICE_OFFICIAL_LCD
enum action oracle_input(enum action key, bool shake, bool connected);
bool xz_interpret_result(const char *result, const char *instruction);
#endif
void hw_init(void);
void ui_start(void);
enum action next_action(unsigned timeout_ms);
void status(const char *s);
#ifdef VOICE_OFFICIAL_LCD
void display_service(void);
void display_chat(const char *role,const char *text);
#endif
#ifdef VOICE_WAKE
void display_volume(int percent);
void display_emotion(const char *name);
int take_volume_steps(void);
void speaker_service(void);
int speaker_set_percent(int percent);
#endif
void log_line(const char *s);
uint32_t now_ms(void);
void pause_ms(unsigned ms);
uint32_t random_word(void);
int modem_byte(void);
bool modem_available(void);
void modem_write(const void *data, size_t n);
bool prepare_lte(void);
bool lte_online(void);
bool prepare_tls(void);
bool at_ok(const char *cmd, unsigned timeout);
bool play_wav(const char *file);
bool start_wav(const char *file);
bool finish_wav(void);
bool record_wav(unsigned timeout_ms);
bool mic_start(unsigned timeout_ms);
void mic_discard(void);
int file_open(const char *file, unsigned mode);
void file_close(int fd);
int file_read(int fd, void *buf, unsigned n);
int file_read_begin(int fd, unsigned n);
int file_read_finish(void *buf, unsigned count);
bool file_write(int fd, const void *buf, unsigned n);
bool file_seek_start(int fd);
bool tls_open(void);
bool tls_host(const char *host);
#ifdef VOICE_XZ_MQTT
bool tls_host_port(const char *host, unsigned port);
bool udp_open(const char *host, unsigned port);
void udp_close(void);
bool udp_send(const void *data, unsigned len);
int udp_read(void *data, unsigned capacity);
void mic_service(void);
bool xz_mqtt_connected(void);
bool xz_idle_control(void);
void xz_end_session(bool notify_peer);
#endif
#ifdef VOICE_XIAOZHI
void modem_tx_begin(const void *data, unsigned n);
bool modem_tx_finish(void);
bool file_write_begin(int fd, const void *buf, unsigned n);
bool file_write_finish(unsigned n);
bool wait_local_play(unsigned timeout);
unsigned audio_ufs_free(void);
bool local_play_done(void);
bool poll_local_play(void);
bool modem_has_reference_clock(void);
void modem_uart_rate(unsigned rate);
bool audio_link_begin(void);
bool audio_link_end(void);
uint32_t playback_end_ms(void);
bool xiaozhi_connect(void);
bool xiaozhi_provision(void);
bool xiaozhi_played(void);
#endif
bool tls_send(const void *data, size_t n);
int tls_poll(void);
int tls_buffered_byte(void);
bool tls_announced(void);
int tls_recv(void *buf, unsigned n);
void tls_close(void);
bool read_config_key(char *key, size_t size);
bool ws_open(const char *key);
bool ws_service(void);
#ifdef VOICE_WAKE
void xz_auto_conversation(unsigned session_number);
#endif
bool ws_output_audio(bool enable);
bool ws_is_open(void);
void ws_close(void);
bool send_input(const char *file);
enum reply_result { REPLY_BROKEN, REPLY_REJECTED, REPLY_READY };
enum reply_result receive_answer(void);
int json_field(const char *json, const char *object, const char *key, char *out, size_t cap);
int json_number(const char *json, const char *object, const char *key, int fallback);
