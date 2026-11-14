// Device USB HAL. This file is the only one allowed to touch the USB peripheral (S4).
//
// Contents:
//  - usb_boot_restore_serial_jtag(): register-only PHY restore, the first statement of setup().
//  - usb_host_present(): USB-Serial/JTAG SOF-frame check (read-only registers, no GPIO access).
//  - handoffUsbOtgToSerialJtag(): VERBATIM from CrossPoint Reader (src/platform/UsbSerialJtagHandoff.cpp, MIT).
//    Only the surrounding preprocessor guard was dropped (this build is always ESP32-S3 with FREEINK_CAP_USB_MSC=1).
//    It briefly drives the USB D+/D- pads to force a host-visible re-enumeration; its sole purpose is to restore
//    USB-Serial/JTAG after USB Drive. See NOTICE and plan risk R9.
//  - hal::usb: USB Drive (SD card as mass storage) through the SDK UsbMassStorage.
#include <Arduino.h>
#include <SDCardManager.h>
#include <UsbMassStorage.h>
#include <esp_err.h>
#include <esp_intr_alloc.h>
#include <esp_rom_sys.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <hal/clk_gate_ll.h>
#include <hal/usb_serial_jtag_ll.h>
#include <soc/periph_defs.h>
#include <soc/rtc_cntl_reg.h>
#include <soc/soc.h>
#include <soc/usb_serial_jtag_reg.h>
#include <soc/usb_serial_jtag_struct.h>

#include <HWCDC.h>

#include "hal/esp32/usb_boot.h"
#include "hal/esp32/usb_flow.h"
#include "hal/usb.h"

extern "C" esp_err_t deinit_usb_hal();

namespace {
void IRAM_ATTR onUsbSerialJtagReset(void* context) {
  BaseType_t higherPriorityTaskWoken = pdFALSE;
  const uint32_t interruptStatus = usb_serial_jtag_ll_get_intsts_mask();
  usb_serial_jtag_ll_clr_intsts_mask(interruptStatus);
  if (interruptStatus & USB_SERIAL_JTAG_INTR_BUS_RESET) {
    xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(context), &higherPriorityTaskWoken);
  }
  if (higherPriorityTaskWoken == pdTRUE) portYIELD_FROM_ISR();
}
}  // namespace

void handoffUsbOtgToSerialJtag() {
  // Serial/JTAG was active before USB Drive claimed the shared PHY. Release
  // its old ISR first so the temporary BUS_RESET listener below can own it.
  Serial.end();

  // Match Arduino's usb_switch_to_cdc_jtag(): stop USB-OTG, select the
  // hardware Serial/JTAG PHY, and force a host-visible disconnect/reconnect.
  (void)deinit_usb_hal();
  periph_ll_reset(PERIPH_USB_MODULE);
  periph_ll_disable_clk_set_rst(PERIPH_USB_MODULE);
  CLEAR_PERI_REG_MASK(RTC_CNTL_USB_CONF_REG,
                      RTC_CNTL_SW_HW_USB_PHY_SEL | RTC_CNTL_SW_USB_PHY_SEL | RTC_CNTL_USB_PAD_ENABLE);
  CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_PHY_SEL | USB_SERIAL_JTAG_USB_PAD_ENABLE);

  pinMode(USB_INT_PHY0_DM_GPIO_NUM, OUTPUT_OPEN_DRAIN);
  pinMode(USB_INT_PHY0_DP_GPIO_NUM, OUTPUT_OPEN_DRAIN);
  digitalWrite(USB_INT_PHY0_DM_GPIO_NUM, LOW);
  digitalWrite(USB_INT_PHY0_DP_GPIO_NUM, LOW);

  const usb_serial_jtag_pull_override_vals_t pullConfig = {
      .dp_pu = 1,
      .dm_pu = 0,
      .dp_pd = 0,
      .dm_pd = 0,
  };
  usb_serial_jtag_ll_phy_enable_pull_override(&pullConfig);
  usb_serial_jtag_ll_phy_disable_pull_override();
  usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_LL_INTR_MASK);
  usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_LL_INTR_MASK);
  usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_BUS_RESET);

  SemaphoreHandle_t resetSemaphore = xSemaphoreCreateBinary();
  intr_handle_t resetInterrupt = nullptr;
  if (!resetSemaphore || esp_intr_alloc(ETS_USB_SERIAL_JTAG_INTR_SOURCE, 0, onUsbSerialJtagReset, resetSemaphore,
                                        &resetInterrupt) != ESP_OK) {
    if (resetSemaphore) vSemaphoreDelete(resetSemaphore);
    resetSemaphore = nullptr;
  }

  SET_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE);
  if (resetSemaphore) {
    (void)xSemaphoreTake(resetSemaphore, pdMS_TO_TICKS(1000));
    usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_LL_INTR_MASK);
    esp_intr_free(resetInterrupt);
    vSemaphoreDelete(resetSemaphore);
  } else {
    // Preserve a visible disconnect even if the temporary listener could not
    // be allocated; the subsequent normal reboot initializes Serial/JTAG.
    usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_LL_INTR_MASK);
    delay(20);
  }
}


