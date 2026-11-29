// e32_storage.cpp - e32_file_* on the SD card, under /e32/<app>/<name> (SD on its own SPI bus,
// pins from the profile; mount with speed fallbacks as in retro_bt mountSD). With sd.bus
// "shared" (M5Stack Core, ODROID-GO) the card sits on the display's SPI bus: it uses TFT_eSPI's
// SPIClass, and is only touched from app code, i.e. between frames, when the display has
// released the bus (display_present ends with endWrite).
#include "e32_internal.h"

#if E32_HAS_SD
#include <Arduino.h>
#include <FS.h>
#include <SD.h>
#include <SPI.h>
#include <string.h>
#if E32_SD_SHARED
#include <TFT_eSPI.h>
#endif

namespace {

#if E32_SD_SHARED
#define sd_spi (TFT_eSPI::getSPIinstance())
#else
SPIClass sd_spi(E32_SD_SPI_PORT);
#endif
bool mounted = false;
bool spi_started = false;
uint32_t last_try = 0;
const char DIR_ROOT[] = "/e32";
const char DIR_APP[] = "/e32/" E32_APP_NAME;

bool mount() {
    if (!spi_started) {
#if !E32_SD_SHARED  // shared: tft.begin already started the bus on the display pins
        sd_spi.begin(E32_SD_SCLK, E32_SD_MISO, E32_SD_MOSI, E32_SD_CS);
#endif
        spi_started = true;
    }
    const uint32_t freqs[] = {(uint32_t)E32_SD_HZ, 20000000u, 10000000u, 4000000u};
    for (uint32_t f : freqs) {
        if (f > (uint32_t)E32_SD_HZ) continue;
        if (SD.begin(E32_SD_CS, sd_spi, f)) {
            e32::logf_raw("[e32] SD card mounted at %u MHz, files in %s/", (unsigned)(f / 1000000), DIR_APP);
            return true;
        }
        SD.end();
    }
    return false;
}

// Mounted, or retried at most every 2 s (a card inserted later still works).
bool ready() {
    if (mounted) return true;
    const uint32_t now = millis();
    if (last_try && now - last_try < 2000) return false;
    last_try = now ? now : 1;
    mounted = mount();
    return mounted;
}

bool valid_name(const char *name) {
    if (!name) return false;
    const size_t n = strlen(name);
    if (n < 1 || n > E32_FILE_NAME_MAX) return false;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
    for (size_t i = 0; i < n; i++) {
        const char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' ||
              c == '-'))
            return false;
    }
    return true;
}

bool path_for(const char *name, char *out, size_t cap, const char *suffix = "") {
    if (!valid_name(name)) return false;
    snprintf(out, cap, "%s/%s%s", DIR_APP, name, suffix);
    return true;
}

}  // namespace

namespace e32 {
void storage_init() {
    last_try = 0;
    mounted = mount();
    last_try = millis() | 1;
    if (!mounted) logf_raw("[e32] no SD card (FAT32): e32_file_* will fail until one is inserted");
}
bool storage_ready() { return mounted; }
}  // namespace e32

extern "C" {

int32_t e32_file_read(const char *name, void *buf, uint32_t max) {
    char path[80];
    if (!path_for(name, path, sizeof(path)) || !ready()) return -1;
    if (!buf && max) return -1;
    File f = SD.open(path, FILE_READ);
    if (!f || f.isDirectory()) return -1;
    const size_t n = max ? f.read((uint8_t *)buf, max) : 0;
    f.close();
    return (int32_t)n;
}

int32_t e32_file_write(const char *name, const void *data, uint32_t len) {
    char path[80], tmp[84];
    if (!path_for(name, path, sizeof(path)) || !path_for(name, tmp, sizeof(tmp), "~") || !ready()) return -1;
    if (!data && len) return -1;
    if (!SD.exists(DIR_ROOT)) SD.mkdir(DIR_ROOT);
    if (!SD.exists(DIR_APP)) SD.mkdir(DIR_APP);
    // Write a temporary file, then replace: a power cut never leaves a half-written save.
    File f = SD.open(tmp, FILE_WRITE);
    if (!f) return -1;
    const size_t n = len ? f.write((const uint8_t *)data, len) : 0;
    f.close();
    if (n != len) {
        SD.remove(tmp);
        return -1;
    }
    if (SD.exists(path)) SD.remove(path);
    if (!SD.rename(tmp, path)) return -1;
    return (int32_t)len;
}

int32_t e32_file_size(const char *name) {
    char path[80];
    if (!path_for(name, path, sizeof(path)) || !ready()) return -1;
    File f = SD.open(path, FILE_READ);
    if (!f || f.isDirectory()) return -1;
    const int32_t n = (int32_t)f.size();
    f.close();
    return n;
}

bool e32_file_remove(const char *name) {
    char path[80];
    if (!path_for(name, path, sizeof(path)) || !ready()) return false;
    return SD.remove(path);
}

}  // extern "C"

#else  // no SD slot

namespace e32 {
void storage_init() {}
bool storage_ready() { return false; }
}  // namespace e32
extern "C" {
int32_t e32_file_read(const char *, void *, uint32_t) { return -1; }
int32_t e32_file_write(const char *, const void *, uint32_t) { return -1; }
int32_t e32_file_size(const char *) { return -1; }
bool e32_file_remove(const char *) { return false; }
}
#endif
