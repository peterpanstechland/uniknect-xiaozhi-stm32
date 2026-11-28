#include "mqtt_udp.h"
#include "wire.h"
#include "mbedtls/aes.h"
#include "mbedtls/platform_util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char host[112], client[256], user[768], password[512], topic[256];
static unsigned port, keepalive;
static bool broker, channel, ping_pending;
static uint32_t last_tx, last_check, ping_at;
static mbedtls_aes_context aes;
static uint8_t base_nonce[16];
static uint32_t sent_seq, received_seq, gaps, old_packets;
/* A connected EC200U UDP socket can expose several datagrams through QIRD.
   Keep a trailing partial envelope until the next modem read. */
static uint8_t incoming[3000];
static unsigned begin, end;

static unsigned be16(const uint8_t *p) { return ((unsigned)p[0] << 8) | p[1]; }
static uint32_t be32(const uint8_t *p) { return ((uint32_t)be16(p) << 16) | be16(p + 2); }
static void put16(uint8_t *p, unsigned v) { p[0] = v >> 8; p[1] = v; }
static void put32be(uint8_t *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v); }

bool xz_mqtt_config(const char *ota) {
    if (json_field(ota, "mqtt", "endpoint", host, sizeof host) <= 0 ||
        json_field(ota, "mqtt", "client_id", client, sizeof client) <= 0 ||
        json_field(ota, "mqtt", "username", user, sizeof user) < 0 ||
        json_field(ota, "mqtt", "password", password, sizeof password) < 0 ||
        json_field(ota, "mqtt", "publish_topic", topic, sizeof topic) <= 0) return false;
    port = 8883;
    char *suffix = strchr(host, ':');
    if (suffix) {
        *suffix++ = 0;
        if (!*suffix || strspn(suffix, "0123456789") != strlen(suffix) || strlen(suffix) > 5)
            return false;
        port = (unsigned)strtoul(suffix, NULL, 10);
    }
    keepalive = json_number(ota, "mqtt", "keepalive", 240);
    return port > 0 && port <= 65535 && keepalive > 0 && keepalive <= 65535;
}

