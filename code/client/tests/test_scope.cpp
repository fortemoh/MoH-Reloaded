// Test the scope line width and the cached line boxes before blending: whole
// pixels at the measured CS2 position, each drawn once, the upper arm last.
#include "../cl_scope.h"
#include <cstdio>
#include <cstdlib>

static void Check(bool ok)
{
    if (!ok) {
        std::fprintf(stderr, "unexpected scope coverage\n");
        std::exit(1);
    }
}

// Like zoomBoxes_t: empty boxes are dropped. Each pixel records its box.
struct Boxes {
    int pixels[24][32];
    int count;

    void add(int x, int y, int w, int h)
    {
        if (w <= 0 || h <= 0) {
            return;
        }
        Check(x >= 0 && x + w <= 32 && y >= 0 && y + h <= 24);
        count++;
        for (int j = y; j < y + h; j++) {
            for (int i = x; i < x + w; i++) {
                Check(!pixels[j][i]);
                pixels[j][i] = count;
            }
        }
    }
};

static void Test(int qw, int qh, int width, int drawn)
{
    const int cx = 15, cy = 11, x0 = cx - drawn / 2, y0 = cy - drawn / 2;
    Boxes     boxes = {};

    Scope_Lines(boxes, cx, cy, qw, qh, width);
    for (int y = 0; y < 24; y++) {
        for (int x = 0; x < 32; x++) {
            int expected = 0;
            if (x >= cx - qw && x < cx + qw && y >= cy - qh && y < cy + qh) {
                if (y >= y0 && y < y0 + drawn) {
                    expected = 1;
                } else if (x >= x0 && x < x0 + drawn) {
                    // A T skips the last box, which must be the whole upper arm.
                    expected = y < y0 ? boxes.count : 2;
                }
            }
            Check(boxes.pixels[y][x] == expected);
        }
    }
}

int main()
{
    // cg_scope_width, output height, pixels: the default, 1, fractions, the floor.
    static const struct {
        float width;
        int   height, px;
    } widths[] = {
        {2, 720, 1},     {2, 1080, 2},    {2, 1440, 3}, {2, 2160, 4},
        {1, 1080, 1},    {1, 1440, 1},    {1, 2160, 2},
        {1.5f, 1080, 2}, {2.5f, 2160, 5}, {0, 2160, 1}, {-3, 1080, 1},
    };

    for (const auto& w : widths) {
        Check(Scope_LineWidth(w.width, w.height) == w.px);
    }
    for (int width = 1; width <= 6; width++) {
        Test(14, 10, width, width);
        Test(15, 11, width, width);
    }
    // Small masks clamp the width and keep a row of the upper arm.
    Test(1, 3, 1, 1);
    Test(3, 1, 4, 1);
    Test(2, 5, 6, 3);
    Test(1, 1, 2, 1);
}
