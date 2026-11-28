#include "sensors.h"
#include "voice.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool engine, nmea;
static uint32_t attempt;
static void read_mode(char *s, void *ctx) { *(int*)ctx=atoi(s); }
static void nmea_config(char *s, void *ctx) {
    char *comma=strchr(s,',');
    if (comma) *(int*)ctx=atoi(comma+1);
}
void gnss_start(void) {
    if (engine || (attempt && now_ms()-attempt<30000)) return;
    attempt=now_ms();
    int mode=-1;
    sensor_at_query("AT+QGPS?","+QGPS: ",read_mode,&mode);
    engine=mode==1 || at_ok("AT+QGPS=1",2000);
    if (!engine) { log_line("GNSS ENGINE UNAVAILABLE"); return; }
    int cfg=-1;
    sensor_at_query("AT+QGPSCFG=\"nmeasrc\"","+QGPSCFG: ",nmea_config,&cfg);
    nmea=cfg==1 || (cfg==0 && at_ok("AT+QGPSCFG=\"nmeasrc\",1",600));
    log_line(nmea?"GNSS ENGINE ON / GSV ENABLED":"GNSS ENGINE ON");
}
static int split(char *s,char **parts,int cap) {
    int n=0;
    while (n<cap) {
        parts[n++]=s;
        char *comma=strchr(s,',');
        if (!comma) break;
        *comma=0; s=comma+1;
    }
    return n;
}
typedef struct { char summary[110],position[72]; int view,cn0; } Fix;
static bool decimal(const char *p) {
    if (*p=='-') ++p;
    if (*p<'0' || *p>'9') return false;
    p+=strspn(p,"0123456789");
    if (*p=='.') { ++p; p+=strspn(p,"0123456789"); }
    return !*p;
}
static void location_row(char *s,void *ctx) {
    Fix *f=ctx; char *p[12];
    if (split(s,p,12)!=11 || (strcmp(p[5],"2") && strcmp(p[5],"3")) ||
        !decimal(p[1]) || !decimal(p[2]) || !decimal(p[3]) || !decimal(p[10]) ||
        strlen(p[1])>14 || strlen(p[2])>14 || strlen(p[3])>8 || strlen(p[10])>3) return;
    snprintf(f->summary,sizeof f->summary,"fix=%sD satellites_used=%s HDOP=%s",p[5],p[10],p[3]);
    snprintf(f->position,sizeof f->position," latitude=%s longitude=%s",p[1],p[2]);
}
static void gsv_row(char *s,void *ctx) {
    Fix *f=ctx; char *p[24];
    char *star=strchr(s,'*');
    if (star) *star=0;
    int n=split(s,p,24);
    if (n<4 || strlen(p[0])!=6 || strcmp(p[0]+3,"GSV") || !decimal(p[3])) return;
    int view=atoi(p[3]);
    if (view>=0 && view<=99 && view>f->view) f->view=view;
    for (int i=7;i<n;i+=4) {
        if (!decimal(p[i])) continue;
        int val=atoi(p[i]);
        if (val>0 && val<=99 && val>f->cn0) f->cn0=val;
    }
}
void gnss_describe(bool location,char *out,unsigned cap) {
    gnss_start();
    if (!engine) { snprintf(out,cap,"GNSS engine unavailable. No current fix or coordinates."); return; }
    Fix f={.view=-1,.cn0=-1};
    int rc=sensor_at_query("AT+QGPSLOC=2","+QGPSLOC: ",location_row,&f);
    if (rc || !*f.summary) {
        if (rc==516) strcpy(f.summary,"searching, no position fix (CME 516)");
        else { snprintf(f.summary,sizeof f.summary,"position unavailable (AT result %d)",rc); engine=false; }
        f.position[0]=0;
    }
    if (nmea && sensor_at_query("AT+QGPSGNMEA=\"GSV\"","+QGPSGNMEA: ",gsv_row,&f)) f.view=f.cn0=-1;
    char count[16]="unknown", signal[16]="unknown";
    if (f.view>=0) snprintf(count,sizeof count,"%d",f.view);
    if (f.cn0>=0) snprintf(signal,sizeof signal,"%d",f.cn0);
    snprintf(out,cap,"%s%s; in_view_largest_GSV_group=%s; strongest_CN0_dBHz=%s",
             f.summary,location?f.position:"",count,signal);
}
