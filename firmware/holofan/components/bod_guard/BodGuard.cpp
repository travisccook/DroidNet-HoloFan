#include "BodGuard.h"
#include <stdio.h>
#include "BrownoutRide.h"
#include "esp_attr.h"
#include "esp_flash.h"
#include "esp_log.h"
#include "esp_private/cache_utils.h"
#include "esp_private/rtc_ctrl.h"
#include "esp_private/system_internal.h"
#include "esp_rom_sys.h"
#include "esp_rom_uart.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/brownout_hal.h"
#include "hal/brownout_ll.h"
#include "hal/uart_ll.h"
#include "sdkconfig.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/rtc_cntl_struct.h"
#include "soc/soc_caps.h"

// ESP-IDF's own (esp_system/port/brownout.c), declared in a private header
// that is not on a component's include path.
extern "C" void esp_brownout_init(void);
extern "C" void esp_brownout_disable(void);
// bootloader_flash.h and esp_private/spi_flash_os.h (IRAM; ESP-IDF's handler
// calls both): their C headers warn in C++, so declared here.
extern "C" esp_err_t bootloader_flash_reset_chip(void);
extern "C" bool spi_flash_brownout_need_reset(void);

static const char* TAG = "bod";

using fanlogic::BodVerdict;

static fanlogic::BrownoutRide s_ride;          // the guard task only
static BodHooks               s_hooks;
static TaskHandle_t           s_task = nullptr;
static bool                   s_active = false;
static portMUX_TYPE           s_mux = portMUX_INITIALIZER_UNLOCKED;
// Shared with the interrupt and the flash wrappers: DRAM, plain words.
static DRAM_ATTR volatile uint32_t s_writing = 0;      // flash writes and erases under way
static DRAM_ATTR volatile bool     s_paused = false;   // #HLFE/#HLFJ hold the detector
static DRAM_ATTR volatile bool     s_dip = false;      // the interrupt fired; the task has not taken it yet
static DRAM_ATTR volatile uint32_t s_dipUs = 0;        // that interrupt's uptime in us, low 32 bits
static volatile bool     s_haveQuiet = false;
static volatile uint32_t s_quietUntil = 0;             // uptime ms the hold ends
static volatile uint32_t s_ridden = 0;
static volatile uint32_t s_longest = 0;

static constexpr UBaseType_t GUARD_PRIO = 10;          // above every task of ours (mesh 6, #HLFE 7), under Wi-Fi's
static constexpr uint32_t    GUARD_STACK = 3072;
static constexpr uint32_t    REPORT_EVERY_MS = 1000;   // the task wakes this often for the report

static uint32_t nowMs() { return (uint32_t)(esp_timer_get_time() / 1000); }

// A dip under the detector's level. A flash write under way: no ride-through
// (a page program or an erase at that voltage may leave bad bits nobody
// checks), so this does what ESP-IDF's handler did. Otherwise the interrupt
// goes quiet until the guard task has measured the dip, and the task runs.
// ESP-IDF's brownout restart (rtc_brownout_isr_handler), for a dip during a
// flash write: the flash chip reset ESP-IDF asks for (XMC chips, while
// erasing), the UARTs drained, then a system reset with the brownout hint.
static void IRAM_ATTR flashDipReset() {
  esp_reset_reason_set_hint(ESP_RST_BROWNOUT);
#if CONFIG_SPI_FLASH_BROWNOUT_RESET
  if (spi_flash_brownout_need_reset()) bootloader_flash_reset_chip();
#endif
  for (int i = 0; i < SOC_UART_HP_NUM; ++i)
    if (uart_ll_is_enabled(i)) esp_rom_output_tx_wait_idle(i);
  esp_rom_software_reset_system();
  while (true) {}
}

static void IRAM_ATTR bodIsr(void*) {
  brownout_ll_intr_enable(false);
  brownout_ll_intr_clear();
  if (s_writing) flashDipReset();
  if (!s_dip) {
    s_dipUs = (uint32_t)esp_timer_get_time();          // no 64-bit division in here
    s_dip = true;
  }
  BaseType_t woken = pdFALSE;
  if (s_task) vTaskNotifyGiveFromISR(s_task, &woken);
  if (woken) portYIELD_FROM_ISR();
}

