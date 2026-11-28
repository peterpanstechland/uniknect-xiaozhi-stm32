#include "voice.h"
#include "FreeRTOS.h"
#include "task.h"
#include <stdio.h>
#ifdef VOICE_OFFICIAL_LCD
#include "oracle.h"
#endif
#ifdef VOICE_SENSORS
#include "sensors/sensors.h"
#endif
#ifdef VOICE_WAKE
#include "wake.h"
#define idle_action wake_wait
#else
#define idle_action next_action
#endif

static unsigned session_number;

static bool connect_cloud(enum action pending) {
    status("AI CONNECT");
#ifdef VOICE_XIAOZHI
#ifdef VOICE_WAKE
    if (pending == COLD_FIXTURE) {
#else
    if (pending == BUTTON_TALK || pending == TALK || pending == WAKE_TALK || pending == COLD_FIXTURE) {
#endif
        if (!mic_start(6000)) return false;
        log_line("XZ CONNECT WHILE RECORDING");
    }
    if (!xiaozhi_connect()) {
        ws_close();
        return false;
    }
#else
    (void)pending;
    if (!prepare_tls() || !tls_open()) {
        log_line("TLS SETUP FAILED");
        return false;
    }
    log_line("TLS CONNECTED");
    char key[256] = {0};
    bool ok = read_config_key(key, sizeof key);
    if (ok)
        ok = ws_open(key);
    else
        log_line("KEY FILE ERROR");
    for (volatile size_t i = 0; i < sizeof key; i++)
        key[i] = 0;
    if (!ok) {
        ws_close();
        return false;
    }
#endif
    char line[48];
    snprintf(line, sizeof line, "SESSION %u ONLINE", ++session_number);
    log_line(line);
    return true;
}

static bool cloud_turn(const char *file) {
    if (!ws_is_open())
        return false;
    char line[48];
    snprintf(line, sizeof line, "TURN ON SESSION %u", session_number);
    log_line(line);
    status("SENDING");
#ifndef VOICE_XIAOZHI
    uint32_t upload_start = now_ms();
#endif
    enum reply_result result = REPLY_BROKEN;
#ifdef VOICE_XIAOZHI
    if (!audio_link_begin()) return false;
#endif
    if (send_input(file)) {
        status("RECEIVING");
        result = receive_answer();
    }
    /* An incomplete turn can leave uncommitted audio or a partial response.
       Reconnect instead of replaying an utterance with uncertain delivery. */
#ifdef VOICE_XIAOZHI
    bool playing = result == REPLY_READY && xiaozhi_played();
#else
    bool playing = result == REPLY_READY && start_wav(REPLY_WAV);
    if (playing) {
        snprintf(line, sizeof line, "PLAY START %lu ms", (unsigned long)(now_ms() - upload_start));
        log_line(line);
        status("SPEAKING");
    }
#endif
    if (result != REPLY_BROKEN && !ws_output_audio(false))
        result = REPLY_BROKEN;
    if (result == REPLY_BROKEN && ws_is_open())
        ws_close();
#ifdef VOICE_XIAOZHI
    bool ok = audio_link_end() && playing;
#else
    bool ok = playing && finish_wav();
#endif
    at_ok("AT+QFDEL=\"" REPLY_WAV "\"", 1500);
    return ok;
}

static void run_action(enum action action) {
    bool online_turn = action != MIC_TEST;
    const char *sample = action == LONG_FIXTURE ? LONG_TEST_WAV :
                         action == LONG_REPLY ? LONG_REPLY_WAV :
                         action == FIXTURE || action == COLD_FIXTURE ? TEST_WAV : NULL;
    uint32_t start = now_ms();
    bool ok = !online_turn || ws_output_audio(true);
    if (!ok && ws_is_open())
        ws_close();
    if (ok && (!sample || action == COLD_FIXTURE))
        ok = record_wav(action == MIC_TEST ? 1200 : 6000);
    if (action == COLD_FIXTURE) {
        /* The regression exercises capture timing but uploads only its known fixture. */
        ok = at_ok("AT+QFDEL=\"" MIC_WAV "\"",1500) && ok;
        log_line("XZ COLD TEST MIC DISCARDED");
    }
    if (ok && action == MIC_TEST) {
        status("PLAYBACK");
        ok = play_wav(MIC_WAV);
    } else if (ok) {
        ok = cloud_turn(sample ? sample : MIC_WAV);
    } else if (online_turn && ws_is_open() && !ws_output_audio(false)) {
        ws_close();
    }
    if (!sample)
        at_ok("AT+QFDEL=\"" MIC_WAV "\"", 1500);
    if (ok) {
        char msg[64];
        snprintf(msg, sizeof msg, "PLAY_END %lu ms", (unsigned long)(now_ms() - start));
        log_line(msg);
    } else {
        status("TURN FAILED");
    }
}

static void log_trigger(enum action a) {
    switch (a) {
    case BUTTON_TALK: log_line("KEY PRESS"); break;
    case WAKE_TALK: log_line("LOCAL VOICE WAKE"); break;
    case TALK: log_line("SERIAL TALK"); break;
    case FIXTURE: log_line("SERIAL TEST FIXTURE"); break;
    case LONG_FIXTURE: log_line("SERIAL TEST 96 FRAMES"); break;
    case LONG_REPLY: log_line("SERIAL TEST LONG REPLY"); break;
    case COLD_FIXTURE: log_line("SERIAL TEST COLD MIC"); break;
    case MIC_TEST: log_line("SERIAL MIC LOCAL"); break;
    default: break;
    }
}

static void retry_delay(unsigned *ms) {
    char msg[48];
    snprintf(msg, sizeof msg, "RETRY IN %u ms", *ms);
    log_line(msg);
#ifdef VOICE_SENSORS
    uint32_t began=now_ms();
    while (now_ms()-began < *ms) {
        bool shake=sensors_take_shake(1200);
#ifdef VOICE_OFFICIAL_LCD
        enum action key=next_action(0);
        if (oracle_page_now()!=APP_CLOSED || key==NAV_FORWARD) oracle_input(key,shake,false);
        else
#endif
        if (shake) shake_feedback();
        display_service();
        pause_ms(100);
    }
#else
    pause_ms(*ms);
#endif
    if (*ms < 30000)
        *ms = *ms > 15000 ? 30000 : 2 * *ms;
}

static enum action wait_for_first_turn(void) {
#ifdef VOICE_WAKE
#ifdef VOICE_OFFICIAL_LCD
    if (oracle_page_now()==APP_CLOSED)
#endif
    status(wake_arm() ? WAKE_PROMPT : "PRESS TO TALK");
#else
    status("PRESS TO TALK");
#endif
    uint32_t last_check = now_ms();
    for (;;) {
        enum action action;
#ifdef VOICE_OFFICIAL_LCD
        bool in_app=oracle_page_now()!=APP_CLOSED;
        action=in_app?next_action(25):idle_action(150);
        bool shake=false;
#ifdef VOICE_SENSORS
        shake=sensors_take_shake(1200);
#endif
        if (in_app || action==NAV_FORWARD || action==NAV_BACK || action==NAV_PREV || action==NAV_NEXT) {
            action=oracle_input(action,shake,true);
            if (in_app && oracle_page_now()==APP_CLOSED) status(wake_arm()?WAKE_PROMPT:"PRESS TO TALK");
        } else if (action==IDLE && shake) {
#ifdef VOICE_SENSORS
            wake_disarm(); shake_feedback(); wake_arm();
#endif
        }
#else
        action=idle_action(150);
#ifdef VOICE_SENSORS
        if (action==IDLE && sensors_take_shake(1200)) {
            wake_disarm();
            shake_feedback();
            wake_arm();
        }
#endif
#endif
#ifdef VOICE_WAKE
        speaker_service();
#endif
#ifdef VOICE_XZ_MQTT
        if (!xz_idle_control()) {
#ifdef VOICE_OFFICIAL_LCD
            if (action==APP_INTERPRET) oracle_finished(false);
#endif
            return IDLE;
        }
        if (action == END_SESSION) action = IDLE;
#endif
        log_trigger(action);
        if (action == MIC_TEST) {
            run_action(action);
            status("PRESS TO TALK");
        } else if (action != IDLE) {
            return action;
        }
        if (now_ms() - last_check >= 15000) {
            if (!lte_online()) {
                log_line("LTE LINK LOST");
                return IDLE;
            }
#ifdef VOICE_WAKE
            log_line("LTE ONLINE / WAITING FOR WAKE OR KEY");
#ifdef VOICE_SENSORS
            char measurements[180];
            sensors_describe("environment",measurements,sizeof measurements);
            log_line(measurements);
            sensors_describe("motion",measurements,sizeof measurements);
            log_line(measurements);
#endif
#else
            log_line("LTE ONLINE / AI WAITING FOR KEY");
#endif
            last_check = now_ms();
        }
    }
}

static void assistant(void *arg) {
    (void)arg;
    log_line("UNIKNECT STM32 C / FREERTOS");
    bool requested = false, first_boot = true;
#ifdef VOICE_WAKE
    bool checked_offline_input = false;
#endif
    unsigned retry_ms = 1000;
    for (;;) {
        status("LTE START");
        if (!prepare_lte()) {
            status("LTE RETRY");
#ifdef VOICE_WAKE
            if (first_boot && !checked_offline_input) {
                checked_offline_input = true;
                inmp441_check_input();
            }
#endif
            retry_delay(&retry_ms);
            continue;
        }
        if (first_boot) {
            /* A CPU-only reset can leave the previous instance's socket in the modem. */
            tls_close();
            first_boot = false;
        }
        status("LTE READY");
#ifdef VOICE_SENSORS
        gnss_start();
        static bool reported_gnss;
        if (!reported_gnss) {
            char report[200];
            gnss_describe(false,report,sizeof report);
            log_line(report);
            reported_gnss=true;
        }
#endif
#ifdef VOICE_XIAOZHI
        bool provision = true;
#ifdef VOICE_XZ_MQTT
        provision = !xz_mqtt_connected();
#endif
        if (provision && (!prepare_tls() || !xiaozhi_provision())) {
            retry_delay(&retry_ms);
            continue;
        }
#endif
        enum action pending = IDLE;
        if (!requested) {
            pending = wait_for_first_turn();
            if (pending == IDLE)
                continue;
            requested = true;
            retry_ms = 1000;
        }
        if (!connect_cloud(pending)) {
#ifdef VOICE_OFFICIAL_LCD
            if (pending==APP_INTERPRET) { oracle_finished(false); requested=false; }
#endif
            mic_discard();
            /* Never start recording a delayed first request after a failed handshake. */
            log_line("AI CONNECT FAILED");
            status("RECONNECTING");
            retry_delay(&retry_ms);
            continue;
        }
        retry_ms = 1000;
#ifdef VOICE_OFFICIAL_LCD
        if (pending==APP_INTERPRET) {
            bool ok=xz_interpret_result(oracle_result(),oracle_instruction());
            if (ws_is_open()) xz_end_session(true);
            oracle_finished(ok);
            requested=false;
            continue;
        }
#endif
        if (pending == IDLE) {
#ifdef VOICE_WAKE
            status(wake_arm() ? WAKE_PROMPT : "PRESS TO TALK");
#else
            status("READY");
#endif
        }
        while (ws_service()) {
            enum action action = pending;
            pending = IDLE;
            if (action == IDLE) {
                action = idle_action(40);
                log_trigger(action);
            }
            if (action == IDLE)
                continue;
#ifdef VOICE_OFFICIAL_LCD
            if (action==NAV_FORWARD) {
                xz_end_session(true);
                requested=false;
                oracle_input(action,false,true);
                break;
            }
            if (action==NAV_BACK || action==NAV_PREV || action==NAV_NEXT) continue;
#endif
#ifdef VOICE_XZ_MQTT
            if (action == END_SESSION) {
                xz_end_session(true);
                break;
            }
#endif
#ifdef VOICE_WAKE
            if (action == WAKE_TALK || action == BUTTON_TALK || action == TALK) {
                xz_auto_conversation(session_number);
                requested = false;
                break;
            }
#endif
            run_action(action);
            while (next_action(0) != IDLE) {}
            if (ws_is_open()) {
#ifdef VOICE_WAKE
                status(wake_arm() ? WAKE_PROMPT : "PRESS TO TALK");
#else
                status("READY");
#endif
            }
        }
        mic_discard();
#ifdef VOICE_WAKE
        wake_disarm();
#endif
#ifdef VOICE_XZ_MQTT
        if (xz_mqtt_connected()) {
            requested = false;
            continue;
        }
#endif
        status("RECONNECTING");
    }
}

int main(void) {
    hw_init();
    ui_start();
#ifdef VOICE_XIAOZHI
    configASSERT(xTaskCreate(assistant, "voice", 8704, NULL, 1, NULL) == pdPASS);
#else
    configASSERT(xTaskCreate(assistant, "voice", 2800, NULL, 1, NULL) == pdPASS);
#endif
    vTaskStartScheduler();
    for (;;) {
    }
}
