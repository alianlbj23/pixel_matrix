// pixel-board: 1..kMaxPanels chained 64x32 / 64x64 HUB75 panels (sizes may be mixed) + speaker.
// Shows full red, green and blue for 1 s each, "HELLO" with a startup jingle, then loops the
// PXG animation from the `gif` partition forever (or "NO GIF" if it is missing/invalid) while
// MP3s loop in the background. Panel count and brightness come from the PXG header.
// "PXB IDENTIFY <n> [h1 .. hn]" on the USB Serial/JTAG console shows each panel's number and "up"
// arrow for 5 s. A chain with any 64x64 panel is driven with 64 rows; 64x32 panels on it get each
// row written twice (see rowmap.h).
#include <cstdio>
#include <memory>
#include <new>

#include "ESP32-HUB75-MatrixPanel-I2S-DMA.h"
#include "audio.h"
#include "board_config.h"
#include "cmd.h"
#include "colordepth.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_private/gdma.h"
#include "font5x7.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "identify.h"
#include "mp3_player.h"
#include "pxg.h"
#include "rowmap.h"

namespace {

constexpr const char *TAG = "pixel-board";
constexpr TickType_t kColorHoldTicks = pdMS_TO_TICKS(1000);
constexpr TickType_t kIdentifyHoldTicks = pdMS_TO_TICKS(5000);
constexpr TickType_t kSerialReadTicks = pdMS_TO_TICKS(1000);
constexpr char kHelloText[] = "HELLO";
constexpr char kNoGifText[] = "NO GIF";
constexpr uint8_t kGifPartitionSubtype = 0x40;

constexpr uint32_t kGifTaskStack = 4096;
constexpr UBaseType_t kGifTaskPriority = 2;
constexpr uint32_t kCmdTaskStack = 4096;
constexpr UBaseType_t kCmdTaskPriority = 3;
constexpr BaseType_t kDisplayCore = 0;  // mp3 player runs on core 1
constexpr uint32_t kUsbTxBufferSize = 1024;
constexpr uint32_t kUsbRxBufferSize = 256;
// Colour depths tried in order when the DMA buffers do not fit (8 x 64x64 needs ~256 KB at depth 8).
constexpr uint8_t kColorDepths[] = {8, 7, 6, 5};
// Internal DMA RAM the display must leave free at boot for audio, the MP3 player and the USB
// command task, which are set up after it. Estimate; tune from the "heap after HUB75 init" log.
constexpr size_t kBootDmaReserve = 64 * 1024;

// Exposes the protected DMA bus so the panel can be torn down completely (see destroy_panel()).
class Hub75Panel : public MatrixPanel_I2S_DMA {
public:
    using MatrixPanel_I2S_DMA::MatrixPanel_I2S_DMA;
    Bus_Parallel16 &bus() { return dma_bus; }
};

// The library (3.0.14, ESP32-S3) neither stops nor deletes its GDMA channel when the panel object
// is destroyed, and the channel keeps the LCD peripheral claimed, so a second panel object could
// not connect its own channel. Bus_Parallel16::dma_chan is private; this standard explicit-
// instantiation idiom yields a pointer to it (access checks do not apply to explicit
// instantiation arguments) without patching the managed component.
struct BusDmaChan {
    using type = gdma_channel_handle_t Bus_Parallel16::*;
};
BusDmaChan::type bus_dma_chan_member(BusDmaChan);
template <typename Tag, typename Tag::type Member>
struct PrivateMember {
    friend typename Tag::type bus_dma_chan_member(Tag) { return Member; }
};
template struct PrivateMember<BusDmaChan, &Bus_Parallel16::dma_chan>;

gdma_channel_handle_t &dma_chan_of(Hub75Panel &panel) { return panel.bus().*bus_dma_chan_member(BusDmaChan{}); }

// Guards g_panel, g_canvas_width, g_cur_* and g_resting_text. DMA keeps refreshing the panel from
// the object's buffers, so g_panel must stay alive while anything is shown.
SemaphoreHandle_t g_display_mutex = nullptr;
std::unique_ptr<Hub75Panel> g_panel;
int g_canvas_width = kPanelWidth;      // 64 * chain of the current panel object
uint8_t g_cur_chain = 0;               // panels of the current panel object
uint8_t g_cur_heights[kMaxPanels] = {};
uint8_t g_cur_drive_h = kPanelHeight;  // rows the current panel object drives (32 or 64)
uint8_t g_color_map[256];              // input level -> level to hand the library at the current depth
uint8_t g_cur_depth = 0;               // colour depth of the current panel object
uint8_t g_boot_depth = 8;              // colour depth chosen at boot; identify/restore never go above it
const char *g_resting_text = nullptr;  // static text to redraw after identify (nullptr: none)

// The configuration the display returns to after identify; set once in app_main.
uint8_t g_chain = kPanelChain;
uint8_t g_brightness = kPanelBrightness;
uint8_t g_heights[kMaxPanels] = {kPanelHeight, kPanelHeight, kPanelHeight, kPanelHeight,
                                 kPanelHeight, kPanelHeight, kPanelHeight, kPanelHeight};
static_assert(kMaxPanels == 8, "g_heights initializer lists kMaxPanels entries");

pxg::View g_gif{};  // points into the gif partition mapping, kept for the program's lifetime

class DisplayLock {
public:
    DisplayLock() { xSemaphoreTake(g_display_mutex, portMAX_DELAY); }
    ~DisplayLock() { xSemaphoreGive(g_display_mutex); }
    DisplayLock(const DisplayLock &) = delete;
    DisplayLock &operator=(const DisplayLock &) = delete;
};

// Maps the `gif` partition and validates its PXG animation. The mapping is kept for the
// lifetime of the program because `out` points into it.
bool load_gif(pxg::View *out) {
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, static_cast<esp_partition_subtype_t>(kGifPartitionSubtype), "gif");
    if (part == nullptr) {
        ESP_LOGE(TAG, "pxg: no \"gif\" partition (old partition table?)");
        return false;
    }
    const void *ptr = nullptr;
    esp_partition_mmap_handle_t handle;
    const esp_err_t err = esp_partition_mmap(part, 0, part->size, ESP_PARTITION_MMAP_DATA, &ptr, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pxg: mmap of gif partition failed (%s)", esp_err_to_name(err));
        return false;
    }
    const char *why = nullptr;
    if (!pxg::parse(static_cast<const uint8_t *>(ptr), part->size, out, &why)) {
        ESP_LOGE(TAG, "pxg: %s", why);
        esp_partition_munmap(handle);
        return false;
    }
    ESP_LOGI(TAG, "pxg: v%u, %u frame(s), chain=%u rows=%u brightness=%u swap=%d", static_cast<unsigned>(out->version),
             static_cast<unsigned>(out->frame_count), static_cast<unsigned>(out->chain),
             static_cast<unsigned>(out->drive_height), static_cast<unsigned>(out->brightness), out->swap ? 1 : 0);
    return true;
}

