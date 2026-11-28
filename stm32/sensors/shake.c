#include "sensors.h"
#include "voice.h"
#include <string.h>
#include <stdlib.h>

extern const uint8_t shake_mp3[], shake_mp3_end[];
#define SHAKE_FILE "UFS:va_shake1.mp3"

static void file_size(char *line,void *ctx) {
    char *comma=strrchr(line,',');
    if (comma) *(int*)ctx=atoi(comma+1);
}
static bool matches(unsigned size) {
    int listed=-1;
    if (sensor_at_query("AT+QFLST=\"" SHAKE_FILE "\"","+QFLST: ",file_size,&listed) || listed!=(int)size) return false;
    int fd=file_open(SHAKE_FILE,2);
    if (fd<0) return false;
    uint8_t block[384];
    unsigned pos=0;
    while (pos<size) {
        unsigned n=size-pos;
        if (n>sizeof block) n=sizeof block;
        if (file_read(fd,block,n)!=(int)n || memcmp(block,shake_mp3+pos,n)) break;
        pos+=n;
    }
    file_close(fd);
    return pos==size;
}
static bool install_clip(void) {
    unsigned size=(uintptr_t)shake_mp3_end-(uintptr_t)shake_mp3;
    if (matches(size)) return true;
    int fd=file_open(SHAKE_FILE,1); /* truncate this project's sound only */
    if (fd<0) return false;
    bool ok=true;
    for (unsigned pos=0; ok && pos<size; pos+=1024) {
        unsigned n=size-pos;
        ok=file_write(fd,shake_mp3+pos,n>1024?1024:n);
    }
    file_close(fd);
    return ok && matches(size);
}
void shake_feedback(void) {
    static bool installed;
    log_line("IMU SHAKE / LOCAL FEEDBACK");
    if (!installed) installed=install_clip();
    if (installed && start_wav(SHAKE_FILE) && wait_local_play(5500)) {
        log_line("IMU SHAKE / PLAY END");
    } else {
        if (installed) at_ok("AT+QAUDSTOP",500);
        installed=false;
        log_line("IMU SHAKE / PLAY FAILED");
    }
}
