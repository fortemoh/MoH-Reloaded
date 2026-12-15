// SPDX-License-Identifier: GPL-2.0-or-later
// Exercise client drawing code offline with a counted renderer and static glyph metrics.
#include "../cl_uiextras.cpp"
#include "../cl_crosshair.c"
#include "../cl_invrender.cpp"
#include "../../qcommon/crosshair_layout.h"

uiimport_t uii;
uidef_t uid;
clientStatic_t cls;
clientActive_t cl;
refexport_t re;
static fontheader_t font;
static fontheader_sgl_t glyphs;
static int boxes, labels, measures, stamp;

void Com_Error(int, const char *, ...) { abort(); }
void Com_Printf(const char *, ...) { abort(); }
void Com_DPrintf(const char *, ...) { abort(); }
void RL_SetColor(rlColor_t) {}
int UI_BakeStamp() { return stamp; }
int UI_FontStamp() { return stamp; }
rlFace_t RL_Face(const rlView_t&, float size, bool, bool) { return {&font, 1, (int)size}; }
int RL_P(const rlView_t& v, float d) { return (int)floorf(v.s * d + 0.5f); }
float RL_WidthPx(const rlFace_t&, const char *text, float) { ++measures; return strlen(text) * 5; }
qboolean CL_Lagometer_Missing(const lgStats_t *, int) { return qfalse; }
const lgColumn_t *CL_Lagometer_Column(int) {
    static lgColumn_t c = {};
    c.flags = LG_F_UPDATE | LG_F_FAIL;
    return &c;
}
clientGameExport_t *cge;
static int animationLookups, draws;
void Cvar_Set(const char *, const char *) { abort(); }
int TIKI_Anim_NumForName(dtiki_t *, const char *) { return ++animationLookups; }
float TIKI_Anim_Time(dtiki_t *, int) { return 10; }

static void testMenuModel() {
    static dtiki_t model = {};
    vec3_t zero = {};
    re.ClearScene = [] {};
    re.R_Model_GetHandle = [](qhandle_t) { return &model; };
    re.AddRefEntityToScene = [](const refEntity_t *entity, int) {
        for (auto value : entity->shaderRGBA) assert(value == 255);
        assert(entity->frameInfo[0].index == 1 + draws / 2);
        assert((entity->frameInfo[0].time > 0) == (draws % 2 != 0));
        ++draws;
    };
    re.RenderScene = [](const refdef_t *) {};
    for (int generation = 0; generation < 2; ++generation) {
        ++cl_menuModelGeneration;
        for (int frame = 0; frame < 2; ++frame) {
            cls.realtime += 100;
            CL_Draw3DModel(0, 0, 320, 480, 5, zero, zero, zero, zero, "idle", true, true);
        }
    }
    assert(draws == 4 && animationLookups == 2);
    puts("Menu model RGBA and animation reset on handle reuse passed");
}

static void testCrosshair() {
    byte bytes[XC_BYTES], decoded[XC_BYTES];
    char code[2 + XC_CHARS + 1];
    assert(!CL_XcDecode("CSGOExepJFMnidiS54srNjhUhOmPLpcDASekCNWTTcExSZ", bytes));
    assert(bytes[5] == 0xff && bytes[6] == 4 && bytes[7] == 0xe2);
    CL_XcEncode(bytes, code);
    assert(!CL_XcDecode(code, decoded) && !memcmp(bytes, decoded, sizeof(bytes)));
    assert(CL_XcDecode("CSGO-old", decoded) == &xcOldCode);
    for (int thickness : {1, 2, 3, 4}) for (int mode : {0, 1, 2}) for (int gap : {0, 1, 5})
        for (bool dot : {false, true}) for (bool t : {false, true}) {
            crosshairLayout_t layout;
            CrosshairLayout(layout, 16, 16, 1080, 8, thickness, gap, t, dot, mode);
            int coverage[32][32] = {};
            auto paint = [&](const float (*boxes)[4], int count) {
                for (int i = 0; i < count; ++i) {
                    const float *b = boxes[i];
                    for (int y = b[1]; y < b[1] + b[3]; ++y)
                        for (int x = b[0]; x < b[0] + b[2]; ++x) assert(++coverage[y][x] == 1);
                }
            };
            paint(layout.boxes, layout.count);
            if (!gap || dot) assert(coverage[15][15] == 1);
            assert((layout.outlineCount > 0) == (mode != 0));
            paint(layout.outline, layout.outlineCount);
        }
    puts("Crosshair code round trip and 144 single-coverage layouts passed");
}

int main() {
    testMenuModel();
    testCrosshair();
    font.sgl[0] = &glyphs;
    uid.vidWidth = 1920;
    uid.vidHeight = 1080;
    re.DrawBoxes = [](const float (*)[4], int count, const float *color) {
        if (color[2] == 1 && color[0] == lg_colors[LG_PRED].r) boxes = count;
    };
    uii.Rend_DrawString = [](fontheader_t *, const char *s, float, float, int, const float *) {
        if (!strcmp(s, "Prediction off (12 u+)")) ++labels;
    };
    const rlView_t view = {1, 1920, 1080};
    for (int scale : {350, 500}) {
        lgStats_t stats = {};
        stats.scaleMs = stats.serial = scale;
        stats.predActive = 1;
        stats.edge = 200;
        cl.serverTime = (stats.edge - 1) * LG_SLOT_MS + 25;
        boxes = labels = measures = 0;
        LG_Graph(view, &stats, 1080);
        assert(measures == (scale == 350 ? 17 : 18));
        assert(labels == 1 && boxes == (LG_COLUMNS + 1) * 4 + 1);
    }
    measures = 0;
    char transient[] = "  Alpha \r\n\t \n  Beta\t";
    const auto& first = EX_PrintLayout(view, transient);
    transient[2] = 'Z';
    assert(first.lines.size() == 2 && first.lines[0].text == "Alpha" && first.lines[1].text == "Beta");
    assert(first.widest == 25 && first.lines[1].pixels == 20);
    for (int i = 0; i < 100; ++i) EX_PrintLayout(view, "  Alpha \r\n\t \n  Beta\t");
    assert(measures == 2);
    assert(EX_PrintLayout(view, transient).lines[0].text == "Zlpha" && measures == 4);
    ++stamp;
    EX_PrintLayout(view, transient);
    assert(measures == 6);
    puts("Print lifetime, trimming, reuse and font invalidation passed");
    puts("Dense lag graph, partial edge and prediction legend passed at 350 and 500 ms");
}
