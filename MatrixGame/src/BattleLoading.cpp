// MatrixGame - licensed under GPLv2 or any later version.
#include "BattleLoading.hpp"

#include <algorithm>
#include <stdexcept>

namespace BattleLoading {
namespace {
constexpr std::wstring_view event_prefix = L"Local\\MatrixGame-Battle-";

struct Handle {
    HANDLE value;
    explicit Handle(HANDLE handle = nullptr) : value(handle) {}
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    ~Handle() { if (value) CloseHandle(value); }
    void reset() { if (value) CloseHandle(value); value = nullptr; }
};
Handle parent;

// Keep WM_QUIT available to the caller, but do not let it prevent a handoff
// after the old game window has been destroyed. Bound message batches too.
DWORD pump_wait(DWORD count, const HANDLE *handles, DWORD timeout) {
    const DWORD start = GetTickCount();
    struct Quit {
        bool seen = false;
        int code = 0;
        ~Quit() { if (seen) PostQuitMessage(code); }
    } quit;
    for (;;) {
        const DWORD elapsed = GetTickCount() - start;
        const DWORD remaining = elapsed < timeout ? timeout - elapsed : 0;
        const DWORD result = MsgWaitForMultipleObjectsEx(count, handles, remaining, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (result != WAIT_OBJECT_0 + count) return result;
        MSG message{};
        for (int i = 0; i < 64 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
            if (message.message == WM_QUIT) { quit.seen = true; quit.code = static_cast<int>(message.wParam); }
            else { TranslateMessage(&message); DispatchMessageW(&message); }
        }
        if (GetTickCount() - start >= timeout) return WAIT_TIMEOUT;
    }
}

struct Screen {
    HWND window = nullptr;
    bool russian = false;
} screen;
} // namespace

bool paint(HWND window) noexcept {
    if (!window || window != screen.window) return false;
    PAINTSTRUCT update{};
    const HDC dc = BeginPaint(window, &update);
    RECT area{};
    GetClientRect(window, &area);
    if (const HBRUSH background = CreateSolidBrush(RGB(20, 35, 44))) {
        FillRect(dc, &area, background);
        DeleteObject(background);
    }
    // Match the native size, face and weight of the D3D Font.Heavy14 fallback.
    SetBkColor(dc, RGB(20, 35, 44));
    SetBkMode(dc, OPAQUE);
    SetTextColor(dc, RGB(225, 242, 245));
    const HFONT label_font = CreateFontW(14, 0, 0, 0, FW_NORMAL,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
        DEFAULT_PITCH, L"Verdana");
    const auto font = SelectObject(dc, label_font ? HGDIOBJ(label_font) : GetStockObject(DEFAULT_GUI_FONT));
    DrawTextW(dc, label(screen.russian), -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, font);
    if (label_font) DeleteObject(label_font);
    EndPaint(window, &update);
    return true;
}

const wchar_t *label(bool russian) noexcept {
    return russian ? L"\u0417\u0430\u0433\u0440\u0443\u0437\u043a\u0430" : L"Loading";
}

bool show(HWND game_window, bool russian) noexcept {
    if (!IsWindowVisible(game_window)) return true;
    screen = {game_window, russian};
    InvalidateRect(game_window, nullptr, FALSE);
    return UpdateWindow(game_window) != FALSE;
}

void hide() noexcept { screen = {}; }

void refresh() noexcept {
    if (!screen.window) return;
    MSG message{};
    for (int i = 0; i < 64 && PeekMessageW(&message, screen.window, 0, 0, PM_REMOVE); ++i) {
        if (message.message == WM_QUIT) {
            PostQuitMessage(static_cast<int>(message.wParam));
            break;
        }
        DispatchMessageW(&message);
    }
}

std::wstring event_name() {
    return std::wstring(event_prefix) + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount());
}
bool valid_event_name(std::wstring_view name) {
    if (!name.starts_with(event_prefix) || name.size() <= event_prefix.size() || name.size() > 96) return false;
    return std::all_of(name.begin() + event_prefix.size(), name.end(), [](wchar_t ch) {
        return (ch >= L'0' && ch <= L'9') || ch == L'-';
    });
}
void connect(std::wstring_view name) {
    if (!valid_event_name(name)) throw std::runtime_error("Invalid battle-loading handshake");
    parent.reset();
    parent.value = OpenEventW(EVENT_MODIFY_STATE, FALSE, std::wstring(name).c_str());
    // Dismissal can let the old process exit before this process reaches WinMain.
    // An expired event must not turn that harmless race into a startup failure.
    if (!parent.value && GetLastError() != ERROR_FILE_NOT_FOUND)
        throw std::runtime_error("Cannot open the battle-loading handshake");
}
bool has_parent() { return parent.value != nullptr; }
bool presented(HRESULT result) {
    // Any success, including S_PRESENT_OCCLUDED, completes the handoff.
    if (FAILED(result) || (!screen.window && !parent.value)) return false;
    if (parent.value) SetEvent(parent.value);
    parent.reset();
    hide();
    return true;
}
void failed() noexcept {
    if (parent.value) SetEvent(parent.value);
    parent.reset();
    hide();
}
WaitResult wait(HANDLE ready, HANDLE process, DWORD timeout_ms, HANDLE cancel) {
    const HANDLE handles[] = {ready, process, cancel};
    const DWORD result = pump_wait(cancel ? 3 : 2, handles, std::min(timeout_ms, handoff_timeout_ms));
    if (result == WAIT_OBJECT_0) return WaitResult::Ready;
    if (result == WAIT_OBJECT_0 + 1) return WaitResult::ChildExited;
    if (cancel && result == WAIT_OBJECT_0 + 2) return WaitResult::Dismissed;
    if (result == WAIT_TIMEOUT) return WaitResult::TimedOut;
    return WaitResult::Failed;
}
} // namespace BattleLoading
