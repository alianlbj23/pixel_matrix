// Host-side unit tests for main/identify (panel identification screen). Run from the repo root:
//   g++ -std=c++17 -Wall -Wextra -Werror -I main test/host/test_identify.cpp main/identify.cpp main/font5x7.cpp -o /tmp/t && /tmp/t
#include <cstdint>
#include <cstdio>
#include <vector>

#include "identify.h"

static int g_failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

namespace {

constexpr int kW = 64;
constexpr int kH = 32;

struct Rgb {
    uint8_t r, g, b;
    bool set;
};

struct Canvas {
    int width;
    int height;
    std::vector<Rgb> px;
    int out_of_range = 0;
    Canvas(int n, int h) : width(kW * n), height(h), px(static_cast<size_t>(kW * n * h), Rgb{0, 0, 0, false}) {}
    const Rgb &at(int x, int y) const { return px[static_cast<size_t>(y * width + x)]; }
    bool lit(int x, int y) const {
        const Rgb &c = at(x, y);
        return c.r != 0 || c.g != 0 || c.b != 0;
    }
};

// heights == nullptr: all panels 64x32 (the canvas is 32 rows); otherwise the canvas is 64 rows.
Canvas render(int n, const uint8_t *heights = nullptr) {
    Canvas c(n, heights == nullptr ? kH : 64);
    identify::draw(n, heights, [&c](int x, int y, uint8_t r, uint8_t g, uint8_t b) {
        if (x < 0 || x >= c.width || y < 0 || y >= c.height) {
            ++c.out_of_range;
            return;
        }
        c.px[static_cast<size_t>(y * c.width + x)] = Rgb{r, g, b, true};
    });
    return c;
}

bool is_border_blue(const Rgb &c) { return c.r == 0 && c.g == 80 && c.b == 255; }

}  // namespace

static void test_border() {
    const Canvas c = render(2);
    CHECK(c.out_of_range == 0);
    CHECK(is_border_blue(c.at(0, 0)));
    CHECK(is_border_blue(c.at(63, 0)));
    CHECK(is_border_blue(c.at(0, 31)));
    CHECK(is_border_blue(c.at(63, 31)));
    CHECK(is_border_blue(c.at(64, 0)));   // panel 2 border starts at x=64
    CHECK(is_border_blue(c.at(64, 15)));
    CHECK(is_border_blue(c.at(127, 15)));
    CHECK(is_border_blue(c.at(100, 31)));
    CHECK(!c.lit(1, 1));   // just inside the border is background
    CHECK(!c.lit(65, 1));
}

static void test_whole_canvas_painted() {
    const Canvas c = render(2);
    int unset = 0;
    for (const Rgb &p : c.px) unset += p.set ? 0 : 1;
    CHECK(unset == 0);  // background is painted too, so no stale frame shows through
}

static int lit_in(const Canvas &c, int x0, int x1, int y0, int y1) {
    int count = 0;
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) count += c.lit(x, y) ? 1 : 0;
    return count;
}

static void test_numbers() {
    const Canvas c = render(2);
    // 3x digit at local (6,5): 15x21 px -> lx 6..20, ly 5..25.
    for (int i = 0; i < 2; ++i) {
        const int ox = kW * i;
        CHECK(lit_in(c, ox + 6, ox + 20, 5, 25) > 20);
        CHECK(lit_in(c, ox + 2, ox + 5, 2, 29) == 0);    // nothing left of the digit
        CHECK(lit_in(c, ox + 21, ox + 39, 2, 29) == 0);  // gap between digit and arrow
    }
    // "1" and "2" differ: the panel numbers are not the same picture.
    int diff = 0;
    for (int y = 5; y <= 25; ++y)
        for (int x = 6; x <= 20; ++x) diff += (c.lit(x, y) != c.lit(x + kW, y)) ? 1 : 0;
    CHECK(diff > 10);
}

