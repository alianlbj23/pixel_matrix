// Host-side unit tests for main/rowmap (which driver rows a panel row is written to). Run from the repo root:
//   g++ -std=c++17 -Wall -Wextra -Werror -I main test/host/test_rowmap.cpp main/rowmap.cpp -o /tmp/t && /tmp/t
#include <cstdio>

#include "rowmap.h"

static int g_failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                              \
        }                                                              \
    } while (0)

static bool rows_are(int panel_h, int drive_h, int ly, int count, int a, int b) {
    int out[2] = {-1, -1};
    const int n = rowmap::drive_rows(panel_h, drive_h, ly, out);
    if (n != count) return false;
    if (n >= 1 && out[0] != a) return false;
    if (n == 2 && out[1] != b) return false;
    return true;
}

static void test_native_heights_map_one_to_one() {
    CHECK(rows_are(32, 32, 0, 1, 0, 0));
    CHECK(rows_are(32, 32, 31, 1, 31, 0));
    CHECK(rows_are(64, 64, 0, 1, 0, 0));
    CHECK(rows_are(64, 64, 63, 1, 63, 0));
}

static void test_64x32_on_64_row_chain_written_twice() {
    // Upper half (R1): physical row p shows at address p and p+16 -> virtual rows p, p+16.
    CHECK(rows_are(32, 64, 0, 2, 0, 16));
    CHECK(rows_are(32, 64, 15, 2, 15, 31));
    // Lower half (R2): physical row p (16..31) -> virtual rows p+16, p+32.
    CHECK(rows_are(32, 64, 16, 2, 32, 48));
    CHECK(rows_are(32, 64, 31, 2, 47, 63));
}

static void test_64x32_on_64_rows_covers_every_row_once() {
    int hits[64] = {};
    for (int ly = 0; ly < 32; ++ly) {
        int out[2] = {-1, -1};
        CHECK(rowmap::drive_rows(32, 64, ly, out) == 2);
        for (int v : out) {
            if (v >= 0 && v < 64) ++hits[v];
        }
    }
    for (int v = 0; v < 64; ++v) CHECK(hits[v] == 1);
}

static void test_invalid_inputs_map_nowhere() {
    int out[2] = {-1, -1};
    CHECK(rowmap::drive_rows(32, 32, 32, out) == 0);
    CHECK(rowmap::drive_rows(32, 32, -1, out) == 0);
    CHECK(rowmap::drive_rows(32, 64, 32, out) == 0);
    CHECK(rowmap::drive_rows(64, 64, 64, out) == 0);
    CHECK(rowmap::drive_rows(64, 32, 0, out) == 0);  // a 64-row panel cannot be driven with 32 rows
    CHECK(rowmap::drive_rows(48, 64, 0, out) == 0);
    CHECK(rowmap::drive_rows(32, 48, 0, out) == 0);
    CHECK(out[0] == -1 && out[1] == -1);  // nothing written on failure
}

int main() {
    test_native_heights_map_one_to_one();
    test_64x32_on_64_row_chain_written_twice();
    test_64x32_on_64_rows_covers_every_row_once();
    test_invalid_inputs_map_nowhere();
    if (g_failures != 0) {
        std::printf("%d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("all rowmap tests passed\n");
    return 0;
}
