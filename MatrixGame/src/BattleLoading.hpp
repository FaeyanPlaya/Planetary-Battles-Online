// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include <windows.h>
#include <string>
#include <string_view>

namespace BattleLoading {

// Paint the existing game window while no game form is presenting frames.
// False means the cosmetic screen could not be created; loading may continue.
const wchar_t *label(bool russian) noexcept;
bool show(HWND game_window, bool russian) noexcept;
bool paint(HWND game_window) noexcept;
void refresh() noexcept;
void hide() noexcept;

// Compatibility with the private --start-selected-battle launch arguments.
std::wstring event_name();
bool valid_event_name(std::wstring_view name);
void connect(std::wstring_view name);
bool has_parent();
bool presented(HRESULT result);
void failed() noexcept;
enum class WaitResult { Ready, ChildExited, Dismissed, TimedOut, Failed };
inline constexpr DWORD handoff_timeout_ms = 120000;
// Pumps the caller's messages. A supplied cancellation event is useful to non-UI callers.
WaitResult wait(HANDLE ready, HANDLE process, DWORD timeout_ms = handoff_timeout_ms, HANDLE cancel = nullptr);

} // namespace BattleLoading
