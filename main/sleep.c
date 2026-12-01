/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 电源键唤醒休眠，或经电源控制器手动关机。/ Standby wakes on the power key, or the PMU shuts down explicitly.
 */

#include "sleep.h"

#include "app.h"
#include "display.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_private/sleep_cpu.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "read_pico_board.h"
#include "read_pico_buzzer.h"
#include "read_pico_pmu.h"
#include "read_pico_sd.h"
#include "ttf_font.h"
#include "ui_kit.h"

static const char* TAG = "read_pico";

// 主机下电后等 EN 落下的上限；PMU 确认后约 100 ms 拉低，超时视为失败。
// Upper bound for EN to fall after power-down; the PMU drops it about 100 ms after acknowledging.
#define HOST_EN_DROP_WAIT_MS 5000
#define STANDBY_RETRIES 25

extern const uint8_t lock_4bpp_bin_start[] asm("_binary_lock_4bpp_bin_start");

static cst836u_handle_t s_tp;
static sc7a20h_handle_t s_acc;
static bool s_acc_was_on;

void app_sleep_bind(cst836u_handle_t tp, sc7a20h_handle_t acc) {
    s_tp = tp;
    s_acc = acc;
    // 没开 PM 时 IDF 不分配 CPU 保存区，浅睡里 CPU 不会掉电；这里手动申请一次。
    // Without PM, IDF never allocates CPU retention, so light sleep keeps the CPU powered; request it once here.
    esp_err_t err = sleep_cpu_configure(true);
    if (err != ESP_OK) ESP_LOGW(TAG, "CPU light-sleep power-down off: %s", esp_err_to_name(err));
}

// 触摸、加速度计都在常开 3V3 上，ESP 浅睡或 EN 拉低都不会断它们的电，必须主动送进最低功耗态。
// Touch and accelerometer sit on the always-on 3V3; neither light sleep nor EN low cuts them, so park them explicitly.
static void periph_suspend(bool host_off) {
    if (read_pico_buzzer_score_busy()) (void)read_pico_buzzer_score_stop();
    esp_err_t ioe = read_pico_ioe_sleep(host_off);
    if (ioe != ESP_OK) ESP_LOGW(TAG, "ioe sleep %s", esp_err_to_name(ioe));
    s_acc_was_on = sc7a20h_powered(s_acc);
    if (s_acc_was_on) (void)sc7a20h_power_down(s_acc);
    if (s_tp != NULL && cst836u_get_mode(s_tp) != CST836U_MODE_DEEPSLEEP) {
        esp_err_t err = cst836u_set_mode(s_tp, CST836U_MODE_DEEPSLEEP);
        if (err != ESP_OK) ESP_LOGW(TAG, "touch deepsleep %s", esp_err_to_name(err));
    }
}

// 深睡的触摸只认 TP_RST 复位；加速度计按睡前的配置重新上电。
// Deep-sleeping touch only wakes via TP_RST; the accelerometer comes back with its pre-sleep config.
static void periph_resume(void) {
    (void)read_pico_ioe_wake();
    if (s_tp != NULL && cst836u_get_mode(s_tp) == CST836U_MODE_DEEPSLEEP) {
        esp_err_t err = cst836u_wake(s_tp);
        if (err != ESP_OK) ESP_LOGW(TAG, "touch wake %s", esp_err_to_name(err));
    }
    if (s_acc_was_on) (void)sc7a20h_power_up(s_acc);
    s_acc_was_on = false;
}

static esp_err_t lock_arm_ioe_wakeup(void) {
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << READ_PICO_IOE_INT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) return err;
    read_pico_clear_ioe_int();
    err = gpio_wakeup_enable((gpio_num_t)READ_PICO_IOE_INT_GPIO, GPIO_INTR_LOW_LEVEL);
    return err == ESP_OK ? esp_sleep_enable_gpio_wakeup() : err;
}

