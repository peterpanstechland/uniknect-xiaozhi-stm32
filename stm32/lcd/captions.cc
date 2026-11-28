#include "captions.h"
#include "src/misc/lv_text_private.h"
#include <cstring>

namespace {
lv_obj_t *target;
char *pending;
uint32_t deadline;

bool closing_punctuation(const char *s) {
    switch(lv_text_encoded_next(s,nullptr)) {
    case 0x3002: case 0x3001: case 0xff0c: case 0xff01: case 0xff1f:
    case 0xff1b: case 0xff1a: case 0xff09: case 0x300b: case 0x201d:
    case 0x2019: case 0x300d: case 0x3011: return true;
    default: return false;
    }
}

void show_page() {
    const lv_font_t *font=lv_obj_get_style_text_font(target,LV_PART_MAIN);
    lv_text_attributes_t metrics;
    lv_text_attributes_init(&metrics);
    metrics.max_width=lv_obj_get_content_width(target);
    metrics.letter_space=lv_obj_get_style_text_letter_space(target,LV_PART_MAIN);
    int spacing=lv_obj_get_style_text_line_space(target,LV_PART_MAIN);
    int rows=(lv_obj_get_content_height(target)+spacing)/(font->line_height+spacing);
    size_t length=std::strlen(pending), end=0;
    // Neither the three-line chat footer nor the application body exceeds six lines.
    size_t breaks[6];
    int count=0;
    while(count<rows && count<6 && end<length) {
        const char *line=pending+end;
        uint32_t n=lv_text_get_next_line(line,length-end,font,nullptr,&metrics);
        if(!n) return;
        if(line[n] && line[n-1]!='\n' && line[n-1]!='\r' && closing_punctuation(line+n)) {
            uint32_t previous=n;
            lv_text_encoded_prev(line,&previous);
            if(previous) n=previous;
        }
        end+=n;
        breaks[count++]=end;
    }
    if(!count) return;
    char *page=static_cast<char*>(lv_malloc(end+count));
    if(!page) return;
    size_t from=0,used=0;
    for(int row=0;row<count;row++) {
        size_t size=breaks[row]-from;
        std::memcpy(page+used,pending+from,size);
        used+=size; from=breaks[row];
        if(row+1<count && page[used-1]!='\n' && page[used-1]!='\r') page[used++]='\n';
    }
    page[used]='\0';
    lv_label_set_text(target,page);
    lv_free(page);
    std::memmove(pending,pending+end,length-end+1);
    // Hold a full page for reading, even if the next sentence arrives early.
    deadline=lv_tick_get()+900+lv_text_get_encoded_length(lv_label_get_text(target))*145;
}
}

void captions_clear() {
    if(pending) lv_free(pending);
    pending=nullptr; target=nullptr;
}

void captions_show(lv_obj_t *label,const char *text,bool append) {
    if(!append || target!=label) captions_clear();
    bool first=target==nullptr;
    size_t old=pending?std::strlen(pending):0, incoming=std::strlen(text);
    // Keep a stalled stream bounded on the MCU. A new sentence replaces an exhausted backlog.
    if(old+incoming>4096) old=0;
    if(incoming>4096) return;
    auto *buf=static_cast<char*>(lv_realloc(pending,old+incoming+1));
    if(!buf) return;
    pending=buf;
    std::memcpy(pending+old,text,incoming+1);
    target=label;
    lv_obj_update_layout(label);
    if(first || (int32_t)(lv_tick_get()-deadline)>=0) {
        if(*pending) show_page();
        else lv_label_set_text(label,"");
    }
}

void captions_service() {
    if(pending && *pending && (int32_t)(lv_tick_get()-deadline)>=0) show_page();
}
