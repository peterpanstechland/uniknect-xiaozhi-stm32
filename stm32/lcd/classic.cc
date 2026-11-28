// Thin board port for the unmodified upstream LcdDisplay::SetupUI and SetChatMessage.
#include <lvgl.h>
#include <material_symbols.h>
#include <cbin_font.h>
#include <cstdio>
#include <cstring>
#include "official_strings.h"
#include "art_names.h"
#include "captions.h"
#include "../oracle.h"

extern "C" {
uint32_t now_ms(void);
void log_line(const char*);
void lcd_board_start(void);
void lcd_board_write(int x, int y, int w, int h, const uint16_t* rgb);
extern const uint8_t official_faces[], official_common_font[];
void oracle_ui_font(const lv_font_t *font);
}
LV_FONT_DECLARE(font_material_symbols_14_1);
LV_FONT_DECLARE(font_material_symbols_30_4);

struct FontRef {
    const lv_font_t *value;
    const lv_font_t *font() const { return value; }
};
struct LvglTheme {
    FontRef text, icon, large;
    FontRef *text_font() { return &text; }
    FontRef *icon_font() { return &icon; }
    FontRef *large_icon_font() { return &large; }
    int spacing(int n) const { return 2*n; }
    lv_color_t background_color() const { return lv_color_white(); }
    lv_color_t text_color() const { return lv_color_black(); }
    lv_color_t border_color() const { return lv_color_black(); }
    lv_color_t low_battery_color() const { return lv_color_black(); }
};
struct Display {
    bool setup_ui_called_;
    void SetupUI() { setup_ui_called_ = true; }
};
struct LcdDisplay : Display {
    LvglTheme *current_theme_;
    int width_, height_;
    bool hide_subtitle_;
    lv_obj_t *container_, *emoji_box_, *emoji_label_, *emoji_image_, *preview_image_;
    lv_obj_t *top_bar_, *network_label_, *mute_label_, *battery_label_;
    lv_obj_t *status_bar_, *notification_label_, *status_label_;
    lv_obj_t *bottom_bar_, *chat_message_label_, *low_battery_popup_, *low_battery_label_;
    void SetupUI();
    void SetChatMessage(const char*, const char*);
};
// All display operations are issued on the single FreeRTOS voice task.
struct DisplayLockGuard { explicit DisplayLockGuard(Display*) {} };
#define ESP_LOGW(tag, ...) ((void)0)
#include "upstream_layout.inc"