/* All outgoing packet bodies have four bytes of headroom for the MQTT header. */
static bool mqtt_send(unsigned type, uint8_t *body, unsigned size) {
    uint8_t header[4] = {type};
    unsigned len = size, used = 1;
    do {
        unsigned byte = len % 128;
        len /= 128;
        header[used++] = byte | (len ? 128 : 0);
    } while (len && used < sizeof header);
    if (len) return false;
    memcpy(body - used, header, used);
    if (!tls_send(body - used, size + used)) return false;
    last_tx = now_ms();
    return true;
}
static unsigned put_string(uint8_t *p, const char *value) {
    unsigned n = strlen(value);
    put16(p, n);
    memcpy(p + 2, value, n);
    return n + 2;
}
bool xz_mqtt_connect(void) {
    if (broker) return true;
    bool ok = tls_host_port(host, port);
    if (!ok) { log_line("XZ MQTT TLS FAILED"); return false; }
    uint8_t packet[32 + sizeof client + sizeof user + sizeof password];
    uint8_t *body = packet + 4;
    unsigned n = put_string(body, "MQTT");
    body[n++] = 4;
    body[n++] = 0xc2; /* Clean session with service-issued username and password. */
    put16(body + n, keepalive); n += 2;
    n += put_string(body + n, client);
    n += put_string(body + n, user);
    n += put_string(body + n, password);
    ok = mqtt_send(0x10, body, n);
    mbedtls_platform_zeroize(packet, sizeof packet);
    mbedtls_platform_zeroize(password, sizeof password);
    mbedtls_platform_zeroize(user, sizeof user);
    uint8_t ack[4];
    if (!ok || !exact(ack, sizeof ack) || memcmp(ack, "\x20\x02\x00\x00", 4)) {
        log_line("XZ MQTT CONNACK FAILED");
        return false;
    }
    broker = true;
    ping_pending = false;
    log_line("XZ MQTT CONNACK OK");
    return true;
}
bool xz_mqtt_publish(const char *json) {
    uint8_t packet[1536];
    unsigned length = strlen(json);
    if (!broker || 6 + strlen(topic) + length > sizeof packet) return false;
    unsigned off = put_string(packet + 4, topic);
    memcpy(packet + 4 + off, json, length);
    return mqtt_send(0x30, packet + 4, off + length);
}
static bool hex16(const char *json, const char *field, uint8_t *out) {
    char hex[33];
    if (json_field(json, "udp", field, hex, sizeof hex) != 32) return false;
    for (unsigned i = 0; i < 32; i++) {
        char c = hex[i];
        unsigned v;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else return false;
        if (i & 1) out[i / 2] |= v;
        else out[i / 2] = v << 4;
    }
    mbedtls_platform_zeroize(hex, sizeof hex);
    return true;
}
bool xz_udp_negotiate(const char *hello) {
    char server[112], cipher[32];
    uint8_t key[16];
    int udp_port = json_number(hello, "udp", "port", 0);
    int cipher_len = json_field(hello, "udp", "encryption", cipher, sizeof cipher);
    if (udp_port < 1 || udp_port > 65535 ||
        (cipher_len >= 0 && strcmp(cipher, "aes-128-ctr")) ||
        json_field(hello, "udp", "server", server, sizeof server) <= 0 ||
        !hex16(hello, "nonce", base_nonce) || !hex16(hello, "key", key)) return false;
    mbedtls_aes_init(&aes);
    bool ok = mbedtls_aes_setkey_enc(&aes, key, 128) == 0;
    mbedtls_platform_zeroize(key, sizeof key);
    if (!ok || !udp_open(server, udp_port)) { log_line("XZ UDP OPEN FAILED"); return false; }
    channel = true;
    begin = end = sent_seq = received_seq = gaps = old_packets = 0;
    log_line("XZ UDP CHANNEL OPEN");
    return true;
}
static bool crypt(const uint8_t *header, const uint8_t *src, uint8_t *dst, unsigned n) {
    uint8_t iv[16], stream[16];
    size_t offset = 0;
    memcpy(iv, header, sizeof iv);
    return mbedtls_aes_crypt_ctr(&aes, n, &offset, iv, stream, src, dst) == 0;
}
bool xz_udp_voice(const uint8_t *opus, unsigned bytes, uint32_t timestamp) {
    uint8_t datagram[16 + 480];
    if (!channel || !bytes || bytes > sizeof datagram - 16 || sent_seq == UINT32_MAX) return false;
    memcpy(datagram, base_nonce, 16);
    put16(datagram + 2, bytes);
    put32be(datagram + 8, timestamp);
    put32be(datagram + 12, ++sent_seq);
    return crypt(datagram, opus, datagram + 16, bytes) && udp_send(datagram, bytes + 16);
}
static int mqtt_control(uint8_t *out, unsigned cap, unsigned *size) {
    int available = tls_poll();
    if (available <= 0) return available;
    int type = wire_byte();
    if (type < 0) return -1;
    unsigned length = 0;
    for (unsigned shift = 0;; shift += 7) {
        int b = wire_byte();
        if (b < 0 || shift > 21) return -1;
        length |= (unsigned)(b & 127) << shift;
        if (!(b & 128)) break;
    }
    if (type == 0xd0 && !length) {
        if (ping_pending) log_line("XZ MQTT PINGRESP");
        ping_pending = false;
        return 0;
    }
    if ((type >> 4) != 3 || length < 2 || length >= cap || !exact(out, length)) return -1;
    unsigned skip = 2 + be16(out), qos = (type >> 1) & 3;
    if (qos > 1 || skip + 2 * qos > length) return -1;
    if (qos == 1) {
        uint8_t ack[4] = {0x40, 2, out[skip], out[skip + 1]};
        if (!tls_send(ack, 4)) return -1;
        skip += 2;
    }
    *size = length - skip;
    memmove(out, out + skip, *size);
    out[*size] = 0;
    return 1;
}
static int udp_event(uint8_t *out, unsigned cap, unsigned *size) {
    unsigned n = end - begin;
    if (n < 16 || n < 16 + be16(incoming + begin + 2)) {
        memmove(incoming, incoming + begin, n);
        begin = 0; end = n;
        if (n > sizeof incoming - 1500) return -1;
        int got = udp_read(incoming + n, 1500);
        if (got < 0) return -1;
        end += got; n = end;
    }
    if (n < 16) return 0;
    const uint8_t *h = incoming + begin;
    unsigned len = be16(h + 2);
    if (h[0] != 1 || !len || len > 1444 || len >= cap) return -1;
    if (n < 16 + len) return 0;
    begin += 16 + len;
    uint32_t seq = be32(h + 12);
    if (seq <= received_seq) { old_packets++; return 0; }
    if (!crypt(h, h + 16, out, len)) return -1;
    gaps += seq - received_seq - 1;
    received_seq = seq;
    *size = len;
    return 1;
}
int xz_mqtt_event(uint8_t *out, unsigned cap, unsigned *kind, unsigned *size, bool audio) {
    uint32_t now = now_ms();
    unsigned interval = keepalive < 50 ? keepalive * 500 : 25000;
    if (!broker) return -1;
    if (!ping_pending && now - last_tx >= interval) {
        const uint8_t ping[] = {0xc0, 0};
        if (!tls_send(ping, sizeof ping)) return -1;
        ping_at = last_tx = now; ping_pending = true;
    }
    if (tls_announced() || now - last_check >= (audio ? 80u : 30u)) {
        last_check = now;
        *kind = 1;
        int r = mqtt_control(out, cap, size);
        if (r) return r;
    }
    if (ping_pending && now - ping_at > 15000) return -1;
    if (audio && channel) {
        *kind = 2;
        return udp_event(out, cap, size);
    }
    return 0;
}
void xz_udp_stats(void) {
    char line[88];
    snprintf(line, sizeof line, "XZ UDP seq_tx=%lu seq_rx=%lu missing=%lu old=%lu",
             (unsigned long)sent_seq, (unsigned long)received_seq, (unsigned long)gaps,
             (unsigned long)old_packets);
    log_line(line);
}
bool xz_mqtt_connected(void) { return broker; }
void xz_udp_close(void) {
    if (channel) udp_close();
    channel = false;
    mbedtls_aes_free(&aes);
    mbedtls_platform_zeroize(base_nonce, sizeof base_nonce);
    begin = end = 0;
}
void xz_mqtt_close(void) {
    xz_udp_close();
    if (broker) {
        const uint8_t disconnect[] = {0xe0, 0};
        tls_send(disconnect, sizeof disconnect);
    }
    tls_close();
    broker = false;
}
