// Real shape rasterizer and cache with an in-memory renderer.
#include "../code/uilib/uibake.cpp"
#include <cassert>
#include <map>

uiimport_t uii;
uidef_t uid;
void Com_Error(int, const char *, ...) { abort(); }
void Com_Printf(const char *, ...) { abort(); }
void Com_DPrintf(const char *, ...) { abort(); }

static int sequence = 1;
static int uploads;
static std::map<std::string, std::vector<byte>> images;

static qhandle_t upload(const char *name, byte *rgba, int width, int height)
{
    ++uploads;
    images[name].assign(rgba, rgba + width * height * 4);
    return 1 + atoi(name + strlen("ui_bake/"));
}

int main()
{
    uii.GetRefSequence = [] { return sequence; };
    uii.Rend_RegisterImage2D = upload;
    const char *layers[] = {"circle 1 1 1 1", "shadow"};
    std::map<std::string, std::vector<byte>> first;

    for (int sweep = 0; sweep < 2; ++sweep) {
        for (int i = 5; i <= 40; ++i) {
            const float scale = i / 20.0f;
            const int stamp = UI_BakeStamp();
            assert(UI_SetDesignScale(scale));
            assert(UI_BakeStamp() != stamp);
            const int before = uploads;
            for (int draw = 0; draw < 2; ++draw) {
                assert(!UI_SetDesignScale(scale));
                for (int j = 0; j < 32; ++j) {
                    const int w = i + j;
                    const auto a = UI_BakeShape("test", layers, 1, w, i, scale);
                    const auto b = UI_BakeShape("test", layers, 2, w, i, scale);
                    assert(a && b && a != b);
                }
                assert(uploads == before + 64); // no work on the second draw
                assert(images.size() == 64 && bake_shapes.size() == 64);
            }
            if (i == 5) {
                if (!sweep) first = images;
                else assert(first == images);
            }
        }
    }

    // A map load changes the material handle but keeps the existing pixels.
    const int before = uploads;
    uii.Rend_RegisterMaterial = [](const char *) { return 999; };
    UI_BakeForget();
    assert(UI_BakeShape("test", layers, 1, 40, 40, 2) == 999 && uploads == before);

    // A pending result cannot populate a slot in the next renderer.
    UI_BakeAhead(1);
    assert(!UI_BakeShape("pending", layers, 1, 12, 12, 2));
    assert(bake_made.size() == 1);
    bake_made.begin()->second.wait();
    UI_BakeAhead(0);
    ++sequence;
    assert(UI_BakeShape("restart", layers, 1, 12, 12, 1) == 1);
    assert(bake_made.empty() && bake_shapes.size() == 1 && images.size() == 64 && uploads == before + 1);
    printf("72 scale changes, %zu image slots, %d uploads including restart\n", images.size(), uploads);
}