void log_dma_heap(const char *when) {
    constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    ESP_LOGI(TAG, "heap %s: internal DMA free=%u largest=%u", when,
             static_cast<unsigned>(heap_caps_get_free_size(caps)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(caps)));
}

// Caller holds g_display_mutex. Stops DMA and frees everything the panel object owns.
void destroy_panel() {
    if (!g_panel) return;
    gdma_channel_handle_t &chan = dma_chan_of(*g_panel);
    if (chan != nullptr) {
        g_panel->bus().dma_transfer_stop();
        esp_err_t err = gdma_disconnect(chan);
        if (err != ESP_OK) ESP_LOGE(TAG, "HUB75 teardown: gdma_disconnect failed (%s)", esp_err_to_name(err));
        err = gdma_del_channel(chan);
        if (err != ESP_OK) ESP_LOGE(TAG, "HUB75 teardown: gdma_del_channel failed (%s)", esp_err_to_name(err));
        chan = nullptr;
    }
    g_panel.reset();  // frees the DMA frame buffers and descriptors
}

// Caller holds g_display_mutex. Replaces the panel object with one for `chain` panels of the given
// heights (32 or 64 each). The chain is driven with 64 rows if any panel is 64 high. Colour depths
// up to `max_depth` are tried in kColorDepths order; a depth is taken once begin() succeeds and at
// least `reserve` bytes of internal DMA RAM are left (reserve 0: any success).
bool create_panel(uint8_t chain, const uint8_t *heights, uint8_t brightness, size_t reserve, uint8_t max_depth) {
    if (chain < 1 || chain > kMaxPanels) {
        ESP_LOGE(TAG, "HUB75 init FAILED: chain %u out of range 1..%d", static_cast<unsigned>(chain), kMaxPanels);
        return false;
    }
    uint8_t drive_h = kPanelHeight;
    for (int i = 0; i < chain; ++i) {
        if (heights[i] != 32 && heights[i] != 64) {
            ESP_LOGE(TAG, "HUB75 init FAILED: panel %d height %u is not 32 or 64", i + 1,
                     static_cast<unsigned>(heights[i]));
            return false;
        }
        if (heights[i] > drive_h) drive_h = heights[i];
    }
    destroy_panel();
    log_dma_heap("before HUB75 init");
    HUB75_I2S_CFG::i2s_pins pins = {kPinR1, kPinG1, kPinB1, kPinR2, kPinG2, kPinB2, kPinA,
                                    kPinB,  kPinC,  kPinD,  kPinE,  kPinLat, kPinOe, kPinClk};
    constexpr uint32_t kDmaCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
    auto try_depth = [&](uint8_t d, size_t *free_after) {
        HUB75_I2S_CFG cfg(kPanelWidth, drive_h, chain, pins);
        cfg.driver = HUB75_I2S_CFG::SHIFTREG;
        cfg.clkphase = kPanelClkPhase;
        cfg.setPixelColorDepthBits(d);
        g_panel.reset(new (std::nothrow) Hub75Panel(cfg));
        if (!g_panel) {
            ESP_LOGE(TAG, "HUB75: out of memory creating the panel object (depth %u)", static_cast<unsigned>(d));
            return false;
        }
        dma_chan_of(*g_panel) = nullptr;  // left uninitialised by the library until begin() allocates it
        if (!g_panel->begin()) {
            ESP_LOGW(TAG, "HUB75 begin() failed at colour depth %u (64x%u chain=%u): DMA buffer or GPIO setup",
                     static_cast<unsigned>(d), static_cast<unsigned>(drive_h), static_cast<unsigned>(chain));
            destroy_panel();
            log_dma_heap("after failed HUB75 init");
            return false;
        }
        *free_after = heap_caps_get_free_size(kDmaCaps);
        if (*free_after < reserve) {
            ESP_LOGW(TAG, "HUB75 at colour depth %u leaves %u bytes of DMA RAM, below the %u reserved for audio/USB",
                     static_cast<unsigned>(d), static_cast<unsigned>(*free_after), static_cast<unsigned>(reserve));
        }
        return true;
    };
    size_t first = 0;  // skip the depths above max_depth (kColorDepths is in falling order)
    while (first < sizeof(kColorDepths) && kColorDepths[first] > max_depth) ++first;
    const uint8_t depth = colordepth::select(kColorDepths + first, sizeof(kColorDepths) - first, reserve, try_depth,
                                             [] { destroy_panel(); });
    if (depth == 0) {
        ESP_LOGE(TAG, "HUB75 init FAILED: no colour depth fits, chain=%u rows=%u", static_cast<unsigned>(chain),
                 static_cast<unsigned>(drive_h));
        return false;
    }
    colordepth::build_compensation(lumConvTab_8bit, depth, g_color_map);
    g_panel->setBrightness8(brightness);
    g_panel->clearScreen();
    g_canvas_width = kPanelWidth * chain;
    g_cur_chain = chain;
    g_cur_drive_h = drive_h;
    g_cur_depth = depth;
    for (int i = 0; i < kMaxPanels; ++i) g_cur_heights[i] = i < chain ? heights[i] : 0;
    ESP_LOGI(TAG, "HUB75 init OK: %ux%u chain=%u depth=%u clkphase=%s brightness=%u/255",
             static_cast<unsigned>(kPanelWidth), static_cast<unsigned>(drive_h), static_cast<unsigned>(chain),
             static_cast<unsigned>(depth), kPanelClkPhase ? "true" : "false", static_cast<unsigned>(brightness));
    if (depth != kColorDepths[0]) {
        ESP_LOGW(TAG, "HUB75: colour depth lowered to %u bits to fit the DMA buffers", static_cast<unsigned>(depth));
    }
    log_dma_heap("after HUB75 init");
    return true;
}

