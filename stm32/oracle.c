#ifdef VOICE_OFFICIAL_LCD
#include "oracle.h"
#include "voice.h"
#include <stdio.h>

const char *const oracle_names[ORACLE_COUNT]={"摇签","塔罗","星座","圣杯"};
static const char *const lots[]={"云开见月","春水生波","松间听风","雨后初晴","静水行舟","灯下拾书","山路逢春","潮来有时","花开有期","竹报新安","明月照桥","溪石藏玉"};
static const char *const cards[]={"愚人","魔术师","女祭司","皇后","皇帝","教皇","恋人","战车","力量","隐士","命运之轮","正义","倒吊人","死神","节制","恶魔","高塔","星星","月亮","太阳","审判","世界"};
static const char *const signs[]={"白羊座","金牛座","双子座","巨蟹座","狮子座","处女座","天秤座","天蝎座","射手座","摩羯座","水瓶座","双鱼座"};
static const char *const themes[]={"沟通","行动","休息","好奇","耐心","专注","合作","创造"};
static const char *const instructions[]={
    "解读这支原创签，用一句话解释签意，再给一条今天可做的小事。",
    "根据这张大阿卡纳牌的牌名和正逆位，说出一个象征意义和一条反思建议。",
    "根据所选星座和本次主题给一条具体建议，不要声称知道实时星象。",
    "按民俗掷筊解释这次两片的朝向和杯象，并给一句温和的建议。"
};
static const char *const start_hints[]={"摇动或按中键","中键翻牌","上下选 中键确认","中键掷杯"};
static volatile enum oracle_page page;
static int app, sign;
static unsigned frame, cup_faces;
static uint32_t since;
static char result[80];

int oracle_page_now(void) { return page; }
const char *oracle_result(void) { return result; }
unsigned oracle_cup_faces(void) { return cup_faces; }
const char *oracle_instruction(void) { return instructions[app]; }

static void show(void) {
    const char *text=result, *hint="";
    switch (page) {
    case APP_MENU: hint="上下选 中键进入"; break;
    case APP_READY:
        text=app==ZODIAC ? signs[sign] : (const char *[]){"静心摇一签","抽一张大牌","","心中想个问题"}[app];
        hint=start_hints[app]; break;
    case APP_MOTION: text=(const char *[]){"摇签中","翻牌中","连星中","落杯中"}[app]; break;
    case APP_RESULT: hint="等待解读"; break;
    case APP_READING: hint="小智解读中"; break;
    case APP_DONE: hint="中键再玩 左键返回"; break;
    case APP_ERROR: hint="中键重试 左键返回"; break;
    default: break;
    }
    oracle_draw(page,app,frame,text,hint);
}
static void draw_once(void) {
    uint32_t r=random_word();
    switch (app) {
    case LOTS: {
        unsigned n=r%12;
        snprintf(result,sizeof result,"第%u签 · %s",n+1,lots[n]); break;
    }
    case TAROT:
        snprintf(result,sizeof result,"%s · %s",cards[(r>>1)%22],(r&1)?"正位":"逆位"); break;
    case ZODIAC:
        snprintf(result,sizeof result,"%s · %s",signs[sign],themes[r%8]); break;
    case BLOCKS: {
        const char *faces[]={"阴杯 · 双凸面朝上","圣杯 · 一平一凸","圣杯 · 一平一凸","笑杯 · 双平面朝上"};
        cup_faces=r&3;
        snprintf(result,sizeof result,"%s",faces[cup_faces]); break;
    }
    }
    log_line("APP RESULT");
    log_line(result);
}
/* Keep the transition callable in the linked Cortex-M UI regression. */
__attribute__((noinline,used)) void oracle_finished(int ok) {
    if (page!=APP_READING) return;
    page=ok?APP_DONE:APP_ERROR;
    log_line(ok?"APP READING COMPLETE":"APP READING FAILED");
    show();
}
enum action oracle_input(enum action key,bool shake,bool connected) {
    uint32_t now=now_ms();
    if (page==APP_CLOSED) {
        if (key==NAV_BACK || key==NAV_NEXT || key==NAV_PREV) return IDLE;
        if (key!=NAV_FORWARD) return key;
        page=APP_MENU;
    } else if (key==NAV_BACK || key==END_SESSION) {
        page=page==APP_MENU?APP_CLOSED:APP_MENU;
    } else if (page==APP_MENU) {
        if (key==NAV_NEXT || key==NAV_PREV) app=(app+(key==NAV_NEXT?1:ORACLE_COUNT-1))%ORACLE_COUNT;
        else if (key==BUTTON_TALK || key==NAV_FORWARD) page=APP_READY;
        else return IDLE;
    } else if (page==APP_READY) {
        if (app==ZODIAC && (key==NAV_NEXT || key==NAV_PREV))
            sign=(sign+(key==NAV_NEXT?1:11))%12;
        else if (key==BUTTON_TALK || (shake && app==LOTS)) {
            frame=0; since=now; page=APP_MOTION;
        } else return IDLE;
    } else if (page==APP_MOTION) {
        unsigned step=(now-since)/75;
        if (step==frame) return IDLE;
        frame=step;
        if (step>=18) {
            draw_once();
            since=now;
            page=APP_RESULT;
        }
    } else if (page==APP_RESULT) {
        if (!connected || now-since<650) return IDLE;
        page=APP_READING; show(); return APP_INTERPRET;
    } else if (page==APP_ERROR && key==BUTTON_TALK) {
        page=APP_RESULT; since=now;
    } else if (page==APP_DONE && key==BUTTON_TALK) page=APP_READY;
    else return IDLE;
    if (page!=APP_MOTION) frame=0;
    show();
    return IDLE;
}
#endif
