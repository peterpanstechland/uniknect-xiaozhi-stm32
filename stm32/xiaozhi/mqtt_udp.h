#pragma once
#include "voice.h"

bool xz_mqtt_config(const char *ota);
bool xz_mqtt_connect(void);
bool xz_mqtt_publish(const char *json);
bool xz_udp_negotiate(const char *hello);
bool xz_udp_voice(const uint8_t *opus, unsigned bytes, uint32_t timestamp);
/* Return 1 for a control message (kind 1) or an Opus frame (kind 2), 0 if idle. */
int xz_mqtt_event(uint8_t *out, unsigned cap, unsigned *kind, unsigned *size, bool audio);
void xz_mqtt_close(void);
void xz_udp_close(void);
void xz_udp_stats(void);