static void lock_wait_key_idle(int timeout_ms) {
    int64_t start = esp_timer_get_time() / 1000;
    int64_t high_from = 0;
    while (esp_timer_get_time() / 1000 - start < timeout_ms) {
        read_pico_pmu_drain_events();
        read_pico_clear_ioe_int();
        bool held = false;
        if (read_pico_pmu_poll() == ESP_OK) {
            held = (read_pico_pmu_get()->key_state & 0x01) != 0;
        }
        bool int_high = gpio_get_level((gpio_num_t)READ_PICO_IOE_INT_GPIO) != 0;
        if (!held && int_high) {
            if (high_from == 0) high_from = esp_timer_get_time() / 1000;
            if (esp_timer_get_time() / 1000 - high_from >= 150) return;
        } else {
            high_from = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static bool standby_wait_key(void) {
    periph_suspend(false);
    esp_err_t err = lock_arm_ioe_wakeup();
    bool woke = false;
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "standby: wait power key on GPIO%d", READ_PICO_IOE_INT_GPIO);
        unsigned retries = 0;
        unsigned other_wakes = 0;
        unsigned fast_wakes = 0;
        int64_t slept_us = 0;
        const int64_t started_us = esp_timer_get_time();
        // 锁屏刷新期间的唤醒键可能已排队。/ A wake press may already be queued during the lock refresh.
        woke = read_pico_pmu_take_key_wakeup();
        while (!woke) {
            const int64_t before_sleep_us = esp_timer_get_time();
            err = esp_light_sleep_start();
            const int64_t elapsed_us = esp_timer_get_time() - before_sleep_us;
            if (err == ESP_OK) slept_us += elapsed_us;
            read_pico_clear_ioe_int();
            woke = read_pico_pmu_take_key_wakeup();
            if (woke) break;
            if (err == ESP_OK) {
                ++other_wakes;
                fast_wakes = elapsed_us < 100000 ? fast_wakes + 1 : 0;
                if (fast_wakes == 8) ESP_LOGW(TAG, "standby: 8 rapid wakes without a key");
                retries = 0;
            } else if (++retries >= STANDBY_RETRIES) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        ESP_LOGI(TAG, "standby: elapsed=%lld ms asleep=%lld ms non-key wakes=%u",
                 (esp_timer_get_time() - started_us) / 1000, slept_us / 1000, other_wakes);
    }
    gpio_wakeup_disable((gpio_num_t)READ_PICO_IOE_INT_GPIO);
    periph_resume();
    if (!woke) ESP_LOGW(TAG, "standby failed: %s", esp_err_to_name(err));
    return woke;
}

esp_err_t app_enter_host_power_off(void) {
    read_pico_sd_info_t card = {0};
    (void)read_pico_sd_get_info(&card);
    // 关闭文件字体后才卸载存储卡。/ Close the file-backed font before unmounting.
    (void)ttf_font_suspend_sd(true);
    if (read_pico_rails_on()) epd_poweroff();
    periph_suspend(true);
    esp_err_t sync_result = read_pico_sd_sync();
    esp_err_t err = sync_result;
    if (sync_result == ESP_OK) {
        err = read_pico_pmu_power_off();
        ESP_LOGI(TAG, "power off %s", esp_err_to_name(err));
        if (err == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(HOST_EN_DROP_WAIT_MS));
            err = ESP_ERR_TIMEOUT;
            ESP_LOGE(TAG, "EN still high after PMU ack");
        }
    }
    // 关机失败时恢复外设和原本可用的存储卡。/ Restore peripherals and mounted storage after failed shutdown.
    periph_resume();
    (void)ttf_font_suspend_sd(false);
    if (card.mounted && sync_result != ESP_ERR_NOT_FINISHED) (void)read_pico_sd_remount();
    return err;
}

bool enter_lock_and_sleep(EpdiyHighlevelState* hl, int64_t* ignore_until_ms, bool power_off) {
    // 先停乐曲，避免采样中断和线圈干扰锁屏刷新。/ Stop the score before refreshing the lock face.
    if (read_pico_buzzer_score_busy()) (void)read_pico_buzzer_score_stop();
    // 睡前、醒后都沿用屏上参考帧，只需各刷一次。/ Keep the panel reference across standby so each transition needs a single refresh.
    const int64_t draw_started = esp_timer_get_time();
    ui_draw_full_image(epd_hl_get_framebuffer(hl), lock_4bpp_bin_start);
    guard_draw_result(hl, update_display_full(hl));
    ESP_LOGI(TAG, "lock face drawn in %lld ms", (esp_timer_get_time() - draw_started) / 1000);

    bool woke = false;
    if (power_off) {
        lock_wait_key_idle(800);
        const esp_err_t err = app_enter_host_power_off();
        ESP_LOGW(TAG, "shutdown failed: %s", esp_err_to_name(err));
    } else {
        epd_poweroff();
        woke = standby_wait_key();
    }

    // 已松开的唤醒键没有后续事件；还按着时保留保护时间，避免松手又锁屏。
    // If the wake key is still down, keep the release guard so it does not lock the reader again.
    if (ignore_until_ms) {
        const bool released = read_pico_pmu_poll() == ESP_OK &&
                              (read_pico_pmu_get()->key_state & 0x01) == 0;
        if (woke && released) read_pico_pmu_drain_events();
        *ignore_until_ms = esp_timer_get_time() / 1000 + (released ? 0 : APP_LOCK_IGNORE_BOOT_MS);
    }
    if (woke) ESP_LOGI(TAG, "unlocked");
    return woke;
}
