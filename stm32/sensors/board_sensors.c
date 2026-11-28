/* Dedicated open-drain I2C bus on the Arduino D15/D14 pins. The input task
   owns the bus; the modem and LVGL stay on the existing voice task. */
#include "sensors.h"
#include "voice.h"
#include "stm32f413xx.h"
#include "FreeRTOS.h"
#include "task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SCL = 1u<<8, SDA = 1u<<9, LIS = 0x19, AHT = 0x38 };
static BoardReadings data;
static bool lis_ready, measuring;
static uint32_t imu_due, climate_due, consumed;

static void delay_bus(void) { for (volatile int i=0; i<32; ++i) __NOP(); }
static void line(unsigned pin, bool high) {
    GPIOB->BSRR = high ? pin : pin<<16;
    delay_bus();
}
static bool clock_high(void) {
    line(SCL,true);
    for (unsigned i=0; i<1200; ++i) if (GPIOB->IDR & SCL) return true;
    return false;
}
static bool start_bus(void) {
    line(SDA,true);
    if (!clock_high() || !(GPIOB->IDR & SDA)) return false;
    line(SDA,false); line(SCL,false);
    return true;
}
static bool send_byte(uint8_t byte) {
    for (unsigned i=0; i<8; ++i,byte<<=1) {
        line(SDA,byte&0x80);
        if (!clock_high()) return false;
        line(SCL,false);
    }
    line(SDA,true);
    if (!clock_high()) return false;
    bool ack = !(GPIOB->IDR & SDA);
    line(SCL,false);
    return ack;
}
static bool receive_byte(uint8_t *byte, bool last) {
    unsigned value=0;
    line(SDA,true);
    for (unsigned i=0; i<8; ++i) {
        if (!clock_high()) return false;
        value = (value<<1) | ((GPIOB->IDR & SDA)!=0);
        line(SCL,false);
    }
    line(SDA,last);
    if (!clock_high()) return false;
    line(SCL,false); line(SDA,true);
    *byte = value;
    return true;
}
static bool transfer(uint8_t addr, const uint8_t *tx, unsigned n, uint8_t *rx, unsigned m) {
    bool ok = start_bus();
    if (n && ok) ok = send_byte(addr<<1);
    for (unsigned i=0; ok && i<n; ++i) ok = send_byte(tx[i]);
    if (m && ok) ok = (!n || start_bus()) && send_byte((addr<<1)|1);
    for (unsigned i=0; ok && i<m; ++i) ok = receive_byte(rx+i,i+1==m);
    line(SDA,false); clock_high(); line(SDA,true);
    return ok;
}
void sensors_start(void) {
    GPIOB->BSRR = SCL|SDA;
    GPIOB->OTYPER |= SCL|SDA;
    GPIOB->PUPDR = (GPIOB->PUPDR & ~(15u<<16)) | (5u<<16);
    GPIOB->MODER = (GPIOB->MODER & ~(15u<<16)) | (5u<<16);
    /* Release a slave left halfway through a read by an MCU-only reset. */
    for (unsigned i=0; i<9 && !(GPIOB->IDR&SDA); ++i) { line(SCL,false); clock_high(); }
    line(SDA,false); clock_high(); line(SDA,true);
}
static void sample_motion(uint32_t now) {
    uint8_t reg=0x0f, id, axes[6];
    if (!lis_ready) {
        const uint8_t ctrl1[]={0x20,0x47}, ctrl4[]={0x23,0x98}; /* 50 Hz, ±4 g, HR, BDU */
        lis_ready = transfer(LIS,&reg,1,&id,1) && id==0x33 &&
                    transfer(LIS,ctrl4,2,NULL,0) && transfer(LIS,ctrl1,2,NULL,0);
        imu_due = now+(lis_ready?30:1000);
        return;
    }
    reg = 0x28|0x80;
    if (!transfer(LIS,&reg,1,axes,6)) {
        data.motion_ok=lis_ready=false; imu_due=now+1000; return;
    }
    int xyz[3];
    for (int i=0; i<3; ++i) xyz[i]=((int16_t)(axes[2*i]|(axes[2*i+1]<<8))/16)*2;
    static unsigned peaks;
    static uint32_t first, last;
    if (!data.motion_ok || now-first>750) peaks=0;
    int delta=abs(xyz[0]-data.x)+abs(xyz[1]-data.y)+abs(xyz[2]-data.z);
    if (data.motion_ok && delta>=650 && now-last>=65 && (!data.shakes || now-data.shake_at>=5000)) {
        if (!peaks) first=now;
        last=now;
        if (++peaks>=3) { ++data.shakes; data.shake_at=now; peaks=0; }
    }
    data.x=xyz[0]; data.y=xyz[1]; data.z=xyz[2]; data.motion_at=now; data.motion_ok=true;
    imu_due=now+20;
}
static void sample_climate(uint32_t now) {
    const uint8_t trigger[]={0xac,0x33,0};
    uint8_t b[7];
    if (!measuring) {
        measuring=transfer(AHT,trigger,3,NULL,0);
        if (!measuring) data.climate_ok=false;
        climate_due=now+(measuring?90:2000);
        return;
    }
    measuring=false;
    climate_due=now+2000;
    data.climate_ok=false;
    if (!transfer(AHT,NULL,0,b,7) || (b[0]&0x88)!=0x08) return;
    uint8_t crc=0xff;
    for (unsigned i=0; i<6; ++i) {
        crc^=b[i];
        for (unsigned k=0; k<8; ++k) crc=(crc&0x80)?(crc<<1)^0x31:crc<<1;
    }
    if (crc!=b[6]) return;
    uint32_t h=(b[1]<<12)|(b[2]<<4)|(b[3]>>4), t=((b[3]&15)<<16)|(b[4]<<8)|b[5];
    data.temp10=(int)((t*2000+524288)>>20)-500;
    data.rh10=(h*1000+524288)>>20;
    data.climate_at=now; data.climate_ok=true;
}
void sensors_poll(unsigned light_adc) {
    uint32_t now=now_ms();
    data.light=light_adc;
    if ((int32_t)(now-imu_due)>=0) sample_motion(now);
    if ((int32_t)(now-climate_due)>=0) sample_climate(now);
}
BoardReadings sensors_read(void) {
    taskENTER_CRITICAL();
    BoardReadings copy=data;
    taskEXIT_CRITICAL();
    return copy;
}
bool sensors_take_shake(unsigned max_age_ms) {
    BoardReadings r=sensors_read();
    if (r.shakes==consumed) return false;
    consumed=r.shakes;
    return now_ms()-r.shake_at<max_age_ms;
}
void sensors_show_temperature(void) {
    static uint32_t due;
    uint32_t now=now_ms();
    if ((int32_t)(now-due)<0) return;
    BoardReadings r=sensors_read();
    display_temperature(r.climate_ok && now-r.climate_at<6000,r.temp10);
    due=now+400;
}
void sensors_describe(const char *view,char *out,unsigned cap) {
    BoardReadings r=sensors_read();
    uint32_t now=now_ms();
    if (!strcmp(view,"motion")) {
        if (!r.motion_ok || now-r.motion_at>1000) { snprintf(out,cap,"Accelerometer unavailable"); return; }
        snprintf(out,cap,"LIS2DH12 x=%d y=%d z=%d mg including gravity; shakes=%lu; last_shake_age_s=%ld",
                 r.x,r.y,r.z,(unsigned long)r.shakes,r.shakes?(long)((now-r.shake_at)/1000):-1L);
    } else {
        char climate[95]="AHT20 unavailable";
        if (r.climate_ok && now-r.climate_at<6000)
            snprintf(climate,sizeof climate,"ambient=%s%d.%d C RH=%d.%d%% age_ms=%lu",
                     r.temp10<0?"-":"",abs(r.temp10)/10,abs(r.temp10)%10,r.rh10/10,r.rh10%10,(unsigned long)(now-r.climate_at));
        snprintf(out,cap,"%s; light_ADC=%d/4095 raw, uncalibrated, not lux",climate,r.light);
    }
}
