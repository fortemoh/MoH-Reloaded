// Capture the actual tile stream without a renderer or GPU.
#include <assert.h>
#include <stdio.h>
typedef int qhandle_t;
typedef enum { R2D_TILE_PIC, R2D_TILE_PIC_OFFSET } r2dOp_t;
typedef struct { int width, height, uploadWidth, uploadHeight; } image_t;
typedef struct { struct { image_t *image[1]; } bundle[1]; } stage_t;
typedef struct { stage_t *unfoggedStages[1]; } shader_t;
typedef struct { float f[4]; int i[3]; r2dOp_t op; } r2dCommand_t;
static image_t image = {67, 41, 64, 32};
static stage_t stage;
static shader_t shader;
static struct { shader_t *defaultShader; } tr = {&shader};
static struct { int recording; } r2dl;
static r2dCommand_t record;
static r2dCommand_t *R_2DRecord(r2dOp_t op, int extra) { record.op = op; return &record; }
static shader_t *R_GetShaderByHandle(int handle) { assert(handle == 1); return &shader; }
#define R_IssuePendingRenderCommands()
#define RB_Color4f(...)
#define RB_StreamBegin(s) assert(s == tr.defaultShader)
#define RB_StreamEnd() assert(n == 4)
static int n;
static float u[4], v[4], x[4], y[4];
static void RB_Texcoord2f(float a, float b) { u[n] = a; v[n] = b; }
static void RB_Vertex2f(float a, float b) { x[n] = a; y[n++] = b; }
#include "tiles.inc"

int main(void)
{
    stage.bundle[0].image[0] = &image;
    shader.unfoggedStages[0] = &stage;
    for (int scale = 0; scale <= 4; ++scale) {
        for (int mode = 0; mode < 3; ++mode) {
            const int dx = mode == 2 ? -23 : 0, dy = mode == 2 ? 45 : 0;
            n = 0;
            for (r2dl.recording = 1; r2dl.recording >= 0; --r2dl.recording) {
                if (mode) Draw_TilePicOffset(-17.5f, 4, scale * 96, scale * 48, 1, dx, dy);
                else Draw_TilePic(-17.5f, 4, scale * 96, scale * 48, 0);
                assert(record.op == (mode ? R2D_TILE_PIC_OFFSET : R2D_TILE_PIC));
                assert(record.i[1] == dx && record.i[2] == dy);
            }
            for (int i = 0; i < 4; ++i) {
                float a = -17.5f + (i & 1) * (scale ? scale * 96 : 67);
                float b = 4 + (i >> 1) * (scale ? scale * 48 : 41);
                assert(x[i] == a + dx && y[i] == b + dy);
                assert(u[i] == a / 64 && v[i] == b / 32);
            }
        }
    }
    puts("Tiles: commands, offsets, negative origin, scaled and native dimensions passed");
}
