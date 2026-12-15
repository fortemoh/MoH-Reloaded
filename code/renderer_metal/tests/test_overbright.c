// SPDX-License-Identifier: GPL-2.0-or-later
#include "../tr_bsp.c"
#include "../tr_light.c"
#include <assert.h>
#include <limits.h>

trGlobals_t tr;
refimport_t ri;
glconfig_t glConfig;
static cvar_t mapBits, displayBits, gammaSetting = {.value = 1}, intensity = {.value = 1.25f};
cvar_t *r_mapOverBrightBits = &mapBits, *r_overBrightBits = &displayBits;
cvar_t *r_gamma = &gammaSetting, *r_intensity = &intensity;

void MTLimp_SetGamma(byte red[256], byte green[256], byte blue[256])
{
    for (int i = 0; i < 256; ++i) {
        int expected = Q_min(i << tr.overbrightBits, 255);
        assert(red[i] == expected && green[i] == expected && blue[i] == expected);
    }
}

static void checkSamples(float scale, int lights)
{
    vec3_t origin = {0}, step = {0};
    dli.numLights = lights;
    for (int i = 0; i < lights; ++i)
        VectorSet(dli.lights[i].color, 1, 0, -1);

    // At the light origin each light adds precisely (375, 0, -375).
    for (int i = 0; i < 256; i += 4) {
        byte src[16] = {0}, scalar[16], lanes[16];
        for (int j = 0; j < 4; ++j) {
            byte *rgb = src + 3 * j, *dst = scalar + 4 * j;
            VectorSet(rgb, i + j, 255 - i - j, (i + j) / 2);
            assert(R_DlightSample(rgb, origin, dst) == (lights != 0));
            int r = (rgb[0] + lights * 375) * scale;
            int g = rgb[1] * scale;
            int b = floorf((rgb[2] - lights * 375) * scale);
            int peak = Q_max(r, g);
            float norm = peak > 255 ? 255.0 / peak : 1;
            assert(dst[0] == (int)(r * norm) && dst[1] == (int)(g * norm));
            assert(dst[2] == (byte)(int)(b * norm) && dst[3] == 255);
            if (!lights) {
                byte rgba[4] = {rgb[0], rgb[1], rgb[2], 113};
                R_ColorShiftLightingBytesAlpha(rgba, rgba);
                peak = Q_max(peak, 255);
                assert(rgba[0] == r * 255 / peak && rgba[1] == g * 255 / peak);
                assert(rgba[2] == b * 255 / peak && rgba[3] == 113);
            }
        }
        for (int wide = 0; wide <= 1; ++wide) {
            assert(R_DlightSample4(src, wide, origin, step, lanes) == (lights != 0));
            assert(!memcmp(lanes, scalar, sizeof(lanes)));
        }
    }
}

static void checkMapping(int map, int display, int bits, int shift)
{
    mapBits.integer = map;
    displayBits.integer = display;
    R_SetColorMappings();
    assert(tr.overbrightBits == bits && tr.overbrightShift == shift);
    assert(tr.identityLightByte == (255 >> bits));
    float scale = powf(2, shift);
    assert(tr.overbrightMult == scale);
    checkSamples(scale, 0);
    checkSamples(scale, 1);
    checkSamples(scale, MAX_DLIGHTS);
}

int main(void)
{
    R_ClearRealDlights();
    glConfig.deviceSupportsGamma = glConfig.isFullscreen = qtrue;
    glConfig.colorBits = 24;
    for (int map = 0; map <= 2; ++map)
        for (int display = 0; display <= 2; ++display)
            checkMapping(map, display, display, map - display);
    checkMapping(6, 2, 2, 4);
    checkMapping(INT_MAX, INT_MIN, 0, 8);
    checkMapping(INT_MIN, INT_MAX, 2, -2);
    glConfig.colorBits = 16;
    checkMapping(0, 2, 1, -1);
    glConfig.isFullscreen = qfalse;
    checkMapping(1, 2, 0, 1);
    glConfig.isFullscreen = qtrue;
    glConfig.deviceSupportsGamma = qfalse;
    checkMapping(1, 2, 0, 1);
    puts("Overbright mapping, BSP colors and scalar/NEON dynamic lighting passed");
}