static void test_arrow_points_up() {
    // The '^' glyph at 3x, drawn at panel-local (41, 5): a 3 px tip, a 9 px and a 15 px head row,
    // then a 3 px shaft. Pinning every row's width and position tells an up arrow from a down one.
    struct Row {
        int y0, y1;  // panel-local ly range (inclusive)
        int x0, x1;  // lit panel-local lx range (inclusive), everything else in 40..56 is dark
    };
    static const Row kRows[] = {
        {5, 7, 47, 49},    // tip at the smallest ly
        {8, 10, 44, 52},
        {11, 13, 41, 55},  // widest row of the head
        {14, 25, 47, 49},  // shaft
    };
    const Canvas c = render(2);
    for (int i = 0; i < 2; ++i) {
        const int ox = kW * i;
        for (int ly = 1; ly <= 30; ++ly) {
            int x0 = -1, x1 = -1;  // expected lit range on this row, none if outside the arrow
            for (const Row &r : kRows) {
                if (ly >= r.y0 && ly <= r.y1) {
                    x0 = r.x0;
                    x1 = r.x1;
                }
            }
            for (int lx = 40; lx <= 56; ++lx) {
                const bool want = x0 >= 0 && lx >= x0 && lx <= x1;
                if (c.lit(ox + lx, ly) != want) {
                    std::printf("FAIL arrow panel %d (lx %d, ly %d): lit=%d want=%d\n", i, lx, ly,
                                c.lit(ox + lx, ly) ? 1 : 0, want ? 1 : 0);
                    ++g_failures;
                }
            }
        }
    }
}

static void test_eight_panels() {
    const Canvas c = render(8);
    CHECK(c.out_of_range == 0);
    for (int i = 0; i < 8; ++i) {
        CHECK(is_border_blue(c.at(kW * i, 0)));
        CHECK(is_border_blue(c.at(kW * i + 63, 31)));
        CHECK(lit_in(c, kW * i + 6, kW * i + 20, 5, 25) > 10);
    }
}

static void test_invalid_n_draws_nothing() {
    int calls = 0;
    identify::draw(0, nullptr, [&calls](int, int, uint8_t, uint8_t, uint8_t) { ++calls; });
    identify::draw(9, nullptr, [&calls](int, int, uint8_t, uint8_t, uint8_t) { ++calls; });
    const uint8_t bad[2] = {32, 48};
    identify::draw(2, bad, [&calls](int, int, uint8_t, uint8_t, uint8_t) { ++calls; });
    CHECK(calls == 0);
}

static void test_64x64_panel_border_and_height() {
    const uint8_t heights[2] = {32, 64};
    const Canvas c = render(2, heights);
    CHECK(c.out_of_range == 0);
    CHECK(is_border_blue(c.at(0, 31)));    // 64x32 panel: bottom border at ly 31
    CHECK(is_border_blue(c.at(64, 63)));   // 64x64 panel: bottom border at ly 63
    CHECK(is_border_blue(c.at(127, 63)));
    CHECK(is_border_blue(c.at(64, 40)));   // left edge runs the full 64 rows
    CHECK(!c.lit(65, 62));
    CHECK(!is_border_blue(c.at(64 + 10, 31)));  // no border across the middle of the tall panel
    int below = 0;  // the 64x32 panel paints nothing below its own 32 rows
    for (int y = 32; y < 64; ++y)
        for (int x = 0; x < 64; ++x) below += c.at(x, y).set ? 1 : 0;
    CHECK(below == 0);
    int unset = 0;  // the tall panel is painted completely (background too)
    for (int y = 0; y < 64; ++y)
        for (int x = 64; x < 128; ++x) unset += c.at(x, y).set ? 0 : 1;
    CHECK(unset == 0);
    CHECK(lit_in(c, 64 + 6, 64 + 20, 5, 25) > 20);  // number in the same place on both sizes
}

static void test_all_32_heights_same_as_default() {
    const uint8_t heights[2] = {32, 32};
    Canvas a = render(2);
    Canvas b(2, kH);
    identify::draw(2, heights, [&b](int x, int y, uint8_t r, uint8_t g, uint8_t bl) {
        if (x >= 0 && x < b.width && y >= 0 && y < b.height) b.px[static_cast<size_t>(y * b.width + x)] = Rgb{r, g, bl, true};
    });
    int diff = 0;
    for (size_t i = 0; i < a.px.size(); ++i) {
        diff += (a.px[i].r != b.px[i].r || a.px[i].g != b.px[i].g || a.px[i].b != b.px[i].b) ? 1 : 0;
    }
    CHECK(diff == 0);
}

int main() {
    test_border();
    test_whole_canvas_painted();
    test_numbers();
    test_arrow_points_up();
    test_eight_panels();
    test_invalid_n_draws_nothing();
    test_64x64_panel_border_and_height();
    test_all_32_heights_same_as_default();
    if (g_failures != 0) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all identify tests passed\n");
    return 0;
}
