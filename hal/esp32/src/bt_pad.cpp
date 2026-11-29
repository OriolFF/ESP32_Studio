// bt_pad.cpp - Bluetooth pads through Bluepad32, folded into the e32_button mask + axes.
//
// ORIGIN: copied and adapted from retro/retro_bt/
// src/bt_controller.cpp (2026-11-27), part of the retro_bt console firmware, which is based on
// Anemoia-ESP32 (GPLv3). This file is therefore distributed under the GNU GPL v3 (see
// retro_bt/LICENSE). Kept from the original, including the GameSir G7 Pro fixes:
//   - BLE scanning off (bleOff): BLE scans starved the classic link (HCI reason 0x08).
//   - The known-pads table with the G7 Pro's VID/PID and HID descriptor, applied from a wrapper
//     of uni_bt_sdp_query_start (link flag -Wl,--wrap=uni_bt_sdp_query_start from the profile),
//     so Bluepad32 never opens the pad's broken SDP channel.
//   - A 250 ms BTstack timer as the fallback that applies the known-pad data.
//   - The scan-list hook (on_device_discovered), used to look up a pad's name.
// Changed: the output is the e32_button mask (positional, like the browser Gamepad API: a =
// bottom -> A, b = right -> B, x = left -> X, y = top -> Y) plus the analog axes, and the
// profile's input flags (ble, known_pads) select the fixes.
#include "e32_internal.h"

#if E32_HAS_BLUEPAD32
#include <Arduino.h>
#include <Bluepad32.h>
#include <bt/uni_bt_le.h>
#include <btstack_run_loop.h>
#include <platform/uni_platform.h>
#include <string.h>
#include <uni_hid_device.h>

#ifdef E32_BT_DEBUG
#define BTLOG(...) e32::logf_raw(__VA_ARGS__)
#else
#define BTLOG(...)
#endif

