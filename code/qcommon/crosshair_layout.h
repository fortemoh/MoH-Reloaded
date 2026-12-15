/*
===========================================================================
Copyright (C) 2025 the OpenMoHAA team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenMoHAA source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenMoHAA source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

#pragma once

// Shared whole-pixel geometry for gameplay and the options preview.
#include "q_shared.h"

#define CROSSHAIR_PIECES 5  // four arms and the center dot
#define CROSSHAIR_BOXES  64 // the pieces and their outline strips as boxes that don't overlap

struct crosshairLayout_t {
    float  boxes[CROSSHAIR_BOXES][4];   // x, y, width, height: the pieces
    float  outline[CROSSHAIR_BOXES][4]; // the outline, drawn first in its own color
    int    count, outlineCount;
};

// a size in pixels at 1080 lines in whole pixels at this height, as CS2 rescales its sizes: rounded half away from
// zero, and at least 1 if above 0 (0 below 0 and for NaN: a negative gap draws as 0, as on CS2's static cross)
static inline int CrosshairPixels(float value, int height)
{
    if (!(value > 0.0f)) {
        return 0;
    }
    return Q_max((int)(Q_min(value, 4096.0f) * height / 1080.0f + 0.5f), 1);
}

// the spans of the boxes (x, y, width, height) across the band y0 to y1, sorted and joined where they touch: how many
static int CrosshairSpans(int (*boxes)[4], int n, int y0, int y1, int (*spans)[2])
{
    int ns = 0, m = 0, i, j, x0, x1;

    for (i = 0; i < n; i++) {
        if (boxes[i][1] <= y0 && boxes[i][1] + boxes[i][3] >= y1 && boxes[i][2] > 0) {
            for (x0 = boxes[i][0], x1 = x0 + boxes[i][2], j = ns++; j > 0 && spans[j - 1][0] > x0; j--) {
                spans[j][0] = spans[j - 1][0];
                spans[j][1] = spans[j - 1][1];
            }
            spans[j][0] = x0;
            spans[j][1] = x1;
        }
    }
    for (i = 0; i < ns; i++) {
        if (m && spans[i][0] <= spans[m - 1][1]) {
            spans[m - 1][1] = Q_max(spans[m - 1][1], spans[i][1]);
        } else {
            spans[m][0] = spans[i][0];
            spans[m][1] = spans[i][1];
            m++;
        }
    }
    return m;
}

// the span x0 to x1 across the band y0 to y1 as a box: a box of the bands above going on down when just as wide, else
// a new one if it fits in max. How many boxes there are
static int CrosshairBox(float (*out)[4], int count, int above, int max, int x0, int x1, int y0, int y1)
{
    int i;

    for (i = 0; i < above; i++) {
        if (out[i][0] == x0 && out[i][2] == x1 - x0 && out[i][1] + out[i][3] == y0) {
            out[i][3] += y1 - y0;
            return count;
        }
    }
    if (count < max) {
        VectorSet4(out[count], x0, y0, x1 - x0, y1 - y0);
        count++;
    }
    return count;
}

// the pixels of n boxes less those of nm others (x, y, width, height), as boxes that don't overlap (at most max):
// in each band between the boxes' top and bottom edges, the first boxes' spans less the others'. CS2 draws each pixel
// once where pieces (or outline strips) meet, and the outline nowhere under a piece
static int CrosshairUnion(int (*in)[4], int n, int (*minus)[4], int nm, float (*out)[4], int max)
{
    int edges[CROSSHAIR_PIECES * 10], spans[CROSSHAIR_PIECES * 4][2], cut[CROSSHAIR_PIECES][2];
    int ne = 0, count = 0, i, j, k, e, ns, nc, x0, x1;

    for (i = 0; i < n + nm; i++) {
        const int *b = i < n ? in[i] : minus[i - n];

        edges[ne++] = b[1];
        edges[ne++] = b[1] + b[3];
    }
    for (i = 1; i < ne; i++) {
        for (e = edges[i], j = i; j > 0 && edges[j - 1] > e; j--) {
            edges[j] = edges[j - 1];
        }
        edges[j] = e;
    }

    for (k = 0; k + 1 < ne; k++) {
        const int y0 = edges[k], y1 = edges[k + 1], above = count;

        if (y0 == y1) {
            continue;
        }
        ns = CrosshairSpans(in, n, y0, y1, spans);
        nc = CrosshairSpans(minus, nm, y0, y1, cut);
        for (i = 0; i < ns; i++) {
            // the span up to each cut, then on from its end
            for (x0 = spans[i][0], j = 0; j <= nc && x0 < spans[i][1]; j++) {
                x1 = j < nc ? Q_min(Q_max(cut[j][0], x0), spans[i][1]) : spans[i][1];
                if (x1 > x0) {
                    count = CrosshairBox(out, count, above, max, x0, x1, y0, y1);
                }
                if (j < nc) {
                    x0 = Q_max(x0, cut[j][1]);
                }
            }
        }
    }
    return count;
}

/*
====================
CrosshairLayout

As CS2 draws its static cross, the sizes pixels at 1080 lines scaled with the screen's height (CrosshairPixels).
Around the screen's middle pixel (width / 2, height / 2), a line t pixels thick has (t + 1) / 2 of them before it.
The gap counts from that pixel: the left arm ends gap pixels before it, the right arm starts gap pixels after it,
a pixel sooner when t is odd (the same for the top and bottom); at gap 0 the arms meet. Length 0 draws no arms, the
dot is the middle t by t, cg_crosshair_t has no top arm. The outline is always one pixel, round every piece (1) or
above and left of it only (2, CS2's half outline), and nowhere under a piece. By default CS2's default crosshair
without its outline, white: arms two pixels thick and eight long, a gap of four. Out-of-range settings are clamped
here, never rewritten: crosshair_export gives back the code they were imported from
====================
*/
static inline void CrosshairLayout(crosshairLayout_t& crosshairLayout, int x, int y, int height,
                                   float arm, float stroke, float spacing, bool t, bool dot, int outline)
{
    int pieces[CROSSHAIR_PIECES][4], strips[CROSSHAIR_PIECES * 4][4];
    const int length = CrosshairPixels(arm, height);
    const int thickness = CrosshairPixels(stroke, height);
    const int gap = CrosshairPixels(spacing, height);
    const int before = (thickness + 1) / 2, odd = thickness & 1;
    int n, ns, mode, i;

    n = 0;
    if (thickness && length) {
        VectorSet4(pieces[n], x - gap - length, y - before, length, thickness);
        n++;
        VectorSet4(pieces[n], x + gap - odd, y - before, length, thickness);
        n++;
        VectorSet4(pieces[n], x - before, y + gap - odd, thickness, length);
        n++;
        if (!t) {
            VectorSet4(pieces[n], x - before, y - gap - length, thickness, length);
            n++;
        }
    }
    if (thickness && dot) {
        VectorSet4(pieces[n], x - before, y - before, thickness, thickness);
        n++;
    }

    mode = Q_min(Q_max(outline, 0), 2);
    for (ns = 0, i = 0; mode && i < n; i++) {
        const int *p = pieces[i];

        // above (over the corners) and left; full: below and right too
        VectorSet4(strips[ns], p[0] - 1, p[1] - 1, p[2] + (mode == 1 ? 2 : 1), 1);
        ns++;
        VectorSet4(strips[ns], p[0] - 1, p[1], 1, p[3]);
        ns++;
        if (mode == 1) {
            VectorSet4(strips[ns], p[0] - 1, p[1] + p[3], p[2] + 2, 1);
            ns++;
            VectorSet4(strips[ns], p[0] + p[2], p[1], 1, p[3]);
            ns++;
        }
    }

    crosshairLayout.count        = CrosshairUnion(pieces, n, NULL, 0, crosshairLayout.boxes, CROSSHAIR_BOXES);
    crosshairLayout.outlineCount = CrosshairUnion(strips, ns, pieces, n, crosshairLayout.outline, CROSSHAIR_BOXES);
}
