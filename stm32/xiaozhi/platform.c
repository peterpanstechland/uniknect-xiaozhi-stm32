#include "mbedtls/sha256.h"
#include "wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define OTA_HOST "api.tenclass.net"
extern bool xz_hello(unsigned version);
#ifdef VOICE_XZ_MQTT
#include "mqtt_udp.h"
#endif

static void identity(char *mac, char *client) {
    static const char domain[] = "UniKnect XiaoZhi v1";
    uint8_t input[sizeof domain - 1 + 12], h[32];
    memcpy(input, domain, sizeof domain - 1);
    memcpy(input + sizeof domain - 1, (const void *)0x1fff7a10u, 12);
    mbedtls_sha256(input, sizeof input, h, 0);
    h[0] = (h[0] & 252) | 2;
    snprintf(mac, 18, "%02x:%02x:%02x:%02x:%02x:%02x", h[0], h[1], h[2], h[3], h[4], h[5]);
    h[14] = (h[14] & 15) | 64;
    h[16] = (h[16] & 63) | 128;
    snprintf(client, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             h[8], h[9], h[10], h[11], h[12], h[13], h[14], h[15], h[16], h[17], h[18], h[19],
             h[20], h[21], h[22], h[23]);
}

static bool read_body(char *body, size_t cap) {
    char line[512];
    if (!http_line(line, sizeof line) || strncmp(line, "HTTP/1.1 200 ", 13))
        return false;
    unsigned long length = 0;
    bool chunked = false;
    unsigned fields = 0;
    do {
        if (++fields > 64 || !http_line(line, sizeof line))
            return false;
        if (!strncasecmp(line, "Content-Length:", 15))
            length = strtoul(line + 15, NULL, 10);
        if (!strncasecmp(line, "Transfer-Encoding:", 18) && strstr(line + 18, "chunked"))
            chunked = true;
    } while (*line);
    size_t used = 0;
    for (;;) {
        if (chunked) {
            if (!http_line(line, sizeof line))
                return false;
            char *end;
            length = strtoul(line, &end, 16);
            if (end == line || (*end && *end != ';'))
                return false;
        }
        if (!length)
            break;
        if (length >= cap - used || !exact(body + used, length))
            return false;
        used += length;
        if (!chunked)
            break;
        if (!http_line(line, sizeof line) || *line)
            return false;
    }
    body[used] = 0;
    return used != 0;
}

#ifndef VOICE_XZ_MQTT
static char url[256], token[512];
static int version;
static const char origin[] = "wss://" OTA_HOST "/";
#endif

bool xiaozhi_provision(void) {
    char mac[18], client[37], request[1024], body[384];
#ifdef VOICE_WAKE
    /* Provisioning runs on the 34 KiB voice task stack before the codec starts. */
    char config[4096];
#else
    static char config[4096];
#endif
    identity(mac, client);
    status("XIAOZHI OTA");
    if (!tls_host(OTA_HOST)) {
        log_line("XZ OTA TLS FAILED");
        return false;
    }
    snprintf(
        body, sizeof body,
        "{\"version\":2,\"mac_address\":\"%s\",\"chip_model_name\":\"STM32F413ZH\","
        "\"application\":{\"name\":\"uniknect-stm32\",\"version\":\"1.0.0\"},"
        "\"board\":{\"type\":\"uniknect-stm32\",\"name\":\"NUCLEO-F413ZH\",\"network\":\"4G\"}}",
        mac);
    int n = snprintf(
        request, sizeof request,
        "POST /xiaozhi/ota/ HTTP/1.1\r\nHost: " OTA_HOST "\r\nDevice-Id: %s\r\nClient-Id: %s\r\n"
        "User-Agent: uniknect-stm32/1.0.0\r\nActivation-Version: 1\r\nAccept-Language: zh-CN\r\n"
        "Content-Type: application/json\r\nContent-Length: %u\r\nConnection: keep-alive\r\n\r\n%s",
        mac, client, (unsigned)strlen(body), body);
    bool ok = n > 0 && (size_t)n < sizeof request && tls_send(request, n) &&
              read_body(config, sizeof config);
    tls_close();
    if (!ok) {
        log_line("XZ OTA RESPONSE FAILED");
        return false;
    }
    char code[16];
    if (json_field(config, "activation", "code", code, sizeof code) > 0) {
        if (strspn(code, "0123456789") == strlen(code)) {
            snprintf(request, sizeof request, "XZ PAIR CODE %s", code);
            log_line(request);
        }
        status("PAIR DEVICE");
        memset(config, 0, sizeof config);
        return false;
    }
    char endpoint[128];
    log_line(json_field(config, "mqtt", "endpoint", endpoint, sizeof endpoint) > 0 ?
             "XZ OTA OFFERS MQTT" : "XZ OTA NO MQTT ENDPOINT");
#ifdef VOICE_XZ_MQTT
    ok = xz_mqtt_config(config);
    memset(config, 0, sizeof config);
    log_line(ok ? "XZ BOUND / MQTT CONFIG RECEIVED" : "XZ MQTT CONFIG INVALID");
#ifdef VOICE_WAKE
    /* Standby services MQTT keepalives. Negotiate the audio session only on wake. */
    if (ok && !xz_mqtt_connect()) {
        xz_mqtt_close();
        return false;
    }
#endif
    return ok;
#else
    version = json_number(config, "websocket", "version", 1);
    ok = json_field(config, "websocket", "url", url, sizeof url) > 0 &&
         json_field(config, "websocket", "token", token, sizeof token) >= 0;
    memset(config, 0, sizeof config);
    /* Credentials from this OTA service are scoped to its own WSS endpoint. */
    if (!ok || strncmp(url, origin, sizeof origin - 1) || strpbrk(url, " \t\r\n") ||
        strpbrk(token, "\r\n") || version < 1 || version > 3) {
        log_line("XZ OTA ENDPOINT INVALID");
        return false;
    }
    log_line("XZ BOUND / WSS CONFIG RECEIVED");
    return true;
#endif
}
bool xiaozhi_connect(void) {
#ifdef VOICE_XZ_MQTT
#ifdef VOICE_WAKE
    return xz_mqtt_connected() && xz_hello(3);
#else
    return xz_mqtt_connect() && xz_hello(3);
#endif
#else
    char mac[18], client[37], request[1024];
    identity(mac, client);
    uint32_t start = now_ms();
    if (!tls_host(OTA_HOST)) {
        log_line("XZ WSS TLS FAILED");
        return false;
    }
    char timing[48];
    snprintf(timing, sizeof timing, "XZ TLS OPEN %lu ms", (unsigned long)(now_ms() - start));
    log_line(timing);
    start = now_ms();
    int n = snprintf(request, sizeof request,
                     "Device-Id: %s\r\nClient-Id: %s\r\nProtocol-Version: %d\r\n%s%s%s%s", mac,
                     client, version, *token ? "Authorization: " : "",
                     *token && !strchr(token, ' ') ? "Bearer " : "", token, *token ? "\r\n" : "");
    bool ok = n > 0 && (size_t)n < sizeof request &&
              wire_upgrade(OTA_HOST, url + sizeof origin - 2, request);
    memset(token, 0, sizeof token);
    memset(request, 0, sizeof request);
    if (!ok) {
        log_line("XZ WSS UPGRADE FAILED");
        return false;
    }
    log_line("XZ WSS UPGRADE OK");
    snprintf(timing, sizeof timing, "XZ WS UPGRADE %lu ms", (unsigned long)(now_ms() - start));
    log_line(timing);
    return xz_hello(version);
#endif
}