// Caller holds g_display_mutex. Draws chain pixel (x, y) (panel x / 64, panel-local row y) on the
// driver rows rowmap picks for that panel's height; pixels outside the panel are ignored.
void put_pixel(int x, int y, uint8_t r, uint8_t g, uint8_t b) {
    if (!g_panel || x < 0 || x >= g_canvas_width) return;
    const int panel = x / kPanelWidth;
    if (panel >= g_cur_chain) return;
    int rows[2];
    const int count = rowmap::drive_rows(g_cur_heights[panel], g_cur_drive_h, y, rows);
    const uint8_t mr = g_color_map[r], mg = g_color_map[g], mb = g_color_map[b];
    for (int i = 0; i < count; ++i) {
        g_panel->drawPixelRGB888(static_cast<int16_t>(x), static_cast<int16_t>(rows[i]), mr, mg, mb);
    }
}

void show_color(const char *name, uint8_t r, uint8_t g, uint8_t b) {
    ESP_LOGI(TAG, "fill %s", name);
    {
        DisplayLock lock;
        if (g_panel) g_panel->fillScreenRGB888(g_color_map[r], g_color_map[g], g_color_map[b]);
    }
    vTaskDelay(kColorHoldTicks);
}

// Caller holds g_display_mutex.
void draw_text_centered(const char *text) {
    if (!g_panel) return;
    g_panel->clearScreen();
    const int x = (g_canvas_width - font5x7::text_width(text)) / 2;
    const int y = (kPanelHeight - font5x7::kGlyphHeight) / 2;
    const int unsupported = font5x7::draw_text(text, x, y, [](int px, int py) { put_pixel(px, py, 255, 255, 255); });
    if (unsupported > 0) {
        ESP_LOGW(TAG, "text \"%s\": %d character(s) not in font, left blank", text, unsupported);
    }
}

