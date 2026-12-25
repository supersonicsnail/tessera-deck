#pragma once
#include <cstdint>
#include <memory>
#include <vector>
#include <string>

struct DeckImage {
    int width=0, height=0;
    std::vector<std::vector<uint8_t>> frames;
    std::vector<uint16_t> durations;
};
std::shared_ptr<const DeckImage> deck_image_get(const char* id);
// Call at boot and on the console thread only.
void deck_image_store(const std::string& directory);
bool deck_image_restore(const char* id);
// Decoded bytes kept between pages: 16 MiB.
size_t deck_image_cache_limit();
// Decoded bytes and number of cached images (diagnostics and tests); the limit between pages, one page more while its images upload.
void deck_image_cache_stats(size_t* bytes, size_t* count);
// After a layout is accepted: renews the images it names and trims the cache to the limit by dropping the oldest
// others, the same rule host/panel_serial.py push_assets applies, so the host resends whatever the panel dropped.
void deck_image_keep(const std::vector<std::string>& ids);
// Changes whenever an image is stored, so a key waiting for one can tell it has arrived.
uint32_t deck_image_generation();
// USB task only; publishes immutable decoded frames after complete validation.
bool deck_image_command(const char* line, std::string& response);
/* Drops the upload in progress, if any: its sender went away, or stopped halfway. */
void deck_image_cancel();
/* The bytes of one AD_IMG_BIN piece at `offset` (Wi-Fi binary transfer): answers like an acknowledged AD_IMG_DATA,
 * "AD_IMG_DATA OK <bytes received>" after every piece, or "AD_IMG_DATA INVALID". */
void deck_image_bytes(unsigned offset, const uint8_t* data, size_t length, std::string& response);
constexpr int deck_image_size(int cols) {return cols==6?160:cols==7?112:104;}