namespace {

ControllerPtr pads[BP32_MAX_GAMEPADS];
portMUX_TYPE state_mux = portMUX_INITIALIZER_UNLOCKED;
e32::PadState state = {};

// ---- Scan list (names of devices heard, for the known-pads lookup) ----
constexpr int MAX_SEEN = 16;
struct Seen {
    uint8_t addr[6];
    char name[32];
    uint32_t last_seen;
};
portMUX_TYPE seen_mux = portMUX_INITIALIZER_UNLOCKED;
Seen seen[MAX_SEEN];
int seen_count = 0;
uni_error_t (*orig_discovered)(bd_addr_t, const char *, uint16_t, uint8_t) = nullptr;

uni_error_t onDiscovered(bd_addr_t addr, const char *name, uint16_t cod, uint8_t rssi) {
    const uni_error_t r = orig_discovered ? orig_discovered(addr, name, cod, rssi) : UNI_ERROR_SUCCESS;
    portENTER_CRITICAL(&seen_mux);
    int i = 0;
    while (i < seen_count && memcmp(seen[i].addr, addr, 6) != 0) i++;
    if (i == seen_count) {
        if (seen_count < MAX_SEEN) seen_count++;
        else {  // full: reuse the oldest entry
            i = 0;
            for (int j = 1; j < seen_count; j++)
                if (seen[j].last_seen < seen[i].last_seen) i = j;
        }
        memset(&seen[i], 0, sizeof(seen[i]));
        memcpy(seen[i].addr, addr, 6);
    }
    if (name && name[0]) strlcpy(seen[i].name, name, sizeof(seen[i].name));
    seen[i].last_seen = millis();
    portEXIT_CRITICAL(&seen_mux);
    BTLOG("[bt] seen %02X:%02X:%02X:%02X:%02X:%02X cod 0x%04X rssi %d '%s'", addr[0], addr[1], addr[2], addr[3],
          addr[4], addr[5], cod, (int8_t)rssi, name ? name : "");
    return r;
}

void onConnected(ControllerPtr ctl) {
    for (int i = 0; i < BP32_MAX_GAMEPADS; i++) {
        if (pads[i] == nullptr) {
            pads[i] = ctl;
            e32::logf_raw("[e32] pad %d connected: %s", i, ctl->getModelName().c_str());
            break;
        }
    }
}

void onDisconnected(ControllerPtr ctl) {
    for (int i = 0; i < BP32_MAX_GAMEPADS; i++) {
        if (pads[i] == ctl) {
            pads[i] = nullptr;
            e32::logf_raw("[e32] pad %d disconnected", i);
        }
    }
}

// Stick deflection (range -512..511) that also counts as a d-pad press.
constexpr int32_t STICK_THRESHOLD = 256;

int16_t clampAxis(int32_t v) { return (int16_t)(v < -512 ? -512 : v > 511 ? 511 : v); }

uint32_t mapGamepad(ControllerPtr p) {
    uint32_t s = 0;
    const uint8_t d = p->dpad();
    if (d & DPAD_UP) s |= E32_BTN_UP;
    if (d & DPAD_DOWN) s |= E32_BTN_DOWN;
    if (d & DPAD_LEFT) s |= E32_BTN_LEFT;
    if (d & DPAD_RIGHT) s |= E32_BTN_RIGHT;
    const int32_t ax = p->axisX(), ay = p->axisY();
    if (ay < -STICK_THRESHOLD) s |= E32_BTN_UP;
    if (ay > STICK_THRESHOLD) s |= E32_BTN_DOWN;
    if (ax < -STICK_THRESHOLD) s |= E32_BTN_LEFT;
    if (ax > STICK_THRESHOLD) s |= E32_BTN_RIGHT;
    if (p->a()) s |= E32_BTN_A;
    if (p->b()) s |= E32_BTN_B;
    if (p->x()) s |= E32_BTN_X;
    if (p->y()) s |= E32_BTN_Y;
    if (p->l1() || p->l2()) s |= E32_BTN_L;
    if (p->r1() || p->r2()) s |= E32_BTN_R;
    if (p->miscStart()) s |= E32_BTN_START;
    if (p->miscSelect()) s |= E32_BTN_SELECT;
    if (p->miscSystem()) s |= E32_BTN_MENU;
    // A pad can't press opposite directions; a stick + d-pad combination could. Drop both.
    if ((s & (E32_BTN_UP | E32_BTN_DOWN)) == (E32_BTN_UP | E32_BTN_DOWN)) s &= ~(uint32_t)(E32_BTN_UP | E32_BTN_DOWN);
    if ((s & (E32_BTN_LEFT | E32_BTN_RIGHT)) == (E32_BTN_LEFT | E32_BTN_RIGHT))
        s &= ~(uint32_t)(E32_BTN_LEFT | E32_BTN_RIGHT);
    return s;
}

void btTask(void *) {
    TickType_t last = xTaskGetTickCount();
    while (true) {
        if (BP32.update()) {
            e32::PadState s = {};
            bool have_axes = false;
            for (int i = 0; i < BP32_MAX_GAMEPADS; i++) {
                ControllerPtr p = pads[i];
                if (!p || !p->isConnected() || !p->isGamepad()) continue;
                s.connected++;
                s.buttons |= mapGamepad(p);
                if (!have_axes) {
                    have_axes = true;
                    s.axis[E32_AXIS_LX] = clampAxis(p->axisX());
                    s.axis[E32_AXIS_LY] = clampAxis(p->axisY());
                    s.axis[E32_AXIS_RX] = clampAxis(p->axisRX());
                    s.axis[E32_AXIS_RY] = clampAxis(p->axisRY());
                }
            }
            portENTER_CRITICAL(&state_mux);
            state = s;
            portEXIT_CRITICAL(&state_mux);
        }
        vTaskDelayUntil(&last, pdMS_TO_TICKS(8));
    }
}

#if E32_BT_KNOWN_PADS
// ---- Pads whose SDP server is broken ----
// Bluepad32 reads a pad's VID/PID and HID report descriptor over SDP before using it. The GameSir
// G7 Pro (Bluetooth "Android" mode) accepts the SDP L2CAP channel but never sends its own
// L2CAP configure request, so the channel never opens and SDP times out, although the HID
// channels work and input reports already flow. For such pads we fill in what SDP would have
// returned (read once from macOS: ioreg -r -c IOHIDDevice -l) and mark the device ready.
struct KnownPad {
    const char *name_prefix;
    uint16_t vid, pid;
    const uint8_t *desc;
    uint16_t desc_len;
};
const uint8_t gamesir_g7_pro_desc[] = {
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x02, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0c,
    0x09, 0xea, 0x09, 0xcd, 0x09, 0xb6, 0x09, 0xb5, 0x09, 0xe9, 0x09, 0xb8, 0x09, 0x95, 0x0a, 0x23,
    0x02, 0x0a, 0x24, 0x02, 0x09, 0x40, 0x09, 0xb7, 0x09, 0xe2, 0x81, 0x02, 0x95, 0x01, 0x75, 0x04,
    0x81, 0x03, 0xc0, 0x05, 0x01, 0x09, 0x05, 0xa1, 0x01, 0x85, 0x07, 0x09, 0x01, 0xa1, 0x00, 0x09,
    0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x04,
    0x81, 0x02, 0xc0, 0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x35, 0x00, 0x46, 0x3b, 0x01, 0x65, 0x14,
    0x75, 0x04, 0x95, 0x01, 0x81, 0x42, 0x75, 0x04, 0x95, 0x01, 0x81, 0x01, 0x05, 0x09, 0x19, 0x01,
    0x29, 0x10, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x10, 0x81, 0x02, 0x05, 0x02, 0x15, 0x00,
    0x26, 0xff, 0x00, 0x09, 0xc4, 0x09, 0xc5, 0x95, 0x02, 0x75, 0x08, 0x81, 0x02, 0x75, 0x08, 0x95,
    0x01, 0x81, 0x01, 0xc0, 0x05, 0x01, 0x09, 0x06, 0xa1, 0x01, 0x85, 0x01, 0x75, 0x01, 0x95, 0x08,
    0x05, 0x07, 0x19, 0xe0, 0x29, 0xe7, 0x15, 0x00, 0x25, 0x01, 0x81, 0x02, 0x95, 0x01, 0x75, 0x08,
    0x81, 0x03, 0x95, 0x05, 0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02, 0x95, 0x01,
    0x75, 0x03, 0x91, 0x03, 0x95, 0x0a, 0x75, 0x08, 0x15, 0x00, 0x26, 0xff, 0x00, 0x05, 0x07, 0x19,
    0x00, 0x29, 0xff, 0x81, 0x00, 0xc0, 0x05, 0x01, 0x09, 0x02, 0xa1, 0x01, 0x85, 0x06, 0x09, 0x01,
    0xa1, 0x00, 0x05, 0x09, 0x19, 0x01, 0x29, 0x05, 0x15, 0x00, 0x25, 0x01, 0x95, 0x05, 0x75, 0x01,
    0x81, 0x02, 0x95, 0x01, 0x75, 0x03, 0x81, 0x01, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x16, 0x01,
    0x80, 0x26, 0xff, 0x7f, 0x75, 0x10, 0x95, 0x02, 0x81, 0x06, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7f,
    0x75, 0x08, 0x95, 0x01, 0x81, 0x06, 0x95, 0x01, 0x81, 0x03, 0xc0, 0xc0,
};
const KnownPad known_pads[] = {
    {"GameSir-G7 Pro", 0x3537, 0x1022, gamesir_g7_pro_desc, sizeof(gamesir_g7_pro_desc)},
};

const KnownPad *knownPadFor(const uint8_t *addr, const char *dev_name) {
    char name[32] = "";
    if (dev_name && dev_name[0]) strlcpy(name, dev_name, sizeof(name));
    else {  // name from the scan (Bluepad32 fetches it after the HID channels open)
        portENTER_CRITICAL(&seen_mux);
        for (int i = 0; i < seen_count; i++)
            if (memcmp(seen[i].addr, addr, 6) == 0) strlcpy(name, seen[i].name, sizeof(name));
        portEXIT_CRITICAL(&seen_mux);
    }
    for (const KnownPad &k : known_pads)
        if (strncmp(name, k.name_prefix, strlen(k.name_prefix)) == 0) return &k;
    return nullptr;
}

// Fills in what SDP would have returned and marks the device ready. BTstack thread only.
bool applyKnownPad(uni_hid_device_t *d) {
    if (uni_hid_device_has_hid_descriptor(d)) return false;
    const KnownPad *k = knownPadFor(d->conn.btaddr, d->name);
    if (!k) return false;
    BTLOG("[bt] %s: skipping its broken SDP, using built-in VID/PID and descriptor", k->name_prefix);
    uni_hid_device_set_vendor_id(d, k->vid);
    uni_hid_device_set_product_id(d, k->pid);
    if (!uni_hid_device_has_name(d)) uni_hid_device_set_name(d, k->name_prefix);
    uni_hid_device_set_hid_descriptor(d, k->desc, k->desc_len);
    uni_hid_device_guess_controller_type_from_pid_vid(d);
    uni_hid_device_set_ready(d);
    return true;
}

// Fallback, in case SDP was started some other way: every 250 ms on the BTstack thread.
btstack_timer_source_t quirk_timer;
void quirkTick(btstack_timer_source_t *ts) {
    for (int i = 0; i < CONFIG_BLUEPAD32_MAX_DEVICES; i++) {
        uni_hid_device_t *d = uni_hid_device_get_instance_for_idx(i);
        if (!d || !d->conn.connected || d->conn.interrupt_cid == 0) continue;
        const uni_bt_conn_state_t st = d->conn.state;
        if (st == UNI_BT_CONN_STATE_DEVICE_READY || st == UNI_BT_CONN_STATE_DEVICE_PENDING_READY) continue;
        applyKnownPad(d);
    }
    btstack_run_loop_set_timer(ts, 250);
    btstack_run_loop_add_timer(ts);
}
#endif  // E32_BT_KNOWN_PADS

// Runs on the BTstack thread: BLE off (see the file header) and the known-pads fallback timer.
btstack_context_callback_registration_t main_thread_cb;
void onBtstackThread(void *) {
#if !E32_BT_BLE
    uni_bt_le_set_enabled(false);
    BTLOG("[bt] BLE scan off (classic only)");
#endif
#if E32_BT_KNOWN_PADS
    btstack_run_loop_set_timer_handler(&quirk_timer, quirkTick);
    btstack_run_loop_set_timer(&quirk_timer, 250);
    btstack_run_loop_add_timer(&quirk_timer);
#endif
}

}  // namespace