// Shows text until something else is drawn; it is redrawn after identify.
void show_text_centered(const char *text) {
    DisplayLock lock;
    g_resting_text = text;
    draw_text_centered(text);
    ESP_LOGI(TAG, "showing text \"%s\"", text);
}

// Caller holds g_display_mutex. v3 frames are panel-major, v1/v2 one row-major 64*chain x 32 image.
void draw_gif_frame(const pxg::View &gif, uint16_t index) {
    const uint8_t *p = gif.frames + static_cast<size_t>(index) * gif.frame_bytes;
    if (gif.panel_major) {
        for (int i = 0; i < gif.chain; ++i) {
            const int ox = pxg::kPanelW * i;
            for (int y = 0; y < gif.heights[i]; ++y) {
                for (int x = 0; x < pxg::kPanelW; ++x, p += 3) put_pixel(ox + x, y, p[0], p[1], p[2]);
            }
        }
        return;
    }
    const int width = pxg::kPanelW * gif.chain;
    for (int y = 0; y < pxg::kPanelH; ++y) {
        for (int x = 0; x < width; ++x, p += 3) {
            put_pixel(pxg::panel_x(x, gif.chain, gif.swap), y, p[0], p[1], p[2]);
        }
    }
}

[[noreturn]] void gif_task(void *) {
    ESP_LOGI(TAG, "GIF: playing %u frame(s)", static_cast<unsigned>(g_gif.frame_count));
    for (;;) {
        for (uint16_t i = 0; i < g_gif.frame_count; ++i) {
            {
                DisplayLock lock;
                if (g_panel) draw_gif_frame(g_gif, i);
            }
            const TickType_t ticks = pdMS_TO_TICKS(pxg::duration_ms(g_gif, i));
            vTaskDelay(ticks > 0 ? ticks : 1);
        }
    }
}

