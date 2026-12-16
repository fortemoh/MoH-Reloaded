// SPDX-License-Identifier: GPL-2.0-or-later
// port/consoletest.sh builds the real console with unit-width glyphs and records its draw calls.
#include "../../corepp/str.h"
#include "../../uilib/ulist.h"
#include <string>
#include <vector>
#include <algorithm>
#include <utility>
using qboolean = bool;
enum { K_CTRL = 256, K_TAB, K_ENTER, K_KP_ENTER, K_BACKSPACE, K_UPARROW, K_DOWNARROW, K_LEFTARROW,
       K_RIGHTARROW, K_DEL, K_PGDN, K_PGUP, K_HOME, K_END, K_MWHEELDOWN, K_MWHEELUP, MAX_STRING_CHARS = 1024 };
#define CLASS_PROTOTYPE(x)
#define Q_strncpyz(dst, src, n) snprintf(dst, n, "%s", src)
struct Event { const char *GetString(int) { return ""; } };
struct UColor {};
struct Size { int width = 0, height = 0; };
struct UIVertScroll {
    int top = 0, rows = 0, page = 1;
    void InitFrameAlignRight(void *, int, int) {}
    Size getSize() { return {}; }
    int getPageHeight() { return page; }
    int getTopItem() { return top; }
    int getNumItems() { return rows; }
    void setPageHeight(int n) { page = n; }
    void setNumItems(int n) { rows = n; }
    void setTopItem(int n) { top = std::max(0, n); }
    void AttemptScrollTo(int n) { setTopItem(n); }
    void setSolidBorderColor(UColor) {}
    void setBackgroundColor(UColor, bool) {}
    void setBackgroundAlpha(float) {}
    void setForegroundColor(UColor) {}
};
using Rows = std::vector<std::pair<int, std::string>>;
struct Font {
    Rows printed;
    int getCharWidth(char) { return 1; }
    int getHeight(float *) { return 1; }
    int getWidth(const char *s, int n) { return n < 0 ? strlen(s) : n; }
    void setColor(UColor) {}
    void setAlpha(float) {}
    void Print(int, int y, const char *s, int n, float *) { printed.emplace_back(y, std::string(s).substr(0, n)); }
};
struct UIWidget {
    virtual void FrameInitialized() {}
    virtual void Draw() {}
    virtual void CharEvent(int) {}
    virtual bool TakesText(void) { return false; }
    virtual bool KeyEvent(int, unsigned) { return false; }
    struct { Size size; } m_frame;
    Font font, *m_font = &font;
    UColor m_foreground_color, m_background_color;
    float m_alpha = 1, scale[2] = {1, 1};
    float *getHighResScale() { return scale; }
    bool IsActive() { return false; }
    void AllowActivate(bool) {}
    void DrawBox(int, UColor, float) {}
    void Connect(void *, int, int) {}
};
int W_SizeChanged;
int UIRect2D(float, float, float, float) { return 0; }
struct { int time; } uid;
struct {
    const char *Sys_GetClipboard() { return "x\ny\t!"; }
    bool ctrl = false;
    bool Sys_IsKeyDown(int) { return ctrl; }
    void Cmd_CompleteLine(char *line, size_t n) { assert(!strcmp(line, "ec")); snprintf(line, n, "echo "); }
} uii;
#include "console.inc"

struct Console : UIConsole {
    ~Console() { delete m_scroll; }
    void resize(int width) { m_frame.size = {width, 6}; Event e; OnSizeChanged(&e); }
    // Compare the incremental range and draw position with a complete walk, including zero-row entries.
    void check() {
        Rows all;
        for (int i = 0; i < m_numitems; ++i) {
            const item& e = m_items[(m_firstitem + i) % m_maxitems];
            for (int j = 0; j < e.lines; ++j)
                all.emplace_back(all.size(), std::string(e.string.c_str() + e.begins[j]).substr(0, e.breaks[j]));
        }
        assert(m_scroll->rows == (int)all.size());
        const int last = std::max(0, (int)all.size() - m_scroll->page);
        for (int top : {0, last / 2, last}) {
            m_scroll->setTopItem(top);
            font.printed.clear();
            Draw();
            Rows expected;
            for (auto r : all)
                if (r.first >= top - 1 && r.first < top + m_scroll->page)
                    expected.emplace_back(r.first - top, r.second);
            expected.emplace_back(5, ">");
            expected.emplace_back(5, "");
            assert(font.printed == expected);
        }
    }
    void run() {
        resize(12);
        check();
        CharEvent('e'); CharEvent('c'); KeyEvent(K_TAB, 0); KeyEvent(K_BACKSPACE, 0);
        assert(!strcmp(getCurrentLine(), "echo") && getCaret() == 4);
        KeyEvent(K_LEFTARROW, 0); uii.ctrl = true; KeyEvent('v', 0); uii.ctrl = false;
        assert(!strcmp(getCurrentLine(), "echx y !o") && getCaret() == 8);
        KeyEvent(K_ENTER, 0); KeyEvent(K_UPARROW, 0);
        assert(!strcmp(getCurrentLine(), "echx y !o"));
        KeyEvent(K_DOWNARROW, 0);
        assert(!getCaret() && !getCurrentLine().length());
        for (int n : {1, 2, 17, 300, 4000}) {
            setMaxItems(n);
            for (int i = 0; i < n + 30; ++i) {
                AddText("abc", nullptr);
                AddText(i % 3 ? " def ghi jkl mn\n" : "\n\npartial", nullptr);
                if (i < 20 || i == n) check();
            }
            check(); resize(5); check(); resize(17); check();
            Clear(); resize(8); check();
        }
        AddText("a\nb\nc\nd\ne\nf\ng\nh\ni\nj\n", nullptr);
        m_scroll->setTopItem(3);
        AddText("k\n", nullptr);
        assert(m_scroll->top == 3);
        check();
    }
};
int main() { Console c; c.run(); puts("console: scrollback, wrapping, resize, editing and history passed"); }
