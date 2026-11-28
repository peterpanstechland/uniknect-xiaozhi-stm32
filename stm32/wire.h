#pragma once
#include "voice.h"
typedef struct {
    uint8_t header[10], control[125];
    unsigned header_used, control_used, left, total, opcode, kind;
    bool started, finished, frame_ready, fin;
} Message;
enum { END_MESSAGE = -2, CONTROL_FRAME = -3, WOULD_BLOCK = -4 };

bool exact(void *dst, unsigned n);
int wire_byte(void);
bool http_line(char *line, unsigned cap);
bool frame_part(unsigned opcode, bool final, const uint8_t *data, unsigned n);
unsigned pack_frame(uint8_t *dst, unsigned cap, unsigned opcode, bool final, const uint8_t *data,
                    unsigned n);
bool frame(unsigned opcode, const uint8_t *data, unsigned n);
bool send_json(const char *s);
bool encode(const uint8_t *src, size_t n, char *dst, size_t cap);
bool wire_upgrade(const char *host, const char *path, const char *headers);
int message_byte(Message *m, bool blocking);
void ws_pong(const uint8_t *data, unsigned len);
