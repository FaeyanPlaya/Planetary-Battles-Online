// MatrixGame - licensed under GPLv2 or any later version.
#include "WindowDisplay.hpp"
#include "3g.hpp"
#include "stupid_logger.hpp"

#include <algorithm>
#include <optional>

namespace Display {
namespace {
Settings options;
Mode mode = Mode::Windowed;
bool active = false;
bool in_change = false;
bool pending = false;
std::optional<RECT> menu_source;
std::optional<UINT> requested_interval;
std::optional<Mode> requested;  // Explicit target; otherwise a pending change toggles.
std::optional<Size> requested_size;  // Rendering size to apply with the next change.
Shortcut shortcut;
RECT windowed_rectangle{};
bool have_windowed_rectangle = false;

struct ChangeGuard {
    bool previous = in_change;
    ChangeGuard() { in_change = true; }
    ~ChangeGuard() { in_change = previous; }
};

MONITORINFO monitor() {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfo(g_D3D->GetAdapterMonitor(D3DADAPTER_DEFAULT), &info))
        ERROR_S(L"Cannot read the primary display dimensions");
    return info;
}

void sync_cursor() {
    POINT cursor{};
    if (FLAG(g_Flags, GFLAG_APPACTIVE) && GetCursorPos(&cursor) && ScreenToClient(g_Wnd, &cursor)) {
        int x = cursor.x, y = cursor.y;
        map_mouse(WM_MOUSEMOVE, x, y);
        g_FormCur->MouseMove(x, y);
    }
}
}

bool exclusive_ok = true;

Mode allowed(Mode m) { return m == Mode::Exclusive && !exclusive_ok ? Mode::Borderless : m; }

void initialize(Settings settings) {
    shutdown();
    active = true;
    settings.mode = allowed(settings.mode);
    settings.fullscreen = allowed(settings.fullscreen);
    options = settings;
    mode = settings.mode;
}

void set_exclusive_allowed(bool allowed_now) {
    exclusive_ok = allowed_now;
    if (allowed_now) return;
    options.fullscreen = allowed(options.fullscreen);
    if (requested) requested = allowed(*requested);
    if (active && mode == Mode::Exclusive) {
        requested = Mode::Borderless;
        pending = true;
    }
}

bool exclusive_allowed() { return exclusive_ok; }

void shutdown() {
    active = false;
    menu_source.reset();
    requested_interval.reset();
    pending = false;
    requested.reset();
    requested_size.reset();
    in_change = false;
    shortcut = {};
    have_windowed_rectangle = false;
    options = {};
    mode = Mode::Windowed;
}

bool enabled() { return active; }
bool changing() { return in_change; }
Mode current_mode() { return mode; }
Size current_size() { return {options.width, options.height}; }
Mode fullscreen_mode() { return options.fullscreen; }

void request(Mode target, Mode fullscreen) {
    if (!active || fullscreen == Mode::Windowed) return;
    target = allowed(target);
    fullscreen = allowed(fullscreen);
    options.fullscreen = fullscreen;
    requested = target;
    pending = target != mode;
}

void request_vsync(bool enabled) {
    if (!active) return;
    const UINT interval = enabled ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;
    if (interval == g_D3Dpp.PresentationInterval)
        requested_interval.reset();
    else
        requested_interval = interval;
}

void request_size(int width, int height) {
    if (!active) return;
    width = std::max(width, minimum_width);
    height = std::max(height, minimum_height);
    if (width == options.width && height == options.height)
        requested_size.reset();
    else
        requested_size = Size{width, height};
}

namespace {
bool supports_exclusive(int width, int height) {
    const UINT count = g_D3D->GetAdapterModeCount(D3DADAPTER_DEFAULT, D3DFMT_X8R8G8B8);
    for (UINT i = 0; i < count; ++i) {
        D3DDISPLAYMODE candidate{};
        if (SUCCEEDED(g_D3D->EnumAdapterModes(D3DADAPTER_DEFAULT, D3DFMT_X8R8G8B8, i, &candidate)) &&
            candidate.Width == static_cast<UINT>(width) && candidate.Height == static_cast<UINT>(height))
            return true;
    }
    return false;
}
// The game reads the rendering size from these globals; they change only with the back buffer.
void publish_size() {
    g_ScreenX = options.width;
    g_ScreenY = options.height;
}
}  // namespace

bool supports_exclusive() { return supports_exclusive(options.width, options.height); }

