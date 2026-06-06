/*
 * usb_midi_host.c — USB Host MIDI driver for ESP-IDF ≥ 5.1
 *
 * Overview
 * ────────
 *  Two FreeRTOS tasks collaborate with the ESP-IDF USB Host Library:
 *
 *   usb_host_daemon_task  — calls usb_host_lib_handle_events() in a
 *                            loop; drives the low-level host stack.
 *
 *   usb_midi_client_task  — registers a USB Host client, reacts to
 *                            device attach / detach events, claims
 *                            the MIDI Streaming interface and submits
 *                            Bulk IN transfers.
 *
 *  Incoming USB-MIDI event packets (4 bytes each) are parsed for
 *  Note On (0x9n) and Note Off (0x8n) messages.  Matching events
 *  are forwarded as midi_note_event_t to the user-supplied queue.
 *
 * USB connectivity note
 * ─────────────────────
 *  The MIDI keyboard connects directly to the ESP32-S3-Box-3's
 *  USB-C port via a USB-C cable.  The dock provides power through
 *  the edge connector.  Because the USB-OTG peripheral takes over
 *  GPIO 19/20, USB-Serial-JTAG (serial console) is unavailable —
 *  set CONFIG_ESP_CONSOLE_UART_DEFAULT=y in sdkconfig.
 *
 *  If your MIDI keyboard is bus-powered (needs 5 V from the host),
 *  you may need a powered USB hub between the keyboard and the
 *  Box-3, because the Box-3's USB-C port may not supply VBUS
 *  in host mode.
 */

#include "usb_midi_host.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "usb/usb_host.h"
#include "esp_log.h"
#include "esp_check.h"

#include "ui.h"
#include "bsp/esp-box-3.h"
#include "freertos/timers.h"

static const char *TAG = "usb_midi";

static TimerHandle_t s_status_timer = NULL;

static void status_timer_callback(TimerHandle_t xTimer)
{
    bsp_display_lock(0);
    ui_update_status("", false);
    bsp_display_unlock();
}

/* ── USB Audio / MIDI class constants ─────────────────────────── */

#define USB_CLASS_AUDIO         0x01
#define USB_SUBCLASS_MIDISTREAM 0x03
#define USB_XFER_SIZE           64      /* max bulk packet size   */

/* ── Module state ─────────────────────────────────────────────── */

static QueueHandle_t             s_note_queue     = NULL;
static usb_host_client_handle_t  s_client_hdl     = NULL;
static usb_device_handle_t       s_dev_hdl        = NULL;
static usb_transfer_t           *s_midi_in_xfer   = NULL;
static uint8_t                   s_midi_intf_num   = 0;
static uint8_t                   s_midi_in_ep      = 0;

/* Synchronisation flags (accessed from daemon + client tasks) */
static volatile uint8_t          s_new_dev_addr    = 0;
static volatile bool             s_dev_gone        = false;
static volatile bool             s_xfer_done       = true;

/* ── Descriptor parsing ───────────────────────────────────────── */

/**
 * Walk the raw configuration descriptor looking for a MIDI
 * Streaming interface and its Bulk/Interrupt IN endpoint.
 * Returns true on success.
 */
static bool find_midi_interface(const usb_config_desc_t *cfg,
                                uint8_t *out_intf,
                                uint8_t *out_ep,
                                uint16_t *out_mps)
{
    const uint8_t *p   = (const uint8_t *)cfg;
    int            off = 0;
    int            len = cfg->wTotalLength;
    bool           in_midi_intf = false;

    while (off < len) {
        const usb_standard_desc_t *d =
            (const usb_standard_desc_t *)(p + off);

        if (d->bLength == 0) break;          /* safety */

        /* Interface descriptor */
        if (d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_INTERFACE) {
            const usb_intf_desc_t *intf = (const usb_intf_desc_t *)d;
            if (intf->bInterfaceClass    == USB_CLASS_AUDIO &&
                intf->bInterfaceSubClass == USB_SUBCLASS_MIDISTREAM) {
                *out_intf    = intf->bInterfaceNumber;
                in_midi_intf = true;
                ESP_LOGI(TAG, "Found MIDI Streaming interface %d",
                         intf->bInterfaceNumber);
            } else {
                in_midi_intf = false;
            }
        }

        /* Endpoint descriptor (only within the MIDI interface) */
        if (in_midi_intf &&
            d->bDescriptorType == USB_B_DESCRIPTOR_TYPE_ENDPOINT) {
            const usb_ep_desc_t *ep = (const usb_ep_desc_t *)d;
            /* We want an IN endpoint (Bulk or Interrupt) */
            if (ep->bEndpointAddress & 0x80) {
                *out_ep  = ep->bEndpointAddress;
                *out_mps = ep->wMaxPacketSize;
                ESP_LOGI(TAG, "  IN endpoint 0x%02X  mps=%d",
                         *out_ep, *out_mps);
                return true;
            }
        }

        off += d->bLength;
    }
    return false;
}

/* ── MIDI data parsing ────────────────────────────────────────── */