// The latched trip since the last clear (as SagMeter's takeLatch).
static bool takeLatch() {
  bool hit = RTCCNTL.int_raw.rtc_brown_out;
  if (hit) brownout_ll_intr_clear();
  return hit;
}

static void publishQuiet(uint32_t now) {
  uint32_t in = s_ride.quietIn(now);
  s_quietUntil = now + in;
  s_haveQuiet = in > 0;
}

static void restartNow(BodVerdict v, uint32_t ms) {
  fanlogic::BodWhy why = s_ride.why(v);
  char line[96];
  if (why == fanlogic::BodWhy::LONG)
    snprintf(line, sizeof(line), "[fan] brownout for %lu ms: restarting", (unsigned long)ms);
  else
    snprintf(line, sizeof(line), "[fan] brownout storm: restarting");
  if (s_hooks.report) s_hooks.report(line);
  else ESP_LOGE(TAG, "%s", line);
  if (s_hooks.beforeRestart) s_hooks.beforeRestart((uint8_t)why);
  esp_reset_reason_set_hint(ESP_RST_BROWNOUT);       // the next boot says rst=9, as before 0.9.30
  esp_restart();
}

// One dip, from the interrupt to its end, a restart, or #HLFE taking the
// detector. The interrupt stays off meanwhile; the latch is read every tick.
static void measure() {
  uint32_t ago = ((uint32_t)esp_timer_get_time() - s_dipUs) / 1000;
  const uint32_t dipAt = nowMs() - ago;
  s_ride.dipStart(dipAt, s_hooks.inMaint && s_hooks.inMaint());
  s_dip = false;
  takeLatch();
  for (;;) {
    publishQuiet(nowMs());
    vTaskDelay(1);                                     // 1 ms (CONFIG_FREERTOS_HZ 1000)
    if (s_paused) {
      s_ride.abandon();
      publishQuiet(nowMs());
      return;
    }
    uint32_t now = nowMs();
    bool low = takeLatch();
    // A write that waited out its BOD_DEFER_MAX_MS and started while this dip
    // is still being measured (the interrupt is off): as in bodIsr.
    if (low && s_writing) flashDipReset();
    BodVerdict v = s_ride.poll(now, low);
    if (v == BodVerdict::MEASURING) continue;
    if (v == BodVerdict::RIDDEN || v == BodVerdict::IDLE) {
      s_ridden = s_ride.ridden();
      s_longest = s_ride.longestMs();
      publishQuiet(now);
      portENTER_CRITICAL(&s_mux);
      if (!s_paused) {
        brownout_ll_intr_clear();
        brownout_ll_intr_enable(true);
      }
      portEXIT_CRITICAL(&s_mux);
      return;
    }
    restartNow(v, now - dipAt);
  }
}

static void guardTask(void*) {
  char line[160];                                     // CON_LINE_MAX
  for (;;) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(REPORT_EVERY_MS));
    if (s_dip && !s_paused) measure();
    else s_dip = false;
    bool can = s_hooks.canReport && s_hooks.report && s_hooks.canReport();
    if (s_ride.takeReport(nowMs(), can, line, sizeof(line)) > 0) s_hooks.report(line);
  }
}

bool bodStart() {
  if (s_active) return true;
  if (xTaskCreate(guardTask, "bod", GUARD_STACK, nullptr, GUARD_PRIO, &s_task) != pdPASS) {
    ESP_LOGE(TAG, "no guard task: ESP-IDF's brownout restart stays");
    s_task = nullptr;
    return false;
  }
  // ESP-IDF's handler off (esp_brownout_disable also deregisters it), then
  // the detector as esp_brownout_init sets it, minus the flash close and the
  // RF power-down, with our handler.
  esp_brownout_disable();
  brownout_hal_config_t cfg = {};
  cfg.threshold = CONFIG_ESP_BROWNOUT_DET_LVL;
  cfg.enabled = true;
  cfg.reset_enabled = false;
  cfg.flash_power_down = false;
  cfg.rf_power_down = false;
  brownout_hal_config(&cfg);
  brownout_ll_intr_clear();
  esp_err_t err = rtc_isr_register(bodIsr, nullptr, RTC_CNTL_BROWN_OUT_INT_ENA_M, RTC_INTR_FLAG_IRAM);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "rtc_isr_register: %s; ESP-IDF's brownout restart is back", esp_err_to_name(err));
    esp_brownout_init();
    return false;
  }
  s_active = true;
  brownout_ll_intr_enable(true);
  return true;
}