static LcdDisplay ui;
static LvglTheme theme;
static uint16_t draw_buffer[128*8] __attribute__((aligned(4)));
static lv_image_dsc_t faces[sizeof(names)/sizeof(names[0])];
static uint32_t notification_deadline;
#ifdef VOICE_SENSORS
static lv_obj_t *temperature_label;
extern "C" void sensors_show_temperature(void);
extern "C" void display_temperature(bool valid,int t) {
    if (!temperature_label) return;
    static int previous=-9999;
    int current=valid?t:-9998;
    if (current==previous) return;
    previous=current;
    char text[24]="-- °C";
    if (valid) {
        int a=t<0?-t:t;
        std::snprintf(text,sizeof(text),"%s%d.%d °C",t<0?"-":"",a/10,a%10);
    }
    lv_label_set_text(temperature_label,text);
}
#endif
static int last_volume = -1;

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *data) {
    lcd_board_write(area->x1,area->y1,lv_area_get_width(area),lv_area_get_height(area),
                    reinterpret_cast<uint16_t*>(data));
    lv_display_flush_ready(disp);
}
static void initialize() {
    lcd_board_start();
    lv_init();
    lv_tick_set_cb(now_ms);
    auto *display = lv_display_create(128,160);
    lv_display_set_color_format(display,LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display,draw_buffer,nullptr,sizeof(draw_buffer),LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display,flush);
    theme.text.value = cbin_font_create(const_cast<uint8_t*>(official_common_font));
    oracle_ui_font(theme.text.value);
    LV_ASSERT_NULL(theme.text.value);
    theme.icon.value = &font_material_symbols_14_1;
    theme.large.value = &font_material_symbols_30_4;
    ui.current_theme_ = &theme;
    ui.width_=128;
    ui.height_=160;
    ui.SetupUI();
    auto *chat=ui.chat_message_label_;
    int chat_height=3*theme.text.value->line_height+4;
    lv_obj_set_height(ui.bottom_bar_,chat_height+6);
    lv_obj_set_style_pad_hor(ui.bottom_bar_,4,0);
    lv_obj_set_size(chat,120,chat_height);
    lv_obj_set_style_text_line_space(chat,2,0);
    lv_label_set_long_mode(chat,LV_LABEL_LONG_WRAP);
#ifdef VOICE_SENSORS
    temperature_label=lv_label_create(lv_screen_active());
    lv_obj_set_style_text_font(temperature_label,theme.text.value,0);
    lv_obj_set_style_text_color(temperature_label,theme.text_color(),0);
    lv_obj_align(temperature_label,LV_ALIGN_TOP_RIGHT,-4,24);
    display_temperature(false,0);
#endif
    for (unsigned i=0; i<sizeof(faces)/sizeof(faces[0]); ++i) {
        auto &f=faces[i];
        f.header.magic=LV_IMAGE_HEADER_MAGIC;
        f.header.cf=LV_COLOR_FORMAT_I8;
        f.header.w=32; f.header.h=31; f.header.stride=32;
        f.data_size=1024+32*31;
        f.data=official_faces+i*f.data_size;
    }
    log_line("LCD OFFICIAL LVGL / CLASSIC / 128x160");
}
extern "C" void display_emotion(const char *name) {
    if (!ui.setup_ui_called_) return;
    for (unsigned i=0; i<sizeof(faces)/sizeof(faces[0]); ++i) {
        if (std::strcmp(name,names[i])) continue;
        lv_image_set_src(ui.emoji_image_,&faces[i]);
        lv_obj_add_flag(ui.emoji_label_,LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(ui.emoji_image_,LV_OBJ_FLAG_HIDDEN);
        return;
    }
}
extern "C" void display_chat(const char *role,const char *text) {
    if (!ui.setup_ui_called_ || oracle_page_now()!=APP_CLOSED) return;
    static bool last_assistant;
    bool assistant=std::strcmp(role,"assistant")==0;
    if (!*text) {
        captions_clear();
        ui.SetChatMessage(role,"");
    } else {
        lv_obj_remove_flag(ui.bottom_bar_,LV_OBJ_FLAG_HIDDEN);
        captions_show(ui.chat_message_label_,text,assistant && last_assistant);
    }
    last_assistant=assistant;
}
extern "C" void display_volume(int percent) {
    if (!ui.setup_ui_called_) return;
    lv_label_set_text(ui.mute_label_,percent==0 ? MATERIAL_SYMBOLS_VOLUME_OFF : "");
    if (last_volume >= 0 && last_volume!=percent) {
        char message[32];
        std::snprintf(message,sizeof(message),"音量 %d%%",percent);
        lv_label_set_text(ui.notification_label_,message);
        lv_obj_add_flag(ui.status_label_,LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(ui.notification_label_,LV_OBJ_FLAG_HIDDEN);
        notification_deadline=now_ms()+1800;
    }
    last_volume=percent;
}
extern "C" void display_service(void) {
    if (!ui.setup_ui_called_) return;
#ifdef VOICE_SENSORS
    sensors_show_temperature();
#endif
    if (notification_deadline && (int32_t)(now_ms()-notification_deadline)>=0) {
        lv_obj_add_flag(ui.notification_label_,LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(ui.status_label_,LV_OBJ_FLAG_HIDDEN);
        notification_deadline=0;
    }
    captions_service();
    lv_timer_handler();
}
#ifdef VOICE_MANDARIN
static constexpr const char *wake_state = "SAY NIHAO XIAOZHI";
static constexpr const char *wake_word = "你好小智";
#else
static constexpr const char *wake_state = "SAY YES";
static constexpr const char *wake_word = "yes";
#endif
extern "C" void official_status(const char *state) {
    using namespace Lang::Strings;
    if (!ui.setup_ui_called_) initialize();
    const char *label=CONNECTING;
    if (!std::strcmp(state,"LTE START")) label=REGISTERING_NETWORK;
    else if (!std::strcmp(state,wake_state) || !std::strcmp(state,"PRESS TO TALK") || !std::strcmp(state,"READY")) {
        label=STANDBY;
        char hint[96];
        std::snprintf(hint,sizeof(hint),WAKE_WORD_HINT,wake_word);
        size_t used=std::strlen(hint);
        std::snprintf(hint+used,sizeof(hint)-used," · 右键应用");
        display_chat("system",!std::strcmp(state,wake_state) ? hint : "按键开始");
        display_emotion("neutral");
    } else if (!std::strcmp(state,"LISTENING")) {
        label=LISTENING;
        display_emotion("neutral");
    } else if (!std::strcmp(state,"RECEIVING") || !std::strcmp(state,"SENDING")) label="思考中...";
    else if (!std::strcmp(state,"SPEAKING") || !std::strcmp(state,"PLAYBACK")) label=SPEAKING;
    else if (std::strstr(state,"FAIL") || std::strstr(state,"RETRY")) label=SERVER_ERROR;
    if (!std::strcmp(state,"LTE READY")) lv_label_set_text(ui.network_label_,"4G");
    if (!std::strcmp(state,"LTE RETRY")) lv_label_set_text(ui.network_label_,"");
    // The network indicator uses the board's real LTE registration state.
    lv_obj_set_style_text_font(ui.network_label_,theme.text.value,0);
    lv_label_set_text(ui.status_label_,label);
    display_service();
}