static void parse_midi_data(const uint8_t *data, int len)
{
    /* USB-MIDI event packets are 4 bytes each:
       [cable/CIN] [status] [data1] [data2]                     */
    for (int i = 0; i + 3 < len; i += 4) {
        uint8_t status   = data[i + 1];
        uint8_t note     = data[i + 2];
        uint8_t velocity = data[i + 3];
        uint8_t msg_type = status & 0xF0;

        if (msg_type == 0x90 && velocity > 0) {
            /* Note On */
            midi_note_event_t ev = {
                .note     = note,
                .velocity = velocity,
                .channel  = status & 0x0F,
            };
            xQueueSend(s_note_queue, &ev, 0);

        } else if (msg_type == 0x80 ||
                   (msg_type == 0x90 && velocity == 0)) {
            /* Note Off (or Note On with vel 0) */
            midi_note_event_t ev = {
                .note     = note,
                .velocity = 0,
                .channel  = status & 0x0F,
            };
            xQueueSend(s_note_queue, &ev, 0);
        }
        /* Other MIDI messages (CC, pitch bend …) are ignored. */
    }
}

/* ── Transfer callback ────────────────────────────────────────── */

static void midi_in_xfer_cb(usb_transfer_t *xfer)
{
    if (xfer->status == USB_TRANSFER_STATUS_COMPLETED && !s_dev_gone) {
        if (xfer->actual_num_bytes > 0) {
            parse_midi_data(xfer->data_buffer, xfer->actual_num_bytes);
        }
        /* Re-submit immediately for the next packet */
        usb_host_transfer_submit(xfer);
    } else {
        /* Device disconnected or error — stop re-submitting */
        s_xfer_done = true;
        if (!s_dev_gone && xfer->status != USB_TRANSFER_STATUS_NO_DEVICE) {
            bsp_display_lock(0);
            char buf[32];
            snprintf(buf, sizeof(buf), "USB: Transfer Error %d", xfer->status);
            ui_update_status(buf, true);
            bsp_display_unlock();
        }
    }
}

/* ── Device open / close ──────────────────────────────────────── */

static esp_err_t open_midi_device(uint8_t dev_addr)
{
    esp_err_t err;

    /* Open device */
    err = usb_host_device_open(s_client_hdl, dev_addr, &s_dev_hdl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open device addr %d: %s",
                 dev_addr, esp_err_to_name(err));
        bsp_display_lock(0);
        ui_update_status("Err: USB Open Failed", true);
        bsp_display_unlock();
        return err;
    }

    /* Get the active configuration descriptor */
    const usb_config_desc_t *config_desc = NULL;
    err = usb_host_get_active_config_descriptor(s_dev_hdl, &config_desc);
    if (err != ESP_OK || config_desc == NULL) {
        ESP_LOGE(TAG, "Failed to get config descriptor");
        usb_host_device_close(s_client_hdl, s_dev_hdl);
        s_dev_hdl = NULL;
        bsp_display_lock(0);
        ui_update_status("Err: Get Config Failed", true);
        bsp_display_unlock();
        return ESP_FAIL;
    }

    /* Find the MIDI Streaming interface + IN endpoint */
    uint16_t mps = USB_XFER_SIZE;
    if (!find_midi_interface(config_desc,
                             &s_midi_intf_num, &s_midi_in_ep, &mps)) {
        ESP_LOGW(TAG, "No MIDI Streaming interface found — ignoring device");
        usb_host_device_close(s_client_hdl, s_dev_hdl);
        s_dev_hdl = NULL;
        return ESP_ERR_NOT_FOUND;
    }

    /* Claim the MIDI interface */
    err = usb_host_interface_claim(s_client_hdl, s_dev_hdl,
                                   s_midi_intf_num, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to claim interface %d", s_midi_intf_num);
        usb_host_device_close(s_client_hdl, s_dev_hdl);
        s_dev_hdl = NULL;
        bsp_display_lock(0);
        ui_update_status("Err: Claim Intf Failed", true);
        bsp_display_unlock();
        return err;
    }

    /* Allocate IN transfer */
    err = usb_host_transfer_alloc(mps, 0, &s_midi_in_xfer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to allocate transfer");
        usb_host_interface_release(s_client_hdl, s_dev_hdl, s_midi_intf_num);
        usb_host_device_close(s_client_hdl, s_dev_hdl);
        s_dev_hdl = NULL;
        bsp_display_lock(0);
        ui_update_status("Err: Alloc Transfer Failed", true);
        bsp_display_unlock();
        return err;
    }

    s_midi_in_xfer->device_handle    = s_dev_hdl;
    s_midi_in_xfer->bEndpointAddress = s_midi_in_ep;
    s_midi_in_xfer->callback         = midi_in_xfer_cb;
    s_midi_in_xfer->context          = NULL;
    s_midi_in_xfer->num_bytes        = mps;
    s_midi_in_xfer->timeout_ms       = 0;    /* wait forever */

    s_xfer_done = false;
    err = usb_host_transfer_submit(s_midi_in_xfer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to submit IN transfer");
        usb_host_transfer_free(s_midi_in_xfer);
        s_midi_in_xfer = NULL;
        usb_host_interface_release(s_client_hdl, s_dev_hdl, s_midi_intf_num);
        usb_host_device_close(s_client_hdl, s_dev_hdl);
        s_dev_hdl = NULL;
        bsp_display_lock(0);
        ui_update_status("Err: Submit Transfer Failed", true);
        bsp_display_unlock();
        return err;
    }

    ESP_LOGI(TAG, "MIDI device opened (addr %d, intf %d, ep 0x%02X)",
             dev_addr, s_midi_intf_num, s_midi_in_ep);
    bsp_display_lock(0);
    ui_update_status("MIDI Keyboard Connected!", false);
    bsp_display_unlock();

    if (s_status_timer == NULL) {
        s_status_timer = xTimerCreate("status_timer", pdMS_TO_TICKS(3000), pdFALSE, NULL, status_timer_callback);
    }
    if (s_status_timer) {
        xTimerStart(s_status_timer, 0);
    }
    return ESP_OK;
}

