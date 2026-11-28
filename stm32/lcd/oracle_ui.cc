#include <lvgl.h>
#include "src/misc/cache/instance/lv_image_cache.h"
#include <cstdlib>
#include <cstring>
#include "../oracle.h"
#include "captions.h"

namespace {
constexpr int width=96,height=56;
constexpr uint32_t ink=0x132237, paper=0xf6eddf, muted=0xbac7ce;
constexpr uint32_t colors[]={0xf2af70,0xd5acfa,0x83d3e6,0xf39b91};
constexpr uint32_t palette[]={ink,0x223650,0x455878,0xf5ecdc,0xe7b776,0xd97751,
                             0x923c43,0x9476bb,0xceb5ea,0x78d2db,0x4d899d,0xf39b91,
                             0x753e4c,0xf5d998,0x634b69,0xd8deda};
lv_obj_t *panel,*title,*hint,*caption,*art,*rows[ORACLE_COUNT];
lv_image_dsc_t sprite;
uint8_t *pixels;
const lv_font_t *font;
int last_page=-1,last_app=-1;
bool reading_text;

void dot(int x,int y,int color) {
    if (unsigned(x)>=width || unsigned(y)>=height) return;
    auto &b=pixels[64+y*width/2+x/2];
    if (x&1) b=(b&0xf0)|color;
    else b=(b&15)|(color<<4);
}
void line(int x,int y,int x1,int y1,int c) {
    int dx=std::abs(x1-x),dy=-std::abs(y1-y),sx=x<x1?1:-1,sy=y<y1?1:-1,err=dx+dy;
    for (;;) {
        dot(x,y,c);
        if (x==x1 && y==y1) return;
        int e=2*err;
        if (e>=dy) {err+=dy;x+=sx;}
        if (e<=dx) {err+=dx;y+=sy;}
    }
}
void box(int x,int y,int w,int h,int c) {
    for (int j=0;j<h;j++) for(int i=0;i<w;i++) dot(x+i,y+j,c);
}
void oval(int x,int y,int w,int h,int c) {
    for (int j=-h;j<=h;j++) for(int i=-w;i<=w;i++)
        if (i*i*h*h+j*j*w*w<=w*w*h*h) dot(x+i,y+j,c);
}
void star(int x,int y,int r,int c) {
    line(x-r,y,x+r,y,c); line(x,y-r,x,y+r,c);
}
void picture(int page,int app,unsigned frame) {
    std::memset(pixels+64,0,width*height/2);
    static const int wave[]={0,2,4,5,4,2,0,-2,-4,-5,-4,-2};
    int move=wave[frame%12];
    for(int i=0;i<16;i++) dot((i*37+7)%96,(i*17+5)%54,(i+frame/3)%5?1:2);
    if (app==LOTS) {
        int x=48+move;
        oval(48,51,19,2,1);
        for(int i=-2;i<=2;i++) {
            int tip=x+i*7+move, top=9+(i*i*3)%7-(i==0 && frame>8?8:0);
            for(int t=0;t<3;t++) line(x+i*4+t,31,tip+t,top,4);
            line(tip,top,tip+2,top,5);
        }
        for(int j=0;j<21;j++) line(x-15+j/7,27+j,x+15-j/7,27+j,6);
        box(x-15,26,31,4,5); box(x-11,45,23,2,4);
        for(int j=-4;j<=4;j++) line(x-4+std::abs(j),37+j,x+4-std::abs(j),37+j,13);
    } else if(app==TAROT) {
        for(int i=0;i<2;i++) {
            box(27+i*4,9-i*2,28,40,2); box(29+i*4,11-i*2,24,36,1);
        }
        int w=frame ? 3+std::abs((int)(frame%12)-6)*2:16;
        box(54-w,5,w*2+1,44,8); box(56-w,7,w*2-3,40,7);
        box(57-w,8,w*2-5,38,1);
        for(int j=-10;j<=10;j++) {
            int span=(10-std::abs(j))*w/18;
            line(54-span,26+j,54+span,26+j,8);
        }
        star(54,26,w>8?4:1,13);
    } else if(app==ZODIAC) {
        static const int points[][2]={{17,34},{31,18},{44,29},{59,12},{74,20},{68,38},{82,45}};
        for(int i=0;i<7;i++) {
            int x=points[i][0],y=points[i][1];
            if(i) line(points[i-1][0],points[i-1][1],x,y,frame && i>=(int)(frame%8)?2:10);
            star(x,y,i==(int)(frame%7)?4:2,9); dot(x,y,3);
        }
    } else {
        for(int i=0;i<2;i++) {
            int phase=(frame+3*i)%8;
            int lift=page==APP_MOTION ? (4-std::abs(phase-4))*(18-(int)frame)/3 : 0;
            bool flat=page>=APP_RESULT ? ((oracle_cup_faces()>>i)&1) : (phase/2)%2;
            int x=i?68:28, y=37-lift+(i?3:0);
            oval(x,49+i*3,15,2,1);
            for(int j=-15;j<=15;j++) {
                int arc=j*j/28, depth=9-arc;
                int top=y+arc/2;
                line(x+j,top,x+j,top+depth,flat?5:6);
                dot(x+j,top,flat?13:11);
                if(!flat && depth>3) dot(x+j,top+depth/2,5);
            }
        }
    }
    lv_image_cache_drop(&sprite);
    lv_obj_invalidate(art);
}
lv_obj_t *label(int x,int y,int w,int h,uint32_t color) {
    lv_obj_t *o=lv_label_create(panel);
    lv_obj_set_pos(o,x,y); lv_obj_set_size(o,w,h);
    lv_obj_set_style_text_font(o,font,0);
    lv_obj_set_style_text_color(o,lv_color_hex(color),0);
    lv_label_set_long_mode(o,LV_LABEL_LONG_WRAP);
    return o;
}
void visible(lv_obj_t *o,bool show) {
    if(show) lv_obj_remove_flag(o,LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o,LV_OBJ_FLAG_HIDDEN);
}
void open_panel() {
    panel=lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel,128,160);
    lv_obj_set_style_bg_color(panel,lv_color_hex(ink),0);
    lv_obj_set_style_bg_opa(panel,LV_OPA_COVER,0);
    lv_obj_remove_flag(panel,LV_OBJ_FLAG_SCROLLABLE);
    title=label(7,4,114,19,paper);
    hint=label(4,138,120,22,muted);
    lv_obj_set_style_text_align(hint,LV_TEXT_ALIGN_CENTER,0);
    caption=label(4,85,120,50,paper);
    lv_obj_set_style_text_align(caption,LV_TEXT_ALIGN_CENTER,0);
    for(int i=0;i<ORACLE_COUNT;i++) {
        rows[i]=label(7,28+i*26,114,23,paper);
        lv_obj_set_style_pad_left(rows[i],8,0);
        lv_obj_set_style_pad_top(rows[i],2,0);
        lv_obj_set_style_radius(rows[i],3,0);
        lv_obj_set_style_bg_opa(rows[i],LV_OPA_COVER,0);
        lv_label_set_text(rows[i],oracle_names[i]);
    }
    pixels=(uint8_t*)lv_malloc(64+width*height/2);
    art=lv_image_create(panel);
    lv_obj_set_pos(art,16,25);
    if(pixels) {
        for(int i=0;i<16;i++) {
            uint32_t c=palette[i];
            pixels[4*i]=c; pixels[4*i+1]=c>>8; pixels[4*i+2]=c>>16; pixels[4*i+3]=255;
        }
        sprite.header.magic=LV_IMAGE_HEADER_MAGIC;
        sprite.header.cf=LV_COLOR_FORMAT_I4; sprite.header.w=width; sprite.header.h=height;
        sprite.header.stride=width/2; sprite.data_size=64+width*height/2; sprite.data=pixels;
        lv_image_set_src(art,&sprite);
    }
}
}
extern "C" void oracle_ui_font(const lv_font_t *f) { font=f; }
extern "C" void oracle_draw(int page,int app,unsigned frame,const char *text,const char *help) {
    if(page==APP_CLOSED) {
        if(panel) {
            captions_clear();
            lv_obj_delete(panel); panel=nullptr;
            if(pixels) { lv_image_cache_drop(&sprite); lv_free(pixels); pixels=nullptr; }
        }
        last_page=-1; return;
    }
    if(!panel) { captions_clear(); open_panel(); }
    if(page!=last_page || app!=last_app || page!=APP_MOTION) {
        bool menu=page==APP_MENU;
        if(page!=APP_DONE && page!=APP_READING) { captions_clear(); reading_text=false; }
        bool transcript=reading_text && (page==APP_READING || page==APP_DONE);
        lv_obj_set_height(title,transcript?39:19);
        lv_label_set_text(title,transcript?oracle_result():(menu?"小智应用":oracle_names[app]));
        lv_obj_set_style_text_color(title,lv_color_hex(menu?paper:colors[app]),0);
        for(int i=0;i<ORACLE_COUNT;i++) {
            visible(rows[i],menu);
            if(menu) {
                lv_obj_set_style_bg_color(rows[i],lv_color_hex(i==app?colors[i]:0x223650),0);
                lv_obj_set_style_text_color(rows[i],lv_color_hex(i==app?ink:paper),0);
            }
        }
        visible(art,!menu && !transcript); visible(caption,!menu);
        if(!menu && !transcript) {
            lv_obj_set_pos(caption,4,85);
            lv_obj_set_size(caption,120,50);
            lv_obj_set_style_text_align(caption,LV_TEXT_ALIGN_CENTER,0);
            lv_label_set_text(caption,text);
        }
        lv_label_set_text(hint,help);
    }
    if(pixels && page!=APP_MENU && !reading_text) picture(page,app,frame);
    last_page=page; last_app=app;
}
extern "C" void oracle_caption(const char *text) {
    if(!panel || last_page!=APP_READING || !*text || std::strncmp(text,"% ",2)==0) return;
    if(!reading_text) {
        visible(art,false);
        lv_obj_set_height(title,39);
        lv_label_set_text(title,oracle_result());
        lv_obj_set_pos(caption,5,47); lv_obj_set_size(caption,118,86);
        lv_obj_set_style_text_align(caption,LV_TEXT_ALIGN_LEFT,0);
        lv_obj_set_style_text_line_space(caption,2,0);
    }
    captions_show(caption,text,reading_text);
    reading_text=true;
}
