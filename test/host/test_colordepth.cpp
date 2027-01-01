// Host-side unit tests for main/colordepth (colour-depth choice and LUT compensation). Run from the repo root:
//   g++ -std=c++17 -Wall -Wextra -Werror -I main -I managed_components/ESP32-HUB75-MatrixPanel-DMA/src
//       test/host/test_colordepth.cpp main/colordepth.cpp -o /tmp/t && /tmp/t
// Uses the HUB75 library's real 8-bit CIE table (lumConvTab_8bit), the one the firmware is built with.
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

#include "cie_luts.h"
#include "colordepth.h"

static int g_failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

// What the library shows for input v at runtime depth d: it looks v up in the 8-bit CIE table,
// then only emits the low d bits (bitplanes d-1 .. 0).
static int shown(uint8_t v, int depth) { return lumConvTab_8bit[v] & ((1 << depth) - 1); }

static void test_uncompensated_depth5_is_broken() {
    // Documents the bug the compensation fixes: a bright input can come out darker than a dim one.
    bool non_monotonic = false;
    for (int v = 1; v < 256; ++v) non_monotonic = non_monotonic || shown(static_cast<uint8_t>(v), 5) < shown(static_cast<uint8_t>(v - 1), 5);
    CHECK(non_monotonic);
}

static void test_depth8_is_identity() {
    uint8_t table[256];
    colordepth::build_compensation(lumConvTab_8bit, 8, table);
    for (int v = 0; v < 256; ++v) CHECK(table[v] == v);
}

static void test_low_depths_monotonic_and_in_range() {
    for (int depth = 5; depth <= 7; ++depth) {
        uint8_t table[256];
        colordepth::build_compensation(lumConvTab_8bit, static_cast<uint8_t>(depth), table);
        const int top = (1 << depth) - 1;
        int prev = -1;
        for (int v = 0; v < 256; ++v) {
            const int lum = lumConvTab_8bit[table[v]];
            CHECK(lum <= top);                      // no bitplane the panel does not show is needed
            CHECK(shown(table[v], depth) == lum);   // so the panel shows exactly this level
            CHECK(lum >= prev);                     // brighter input never comes out darker
            prev = lum;
        }
        CHECK(table[0] == 0);
    }
}

static void test_low_depth_tracks_brightness() {
    uint8_t table[256];
    colordepth::build_compensation(lumConvTab_8bit, 5, table);
    for (int v = 0; v < 256; ++v) {
        const int target = lumConvTab_8bit[v] >> 3;  // the 8-bit level scaled to 5 bits
        const int lum = lumConvTab_8bit[table[v]];
        CHECK(lum <= target);
        // the largest level the table can reach without going over the target
        int best = 0;
        for (int x = 0; x < 256; ++x) {
            if (lumConvTab_8bit[x] <= target && lumConvTab_8bit[x] > best) best = lumConvTab_8bit[x];
        }
        CHECK(lum == best);
    }
}

static void test_out_of_range_depth_is_identity() {
    uint8_t table[256];
    colordepth::build_compensation(lumConvTab_8bit, 9, table);
    CHECK(table[200] == 200);
    colordepth::build_compensation(lumConvTab_8bit, 1, table);
    CHECK(table[200] == 200);
}

// ---- select() ----------------------------------------------------------------------------------

struct Fake {
    Fake(std::vector<int> ok_depths, size_t left) : ok(std::move(ok_depths)), free_after(left) {}
    std::vector<int> ok;        // depths whose begin() succeeds
    size_t free_after = 0;      // internal DMA left after a successful begin()
    std::vector<int> tried;
    int undos = 0;
    colordepth::TryDepth try_fn() {
        return [this](uint8_t d, size_t *free_after_out) {
            tried.push_back(d);
            for (int o : ok) {
                if (o == d) {
                    *free_after_out = free_after;
                    return true;
                }
            }
            return false;
        };
    }
    colordepth::Undo undo_fn() {
        return [this] { ++undos; };
    }
};

static const uint8_t kDepths[] = {8, 7, 6, 5};

static void test_select_first_fit() {
    Fake f{{8, 7, 6, 5}, 200000};
    CHECK(colordepth::select(kDepths, 4, 65536, f.try_fn(), f.undo_fn()) == 8);
    CHECK(f.tried.size() == 1);
    CHECK(f.undos == 0);
}

static void test_select_after_begin_failure() {
    Fake f{{7, 6, 5}, 200000};
    CHECK(colordepth::select(kDepths, 4, 65536, f.try_fn(), f.undo_fn()) == 7);
    CHECK(f.undos == 0);  // a failed begin() cleans up itself
}

static void test_select_keeps_reserve() {
    // begin() works at 8 but leaves too little for audio / USB: undo and take the next depth.
    std::vector<size_t> left = {30000, 90000};
    std::vector<int> tried;
    int undos = 0;
    size_t call = 0;
    const uint8_t d = colordepth::select(
        kDepths, 4, 65536,
        [&](uint8_t depth, size_t *free_after) {
            tried.push_back(depth);
            *free_after = left[call < left.size() ? call : left.size() - 1];
            ++call;
            return true;
        },
        [&] { ++undos; });
    CHECK(d == 7);
    CHECK(undos == 1);
    CHECK(tried.size() == 2);
}

static void test_select_nothing_fits() {
    Fake f{{8, 7, 6, 5}, 1000};
    CHECK(colordepth::select(kDepths, 4, 65536, f.try_fn(), f.undo_fn()) == 0);
    CHECK(f.undos == 4);
    Fake g{{}, 0};
    CHECK(colordepth::select(kDepths, 4, 0, g.try_fn(), g.undo_fn()) == 0);
    CHECK(g.undos == 0);
}

static void test_select_zero_reserve_accepts_any_success() {
    Fake f{{8}, 0};
    CHECK(colordepth::select(kDepths, 4, 0, f.try_fn(), f.undo_fn()) == 8);
}

int main() {
    test_uncompensated_depth5_is_broken();
    test_depth8_is_identity();
    test_low_depths_monotonic_and_in_range();
    test_low_depth_tracks_brightness();
    test_out_of_range_depth_is_identity();
    test_select_first_fit();
    test_select_after_begin_failure();
    test_select_keeps_reserve();
    test_select_nothing_fits();
    test_select_zero_reserve_accepts_any_success();
    if (g_failures != 0) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all colordepth tests passed\n");
    return 0;
}