void usb_boot_restore_serial_jtag() {
  // Deselect the software-selected PHY and the OTG pad, so the chip's default USB-Serial/JTAG owns the pins again.
  CLEAR_PERI_REG_MASK(RTC_CNTL_USB_CONF_REG,
                      RTC_CNTL_SW_HW_USB_PHY_SEL | RTC_CNTL_SW_USB_PHY_SEL | RTC_CNTL_USB_PAD_ENABLE);
  CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_PHY_SEL | USB_SERIAL_JTAG_USB_PAD_ENABLE);
}

namespace {
freeink::UsbMassStorage g_msc;
bool g_msc_on = false;
}  // namespace

static bool sof_present();
bool usb_debug_sample(uint32_t* frame, bool* plugged) {
  *frame = REG_GET_FIELD(USB_SERIAL_JTAG_FRAM_NUM_REG, USB_SERIAL_JTAG_SOF_FRAME_INDEX);
  *plugged = HWCDC::isPlugged();
  return true;
}

bool usb_host_present() {
  // While USB Drive owns the PHY the host is, by definition, there.
  if (g_msc_on) return true;
  // Latched for the rest of this boot once a host was seen. macOS suspends an idle USB device, and a suspended bus
  // sends no SOF: without the latch the device then light-slept, its USB-Serial/JTAG went away and the Mac lost the
  // port until a replug (on-device session 1, after the battery stopped charging; charging had masked it). The cost:
  // after an unplug the device stays out of light sleep until its next deep sleep (idle timeout or Power).
  static bool seen = false;
  if (!seen && (sof_present() || HWCDC::isPlugged())) seen = true;
  return seen;
}

static bool sof_present() {
  // The USB-Serial/JTAG SOF frame counter advances once per ms while a host is attached (a bare power bank sends no
  // SOF). ponytail: cached 5 ms sample, first call blocks 3 ms; upgrade to a tick hook if idle() needs it hotter.
  static bool init = false, present = false;
  static uint32_t last_frame = 0, last_ms = 0;
  const uint32_t now = millis();
  const uint32_t f = REG_GET_FIELD(USB_SERIAL_JTAG_FRAM_NUM_REG, USB_SERIAL_JTAG_SOF_FRAME_INDEX);
  if (!init) {
    init = true;
    esp_rom_delay_us(3000);
    present = REG_GET_FIELD(USB_SERIAL_JTAG_FRAM_NUM_REG, USB_SERIAL_JTAG_SOF_FRAME_INDEX) != f;
    last_frame = REG_GET_FIELD(USB_SERIAL_JTAG_FRAM_NUM_REG, USB_SERIAL_JTAG_SOF_FRAME_INDEX);
    last_ms = millis();
    return present;
  }
  if (now - last_ms >= 5) {
    present = f != last_frame;
    last_frame = f;
    last_ms = now;
  }
  return present;
}


namespace hal::usb {
namespace {
// Adapter for usb_flow: a failed SDK start may have switched the PHY, so it ends in handoff + restart (audit F7).
struct StartApi {
  FsBlockDeviceInterface* dev = nullptr;
  bool prepare() {
    // The caller unmounted the filesystem (and released the radios) first. SDCardManager::shutdown() also stopped the
    // card host, so bring the card up again and detach the FAT volume: the SDK hands the raw block device to the host.
    // ponytail: re-init costs about 100 ms, upgrade by having fs::unmount() keep the block device alive.
    if (!SdMan.ready() && !SdMan.begin()) return false;
    dev = SdMan.detachFilesystemForRawAccess();
    return dev != nullptr;
  }
  bool begin() { return g_msc.begin(dev); }
  void recover() {
    handoffUsbOtgToSerialJtag();
    esp_restart();
  }
};
}  // namespace

bool msc_start() {
  if (g_msc_on) return true;
  StartApi api;
  if (!usb_flow::start(api)) return false;
  g_msc_on = true;
  return true;
}
Msc msc_state() {
  if (!g_msc_on) return Msc::Idle;
  switch (g_msc.state()) {
    case freeink::UsbMassStorageState::Idle: return Msc::Idle;
    case freeink::UsbMassStorageState::WaitingForHost: return Msc::Waiting;
    case freeink::UsbMassStorageState::Connected:
    case freeink::UsbMassStorageState::Accessed: return Msc::Connected;
    case freeink::UsbMassStorageState::Ejected:
    case freeink::UsbMassStorageState::Disconnected: return Msc::Ejected;
    default: return Msc::Error;
  }
}
bool msc_host_suspended() { return g_msc_on && g_msc.hostSuspended(); }
[[noreturn]] void msc_stop_and_restart() {
  if (g_msc_on) {
    g_msc.end();
    g_msc_on = false;
  }
  handoffUsbOtgToSerialJtag();
  esp_restart();
  for (;;) {
  }
}
}  // namespace hal::usb