// Command replies share stdout with ESP_LOG; one printf call is written as a whole line.
void reply_ok_identify(int n) {
    std::printf("PXB OK IDENTIFY %d\n", n);
    std::fflush(stdout);
}

void reply_error(const char *reason) {
    std::printf("PXB ERR %s\n", reason);
    std::fflush(stdout);
}

// Caller holds g_display_mutex. Back to the normal panel and whatever static text was showing;
// the GIF task redraws its next frame on its own.
void restore_display() {
    if (!create_panel(g_chain, g_heights, g_brightness, 0, g_boot_depth)) {
        ESP_LOGE(TAG, "identify: could not restore the %u-panel display", static_cast<unsigned>(g_chain));
        return;
    }
    if (g_resting_text != nullptr) draw_text_centered(g_resting_text);
}

void run_identify(int n, const uint8_t *heights) {
    DisplayLock lock;
    ESP_LOGI(TAG, "identify: showing %d panel(s) for 5 s", n);
    // No reserve check (audio is running and owns its memory), but never above the boot depth so the
    // 5 s identify screen does not take memory the MP3 player may need while it shows.
    if (!create_panel(static_cast<uint8_t>(n), heights, g_brightness, 0, g_boot_depth)) {
        reply_error("panel init failed");
        restore_display();
        return;
    }
    identify::draw(n, heights, put_pixel);
    reply_ok_identify(n);
    vTaskDelay(kIdentifyHoldTicks);
    restore_display();
    ESP_LOGI(TAG, "identify: done, display restored to chain=%u", static_cast<unsigned>(g_chain));
}

void handle_line(const char *line) {
    const cmd::Result r = cmd::parse(line);
    switch (r.kind) {
        case cmd::Kind::None:
            break;
        case cmd::Kind::Error:
            ESP_LOGW(TAG, "command rejected: %s", r.reason);
            reply_error(r.reason);
            break;
        case cmd::Kind::Identify:
            run_identify(r.n, r.heights);
            break;
    }
}

// Reads "\n"-terminated lines from USB Serial/JTAG. Lines longer than cmd::kMaxLineLength are
// discarded; if they look like a PXB command the sender gets an error reply.
[[noreturn]] void cmd_task(void *) {
    char line[cmd::kMaxLineLength + 1];
    size_t len = 0;
    bool overflow = false;
    uint8_t buf[64];
    for (;;) {
        const int got = usb_serial_jtag_read_bytes(buf, sizeof(buf), kSerialReadTicks);
        for (int i = 0; i < got; ++i) {
            const char c = static_cast<char>(buf[i]);
            if (c == '\n') {
                line[len] = '\0';
                if (!overflow) {
                    handle_line(line);
                } else if (cmd::parse(line).kind != cmd::Kind::None) {
                    ESP_LOGW(TAG, "command rejected: line longer than %u characters",
                             static_cast<unsigned>(cmd::kMaxLineLength));
                    reply_error("line too long");
                }
                len = 0;
                overflow = false;
            } else if (len < cmd::kMaxLineLength) {
                line[len++] = c;
            } else {
                overflow = true;
            }
        }
    }
}

// Installs the USB Serial/JTAG driver (needed to read the console), keeps ESP_LOG/stdout on it
// and starts the command task. Problems are logged; the display keeps working without commands.
void start_cmd_task() {
    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t cfg = {};
        cfg.tx_buffer_size = kUsbTxBufferSize;
        cfg.rx_buffer_size = kUsbRxBufferSize;
        const esp_err_t err = usb_serial_jtag_driver_install(&cfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "USB Serial/JTAG driver install failed (%s), commands disabled", esp_err_to_name(err));
            return;
        }
    }
    usb_serial_jtag_vfs_use_driver();
    if (xTaskCreatePinnedToCore(cmd_task, "cmd", kCmdTaskStack, nullptr, kCmdTaskPriority, nullptr, kDisplayCore) !=
        pdPASS) {
        ESP_LOGE(TAG, "could not start command task, commands disabled");
        return;
    }
    ESP_LOGI(TAG, "USB commands ready (PXB IDENTIFY <1..%d> [heights])", kMaxPanels);
}

