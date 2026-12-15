// Competitive HUD scope lines in output pixels. See tests/test_scope.cpp.
#pragma once

// cg_scope_width is in pixels at 1080 lines. It scales with the output height
// and rounds to whole pixels, as the crosshair's sizes do. Never under one.
inline int Scope_LineWidth(float width, int outputHeight)
{
    const int px = (int)((width < 4096.0f ? width : 4096.0f) * outputHeight / 1080.0f + 0.5f);

    return px > 1 ? px : 1;
}

// Whole opaque pixels, placed as CS2 places a scope line of that many pixels
// (native frames at 1080p and 2160p): from the center pixel less half the
// width, rounded down. One pixel is the first row and column of the
// lower-right quarter. Even widths straddle the center. The horizontal line
// owns the junction, so each pixel belongs to one box and keeps the batch
// opacity during a zoom fade. The upper arm is last and keeps a row.
template<class Boxes>
void Scope_Lines(Boxes& boxes, int cx, int cy, int qw, int qh, int width)
{
    const int room = 2 * (qw < qh ? qw : qh) - 1;
    const int t    = width < room ? width : room > 1 ? room : 1;
    const int x    = cx - t / 2, y = cy - t / 2;

    boxes.add(cx - qw, y, 2 * qw, t);
    boxes.add(x, y + t, t, cy + qh - y - t);
    boxes.add(x, cy - qh, t, y - cy + qh);
}
