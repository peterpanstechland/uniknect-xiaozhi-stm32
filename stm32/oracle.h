#pragma once
#ifdef __cplusplus
extern "C" {
#endif
enum oracle_app { LOTS, TAROT, ZODIAC, BLOCKS, ORACLE_COUNT };
enum oracle_page { APP_CLOSED, APP_MENU, APP_READY, APP_MOTION, APP_RESULT, APP_READING, APP_DONE, APP_ERROR };
extern const char *const oracle_names[ORACLE_COUNT];
int oracle_page_now(void);
void oracle_draw(int page, int app, unsigned frame, const char *text, const char *hint);
const char *oracle_result(void);
unsigned oracle_cup_faces(void);
const char *oracle_instruction(void);
void oracle_finished(int ok);
void oracle_caption(const char *text);
#ifdef __cplusplus
}
#endif
