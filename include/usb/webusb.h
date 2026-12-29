#ifndef USB_WEBUSB_H
#define USB_WEBUSB_H

#include <stdint.h>
#include <stdbool.h>
#include "settings_shared_types.h"

typedef enum
{
  WEBUSB_ID_READ_CONFIG_BLOCK = 0x1, 
  WEBUSB_ID_WRITE_CONFIG_BLOCK, 
  WEBUSB_ID_READ_STATIC_BLOCK, 
  WEBUSB_ID_CONFIG_COMMAND, 
  WEBUSB_ID_INPUT_COMMAND, 
  WEBUSB_ID_BLOCK_FINGERPRINTS, // CRC32s of every block, so the app reads only what changed
  WEBUSB_ID_PROFILE,            // Settings profiles: list, switch, rename, copy (utilities/profiles.h)
  WEBUSB_ID_CONSOLE_HOSTS = 0xB1, // GCU opt-in read-only host metadata (never link keys)
  WEBUSB_LEGACY_SET_BOOTLOADER = 15,
  WEBUSB_ID_BENCH_LOG = 0xB0,   // Bench only (HOJA_BENCH_LOG): the next of the text kept by utilities/bench_log.h
  WEBUSB_ID_GCU_GRIP_TRACE = 0xB8, // Diagnostic build only; no identities or configuration bytes
  WEBUSB_ID_GCU_RGB_TELEMETRY = 0xB9, // Opt-in GCU V1 requested LED frame, read only
  WEBUSB_ID_GCU_STARTUP_PROFILES = 0xBA, // Opt-in Capture + D-pad profile selection
  WEBUSB_LEGACY_GET_FW_VERSION = 0xAF, 
  WEBUSB_SNAPBACK_CAPTURE = 249, // A stick coming back from a push, both axes at the analog rate (snapback_capture.h)
  WEBUSB_ANALOG_DUMP = 250,
  WEBUSB_INPUT_JOYSTICKS = 254,
  WEBUSB_INPUT_RAW = 255, 
} webusb_report_id_t;

typedef struct webusb_sink webusb_sink_s;
// A queued configuration operation keeps this ticket until its reply. The
// generation changes even when the same transport reconnects and reclaims
// the sink. NULL sink denotes USB; generation zero is invalid.
typedef struct {
    const webusb_sink_s *sink;
    uint32_t generation;
} webusb_session_s;

// Where WebUSB traffic for the config app goes: USB, or a radio tunnel.
struct webusb_sink {
    bool (*send)(const uint8_t *data, uint16_t size);       // Legacy replies
    bool (*send_input)(const uint8_t *data, uint16_t size); // Live input, newest wins
    bool (*ready)(int timeout_ms);
    // Optional: a sink that reuses its static object across connections can
    // validate the exact ticket at the final send boundary.
    bool (*send_session)(webusb_session_s session, const uint8_t *data,
                         uint16_t size);
    // Optional final link check for live input on reconnecting transports.
    bool (*send_input_session)(webusb_session_s session, const uint8_t *data,
                               uint16_t size);
};

// NULL goes back to USB
void webusb_set_sink(const webusb_sink_s *sink);
// The current sink, NULL for USB
const webusb_sink_s *webusb_get_sink(void);
// Transport task owners use this when ending a session. A stale owner must
// not replace a newer session's sink. NULL denotes the USB endpoint.
bool webusb_set_sink_if_current(const webusb_sink_s *expected,
                                const webusb_sink_s *replacement);

webusb_session_s webusb_session_capture(void);
bool webusb_session_current(webusb_session_s session);
// Release only the exact claim that created this ticket, including reconnects
// through the same sink pointer. Transport ownership changes run on one task.
bool webusb_set_sink_if_session(webusb_session_s expected,
                                const webusb_sink_s *replacement);
bool webusb_send_bulk_session(webusb_session_s session,
                              const uint8_t *data, uint16_t size);

bool webusb_outputting_check();
// Nothing reads the app's traffic any more (the dongle says so): the live report stops until the
// app's next command
void webusb_stream_stop(void);
void webusb_command_confirm_cb(uint8_t config_block, uint8_t cmd, bool success, uint8_t *data, uint32_t size);
void webusb_command_confirm_cb_session(webusb_session_s session, uint8_t config_block,
                                       uint8_t cmd, bool success, uint8_t *data, uint32_t size);
void webusb_command_confirm_owned(webreport_cmd_confirm_t cb, webusb_session_s session,
                                  uint8_t config_block, uint8_t cmd, bool success,
                                  uint8_t *data, uint32_t size);
void webusb_send_bulk(const uint8_t *data, uint16_t size);
void webusb_command_handler(uint8_t *data, uint32_t size);
// Wireless callers supply the sink that owns their link. Refuse a queued
// packet if that link no longer owns replies; NULL denotes the USB endpoint.
bool webusb_command_handler_owned(const webusb_sink_s *source_sink,
                                  uint8_t *data, uint32_t size);
// Queued transports capture this ticket when they receive a packet, then
// supply the same ticket at dispatch. Reclaiming the same sink invalidates
// commands from its previous link.
bool webusb_command_handler_session(webusb_session_s source,
                                    uint8_t *data, uint32_t size);
// Drain session-bound replies on the transport task without enabling live
// input streaming or waiting for transport readiness.
void webusb_drain_replies(void);
void webusb_send_rawinput(uint64_t timestamp);

#endif
