// The overlay: the same interface on the Tesla/Ultrahand side panel, with its own keyboard.
// SPDX-License-Identifier: GPL-2.0-or-later (because of libtesla)
#define TESLA_INIT_IMPL
#include <tesla.hpp>
#include "api_nx.h"

using namespace dnx;

class TeslaCanvas : public Canvas {
public:
    tsl::gfx::Renderer* r = nullptr;
    int width() const override { return tsl::cfg::FramebufferWidth; }
    int height() const override { return tsl::cfg::FramebufferHeight; }
    static tsl::Color col(uint32_t c) { return tsl::Color(u8(c >> 28), u8(c >> 20 & 15), u8(c >> 12 & 15), u8(c >> 4 & 15)); }
    void rect(int x, int y, int w, int h, uint32_t c) override
    {
        if (x == 0 && y == 0 && w >= width() && h >= height()) { // the background, slightly see-through
            tsl::Color b = col(c);
            b.a = 0xE;
            r->fillScreen(tsl::gfx::Renderer::a(b));
            return;
        }
        // Cut to the visible area first: the renderer tests every single pixel.
        if (x < x0_) { w += x - x0_; x = x0_; }
        if (y < y0_) { h += y - y0_; y = y0_; }
        if (x + w > x1_) w = x1_ - x;
        if (y + h > y1_) h = y1_ - y;
        if (w > 0 && h > 0) r->drawRect(x, y, w, h, tsl::gfx::Renderer::a(col(c)));
    }
    void text(int x, int base, int size, uint32_t c, const std::string& s) override
    {
        if (!s.empty()) r->drawString(s.c_str(), false, x, base, float(size), tsl::gfx::Renderer::a(col(c)));
    }
    int measure(int size, const std::string& s) override
    {
        return s.empty() ? 0 : int(r->drawString(s.c_str(), false, 0, 0, float(size), tsl::style::color::ColorTransparent).first);
    }
    void blend(int x, int y, uint32_t c, int a) override
    {
        if (x < x0_ || x >= x1_ || y < y0_ || y >= y1_) return;
        tsl::Color k = col(c);
        k.a = u8(a >> 4);
        if (k.a) r->setPixelBlendDst(x, y, tsl::gfx::Renderer::a(k));
    }
    void clip(int x, int y, int w, int h) override
    {
        x0_ = x < 0 ? 0 : x;
        y0_ = y < 0 ? 0 : y;
        x1_ = x + w > width() ? width() : x + w;
        y1_ = y + h > height() ? height() : y + h;
        r->enableScissoring(x0_, y0_, x1_ - x0_, y1_ - y0_);
    }
    void unclip() override
    {
        r->disableScissoring();
        x0_ = y0_ = 0;
        x1_ = width();
        y1_ = height();
    }

private:
    int x0_ = 0, y0_ = 0, x1_ = 448, y1_ = 720;
};

static struct { bool on; int x, y; u64 at; } g_touch;
static NxApi* g_api;
static Ui* g_ui;
static LogShare* g_logs;

class Panel : public tsl::elm::Element {
public:
    void draw(tsl::gfx::Renderer* r) override
    {
        canvas_.r = r;
        g_ui->draw(canvas_);
    }
    void layout(u16, u16, u16, u16) override { setBoundaries(0, 0, tsl::cfg::FramebufferWidth, tsl::cfg::FramebufferHeight); }
    // Only this call reports real fingers: the position given to handleInput can be an old one.
    bool onTouch(tsl::elm::TouchEvent e, s32 x, s32 y, s32, s32, s32, s32) override
    {
        g_touch = {e != tsl::elm::TouchEvent::Release && x < tsl::cfg::FramebufferWidth, x, y, nx_ms()};
        return true;
    }
    tsl::elm::Element* requestFocus(tsl::elm::Element*, tsl::FocusDirection) override { return nullptr; }

private:
    TeslaCanvas canvas_;
};

class MainGui : public tsl::Gui {
public:
    tsl::elm::Element* createUI() override { return new Panel(); }
    void update() override { g_ui->update(nx_ms()); }
    bool handleInput(u64 down, u64 held, const HidTouchState&, HidAnalogStickState, HidAnalogStickState) override
    {
        // The menu's own open and close combination must not press our buttons.
        if ((held & tsl::cfg::launchCombo) == tsl::cfg::launchCombo) return false;
        auto map = [](u64 k) {
            uint32_t r = 0;
            if (k & HidNpadButton_A) r |= KeyA;
            if (k & HidNpadButton_B) r |= KeyB;
            if (k & HidNpadButton_X) r |= KeyX;
            if (k & HidNpadButton_Y) r |= KeyY;
            if (k & HidNpadButton_AnyUp) r |= KeyUp;
            if (k & HidNpadButton_AnyDown) r |= KeyDown;
            if (k & HidNpadButton_AnyLeft) r |= KeyLeft;
            if (k & HidNpadButton_AnyRight) r |= KeyRight;
            if (k & HidNpadButton_L) r |= KeyL;
            if (k & HidNpadButton_R) r |= KeyR;
            if (k & HidNpadButton_Plus) r |= KeyPlus;
            if (k & HidNpadButton_Minus) r |= KeyMinus;
            return r;
        };
        Input in;
        in.down = map(down);
        in.held = map(held | down);
        // The panel covers the left 448 of 1280 columns, so touch positions fit without scaling.
        in.touching = g_touch.on && nx_ms() - g_touch.at < 200;
        in.touched = in.touching && !touching_;
        touching_ = in.touching;
        in.tx = g_touch.x;
        in.ty = g_touch.y;
        g_ui->input(in, nx_ms());
        if (g_ui->wants_exit()) tsl::goBack();
        return true;
    }

private:
    bool touching_ = false;
};

class DnxOverlay : public tsl::Overlay {
public:
    void initServices() override
    {
        timeInitialize();
        g_api = new NxApi();
        g_ui = new Ui(*g_api, true);
        g_ui->local_time = nx_local_time;
        g_logs = new LogShare("sdmc:");
        nx_logs_begin(*g_ui, *g_logs, "overlay");
    }
    void exitServices() override
    {
        nx_logs_end(*g_logs, "overlay");
        delete g_ui;
        delete g_logs;
        delete g_api;
        timeExit();
    }
    std::unique_ptr<tsl::Gui> loadInitialGui() override { return initially<MainGui>(); }
};

int main(int argc, char** argv) { return tsl::loop<DnxOverlay>(argc, argv); }