void apply_window(Mode target) {
    menu_source.reset();
    ChangeGuard guard;
    if (mode == Mode::Windowed && target != Mode::Windowed) {
        if (!GetWindowRect(g_Wnd, &windowed_rectangle)) ERROR_S(L"Cannot save the game window position");
        have_windowed_rectangle = true;
    }
    const auto info = monitor();
    const LONG_PTR previous_style = GetWindowLongPtr(g_Wnd, GWL_STYLE);
    if (target == Mode::Windowed && !have_windowed_rectangle && (previous_style & WS_VISIBLE) &&
        !(previous_style & WS_POPUP))
        have_windowed_rectangle = GetWindowRect(g_Wnd, &windowed_rectangle) != FALSE;
    const LONG style = target == Mode::Windowed ? WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX : WS_POPUP;
    SetLastError(0);
    if (!SetWindowLongPtr(g_Wnd, GWL_STYLE, style | (previous_style & WS_VISIBLE)) && GetLastError())
        ERROR_S(L"Cannot change the game window style");
    RECT rectangle = info.rcMonitor;
    if (target == Mode::Windowed) {
        rectangle = {0, 0, options.width, options.height};
        if (!AdjustWindowRectEx(&rectangle, style, FALSE, 0)) ERROR_S(L"Cannot size the game window");
        const LONG width = std::min(rectangle.right - rectangle.left, info.rcWork.right - info.rcWork.left);
        const LONG height = std::min(rectangle.bottom - rectangle.top, info.rcWork.bottom - info.rcWork.top);
        LONG x = have_windowed_rectangle ? windowed_rectangle.left : info.rcWork.left + (info.rcWork.right - info.rcWork.left - width) / 2;
        LONG y = have_windowed_rectangle ? windowed_rectangle.top : info.rcWork.top + (info.rcWork.bottom - info.rcWork.top - height) / 2;
        x = std::clamp(x, info.rcWork.left, info.rcWork.right - width);
        y = std::clamp(y, info.rcWork.top, info.rcWork.bottom - height);
        rectangle = {x, y, x + width, y + height};
    } else if (target == Mode::Exclusive) {
        rectangle.right = rectangle.left + options.width;
        rectangle.bottom = rectangle.top + options.height;
    }
    mode = target;
    INITFLAG(g_Flags, GFLAG_FULLSCREEN, mode == Mode::Exclusive);
    if (!SetWindowPos(g_Wnd, HWND_NOTOPMOST, rectangle.left, rectangle.top,
                      rectangle.right - rectangle.left, rectangle.bottom - rectangle.top,
                      SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOOWNERZORDER))
        ERROR_S(L"Cannot position the game window");
}

void configure_parameters(D3DPRESENT_PARAMETERS &parameters) {
    parameters.Windowed = mode != Mode::Exclusive;
    parameters.BackBufferWidth = options.width;
    parameters.BackBufferHeight = options.height;
    // In windowed and borderless modes Direct3D requires the back buffer to match
    // the desktop format. Let it choose that format: HDR desktops can use a
    // different format than X8R8G8B8, which makes CreateDevice fail with
    // D3DERR_INVALIDCALL. Exclusive fullscreen still requests the game's format.
    parameters.BackBufferFormat = mode == Mode::Exclusive ? D3DFMT_X8R8G8B8 : D3DFMT_UNKNOWN;
    parameters.BackBufferCount = 1;
    parameters.FullScreen_RefreshRateInHz = D3DPRESENT_RATE_DEFAULT;
    if (parameters.SwapEffect != D3DSWAPEFFECT_COPY) parameters.SwapEffect = D3DSWAPEFFECT_DISCARD;
    parameters.hDeviceWindow = g_Wnd;
}

HRESULT reset_device(const D3DPRESENT_PARAMETERS &parameters) {
    ChangeGuard guard;
    const HRESULT result = reset_copy(parameters, [](D3DPRESENT_PARAMETERS *attempt) { return g_D3DD->Reset(attempt); });
    // Also runs after a deferred reset succeeds through ordinary device recovery.
    if (result == D3D_OK && active) {
        publish_size();
        apply_window(mode);
        confine_cursor();
    }
    return result;
}

bool handle_shortcut(UINT message, WPARAM key, LPARAM flags) {
    if (!active) return false;
    bool request = false;
    const bool consumed = shortcut.handle(message, key, flags, request);
    if (request && !in_change) {
        pending = !pending;
        requested.reset();
    }
    return consumed;
}

void focus_lost() { shortcut = {}; }

void confine_cursor() {
    if (!active || !FLAG(g_Flags, GFLAG_APPACTIVE) || mode == Mode::Windowed) {
        ClipCursor(nullptr);
        return;
    }
    RECT rect{};
    if (GetClientRect(g_Wnd, &rect)) {
        MapWindowPoints(g_Wnd, nullptr, reinterpret_cast<POINT *>(&rect), 2);
        ClipCursor(&rect);
    }
}