static void close_midi_device(void)
{
    if (s_dev_hdl == NULL) return;

    /* Wait for any in-flight transfer to finish */
    int retries = 50;
    while (!s_xfer_done && retries-- > 0) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (s_midi_in_xfer) {
        usb_host_transfer_free(s_midi_in_xfer);
        s_midi_in_xfer = NULL;
    }

    usb_host_interface_release(s_client_hdl, s_dev_hdl, s_midi_intf_num);
    usb_host_device_close(s_client_hdl, s_dev_hdl);
    s_dev_hdl = NULL;

    ESP_LOGI(TAG, "MIDI device closed");
}

/* ── Client event callback ────────────────────────────────────── */

static void client_event_cb(const usb_host_client_event_msg_t *msg,
                             void *arg)
{
    switch (msg->event) {
    case USB_HOST_CLIENT_EVENT_NEW_DEV:
        ESP_LOGI(TAG, "New USB device (addr %d)", msg->new_dev.address);
        s_new_dev_addr = msg->new_dev.address;
        break;
    case USB_HOST_CLIENT_EVENT_DEV_GONE:
        ESP_LOGW(TAG, "USB device disconnected");
        s_dev_gone = true;
        if (s_status_timer) {
            xTimerStop(s_status_timer, 0);
        }
        bsp_display_lock(0);
        ui_update_status("USB: Device disconnected", false);
        bsp_display_unlock();
        break;
    default:
        break;
    }
}

/* ── FreeRTOS tasks ───────────────────────────────────────────── */

static void usb_host_daemon_task(void *arg)
{
    ESP_LOGI(TAG, "USB Host daemon started");

    while (true) {
        uint32_t event_flags = 0;
        usb_host_lib_handle_events(portMAX_DELAY, &event_flags);

        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            ESP_LOGW(TAG, "No USB clients registered");
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
}

static void usb_midi_client_task(void *arg)
{
    /* Register as a USB Host client */
    usb_host_client_config_t client_cfg = {
        .is_synchronous    = false,
        .max_num_event_msg = 5,
        .async = {
            .client_event_callback = client_event_cb,
            .callback_arg          = NULL,
        },
    };

    esp_err_t err = usb_host_client_register(&client_cfg, &s_client_hdl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Client register failed: %s", esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "MIDI client registered — waiting for device…");

    while (true) {
        /* Process client events (blocks up to 100 ms) */
        usb_host_client_handle_events(s_client_hdl, pdMS_TO_TICKS(100));

        /* Handle new device */
        if (s_new_dev_addr != 0) {
            uint8_t addr = s_new_dev_addr;
            s_new_dev_addr = 0;
            open_midi_device(addr);
        }

        /* Handle device disconnection */
        if (s_dev_gone) {
            s_dev_gone = false;
            close_midi_device();
            ESP_LOGI(TAG, "Waiting for new device…");
        }
    }
}

/* ── Public API ───────────────────────────────────────────────── */

esp_err_t usb_midi_host_init(QueueHandle_t note_event_queue)
{
    if (note_event_queue == NULL) return ESP_ERR_INVALID_ARG;
    s_note_queue = note_event_queue;

    /* Install USB Host Library */
    usb_host_config_t host_cfg = {
        .skip_phy_setup = false,
        .intr_flags     = ESP_INTR_FLAG_LEVEL1,
    };
    ESP_RETURN_ON_ERROR(usb_host_install(&host_cfg), TAG,
                        "USB Host install failed");

    /* Start daemon task (drives the host stack) */
    xTaskCreatePinnedToCore(usb_host_daemon_task, "usb_daemon",
                            8192, NULL, 2, NULL, 0);

    /* Start MIDI client task (handles device events) */
    xTaskCreatePinnedToCore(usb_midi_client_task, "midi_client",
                            8192, NULL, 3, NULL, 0);

    ESP_LOGI(TAG, "USB MIDI Host initialised");
    return ESP_OK;
}
