#include "voice.h"
#include "ff.h"
#include "diskio.h"
#include <string.h>
#include <jsmn.h>

DSTATUS disk_status(BYTE drive) { return drive ? STA_NOINIT : 0; }
DSTATUS disk_initialize(BYTE drive) { return disk_status(drive); }
DRESULT disk_read(BYTE drive, BYTE *dst, LBA_t lba, UINT count) {
    if (drive || lba >= 480 || count > 480 - lba)
        return RES_PARERR;
    for (unsigned i = 0; i < count; i++, lba++, dst += 512) {
        uintptr_t addr = lba < 352 ? 0x08004000u + 512 * lba : 0x08040000u + 512 * (lba - 352);
        memcpy(dst, (const void *)addr, 512);
    }
    return RES_OK;
}
DRESULT disk_ioctl(BYTE d, BYTE cmd, void *out) {
    (void)d;
    (void)cmd;
    (void)out;
    return RES_PARERR;
}
static bool matches(const char *s, const jsmntok_t *t, const char *v) {
    return (size_t)(t->end - t->start) == strlen(v) && !memcmp(s + t->start, v, strlen(v));
}
static int lookup(const char *s, jsmntok_t *t, int n, int obj, const char *name) {
    if (obj < 0 || t[obj].type != JSMN_OBJECT)
        return -1;
    for (int i = obj + 1; i + 1 < n && t[i].start < t[obj].end;) {
        if (matches(s, &t[i], name))
            return i + 1;
        int end = t[i + 1].end;
        i += 2;
        while (i < n && t[i].start < end)
            i++;
    }
    return -1;
}
static int field(const char *s, const char *object, const char *key, char *out, size_t cap, jsmntype_t type) {
#ifdef VOICE_XIAOZHI
    static jsmntok_t tokens[220];
#else
    static jsmntok_t tokens[512];
#endif
    jsmn_parser parser;
    jsmn_init(&parser);
    int n = jsmn_parse(&parser, s, strlen(s), tokens, sizeof tokens / sizeof tokens[0]);
    if (n < 1)
        return -1;
    int obj = 0;
#ifdef VOICE_WAKE
    /* XiaoZhi MCP parameters are nested under payload.params.arguments. */
    while (object && strchr(object, '.')) {
        const char *dot = strchr(object, '.');
        size_t len = (size_t)(dot - object);
        char part[24];
        if (len >= sizeof part) return -1;
        memcpy(part, object, len);
        part[len] = 0;
        obj = lookup(s, tokens, n, obj, part);
        object = dot + 1;
    }
#endif
    if (object) obj = lookup(s, tokens, n, obj, object);
    int i = lookup(s, tokens, n, obj, key);
    if (i < 0 || tokens[i].type != type)
        return -1;
    size_t len = tokens[i].end - tokens[i].start;
    if (len >= cap)
        return -1;
    memcpy(out, s + tokens[i].start, len);
    out[len] = 0;
    return (int)len;
}
int json_field(const char *s, const char *object, const char *key, char *out, size_t cap) {
    return field(s, object, key, out, cap, JSMN_STRING);
}
int json_number(const char *s, const char *object, const char *key, int fallback) {
    char value[9];
    if (field(s, object, key, value, sizeof value, JSMN_PRIMITIVE) <= 0) return fallback;
    int number = 0;
    for (char *p = value; *p; ++p) {
        if (*p < '0' || *p > '9') return fallback;
        number = number * 10 + *p - '0';
    }
    return number;
}
bool read_config_key(char *key, size_t size) {
    static FATFS fs;
    FIL f;
    UINT n = 0;
    char buf[768];
    if (f_mount(&fs, "", 1) != FR_OK || f_open(&f, "desk_config.json", FA_READ) != FR_OK)
        return false;
    FRESULT rc = f_read(&f, buf, sizeof buf - 1, &n);
    f_close(&f);
    buf[n] = 0;
    int len = rc == FR_OK ? json_field(buf, NULL, "key", key, size) : -1;
    memset(buf, 0, sizeof buf);
    for (int i = 0; i < len; i++)
        if (key[i] < 33 || key[i] > 126)
            return false;
    return len > 0;
}