bool apply_pending(bool resources_ready, void (*release)(), void (*restore)()) {
    if (!active || (!pending && !requested_size && !requested_interval)) return false;
    const HRESULT status = g_D3DD->TestCooperativeLevel();
    if (status != D3D_OK) return false; // Ordinary recovery runs before a queued change.
    const auto change = plan(mode, options.fullscreen, pending, requested, {options.width, options.height},
                             requested_size);
    pending = false;
    requested.reset();
    requested_size.reset();
    const auto interval = requested_interval;
    requested_interval.reset();
    const Mode target = change.target;
    const int width = change.size.width, height = change.size.height;
    if (target == Mode::Exclusive && !supports_exclusive(width, height)) {
        lgr.error("Exclusive display mode {}x{} is unavailable; keeping the current mode and size")(width, height);
        return false;
    }
    // A windowed resize keeps the window where the player put it.
    if (mode == Mode::Windowed && target == Mode::Windowed && GetWindowRect(g_Wnd, &windowed_rectangle))
        have_windowed_rectangle = true;
    const auto previous_parameters = g_D3Dpp;
    ChangeGuard guard;
    g_FormCur->SystemEvent(SYSEV_INPUT_RESET);
    ClipCursor(nullptr);
    if (!change.reset && !interval) {
        // Present scales the unchanged back buffer to the new client area.
        // A windowed/borderless switch needs no resource release or device reset.
        apply_window(target);
        confine_cursor();
        sync_cursor();
        lgr.notice("Display mode: {}; rendering {}x{}")(name(mode), options.width, options.height);
        return true;
    }
    const HRESULT result = reset_to(target, change.size, resources_ready, release, restore,
        {[](Mode window) { apply_window(window); },
         [interval] {
             configure_parameters(g_D3Dpp);
             if (interval) g_D3Dpp.PresentationInterval = *interval;
             return reset_device(g_D3Dpp);
         },
         [&] {
             g_D3Dpp = previous_parameters;
             return reset_device(g_D3Dpp);
         }});
    if (result != D3D_OK && result != D3DERR_DEVICELOST) throw CExceptionD3D(__FILE__, __LINE__, result);
    confine_cursor();
    if (result == D3D_OK) sync_cursor();
    lgr.notice("Display mode: {}; rendering {}x{}")(name(mode), options.width, options.height);
    return true;
}

HRESULT reset_to(Mode target, Size size, bool resources_ready, void (*release)(), void (*restore)(),
                 const ResetSteps &steps) {
    const Mode previous_mode = mode;
    const Size previous = current_size();
    const HRESULT result = transition(resources_ready, release,
        [&] {
            options.width = size.width;
            options.height = size.height;
            steps.window(target);
            return steps.reset();
        },
        [&](HRESULT failure) {
            lgr.error("Display change to {} {}x{} failed (HRESULT {}); restoring {} {}x{}")(name(target), size.width,
                size.height, static_cast<unsigned long>(failure), name(previous_mode), previous.width, previous.height);
            options.width = previous.width;
            options.height = previous.height;
            steps.window(previous_mode);
            return steps.restore_reset();
        }, restore);
    if (result == D3D_OK) publish_size();
    return result;
}

HRESULT present_menu(bool (*fits)(const RECT &)) {
    menu_source.reset();
    RECT client{};
    if (mode == Mode::Windowed && g_D3Dpp.SwapEffect == D3DSWAPEFFECT_COPY && GetClientRect(g_Wnd, &client)) {
        const auto source = menu_rect({options.width, options.height}, {client.right, client.bottom});
        if (source && fits(*source)) menu_source = source;
    }
    return g_D3DD->Present(menu_source ? &*menu_source : nullptr, nullptr, nullptr, nullptr);
}

void map_mouse(UINT message, int &x, int &y) {
    if (!active) return;
    POINT position{x, y};
    if (message == WM_MOUSEWHEEL) ScreenToClient(g_Wnd, &position);
    RECT rect{};
    if (!GetClientRect(g_Wnd, &rect)) return;
    if (menu_source && rect.right == menu_source->right - menu_source->left &&
        rect.bottom == menu_source->bottom - menu_source->top) {
        x = position.x + menu_source->left;
        y = position.y + menu_source->top;
        return;
    }
    x = map_coordinate(position.x, rect.right, options.width);
    y = map_coordinate(position.y, rect.bottom, options.height);
}
} // namespace Display
