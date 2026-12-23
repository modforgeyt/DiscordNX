// The app: the shared interface on a full screen, with the system keyboard.
#include "api_nx.h"
#include "soft_canvas.h"
#include <cstring>

using namespace dnx;

static bool keyboard(const std::string& title, std::string& text)
{
    SwkbdConfig k;
    if (R_FAILED(swkbdCreate(&k, 0))) return false;
    swkbdConfigMakePresetDefault(&k);
    swkbdConfigSetHeaderText(&k, title.substr(0, 60).c_str());
    swkbdConfigSetInitialText(&k, text.c_str());
    swkbdConfigSetStringLenMax(&k, 500);
    swkbdConfigSetReturnButtonFlag(&k, 1);
    swkbdConfigSetTextDrawType(&k, SwkbdTextDrawType_Box);
    static char out[2048];
    out[0] = 0;
    Result r = swkbdShow(&k, out, sizeof out);
    swkbdClose(&k);
    if (R_FAILED(r)) return false;
    out[sizeof out - 1] = 0;
    text = out;
    return true;
}

static uint32_t keys(u64 k)
{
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
}

int main(int, char**)
{
    plInitialize(PlServiceType_User);
    timeInitialize();
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    hidInitializeTouchScreen();

    {
        SoftCanvas canvas(1280, 720);
        // Button symbols live in the last font; the others cover Chinese and Korean text.
        for (int t : {PlSharedFontType_Standard, PlSharedFontType_NintendoExt, PlSharedFontType_ChineseSimplified,
                      PlSharedFontType_ExtChineseSimplified, PlSharedFontType_ChineseTraditional, PlSharedFontType_KO}) {
            PlFontData f;
            if (R_SUCCEEDED(plGetSharedFontByType(&f, PlSharedFontType(t)))) canvas.add_font(static_cast<unsigned char*>(f.address));
        }
        Framebuffer fb;
        framebufferCreate(&fb, nwindowGetDefault(), 1280, 720, PIXEL_FORMAT_RGBA_8888, 2);
        framebufferMakeLinear(&fb);

        NxApi api;
        Ui ui(api, false);
        LogShare logs("sdmc:");
        nx_logs_begin(ui, logs, "app");
        ui.system_keyboard = keyboard;
        ui.local_time = nx_local_time;
        bool was_touching = false;
        u64 last_draw = 0;
        while (appletMainLoop() && !ui.wants_exit()) {
            padUpdate(&pad);
            Input in;
            in.down = keys(padGetButtonsDown(&pad));
            in.held = keys(padGetButtons(&pad));
            HidTouchScreenState ts{};
            if (hidGetTouchScreenStates(&ts, 1) && ts.count > 0) {
                in.touching = true;
                in.touched = !was_touching;
                in.tx = int(ts.touches[0].x);
                in.ty = int(ts.touches[0].y);
            }
            const bool active = in.held || in.down || in.touching || was_touching;
            was_touching = in.touching;
            const u64 now = nx_ms();
            ui.input(in, now);
            ui.update(now);
            if (!active && now - last_draw < 100) { // nothing moves: save power
                svcSleepThread(16000000LL);
                continue;
            }
            last_draw = now;
            u32 stride = 0;
            u32* px = static_cast<u32*>(framebufferBegin(&fb, &stride));
            canvas.target(px, int(stride / 4));
            ui.draw(canvas);
            framebufferEnd(&fb);
        }
        nx_logs_end(logs, "app");
        framebufferClose(&fb);
    }
    timeExit();
    plExit();
    return 0;
}
