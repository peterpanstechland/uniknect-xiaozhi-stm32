#include "wire.h"
#include "mbedtls/base64.h"
#include "mbedtls/sha1.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

bool exact(void *dst, unsigned n) {
    uint8_t *p = dst;
    while (n) {
        int r = tls_recv(p, n);
        if (r <= 0)
            return false;
        p += r;
        n -= r;
    }
    return true;
}
int wire_byte(void) {
    uint8_t c;
    return exact(&c, 1) ? c : -1;
}
unsigned pack_frame(uint8_t *pkt, unsigned cap, unsigned opcode, bool final, const uint8_t *data,
                    unsigned n) {
    unsigned h = n < 126 ? 2 : 4;
    if (n > 65535 || n + h + 4 > cap)
        return 0;
    pkt[0] = (uint8_t)((final ? 128 : 0) | opcode);
    pkt[1] = n < 126 ? (128 | n) : 254;
    if (h == 4) {
        pkt[2] = n >> 8;
        pkt[3] = n;
    }
    uint32_t mask = random_word();
    memcpy(pkt + h, &mask, 4);
    for (unsigned i = 0; i < n; i++)
        pkt[h + 4 + i] = data[i] ^ pkt[h + i % 4];
    return n + h + 4;
}
bool frame_part(unsigned opcode, bool final, const uint8_t *data, unsigned n) {
    static uint8_t pkt[2048];
    unsigned length = pack_frame(pkt, sizeof pkt, opcode, final, data, n);
    return length && tls_send(pkt, length);
}
bool frame(unsigned opcode, const uint8_t *data, unsigned n) {
    return frame_part(opcode, true, data, n);
}
bool send_json(const char *s) { return frame(1, (const uint8_t *)s, strlen(s)); }
bool encode(const uint8_t *src, size_t n, char *dst, size_t cap) {
    size_t used;
    return mbedtls_base64_encode((uint8_t *)dst, cap, &used, src, n) == 0;
}
bool http_line(char *line, unsigned cap) {
    unsigned used = 0;
    while (used + 1 < cap) {
        int c = wire_byte();
        if (c < 0)
            return false;
        if (c == '\n') {
            line[used] = 0;
            return true;
        }
        if (c != '\r')
            line[used++] = (char)c;
    }
    return false;
}
bool wire_upgrade(const char *host, const char *path, const char *headers) {
    uint8_t nonce[16], hash[20];
    for (unsigned i = 0; i < 16; i += 4) {
        uint32_t w = random_word();
        memcpy(nonce + i, &w, 4);
    }
    char challenge[32], joined[80], accept[32], req[1400], line[512];
    bool sig = false, up = false, conn = false;
    if (!encode(nonce, 16, challenge, sizeof challenge))
        return false;
    snprintf(joined, sizeof joined, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", challenge);
    if (mbedtls_sha1((const uint8_t *)joined, strlen(joined), hash) ||
        !encode(hash, 20, accept, sizeof accept))
        return false;
    int n = snprintf(req, sizeof req,
                     "GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: "
                     "websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: "
                     "13\r\nSec-WebSocket-Key: %s\r\n%s\r\n",
                     path, host, challenge, headers);
    bool sent = n > 0 && (size_t)n < sizeof req && tls_send(req, n);
    memset(req, 0, sizeof req);
    if (!sent || !http_line(line, sizeof line) || strncmp(line, "HTTP/1.1 101 ", 13))
        return false;
    for (unsigned i = 0; i < 48; i++) {
        if (!http_line(line, sizeof line))
            return false;
        if (!line[0])
            return sig && up && conn;
        char *v = strchr(line, ':');
        if (!v)
            return false;
        *v++ = 0;
        while (*v == ' ')
            v++;
        if (!strcasecmp(line, "Sec-WebSocket-Accept"))
            sig = !strcmp(v, accept);
        if (!strcasecmp(line, "Upgrade"))
            up = !strcasecmp(v, "websocket");
        if (!strcasecmp(line, "Connection")) {
            for (char *t = strtok(v, ", "); t; t = strtok(NULL, ", "))
                if (!strcasecmp(t, "upgrade"))
                    conn = true;
        }
    }
    return false;
}

static int next_wire_byte(bool blocking) {
    if (blocking)
        return wire_byte();
    int b = tls_buffered_byte();
    return b < 0 ? WOULD_BLOCK : b;
}

static bool start_frame(Message *m, unsigned bytes) {
    unsigned a = m->header[0], b = m->header[1];
    if ((a & 112) || (b & 128))
        return false;
    uint64_t size = b & 127;
    if (bytes > 2) {
        size = 0;
        for (unsigned i = 2; i < bytes; i++)
            size = (size << 8) | m->header[i];
    }
    m->opcode = a & 15;
    m->fin = (a & 128) != 0;
    if (m->opcode >= 8) {
        if (!m->fin || size > sizeof m->control || m->opcode > 10)
            return false;
    } else {
        if ((m->started ? m->opcode != 0 : (m->opcode != 1 && m->opcode != 2)) ||
            size > 2097152u - m->total)
            return false;
        if (!m->started)
            m->kind = m->opcode;
        m->started = true;
        m->total += (unsigned)size;
    }
    m->left = (unsigned)size;
    m->control_used = 0;
    m->frame_ready = true;
    return true;
}

static bool handle_control(Message *m) {
    if (m->opcode == 8)
        return false;
    if (m->opcode == 9)
        return frame(10, m->control, m->control_used);
    if (m->opcode == 10)
        ws_pong(m->control, m->control_used);
    return true;
}

/* The idle reader consumes only data already fetched from the modem. The same
   frame decoder can block when a turn explicitly waits for its response. */
int message_byte(Message *m, bool blocking) {
    for (;;) {
        if (m->finished)
            return END_MESSAGE;
        if (!m->frame_ready) {
            unsigned need = 2;
            if (m->header_used >= 2) {
                unsigned size = m->header[1] & 127;
                need += size == 127 ? 8 : (size == 126 ? 2 : 0);
            }
            if (m->header_used < need) {
                int b = next_wire_byte(blocking);
                if (b < 0)
                    return b;
                m->header[m->header_used++] = (uint8_t)b;
                continue;
            }
            if (!start_frame(m, need))
                return -1;
        }
        if (m->left) {
            int b = next_wire_byte(blocking);
            if (b < 0)
                return b;
            m->left--;
            if (m->opcode < 8)
                return b;
            m->control[m->control_used++] = (uint8_t)b;
            continue;
        }
        m->frame_ready = false;
        m->header_used = 0;
        if (m->opcode >= 8) {
            if (!handle_control(m))
                return -1;
            if (!m->started)
                return CONTROL_FRAME;
        } else if (m->fin) {
            m->finished = true;
        }
    }
}