#if E32_BT_KNOWN_PADS
// Bluepad32 starts SDP right after it has the pad's name. For known pads, don't: the G7 Pro
// leaves the SDP channel half open and ~2 s later drops the whole link. The profile's
// link_flags (-Wl,--wrap=uni_bt_sdp_query_start) make Bluepad32's calls land here first.
extern "C" void __real_uni_bt_sdp_query_start(uni_hid_device_t *d);
extern "C" void __wrap_uni_bt_sdp_query_start(uni_hid_device_t *d) {
    if (applyKnownPad(d)) return;
    __real_uni_bt_sdp_query_start(d);
}
#endif

namespace e32 {

void bt_init(bool forget_keys) {
    BP32.setup(&onConnected, &onDisconnected);
    if (forget_keys) {
        BP32.forgetBluetoothKeys();
        logf_raw("[e32] forgot paired Bluetooth pads");
    }
    BP32.enableVirtualDevice(false);  // mice / virtual devices would only confuse the mapping
    BP32.enableNewBluetoothConnections(true);
    main_thread_cb.callback = onBtstackThread;
    main_thread_cb.context = nullptr;
    btstack_run_loop_execute_on_main_thread(&main_thread_cb);
    struct uni_platform *plat = uni_get_platform();
    if (plat && plat->on_device_discovered != onDiscovered) {
        orig_discovered = plat->on_device_discovered;
        plat->on_device_discovered = onDiscovered;
    }
    const uint8_t *a = BP32.localBdAddress();
    logf_raw("[e32] Bluepad32 %s, BD addr %02X:%02X:%02X:%02X:%02X:%02X", BP32.firmwareVersion(), a[0], a[1], a[2],
             a[3], a[4], a[5]);
    xTaskCreatePinnedToCore(btTask, "bt_pad", 4096, nullptr, 2, nullptr, 0);
}

void bt_read(PadState *out) {
    portENTER_CRITICAL(&state_mux);
    *out = state;
    portEXIT_CRITICAL(&state_mux);
}

}  // namespace e32

#else  // no Bluepad32 on this board

namespace e32 {
void bt_init(bool) {}
void bt_read(PadState *out) { *out = PadState{}; }
}  // namespace e32

#endif