// Rising C-major arpeggio. Audio problems are logged but never stop the display.
// Returns true if audio is usable.
bool play_startup_jingle() {
    struct Note {
        float freq_hz;
        uint32_t ms;
    };
    static constexpr Note kJingle[] = {{523.25f, 120}, {659.25f, 120}, {783.99f, 120}, {1046.50f, 300}};
    if (!audio::init()) {
        ESP_LOGW(TAG, "audio unavailable, skipping startup jingle");
        return false;
    }
    ESP_LOGI(TAG, "playing startup jingle");
    for (const Note &n : kJingle) {
        if (!audio::play_tone(n.freq_hz, n.ms)) {
            ESP_LOGW(TAG, "startup jingle aborted");
            break;
        }
    }
    return true;
}

}  // namespace

extern "C" void app_main(void) {
    g_display_mutex = xSemaphoreCreateMutex();
    if (g_display_mutex == nullptr) {
        ESP_LOGE(TAG, "out of memory creating the display mutex");
        return;
    }
    bool have_gif = load_gif(&g_gif);
    g_chain = have_gif ? g_gif.chain : kPanelChain;
    g_brightness = have_gif ? g_gif.brightness : kPanelBrightness;
    bool all_default_height = true;
    if (have_gif) {
        for (int i = 0; i < g_gif.chain; ++i) {
            g_heights[i] = g_gif.heights[i];
            all_default_height = all_default_height && g_heights[i] == kPanelHeight;
        }
    }
    bool panel_ok;
    {
        DisplayLock lock;
        panel_ok = create_panel(g_chain, g_heights, g_brightness, kBootDmaReserve, kColorDepths[0]);
        if (!panel_ok && (g_chain != kPanelChain || g_brightness != kPanelBrightness || !all_default_height)) {
            ESP_LOGW(TAG, "retrying HUB75 init with the default chain=%u (64x%u) brightness=%u",
                     static_cast<unsigned>(kPanelChain), static_cast<unsigned>(kPanelHeight),
                     static_cast<unsigned>(kPanelBrightness));
            g_chain = kPanelChain;
            g_brightness = kPanelBrightness;
            for (uint8_t &h : g_heights) h = kPanelHeight;
            panel_ok = create_panel(g_chain, g_heights, g_brightness, kBootDmaReserve, kColorDepths[0]);
            if (panel_ok && have_gif && (g_gif.chain != g_chain || !all_default_height)) {
                ESP_LOGE(TAG, "GIF is laid out for %u panel(s) of other sizes, not playing it on the fallback display",
                         static_cast<unsigned>(g_gif.chain));
                have_gif = false;
            }
        }
    }
    if (panel_ok) g_boot_depth = g_cur_depth;
    start_cmd_task();  // even without a display, so PixelBoard Studio can still reach the board
    if (!panel_ok) {
        ESP_LOGE(TAG, "no display: HUB75 init failed, only USB commands are available");
        return;
    }
    show_color("red", 255, 0, 0);
    show_color("green", 0, 255, 0);
    show_color("blue", 0, 0, 255);
    show_text_centered(kHelloText);
    if (play_startup_jingle() && !mp3_player::start()) {
        ESP_LOGW(TAG, "MP3 player unavailable, continuing without music");
    }
    vTaskDelay(kColorHoldTicks);
    if (have_gif) {
        {
            DisplayLock lock;
            g_resting_text = nullptr;
        }
        if (xTaskCreatePinnedToCore(gif_task, "gif", kGifTaskStack, nullptr, kGifTaskPriority, nullptr,
                                    kDisplayCore) == pdPASS) {
            return;
        }
        ESP_LOGE(TAG, "could not start the GIF task");
    } else {
        ESP_LOGW(TAG, "no valid animation in the gif partition; flash one with PixelBoard Studio");
    }
    show_text_centered(kNoGifText);
}