void bodSetHooks(const BodHooks& hooks) { s_hooks = hooks; }

bool bodActive() { return s_active; }

bool bodHolding() {
  return s_active && !s_paused && s_haveQuiet && (int32_t)(s_quietUntil - nowMs()) > 0;
}

static bool canBlock() {
  return xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && !xPortInIsrContext() && xPortCanYield() &&
         spi_flash_cache_enabled() && xTaskGetCurrentTaskHandle() != s_task;
}

bool bodWaitQuiet(uint32_t maxMs) {
  if (!bodHolding() || !canBlock()) return false;
  uint32_t t0 = nowMs();
  while (bodHolding() && nowMs() - t0 < maxMs) vTaskDelay(pdMS_TO_TICKS(5));
  return true;
}

uint32_t bodRidden() { return s_ridden; }
uint32_t bodLongestMs() { return s_longest; }

void bodPause() {
  portENTER_CRITICAL(&s_mux);
  s_paused = true;
  brownout_ll_intr_enable(false);
  brownout_ll_enable_flash_suspend(false);
  brownout_ll_enable_rf_power_down(false);
  portEXIT_CRITICAL(&s_mux);
}

void bodResume() {
  portENTER_CRITICAL(&s_mux);
  brownout_ll_set_threshold(CONFIG_ESP_BROWNOUT_DET_LVL);
  esp_rom_delay_us(20);                                // as SagMeter: settle before clearing the latch
  brownout_ll_intr_clear();
  if (s_active) {
    brownout_ll_enable_flash_suspend(s_writing != 0);
    brownout_ll_enable_rf_power_down(false);
  } else {                                             // ESP-IDF's handler: its configuration
    brownout_ll_enable_flash_suspend(true);
    brownout_ll_enable_rf_power_down(true);
  }
  s_paused = false;
  s_dip = false;
  brownout_ll_intr_enable(true);
  portEXIT_CRITICAL(&s_mux);
}

// Every flash write and erase of the app (NVS, OTA, otadata, the PHY's
// calibration) goes through esp_partition_* to these two (linked with
// -Wl,--wrap). First it waits out a hold (at most BOD_DEFER_MAX_MS), then
// counts itself under way and puts the detector's flash close on, as ESP-IDF
// had it at every dip: a dip now restarts (bodIsr).
static void IRAM_ATTR writeBegin() {
  if (s_haveQuiet && spi_flash_cache_enabled()) bodWaitQuiet(fanlogic::BOD_DEFER_MAX_MS);   // flash code: cache on only
  portENTER_CRITICAL_SAFE(&s_mux);
  s_writing = s_writing + 1;
  if (s_active && !s_paused) brownout_ll_enable_flash_suspend(true);
  portEXIT_CRITICAL_SAFE(&s_mux);
}

static void IRAM_ATTR writeEnd() {
  portENTER_CRITICAL_SAFE(&s_mux);
  if (s_writing) s_writing = s_writing - 1;
  if (s_writing == 0 && s_active) brownout_ll_enable_flash_suspend(false);
  portEXIT_CRITICAL_SAFE(&s_mux);
}

extern "C" esp_err_t __real_esp_flash_write(esp_flash_t* chip, const void* buffer, uint32_t address, uint32_t length);
extern "C" esp_err_t __real_esp_flash_erase_region(esp_flash_t* chip, uint32_t start, uint32_t len);

extern "C" esp_err_t IRAM_ATTR __wrap_esp_flash_write(esp_flash_t* chip, const void* buffer, uint32_t address,
                                                      uint32_t length) {
  writeBegin();
  esp_err_t err = __real_esp_flash_write(chip, buffer, address, length);
  writeEnd();
  return err;
}

extern "C" esp_err_t IRAM_ATTR __wrap_esp_flash_erase_region(esp_flash_t* chip, uint32_t start, uint32_t len) {
  writeBegin();
  esp_err_t err = __real_esp_flash_erase_region(chip, start, len);
  writeEnd();
  return err;
}
