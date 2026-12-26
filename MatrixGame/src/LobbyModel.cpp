// MatrixGame - licensed under GPLv2 or any later version.
#include "LobbyModel.hpp"
#include "BattleRules.hpp"
#include "UiTheme.hpp"
#include "Factions.hpp"
#include "Lockstep.hpp"
#include "PlayerName.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cwctype>
#include <optional>

namespace LobbyModel {
namespace {

uint32_t text_color() { return UiTheme::pick(0xFF000000, UiTheme::Dark::text); }
// Dark enough to read well on the light panel.
uint32_t selected_color() { return UiTheme::pick(0xFF08498A, UiTheme::Dark::selected); }
uint32_t disabled_color() { return UiTheme::pick(0xFF6F777D, UiTheme::Dark::disabled); }
uint32_t arrow_color() { return UiTheme::pick(0xFF4A555D, UiTheme::Dark::arrow); }
uint32_t legend_color() { return UiTheme::pick(0xFF384046, UiTheme::Dark::legend); }
uint32_t ready_color() { return UiTheme::pick(0xFF1B6420, UiTheme::Dark::ready); }
uint32_t error_color() { return UiTheme::pick(0xFF9A0E0E, UiTheme::Dark::error); }
uint32_t slow_color() { return UiTheme::pick(0xFF8C5200, UiTheme::Dark::slow); }  // a ping that wants a longer delay

using SettingsModel::text_element;

const wchar_t *text(Language language, const wchar_t *english, const wchar_t *russian) {
    return language == Language::Russian ? russian : english;
}

std::wstring frame(int width, int height) {
    return std::to_wstring(UiTheme::border()) + L"|_BORDER:0:0:0:0|_FONT:Font.2Normal|_WIDTH:" + std::to_wstring(width) + L"|_HEIGHT:" +
           std::to_wstring(height) + L"|_TEXTP:L|_TEXT: |_TEXTP:B";
}

int people(const Screen &s) { return int(s.people.size()); }

int px(const Screen &s, int value) { return LobbyModel::px(s.scale, value); }

int font_size(std::wstring_view font) {
    if (font == L"Font.2Small") return 13;
    if (font == L"Font.2Mini" || font == L"Font.2Ranger") return 12;
    return 14;
}

// The font drawn at the screen's scale: heavier Verdana, with the title in the Rangers face (capitals only).
std::wstring sized_font(double scale, const wchar_t *font) {
    if (std::wstring_view(font) == L"Font.Arrows") return L"Font.Arrows" + std::to_wstring(LobbyModel::px(scale, 16));
    const bool title = std::wstring_view(font) == L"Font.2Ranger";
    return (title ? L"Font.Title" : L"Font.Heavy") + std::to_wstring(std::max(6, LobbyModel::px(scale, font_size(font))));
}
std::wstring sized_font(const Screen &s, const wchar_t *font) { return sized_font(s.scale, font); }

// Text in a single row of the grid (SettingsModel::text_element at the screen's scale).
std::wstring el(double scale, const std::wstring &text, const wchar_t *font, uint32_t color, int x, int y, int width,
                int align) {
    const auto p = [scale](int value) { return LobbyModel::px(scale, value); };
    // The Rangers face has no Yo: a title's is drawn as Ye, as Russian print often does.
    std::wstring shown = text;
    if (std::wstring_view(font) == L"Font.2Ranger")
        for (wchar_t &ch : shown)
            if (ch == L'\u0451') ch = L'\u0435';
            else if (ch == L'\u0401') ch = L'\u0415';
    auto element = text_element(shown, sized_font(scale, font).c_str(), color, p(x), p(y), p(width), align);
    const std::wstring key = L"|_HEIGHT:";
    if (const auto at = element.find(key); at != std::wstring::npos)
        element.replace(at, element.find(L'|', at + 1) - at, key + std::to_wstring(p(Layout::row_height - 1)));
    return element;
}
std::wstring el(const Screen &s, const std::wstring &text, const wchar_t *font, uint32_t color, int x, int y, int width,
                int align) {
    // Keep font sizes aligned within the same row.
    return el(s.scale, text, font, color, x, y + 14 - font_size(font), width, align);
}

std::wstring row_button(const Screen &s, int x, int y, int size, const std::wstring &bitmap) {
    return L"|_POS:" + std::to_wstring(px(s, x)) + L":" +
           std::to_wstring(px(s, y + (Layout::row_height - size) / 2)) + L"|_BITMAP:" + bitmap + L":B";
}

std::wstring delay_label(Language l, int delay, int auto_ms) {
    const std::wstring ms = text(l, L" ms", L" \u043c\u0441");
    if (delay > 0) return text(l, L"Delay: ", L"\u0417\u0430\u0434\u0435\u0440\u0436\u043a\u0430: ") + std::to_wstring(delay) + ms;
    if (auto_ms <= 0)  // the pings are being measured
        return text(l, L"Delay: auto (measuring...)", L"\u0417\u0430\u0434\u0435\u0440\u0436\u043a\u0430: \u0430\u0432\u0442\u043e (\u0437\u0430\u043c\u0435\u0440...)");
    return text(l, L"Delay: auto (", L"\u0417\u0430\u0434\u0435\u0440\u0436\u043a\u0430: \u0430\u0432\u0442\u043e (") + std::to_wstring(auto_ms) + ms + L")";
}

// The battle's delay on auto as the host measured it (Lobby::State::auto_delay), in ms; 0: measuring.
int auto_delay_ms(const Screen &s) { return s.auto_delay; }

const MapRow *selected_row(const Screen &s) {
    return s.selected >= 0 && s.selected < int(s.maps.size()) ? &s.maps[s.selected] : nullptr;
}

std::wstring bonus_label(Language l, BattleChoice::Bonus bonus) {
    switch (bonus) {
        case BattleChoice::Bonus::AirSupport: return text(l, L"Air support", L"\u0410\u0432\u0438\u0430\u0446\u0438\u044f");
        case BattleChoice::Bonus::ReinforcedArmor: return text(l, L"Armor", L"\u0411\u0440\u043e\u043d\u044f");
        default: return text(l, L"No bonus", L"\u0411\u0435\u0437 \u0431\u043e\u043d\u0443\u0441\u0430");
    }
}

std::wstring bonus_effect(Language l, BattleChoice::Bonus bonus) {
    switch (bonus) {
        case BattleChoice::Bonus::AirSupport: return text(l, L"wait 33%", L"\u043e\u0436\u0438\u0434\u0430\u043d\u0438\u0435 33%");
        case BattleChoice::Bonus::ReinforcedArmor: return text(l, L"enemy damage 50%", L"\u0443\u0440\u043e\u043d \u0432\u0440\u0430\u0433\u0430 50%");
        default: return {};
    }
}

std::wstring ai_label(Language l, int level) {
    if (level <= 0) return text(l, L"AI resources: as the map says", L"\u0420\u0435\u0441\u0443\u0440\u0441\u044b \u0418\u0418: \u043a\u0430\u043a \u043d\u0430 \u043a\u0430\u0440\u0442\u0435");
    return text(l, L"AI resources: a player's x", L"\u0420\u0435\u0441\u0443\u0440\u0441\u044b \u0418\u0418: \u043a\u0430\u043a \u0443 \u0438\u0433\u0440\u043e\u043a\u0430 x") + std::to_wstring(level);
}

bool parse_number(std::wstring_view text, int most, int &out) {
    if (text.empty() || text.size() > 5) return false;
    out = 0;
    for (wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') return false;
        out = out * 10 + (ch - L'0');
    }
    return out <= most;
}

}  // namespace

int px(double scale, int value) { return int(std::lround(value * scale)); }

double scale_for(int screen_width, int screen_height) {
    // The hint's frame adds a border round the content, and its ornaments over and under it.
    const double k = std::min(double(screen_width - 40) / Layout::width, double(screen_height - 110) / Layout::content_height);
    return std::clamp(std::floor(k * 20) / 20, 1.0, 4.0);
}

std::wstring fit(const Screen &s, const std::wstring &text, const wchar_t *font, int width) {
    constexpr int margin = 6;  // the hint's text box is a little narrower than its width
    const std::wstring drawn = sized_font(s, font);
    const int room = px(s, width - margin);
    if (!s.text_width || s.text_width(text, drawn.c_str()) <= room) return text;
    std::wstring cut = text;
    while (!cut.empty() && s.text_width(cut + L"...", drawn.c_str()) > room) cut.pop_back();
    while (!cut.empty() && cut.back() == L' ') cut.pop_back();
    return cut + L"...";
}

Fitted fit_row(const Screen &s, const std::wstring &text, int width) {
    if (fit(s, text, L"Font.2Normal", width) == text) return {text, L"Font.2Normal"};
    return {fit(s, text, L"Font.2Small", width), L"Font.2Small"};
}

bool offered(const Screen &s, int index) {
    int required = people(s);
    if (s.cooperative && index >= 0 && index < int(s.maps.size()) && s.maps[index].capacity > 0) {
        unsigned selected = 0;
        int any = 0;
        for (const Lobby::Person &person : s.people) {
            if (!person.side) ++any;
            else selected |= 1u << person.side;
        }
        const int chosen_teams = std::popcount(selected);
        const int remaining = std::max(0, s.maps[index].capacity - chosen_teams);
        required = chosen_teams + std::min(any, remaining);
    }
    return index >= 0 && index < int(s.maps.size()) && s.maps[index].capacity >= std::max(2, required);
}

bool can_start(const Screen &s) {
    return s.host && people(s) >= (s.local ? 1 : 2) && people(s) <= s.player_limit &&
           (s.local || s.cooperative || people(s) <= 4) && offered(s, s.selected) && map_fine(s) && mods_fine(s) &&
           Lobby::clients_ready({{}, 0, s.people, {}});
}

bool map_fine(const Screen &s) { return s.map_problem.kind == MapProblem::Kind::None; }

bool mods_fine(const Screen &s) {
    return s.conflicts.empty() &&
           std::none_of(s.mods.begin(), s.mods.end(), [](const ModRow &m) { return m.on && m.problem != ModRow::Problem::None; });
}

int mods_page_count(const Screen &s) {
    constexpr int per_page = Layout::visible_rows / Layout::mod_rows;
    return std::max(1, (battle_rows(s) + per_page - 1) / per_page);
}

int battle_rows(const Screen &s) {
    return int(std::find_if(s.mods.begin(), s.mods.end(), [](const ModRow &m) { return m.kind != ModRow::Kind::Battle; }) -
               s.mods.begin());
}

std::vector<PersonalRow> personal_rows(const Screen &s) {
    std::vector<PersonalRow> rows;
    if (s.local) return rows;
    const int first = battle_rows(s);
    for (int i = first; i < int(s.mods.size()); ++i)
        rows.push_back({i, Layout::personal_y + (i - first) * Layout::row_height});
    return rows;
}

int mods_page_moved(const Screen &s, int delta) { return std::clamp(s.mods_page + delta, 0, mods_page_count(s) - 1); }

bool sides_coincide(const Screen &s) {
    unsigned chosen = 0;
    for (const Lobby::Person &p : s.people) {
        if (!p.side) continue;
        if (chosen & (1u << p.side)) return true;
        chosen |= 1u << p.side;
    }
    return false;
}

int page_count(const Screen &s) {
    return std::max(1, (int(s.maps.size()) + Layout::visible_rows - 1) / Layout::visible_rows);
}

int people_page_count(const Screen &s) {
    const int slots = s.local ? people(s) : std::max(people(s), s.player_limit);
    return std::max(1, (slots + Layout::people_visible_rows - 1) / Layout::people_visible_rows);
}

int page_of(int row) { return std::max(0, row) / Layout::visible_rows; }

namespace {
bool shared_bonus_choices_differ(const Screen &s) {
    if (!s.cooperative) return false;
    std::array<std::optional<BattleChoice::Bonus>, BattleRules::side_count> chosen;
    for (const Lobby::Person &p : s.people) {
        if (p.side < 1 || p.side > BattleRules::side_count) continue;
        auto &bonus = chosen[p.side - 1];
        if (bonus && *bonus != p.bonus) return true;
        bonus = p.bonus;
    }
    return false;
}

std::wstring sort_key(const std::wstring &name) {
    std::wstring key = name;
    for (auto &ch : key) {
        if ((ch >= L'A' && ch <= L'Z') || (ch >= L'\u0410' && ch <= L'\u042F')) ch += 32;
        else if (ch == L'\u0401' || ch == L'\u0451') ch = L'\u0435';  // Yo sorts with Ye
        if (ch >= L'a' && ch <= L'z') ch += 0x1000;  // untranslated names after the Russian ones
    }
    return key;
}

int map_at(const Screen &s, int row) { return s.order.empty() ? row : s.order[row]; }
}  // namespace

std::vector<int> map_order(const std::vector<MapRow> &maps, MapSort sort) {
    std::vector<int> order(maps.size());
    std::vector<std::wstring> keys;
    for (std::size_t i = 0; i < maps.size(); ++i) {
        order[i] = int(i);
        keys.push_back(sort_key(maps[i].name));
    }
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        if (by_people(sort)) {
            const int ca = maps[a].capacity > 0 ? maps[a].capacity : 100, cb = maps[b].capacity > 0 ? maps[b].capacity : 100;
            if (ca != cb) return sort == MapSort::PeopleDesc && ca != 100 && cb != 100 ? ca > cb : ca < cb;
        }
        return sort == MapSort::NameDesc ? keys[a] > keys[b] : keys[a] < keys[b];
    });
    return order;
}

int row_of(const Screen &s, int index) {
    if (index < 0 || index >= int(s.maps.size())) return -1;
    if (s.order.empty()) return index;
    const auto at = std::find(s.order.begin(), s.order.end(), index);
    return at == s.order.end() ? -1 : int(at - s.order.begin());
}

const std::vector<Line> &separators() {
    constexpr int gap = 4;
    constexpr int column_end = Layout::pager_y + Layout::row_height;
    static const std::vector<Line> lines = {
        {352, Layout::header_y, column_end - Layout::header_y, true},                   // maps | preview
        {625, Layout::header_y, column_end - Layout::header_y, true},                   // preview | people
        {Layout::preview_x, Layout::manual_y - gap, Layout::preview_width, false},      // map info | direct control
        {Layout::people_x, Layout::bonus_title_y - gap, Layout::people_width, false},   // people | bonus
        {Layout::people_x, Layout::ai_y - gap, Layout::people_width, false},            // bonus | AI resources, delay
        {Layout::people_x, Layout::address_y - gap, Layout::people_width, false},       // delay | address
        {Layout::list_x, Layout::status_y - gap, Layout::width - 2 * Layout::list_x, false},
        {Layout::list_x, Layout::buttons_y - gap, Layout::width - 2 * Layout::list_x, false},
        {Layout::people_x, Layout::personal_y - gap, Layout::people_width, false},      // addresses | personal mods
    };
    return lines;
}

std::wstring line_bitmap(int index) { return L"LobbyLine" + std::to_wstring(index); }

std::wstring toggle_bitmap(bool on) { return on ? L"LobbyToggleOn" : L"LobbyToggleOff"; }
std::wstring info_bitmap() { return L"LobbyInfo"; }

int button_x(const Screen &s, Button button) {
    const auto first = !s.host ? Button::Primary : s.local ? Button::Mods : Button::Password;
    const int n = int(Button::Leave) - int(first) + 1;
    const int i = int(button) - int(first);
    return Layout::width / 2 + (2 * i - (n - 1)) * Layout::button_step / 2 - Layout::button_width / 2;
}

Hit hit(const Screen &s, int x, int y) {
    if (!s.local && people_page_count(s) > 1 && x >= Layout::people_pager_x &&
        x < Layout::people_pager_x + Layout::people_pager_width) {
        if (y >= Layout::people_title_y && y < Layout::people_title_y + Layout::row_height)
            return s.people_page > 0 ? Hit{.people_page = -1} : Hit{};
        if (y >= Layout::people_pager_down_y && y < Layout::people_pager_down_y + Layout::row_height)
            return s.people_page + 1 < people_page_count(s) ? Hit{.people_page = 1} : Hit{};
    }
    if (y >= Layout::buttons_y && y < Layout::buttons_y + Layout::row_height) {
        const auto on = [&](Button b) { return x >= button_x(s, b) && x < button_x(s, b) + Layout::button_width; };
        if (on(Button::Primary)) return {.action = 1};
        if (on(Button::Leave)) return {.action = -1};
        if (s.host && on(Button::Mods)) return {.action = 2};
        if (s.host && !s.local && on(Button::Password)) return {.action = 3};
        return {};
    }
    if (x >= Layout::people_x && x < Layout::people_x + Layout::people_width) {
        if (s.host && !s.local && y >= Layout::player_limit_y && y < Layout::player_limit_y + Layout::row_height) {
            if (x < Layout::people_x + Layout::people_pager_width) return {.player_limit = -1};
            if (x >= Layout::people_x + Layout::people_width - Layout::people_pager_width) return {.player_limit = 1};
        }
        if (s.host && !s.local && y >= Layout::cooperative_y && y < Layout::cooperative_y + Layout::row_height)
            return {.cooperative = true};
        for (const PersonalRow &row : personal_rows(s))
            if (y >= row.y && y < row.y + Layout::row_height) {
                const int info_x = Layout::people_x + Layout::people_width - Layout::toggle_size - 6 - Layout::info_size;
                return {.mod = row.mod, .info = x >= info_x && x < info_x + Layout::info_size};
            }
        // The host's: a client's name asks whether to send them away; that row then answers.
        const int row = (y - Layout::people_y) / Layout::row_height;
        const int person = s.people_page * Layout::people_visible_rows + row;
        if (y >= Layout::people_y && row < Layout::people_visible_rows && person < people(s) && s.host && !s.local && person > 0) {
            if (person == s.kick_asked && x >= Layout::people_x + Layout::bonus_column)
                return {.kick = x < Layout::people_x + Layout::ready_column ? 1 : -1};
            if (x < Layout::people_x + Layout::side_column) return {.person = person};
        }
        const int own_row = s.you - s.people_page * Layout::people_visible_rows;
        const int own_y = Layout::people_y + own_row * Layout::row_height;
        const int side_x = Layout::people_x + Layout::side_column;
        if (own_row >= 0 && own_row < Layout::people_visible_rows && s.you < people(s) && y >= own_y && y < own_y + Layout::row_height && x >= side_x &&
            x < side_x + Layout::side_width)
            return {.side = x < side_x + Layout::side_width / 2 ? -1 : 1};
        if (y >= Layout::bonus_y && y < Layout::bonus_y + 3 * Layout::row_height)
            return {.bonus = (y - Layout::bonus_y) / Layout::row_height};
        if (y >= Layout::ai_y && y < Layout::ai_y + Layout::row_height) {
            if (x < Layout::people_x + Layout::pager_width) return {.ai = -1};
            if (x >= Layout::people_x + Layout::people_width - Layout::pager_width) return {.ai = 1};
        }
        if (!s.local && y >= Layout::delay_y && y < Layout::delay_y + Layout::row_height) {
            if (x < Layout::people_x + Layout::pager_width) return {.delay = -1};
            if (x >= Layout::people_x + Layout::people_width - Layout::pager_width) return {.delay = 1};
        }
        if (!s.local && y >= Layout::follow_y && y < Layout::follow_y + Layout::row_height) return {.manual = 5};
        return {};
    }
    if (x >= Layout::preview_x && x < Layout::preview_x + Layout::preview_width + 12) {
        if (y >= Layout::manual_y && y < Layout::manual_y + Layout::row_height) return {.manual = 1};
        if (y >= Layout::manual_bonus_y && y < Layout::manual_bonus_y + Layout::row_height) return {.manual = 2};
        if (!s.local && y >= Layout::dropped_y && y < Layout::dropped_y + Layout::row_height) return {.manual = 3};
        if (!s.local && y >= Layout::resync_y && y < Layout::resync_y + Layout::row_height) return {.manual = 4};
        if (s.host && y >= Layout::rng_y(s.local) && y < Layout::damage_y(s.local)) return {.manual = 6};
        if (s.host && y >= Layout::damage_y(s.local) && y < Layout::damage_y(s.local) + Layout::row_height)
            return {.manual = 7};
        return {};
    }
    if (x < Layout::list_x || x >= Layout::list_x + Layout::list_width) return {};
    if (s.mods_view) {
        if (y >= Layout::pager_y && y < Layout::pager_y + Layout::row_height) {
            if (x < Layout::list_x + Layout::pager_width) return {.page = -1};
            if (x >= Layout::list_x + Layout::list_width - Layout::pager_width) return {.page = 1};
            return {};
        }
        if (y < Layout::first_row_y)
            return {.all_mods = s.host && battle_rows(s) > 0 && y >= Layout::header_y &&
                                x >= Layout::list_x + Layout::list_width - Layout::toggle_size};
        const int row = (y - Layout::first_row_y) / Layout::row_height;
        const int index = s.mods_page * (Layout::visible_rows / Layout::mod_rows) + row / Layout::mod_rows;
        if (row >= Layout::visible_rows || index >= battle_rows(s)) return {};
        return {.mod = index, .info = x >= Layout::info_x && x < Layout::info_x + Layout::info_size};
    }
    if (y >= Layout::header_y && y < Layout::first_row_y)
        return {.sort = int(x < Layout::list_x + Layout::list_width - 80 ? MapSort::Name : MapSort::People)};
    if (y >= Layout::pager_y && y < Layout::pager_y + Layout::row_height) {
        if (!s.cooperative && people(s) > 4) return {};
        if (x < Layout::list_x + Layout::pager_width) return {.page = -1};
        if (x >= Layout::list_x + Layout::list_width - Layout::pager_width) return {.page = 1};
        return {};
    }
    if (y < Layout::first_row_y) return {};
    const int row = (y - Layout::first_row_y) / Layout::row_height;
    const int position = s.page * Layout::visible_rows + row;
    if (row >= Layout::visible_rows || position >= int(s.maps.size())) return {};
    return {.map = map_at(s, position)};
}

ModInfo::Info mod_info(const Screen &s, int index) {
    const Language l = s.language;
    ModInfo::Info info;
    if (index < 0 || index >= int(s.mods.size())) return info;
    const ModRow &mod = s.mods[std::size_t(index)];
    info.name = mod.name;
    info.description = mod.description;
    if (mod.kind == ModRow::Kind::Battle) {
        info.kind = ModInfo::Info::Kind::Battle;
        info.author = mod.author;
        info.depends = mod.depends;
        info.conflicts = mod.conflicts;
    }
    if (mod.on && mod.problem == ModRow::Problem::Missing)
        info.problem = text(l, L"This PC does not have it: its folder goes in mods beside the game",
                            L"На этом ПК его нет: его папка нужна в mods рядом с игрой");
    else if (mod.on && mod.problem == ModRow::Problem::Differs)
        info.problem = text(l, L"This PC's copy differs from the host's",
                            L"Копия на этом ПК отличается от копии хоста");
    else if (mod.on && mod.problem == ModRow::Problem::Conflict)
        info.problem = text(l, L"On with a mod it conflicts with: the battle cannot start",
                            L"Включён вместе с несовместимым модом: бой не начнётся");
    return info;
}

namespace {
std::wstring map_problem_text(const Screen &s) {
    const Language l = s.language;
    const MapProblem &p = s.map_problem;
    switch (p.kind) {
        case MapProblem::Kind::PackMissing:
            return text(l, L"This PC does not have the map mod ", L"\u041d\u0430 \u044d\u0442\u043e\u043c \u041f\u041a \u043d\u0435\u0442 \u043c\u043e\u0434\u0430 \u043a\u0430\u0440\u0442 ") + p.what +
                   text(l, L" (the Mods of Space Rangers HD or mods)", L" (\u043f\u0430\u043f\u043a\u0430 Mods \u0438\u0433\u0440\u044b \u0438\u043b\u0438 mods)");
        case MapProblem::Kind::PackDiffers:
            return text(l, L"Your map mod ", L"\u0412\u0430\u0448 \u043c\u043e\u0434 \u043a\u0430\u0440\u0442 ") + p.what +
                   text(l, L" differs from the host's", L" \u043e\u0442\u043b\u0438\u0447\u0430\u0435\u0442\u0441\u044f \u043e\u0442 \u043c\u043e\u0434\u0430 \u0445\u043e\u0441\u0442\u0430");
        case MapProblem::Kind::FilesMissing:
            return text(l, L"The map lacks files: ", L"\u041a\u0430\u0440\u0442\u0435 \u043d\u0435 \u0445\u0432\u0430\u0442\u0430\u0435\u0442 \u0444\u0430\u0439\u043b\u043e\u0432: ") + p.what +
                   (p.count > 1 ? std::wstring(text(l, L" and more", L" \u0438 \u0434\u0440\u0443\u0433\u0438\u0445")) : std::wstring());
        default: return {};
    }
}
}  // namespace

std::wstring status(const Screen &s) {
    const Language l = s.language;
    const MapRow *map = selected_row(s);
    const wchar_t *random_bonus = text(l, L" The shared bonus will be drawn at the start.",
                                         L" Бонус стороны будет выбран случайно при старте.");
    if (s.map_failed && (s.host || s.preparing))
        return text(l, L"Could not prepare the map files.", L"Не удалось подготовить файлы карты.");
    if (s.preparing && !s.loading) {
        if (s.host) return text(l, L"Waiting for players to verify the map...", L"Ждём проверки карты у игроков…");
        if (s.map_progress < 0) return text(l, L"Checking map files...", L"Проверяем файлы карты…");
        return text(l, L"Receiving map files ", L"Получаем файлы карты ") + std::to_wstring(s.map_progress) + L"%";
    }
    if (!s.conflicts.empty() && !s.loading)
        return text(l, L"The mods ", L"Моды «") + s.conflicts[0].first + text(l, L" and ", L"» и «") +
               s.conflicts[0].second +
               text(l, L" conflict: switch one off (battle mods here, personal ones in the settings)",
                    L"» несовместимы: выключите один (моды боя здесь, личные в настройках)");
    if (!s.host) {
        if (s.loading) return text(l, L"The host is loading the battle...", L"\u0425\u043e\u0441\u0442 \u0437\u0430\u0433\u0440\u0443\u0436\u0430\u0435\u0442 \u0431\u043e\u0439...");
        for (const ModRow &m : s.mods) {
            if (!m.on || m.problem == ModRow::Problem::None) continue;
            if (m.problem == ModRow::Problem::Missing)
                return text(l, L"This PC does not have the mod ", L"\u041d\u0430 \u044d\u0442\u043e\u043c \u041f\u041a \u043d\u0435\u0442 \u043c\u043e\u0434\u0430 ") + m.name +
                       text(l, L" (mods folder)", L" (\u043f\u0430\u043f\u043a\u0430 mods)");
            return text(l, L"Your mod ", L"\u0412\u0430\u0448 \u043c\u043e\u0434 ") + m.name +
                   text(l, L" differs from the host's", L" \u043e\u0442\u043b\u0438\u0447\u0430\u0435\u0442\u0441\u044f \u043e\u0442 \u043c\u043e\u0434\u0430 \u0445\u043e\u0441\u0442\u0430");
        }
        if ((!s.missing_map.empty() || s.map_differs) && !s.map_failed)
            return text(l, L"Receiving the map from the host: ", L"\u041f\u043e\u043b\u0443\u0447\u0430\u0435\u043c \u043a\u0430\u0440\u0442\u0443 \u043e\u0442 \u0445\u043e\u0441\u0442\u0430: ") +
                   std::to_wstring(std::max(0, s.map_progress)) + L"%";
        // The host gives a map mod's map with its files: the mod's name says what failed.
        if (s.map_problem.kind == MapProblem::Kind::PackMissing || s.map_problem.kind == MapProblem::Kind::PackDiffers)
            return map_problem_text(s);
        if (!s.missing_map.empty())
            return text(l, L"This PC does not have the map ", L"\u041d\u0430 \u044d\u0442\u043e\u043c \u041f\u041a \u043d\u0435\u0442 \u043a\u0430\u0440\u0442\u044b ") + s.missing_map;
        if (!map) return text(l, L"The host is choosing a map.", L"\u0425\u043e\u0441\u0442 \u0432\u044b\u0431\u0438\u0440\u0430\u0435\u0442 \u043a\u0430\u0440\u0442\u0443.");
        if (s.map_differs)
            return text(l, L"Your file of this map differs from the host's", L"\u0412\u0430\u0448 \u0444\u0430\u0439\u043b \u044d\u0442\u043e\u0439 \u043a\u0430\u0440\u0442\u044b \u043e\u0442\u043b\u0438\u0447\u0430\u0435\u0442\u0441\u044f \u043e\u0442 \u0444\u0430\u0439\u043b\u0430 \u0445\u043e\u0441\u0442\u0430");
        if (!map_fine(s)) return map_problem_text(s);
        if (map->capacity >= 0 && !offered(s, s.selected))
            return text(l, L"The map does not take everyone; the host is choosing another.",
                        L"\u041a\u0430\u0440\u0442\u0430 \u043d\u0435 \u0432\u043c\u0435\u0449\u0430\u0435\u0442 \u0432\u0441\u0435\u0445, \u0445\u043e\u0441\u0442 \u0432\u044b\u0431\u0438\u0440\u0430\u0435\u0442 \u0434\u0440\u0443\u0433\u0443\u044e.");
        const bool ready = s.you > 0 && s.you < people(s) && s.people[s.you].ready;
        if (shared_bonus_choices_differ(s))
            return std::wstring(ready ? text(l, L"You are ready.", L"Вы готовы.")
                                      : text(l, L"Press Ready when you are.", L"Нажмите «Готов», когда будете готовы.")) +
                   random_bonus;
        if (ready)
            return text(l, L"You are ready. Waiting for the host to start.", L"\u0412\u044b \u0433\u043e\u0442\u043e\u0432\u044b. \u0416\u0434\u0451\u043c, \u043a\u043e\u0433\u0434\u0430 \u0445\u043e\u0441\u0442 \u043d\u0430\u0447\u043d\u0451\u0442.");
        if (sides_coincide(s) && !s.cooperative)
            return text(l, L"Coinciding sides are drawn at the start. Press Ready when you are.",
                        L"\u0421\u043e\u0432\u043f\u0430\u0432\u0448\u0438\u0435 \u0441\u0442\u043e\u0440\u043e\u043d\u044b \u0440\u0430\u0441\u043f\u0440\u0435\u0434\u0435\u043b\u044f\u0442\u0441\u044f \u0441\u043b\u0443\u0447\u0430\u0439\u043d\u043e. \u041d\u0430\u0436\u043c\u0438\u0442\u0435 \"\u0413\u043e\u0442\u043e\u0432\".");
        return text(l, L"Press Ready when you are.", L"\u041d\u0430\u0436\u043c\u0438\u0442\u0435 \"\u0413\u043e\u0442\u043e\u0432\", \u043a\u043e\u0433\u0434\u0430 \u0431\u0443\u0434\u0435\u0442\u0435 \u0433\u043e\u0442\u043e\u0432\u044b.");
    }
    if (s.local) {
        if (!map) return text(l, L"Choose a map.", L"\u0412\u044b\u0431\u0435\u0440\u0438\u0442\u0435 \u043a\u0430\u0440\u0442\u0443.");
        if (map->capacity < 0) return text(l, L"Checking the map...", L"\u041f\u0440\u043e\u0432\u0435\u0440\u044f\u0435\u043c \u043a\u0430\u0440\u0442\u0443...");
        if (!map_fine(s)) return map_problem_text(s);
        if (!offered(s, s.selected))
            return text(l, L"The map has no side for the AI. Choose another.",
                        L"\u041d\u0430 \u044d\u0442\u043e\u0439 \u043a\u0430\u0440\u0442\u0435 \u043d\u0435\u0442 \u0441\u0442\u043e\u0440\u043e\u043d\u044b \u0434\u043b\u044f \u0418\u0418. \u0412\u044b\u0431\u0435\u0440\u0438\u0442\u0435 \u0434\u0440\u0443\u0433\u0443\u044e.");
        return text(l, L"The AI plays the other sides: start the battle.",
                    L"\u041e\u0441\u0442\u0430\u043b\u044c\u043d\u044b\u043c\u0438 \u0441\u0442\u043e\u0440\u043e\u043d\u0430\u043c\u0438 \u0438\u0433\u0440\u0430\u0435\u0442 \u0418\u0418, \u043c\u043e\u0436\u043d\u043e \u043d\u0430\u0447\u0438\u043d\u0430\u0442\u044c.");
    }
    if (map && !map_fine(s)) return map_problem_text(s);
    if (people(s) < 2) return text(l, L"Waiting for people: tell them the address below.", L"\u0416\u0434\u0451\u043c \u0438\u0433\u0440\u043e\u043a\u043e\u0432: \u0441\u043e\u043e\u0431\u0449\u0438\u0442\u0435 \u0438\u043c \u0430\u0434\u0440\u0435\u0441 \u043d\u0438\u0436\u0435.");
    if (!s.cooperative && people(s) > 4)
        return text(l, L"Too many players for classic teams: turn Cooperative on or remove players.",
                    L"\u0421\u043b\u0438\u0448\u043a\u043e\u043c \u043c\u043d\u043e\u0433\u043e \u0438\u0433\u0440\u043e\u043a\u043e\u0432: \u0432\u043a\u043b\u044e\u0447\u0438\u0442\u0435 \u043a\u043e\u043e\u043f\u0435\u0440\u0430\u0442\u0438\u0432\u043d\u044b\u0439 \u0440\u0435\u0436\u0438\u043c \u0438\u043b\u0438 \u0443\u043c\u0435\u043d\u044c\u0448\u0438\u0442\u0435 \u0441\u043e\u0441\u0442\u0430\u0432 \u043b\u043e\u0431\u0431\u0438.");
    if (people(s) > s.player_limit)
        return text(l, L"The lobby is over its player limit. Increase the limit or remove players.",
                    L"\u0412 \u043b\u043e\u0431\u0431\u0438 \u0438\u0433\u0440\u043e\u043a\u043e\u0432 \u0431\u043e\u043b\u044c\u0448\u0435 \u043b\u0438\u043c\u0438\u0442\u0430. \u0423\u0432\u0435\u043b\u0438\u0447\u044c\u0442\u0435 \u043b\u0438\u043c\u0438\u0442 \u0438\u043b\u0438 \u0443\u0434\u0430\u043b\u0438\u0442\u0435 \u0438\u0433\u0440\u043e\u043a\u043e\u0432.");
    if (!map) return text(l, L"Choose a map.", L"\u0412\u044b\u0431\u0435\u0440\u0438\u0442\u0435 \u043a\u0430\u0440\u0442\u0443.");
    if (map->capacity < 0) return text(l, L"Checking the map...", L"\u041f\u0440\u043e\u0432\u0435\u0440\u044f\u0435\u043c \u043a\u0430\u0440\u0442\u0443...");
    if (!map_fine(s)) return map_problem_text(s);
    if (!offered(s, s.selected))
        return text(l, L"The map takes up to ", L"\u041a\u0430\u0440\u0442\u0430 \u0432\u043c\u0435\u0449\u0430\u0435\u0442 \u0434\u043e ") + std::to_wstring(map->capacity) +
               text(l, L" people, the lobby has ", L" \u0438\u0433\u0440\u043e\u043a\u043e\u0432, \u0430 \u0432 \u043b\u043e\u0431\u0431\u0438 ") + std::to_wstring(people(s)) +
               text(l, L". Choose another.", L". \u0412\u044b\u0431\u0435\u0440\u0438\u0442\u0435 \u0434\u0440\u0443\u0433\u0443\u044e.");
    const bool ready = Lobby::clients_ready({{}, 0, s.people, {}});
    if (shared_bonus_choices_differ(s))
        return std::wstring(ready ? text(l, L"Everyone is ready.", L"Все готовы.")
                                  : text(l, L"Waiting for everyone to be ready.", L"Ждём, когда все будут готовы.")) +
               random_bonus;
    if (sides_coincide(s) && !s.cooperative && ready)
        return text(l, L"Everyone is ready. Coinciding sides are drawn at the start.", L"\u0412\u0441\u0435 \u0433\u043e\u0442\u043e\u0432\u044b. \u0421\u043e\u0432\u043f\u0430\u0432\u0448\u0438\u0435 \u0441\u0442\u043e\u0440\u043e\u043d\u044b \u0440\u0430\u0441\u043f\u0440\u0435\u0434\u0435\u043b\u044f\u0442\u0441\u044f \u0441\u043b\u0443\u0447\u0430\u0439\u043d\u043e \u043f\u0440\u0438 \u0441\u0442\u0430\u0440\u0442\u0435.");
    if (!ready) return text(l, L"Waiting for everyone to be ready.", L"Ждём, когда все будут готовы.");
    return text(l, L"Everyone is ready: start the battle.", L"\u0412\u0441\u0435 \u0433\u043e\u0442\u043e\u0432\u044b, \u043c\u043e\u0436\u043d\u043e \u043d\u0430\u0447\u0438\u043d\u0430\u0442\u044c.");
}

bool status_is_error(const Screen &s) {
    if (s.map_failed && (s.host || s.preparing)) return true;
    if (!s.host) {
        // While the host's map (a map mod's: with its files) comes, the map's problem is not one yet.
        const bool coming = (!s.missing_map.empty() || s.map_differs) && !s.map_failed;
        return !s.loading && (!mods_fine(s) || (!coming && !map_fine(s)) || ((!s.missing_map.empty() || s.map_differs) && s.map_failed));
    }
    const MapRow *map = selected_row(s);
    return (map && (!map_fine(s) || ((people(s) >= 2 || s.local) && map->capacity >= 0 && !offered(s, s.selected)))) ||
           (map && map_fine(s) && !mods_fine(s));
}

namespace {
// A mod's row: its name, its "i" and, but for the people's row (its "i" lists everyone's mods), its switch at the
// row's right, level with the name's letters: the window draws the buttons (none in tests: no button).
std::wstring mod_row(const Screen &s, const ModRow &mod, int x, int width, int y) {
    const bool problem = mod.on && mod.problem != ModRow::Problem::None;
    const bool person = mod.kind == ModRow::Kind::People;
    const uint32_t color = problem ? error_color() : person ? text_color() : mod.on ? selected_color() : s.host ? text_color() : disabled_color();
    const int info_x = x + width - Layout::toggle_size - 6 - Layout::info_size, name_width = info_x - x - 6;
    const auto name = fit_row(s, mod.name, name_width);
    std::wstring result = el(s, name.text, name.font, color, x, y, name_width, 0);
    result += row_button(s, info_x, y, Layout::info_size, info_bitmap());
    if (!person)
        result += row_button(s, x + width - Layout::toggle_size, y, Layout::toggle_size, toggle_bitmap(mod.on));
    return result;
}
}  // namespace

std::wstring hint_template(const Screen &s) {
    const Language l = s.language;
    std::wstring result = frame(px(s, Layout::width), px(s, Layout::content_height));
    result += el(s, s.local  ? text(l, L"Single player", L"\u041e\u0434\u0438\u043d\u043e\u0447\u043d\u0430\u044f \u0438\u0433\u0440\u0430")
                    : s.host ? std::wstring(text(l, L"Network battle: you are the host", L"\u0421\u0435\u0442\u0435\u0432\u043e\u0439 \u0431\u043e\u0439: \u0432\u044b \u0445\u043e\u0441\u0442")) +
                                   (s.locked ? text(l, L" (password)", L" (\u0441 \u043f\u0430\u0440\u043e\u043b\u0435\u043c)") : L"")
                             : text(l, L"Network battle", L"\u0421\u0435\u0442\u0435\u0432\u043e\u0439 \u0431\u043e\u0439"),
                 L"Font.2Ranger", text_color(), 0, Layout::title_y, Layout::width, 1);

    if (s.mods_view) {
        const bool any_on = std::any_of(s.mods.begin(), s.mods.begin() + battle_rows(s),
                                        [](const ModRow &m) { return m.on; });
        result += el(s, text(l, L"Battle mods", L"Моды боя"), L"Font.2Normal",
                     any_on ? selected_color() : s.host ? text_color() : disabled_color(),
                     Layout::list_x, Layout::header_y, Layout::list_width - Layout::toggle_size, 0);
        if (battle_rows(s))
            result += row_button(s, Layout::list_x + Layout::list_width - Layout::toggle_size,
                                 Layout::header_y, Layout::toggle_size, toggle_bitmap(any_on));
        constexpr int per_page = Layout::visible_rows / Layout::mod_rows;
        if (battle_rows(s) == 0)
            result += el(s, text(l, L"No mods: put them in mods beside the game", L"\u041c\u043e\u0434\u043e\u0432 \u043d\u0435\u0442: \u043f\u0430\u043f\u043a\u0430 mods \u0440\u044f\u0434\u043e\u043c \u0441 \u0438\u0433\u0440\u043e\u0439"),
                         L"Font.2Small", disabled_color(), Layout::list_x, Layout::first_row_y, Layout::list_width, 0);
        for (int i = 0; i < per_page && s.mods_page * per_page + i < battle_rows(s); ++i)
            result += mod_row(s, s.mods[std::size_t(s.mods_page * per_page + i)], Layout::list_x, Layout::list_width,
                              Layout::first_row_y + i * Layout::mod_rows * Layout::row_height);
        if (mods_page_count(s) > 1) {
            result += el(s, L"<", L"Font.2Normal", arrow_color(), Layout::list_x, Layout::pager_y, Layout::pager_width, 0);
            result += el(s, std::to_wstring(s.mods_page + 1) + L"/" + std::to_wstring(mods_page_count(s)), L"Font.2Small",
                         legend_color(), Layout::list_x + Layout::pager_width, Layout::pager_y,
                         Layout::list_width - 2 * Layout::pager_width, 1);
            result += el(s, L">", L"Font.2Normal", arrow_color(), Layout::list_x + Layout::list_width - Layout::pager_width,
                         Layout::pager_y, Layout::pager_width, 0);
        }
    }
    else {
        // Maps: the ones that do not take everyone are greyed and cannot be chosen. The headers choose the
        // order; the chosen one is in the selection's colour.
        const bool people_sort = by_people(s.sort);
        const std::wstring arrow = s.sort == MapSort::NameDesc || s.sort == MapSort::PeopleDesc ? L"↓" : L"↑";
        const std::wstring map_label = text(l, L"Map", L"Карта");
        const std::wstring people_label = text(l, L"People", L"Игроков");
        result += el(s, map_label,
                     L"Font.2Small", people_sort ? legend_color() : selected_color(),
                     Layout::list_x + 12, Layout::header_y, Layout::list_width - 92, 0);
        result += el(s, people_label,
                     L"Font.2Small", people_sort ? selected_color() : legend_color(),
                     Layout::list_x + Layout::list_width - 80, Layout::header_y, 80, 2);
        // Verdana has no arrow glyphs. Place the symbol alongside the measured heading.
        const auto &heading = people_sort ? people_label : map_label;
        const int heading_width = s.text_width
            ? int(std::ceil(s.text_width(heading, sized_font(s, L"Font.2Small").c_str()) / s.scale))
            : int(heading.size()) * 8;
        const int arrow_x = people_sort ? Layout::list_x + Layout::list_width - heading_width - 20
                                        : Layout::list_x + 12 + heading_width + 2;
        result += el(s, arrow, L"Font.Arrows", selected_color(), arrow_x, Layout::header_y - 1, 18, 1);
        const int first = s.page * Layout::visible_rows;
        for (int row = 0; row < Layout::visible_rows && first + row < int(s.maps.size()); ++row) {
            const int index = map_at(s, first + row);
            const MapRow &map = s.maps[index];
            const uint32_t color = !offered(s, index) ? disabled_color() : index == s.selected ? selected_color() : text_color();
            const int y = Layout::first_row_y + row * Layout::row_height;
            const auto row_text = fit_row(s, (index == s.selected ? L"> " : L"  ") + map.name, Layout::list_width - Layout::capacity_width);
            result += el(s, row_text.text, row_text.font, color, Layout::list_x, y, Layout::list_width - Layout::capacity_width, 0);
            const std::wstring capacity = map.capacity > 0 ? std::to_wstring(map.capacity) : map.capacity == 0 ? L"-" : L"..";
            result += el(s, capacity, L"Font.2Small", color, Layout::list_x + Layout::list_width - Layout::capacity_width, y,
                         Layout::capacity_width, 2);
        }
        if (page_count(s) > 1 && (s.cooperative || people(s) <= 4)) {
            result += el(s, L"<", L"Font.2Normal", arrow_color(), Layout::list_x, Layout::pager_y, Layout::pager_width, 0);
            result += el(s, std::to_wstring(s.page + 1) + L"/" + std::to_wstring(page_count(s)), L"Font.2Small",
                         legend_color(), Layout::list_x + Layout::pager_width, Layout::pager_y,
                         Layout::list_width - 2 * Layout::pager_width, 1);
            result += el(s, L">", L"Font.2Normal", arrow_color(), Layout::list_x + Layout::list_width - Layout::pager_width,
                         Layout::pager_y, Layout::pager_width, 0);
        }
    }

    // The lobby's map.
    const MapRow *map = selected_row(s);
    if (map && s.preview.width > 0) {
        result += L"|_POS:" + std::to_wstring(px(s, Layout::preview_x) + (px(s, Layout::preview_width) - s.preview.width) / 2) +
                  L":" + std::to_wstring(px(s, Layout::preview_y) + (px(s, Layout::preview_height) - s.preview.height) / 2) +
                  L"|_BITMAP:MapPreview:B";
    }
    else if (map) {
        result += el(s, text(l, L"No preview", L"\u041d\u0435\u0442 \u0438\u0437\u043e\u0431\u0440\u0430\u0436\u0435\u043d\u0438\u044f"), L"Font.2Small", legend_color(), Layout::preview_x,
                     Layout::preview_y + Layout::preview_height / 2 - Layout::row_height / 2, Layout::preview_width, 1);
    }
    if (map || !s.missing_map.empty()) {
        const std::wstring &name = map ? map->name : s.missing_map;
        constexpr int width = Layout::preview_width + 12;
        constexpr auto font = L"Font.2Normal";
        std::size_t split = name.size();
        if (s.text_width) {
            const auto drawn = sized_font(s, font);
            const int room = px(s, width - 6);
            while (split > 0 && s.text_width(name.substr(0, split), drawn.c_str()) > room) --split;
            if (split < name.size()) {
                const auto space = name.rfind(L' ', split);
                if (space != std::wstring::npos && space > 0) split = space;
            }
        }
        result += el(s, name.substr(0, split), font, selected_color(), Layout::preview_x, Layout::caption_y, width, 0);
        if (const auto next = name.find_first_not_of(L' ', split); next != std::wstring::npos)
            result += el(s, fit(s, name.substr(next), font, width), font, selected_color(), Layout::preview_x,
                         Layout::caption_y + Layout::row_height, width, 0);
    }
    if (map) {
        const std::wstring info = map->capacity > 0 ? text(l, L"People: up to ", L"\u0418\u0433\u0440\u043e\u043a\u043e\u0432: \u0434\u043e ") + std::to_wstring(map->capacity)
                                  : map->capacity == 0 ? std::wstring(text(l, L"Cannot be read", L"\u041a\u0430\u0440\u0442\u0430 \u043d\u0435 \u0447\u0438\u0442\u0430\u0435\u0442\u0441\u044f"))
                                                       : std::wstring(text(l, L"People: ...", L"\u0418\u0433\u0440\u043e\u043a\u043e\u0432: ..."));
        result += el(s, info, L"Font.2Small", text_color(), Layout::preview_x, Layout::map_info_y, Layout::preview_width + 12, 0);
    }

    // Direct robot control: the host switches it (and its bonus), the others see it.
    {
        const uint32_t color = s.host ? selected_color() : text_color();
        const int width = Layout::preview_width + 12;
        const std::wstring on = text(l, L"on", L"\u0432\u043a\u043b"), off = text(l, L"off", L"\u0432\u044b\u043a\u043b");
        result += el(s, fit(s, text(l, L"Robot control: ", L"\u0412\u0445\u043e\u0434 \u0432 \u0440\u043e\u0431\u043e\u0442\u0430: ") + (s.manual_control ? on : off),
                                   L"Font.2Small", width),
                     L"Font.2Small", color, Layout::preview_x, Layout::manual_y, width, 0);
        result += el(s, fit(s, text(l, L"Manual control bonus: ", L"Бонус в ручном управлении: ") + (s.manual_bonus ? on : off),
                                   L"Font.2Small", width),
                     L"Font.2Small", s.manual_control ? color : disabled_color(), Layout::preview_x,
                     Layout::manual_bonus_y, width, 0);
    }

    // A dropped person's side: the AI plays it, or it gets no orders until they are back.
    if (!s.local) {
        const int width = Layout::preview_width + 12;
        result += el(s, fit(s, s.dropped_ai ? text(l, L"Dropped player: AI plays", L"\u0412\u044b\u043b\u0435\u0442\u0435\u0432\u0448\u0438\u0439: \u0438\u0433\u0440\u0430\u0435\u0442 \u0418\u0418")
                                            : text(l, L"Dropped player: no orders", L"\u0412\u044b\u043b\u0435\u0442\u0435\u0432\u0448\u0438\u0439: \u0431\u0435\u0437 \u043f\u0440\u0438\u043a\u0430\u0437\u043e\u0432"),
                            L"Font.2Small", width),
                     L"Font.2Small", s.host ? selected_color() : text_color(), Layout::preview_x, Layout::dropped_y, width, 0);
        result += el(s, fit(s, s.auto_resync ? text(l, L"Desync: repaired", L"Рассинхрон: исправлять")
                                             : text(l, L"Desync: reported only", L"Рассинхрон: только сообщать"),
                            L"Font.2Small", width),
                     L"Font.2Small", s.host ? selected_color() : text_color(), Layout::preview_x, Layout::resync_y, width, 0);
    }

    {
        const int width = Layout::preview_width + 12;
        const auto color = s.host ? selected_color() : text_color();
        const std::wstring generator = text(l, L"Random generator: ", L"Случайные числа: ");
        const std::wstring damage = text(l, L"Status damage: ", L"Урон статусов: ");
        result += el(s, fit(s, generator + (s.legacy_rng ? L"LegacyCRT" : L"ParkMiller"), L"Font.2Small", width),
                     L"Font.2Small", color, Layout::preview_x, Layout::rng_y(s.local), width, 0);
        result += el(s, fit(s, damage + (s.original_damage ? text(l, L"Original", L"Оригинал")
                                                           : text(l, L"Corrected", L"Исправлен")), L"Font.2Small", width),
                     L"Font.2Small", color, Layout::preview_x, Layout::damage_y(s.local), width, 0);
    }

    // People, under the columns' names.
    result += el(s, text(l, L"People", L"\u0418\u0433\u0440\u043e\u043a\u0438"), L"Font.2Normal", text_color(), Layout::people_x, Layout::people_title_y,
                 Layout::side_column, 0);
    result += el(s, text(l, L"Side", L"\u0421\u0442\u043e\u0440\u043e\u043d\u0430"), L"Font.2Mini", legend_color(), Layout::people_x + Layout::side_column,
                 Layout::people_title_y, Layout::side_width, 1);
    result += el(s, text(l, L"Bonus", L"\u0411\u043e\u043d\u0443\u0441"), L"Font.2Mini", legend_color(), Layout::people_x + Layout::bonus_column,
                 Layout::people_title_y, Layout::bonus_width, 0);
    if (!s.local)
        result += el(s, text(l, L"Ping", L"\u041f\u0438\u043d\u0433"), L"Font.2Mini", legend_color(), Layout::people_x + Layout::ping_column,
                     Layout::people_title_y, Layout::ping_width, 0);
    if (!s.local && people_page_count(s) > 1) {
        result += el(s, std::to_wstring(s.people_page + 1) + L"/" + std::to_wstring(people_page_count(s)), L"Font.2Mini",
                     legend_color(), Layout::people_x + Layout::people_width - 2 * Layout::people_pager_width,
                     Layout::people_title_y, 2 * Layout::people_pager_width, 1);
        result += el(s, s.people_page > 0 ? L"↑" : L"", L"Font.2Normal", s.people_page > 0 ? selected_color() : disabled_color(),
                     Layout::people_pager_x, Layout::people_title_y,
                     Layout::people_pager_width, 1);
        result += el(s, s.people_page + 1 < people_page_count(s) ? L"↓" : L"", L"Font.2Normal",
                     s.people_page + 1 < people_page_count(s) ? selected_color() : disabled_color(),
                     Layout::people_pager_x, Layout::people_pager_down_y,
                     Layout::people_pager_width, 1);
    }
    // Four visible rows at a time; the page arrows expose all 16 lobby slots.
    for (int row = 0; row < (s.local ? people(s) : Layout::people_visible_rows); ++row) {
        const int i = s.people_page * Layout::people_visible_rows + row;
        const int y = Layout::people_y + row * Layout::row_height;
        if (i >= people(s)) {
            if (i < s.player_limit)
                result += el(s, text(l, L"free", L"\u0441\u0432\u043e\u0431\u043e\u0434\u043d\u043e"), L"Font.2Small", disabled_color(), Layout::people_x, y, 100, 0);
            continue;
        }
        const Lobby::Person &p = s.people[i];
        if (s.host && i == s.kick_asked && i > 0) {
            // "Rover  Send away?  Yes  No"
            const std::wstring who = !p.name.empty() ? p.name : text(l, L"Player ", L"\u0418\u0433\u0440\u043e\u043a ") + std::to_wstring(i + 1);
            result += el(s, fit(s, who, L"Font.2Small", Layout::side_column - 4), L"Font.2Small", text_color(), Layout::people_x, y,
                         Layout::side_column - 4, 0);
            result += el(s, text(l, L"Send away?", L"\u0412\u044b\u0433\u043d\u0430\u0442\u044c?"), L"Font.2Small", error_color(),
                         Layout::people_x + Layout::side_column, y, Layout::side_width, 1);
            result += el(s, text(l, L"Yes", L"\u0414\u0430"), L"Font.2Normal", error_color(), Layout::people_x + Layout::bonus_column, y,
                         Layout::bonus_width, 1);
            result += el(s, text(l, L"No", L"\u041d\u0435\u0442"), L"Font.2Normal", selected_color(), Layout::people_x + Layout::ready_column,
                         y, Layout::people_width - Layout::ready_column, 1);
            continue;
        }
        const std::wstring name = !p.name.empty() ? p.name
                                  : i == 0     ? std::wstring(text(l, L"Host", L"\u0425\u043e\u0441\u0442"))
                                               : text(l, L"Player ", L"\u0418\u0433\u0440\u043e\u043a ") + std::to_wstring(i + 1);
        const uint32_t color = i == s.you ? selected_color() : text_color();
        result += el(s, fit(s, name, L"Font.2Small", Layout::side_column - 4), L"Font.2Small", color, Layout::people_x, y,
                     Layout::side_column - 4, 0);
        // The chosen side by its faction, in its colour; none chosen: any (the start gives a free one).
        const std::wstring side = p.side ? std::wstring(Factions::name(p.side, l == Language::Russian))
                                         : std::wstring(text(l, L"Any", L"\u041b\u044e\u0431\u0430\u044f"));
        const uint32_t side_color = p.side ? Factions::colour(p.side) : text_color();
        constexpr int arrow = Layout::side_arrow;
        if (i == s.you) {
            result += el(s, L"<", L"Font.2Normal", selected_color(), Layout::people_x + Layout::side_column, y, arrow, 1);
            result += el(s, L">", L"Font.2Normal", selected_color(),
                         Layout::people_x + Layout::side_column + Layout::side_width - arrow, y, arrow, 1);
        }
        result += el(s, side, L"Font.2Small", side_color, Layout::people_x + Layout::side_column + arrow, y,
                     Layout::side_width - 2 * arrow, 1);
        result += el(s, fit(s, p.bonus == BattleChoice::Bonus::None ? std::wstring(L"-") : bonus_label(l, p.bonus), L"Font.2Small",
                            Layout::bonus_width),
                     L"Font.2Small", color, Layout::people_x + Layout::bonus_column, y, Layout::bonus_width, 0);
        // The round trip to the host, as the host measures it: green while the shortest delay copes.
        if (i > 0) {
            const std::wstring ping = p.ping >= 0 ? std::to_wstring(p.ping) + text(l, L" ms", L" \u043c\u0441") : std::wstring(L"...");
            const uint32_t ping_color = p.ping < 0 ? legend_color() : p.ping < 120 ? ready_color() : p.ping < 220 ? slow_color() : error_color();
            result += el(s, ping, L"Font.2Small", ping_color, Layout::people_x + Layout::ping_column, y, Layout::ping_width, 0);
        }
        if (s.local) continue;  // nobody to wait for
        const wchar_t *ready = i == 0     ? text(l, L"host", L"\u0445\u043e\u0441\u0442")
                               : p.ready ? text(l, L"ready", L"\u0433\u043e\u0442\u043e\u0432")
                                         : text(l, L"wait", L"\u0436\u0434\u0451\u043c");
        result += el(s, ready, L"Font.2Small", i > 0 && p.ready ? ready_color() : legend_color(),
                     Layout::people_x + Layout::ready_column, y, Layout::people_width - Layout::ready_column, 0);
    }

    if (!s.local) {
        if (s.host)
            result += el(s, L"<", L"Font.2Normal", s.player_limit > 2 ? selected_color() : disabled_color(), Layout::people_x,
                         Layout::player_limit_y, Layout::pager_width, 0);
        result += el(s, text(l, L"Maximum players (host included): ", L"\u041c\u0430\u043a\u0441. \u0438\u0433\u0440\u043e\u043a\u043e\u0432 (\u0441 \u0445\u043e\u0441\u0442\u043e\u043c): ") +
                         std::to_wstring(s.player_limit), L"Font.2Small", s.host ? selected_color() : text_color(),
                     Layout::people_x + (s.host ? Layout::pager_width : 0), Layout::player_limit_y,
                     Layout::people_width - (s.host ? 2 * Layout::pager_width : 0), 1);
        if (s.host)
            result += el(s, L">", L"Font.2Normal", s.player_limit < Lobby::max_people ? selected_color() : disabled_color(),
                         Layout::people_x + Layout::people_width - Layout::pager_width, Layout::player_limit_y,
                         Layout::pager_width, 0);
        result += el(s, std::wstring(text(l, L"Cooperative mode: ", L"\u041a\u043e\u043e\u043f\u0435\u0440\u0430\u0442\u0438\u0432\u043d\u044b\u0439 \u0440\u0435\u0436\u0438\u043c: ")) +
                         (s.cooperative ? text(l, L"on", L"\u0432\u043a\u043b") : text(l, L"off", L"\u0432\u044b\u043a\u043b")),
                     L"Font.2Small", s.host ? selected_color() : text_color(), Layout::people_x, Layout::cooperative_y, Layout::people_width, 1);
    }

    // This person's bonus and the host's AI economy.
    result += el(s, text(l, L"Your bonus:", L"\u0412\u0430\u0448 \u0431\u043e\u043d\u0443\u0441:"), L"Font.2Small", text_color(), Layout::people_x,
                 Layout::bonus_title_y, Layout::people_width, 0);
    const auto mine = s.you >= 0 && s.you < people(s) ? s.people[s.you].bonus : BattleChoice::Bonus::None;
    for (int i = 0; i < 3; ++i) {
        const auto bonus = static_cast<BattleChoice::Bonus>(i);
        const int y = Layout::bonus_y + i * Layout::row_height;
        constexpr int label_x = Layout::people_x + Layout::toggle_size + 6;
        result += row_button(s, Layout::people_x, y, Layout::toggle_size, toggle_bitmap(bonus == mine));
        result += el(s, bonus_label(l, bonus), L"Font.2Small", selected_color(),
                     label_x, y, Layout::people_x + 160 - label_x, 0);
        result += el(s, bonus_effect(l, bonus), L"Font.2Small", legend_color(), Layout::people_x + 160, y,
                     Layout::people_width - 160, 0);
    }
    if (s.host) {
        result += el(s, L"<", L"Font.2Normal", selected_color(), Layout::people_x, Layout::ai_y, Layout::pager_width, 0);
        result += el(s, L">", L"Font.2Normal", selected_color(), Layout::people_x + Layout::people_width - Layout::pager_width,
                     Layout::ai_y, Layout::pager_width, 0);
    }
    result += el(s, ai_label(l, s.ai_resources), L"Font.2Small", text_color(), Layout::people_x + Layout::pager_width,
                 Layout::ai_y, Layout::people_width - 2 * Layout::pager_width, 1);
    if (!s.local) {  // a network's: the delay, and the address others join at
        // The battle's delay between an order and its execution: the host's choice, auto by the pings.
        if (s.host) {
            result += el(s, L"<", L"Font.2Normal", selected_color(), Layout::people_x, Layout::delay_y, Layout::pager_width, 0);
            result += el(s, L">", L"Font.2Normal", selected_color(), Layout::people_x + Layout::people_width - Layout::pager_width,
                         Layout::delay_y, Layout::pager_width, 0);
        }
        result += el(s, delay_label(l, s.delay, auto_delay_ms(s)), L"Font.2Small", text_color(), Layout::people_x + Layout::pager_width,
                     Layout::delay_y, Layout::people_width - 2 * Layout::pager_width, 1);
        result += el(s, s.delay_follows ? text(l, L"In the battle: follows the pings", L"\u0412 \u0431\u043e\u044e: \u043f\u043e\u0434\u0441\u0442\u0440\u0430\u0438\u0432\u0430\u0435\u0442\u0441\u044f \u043f\u043e\u0434 \u043f\u0438\u043d\u0433")
                                        : text(l, L"In the battle: stays", L"\u0412 \u0431\u043e\u044e: \u043d\u0435 \u043c\u0435\u043d\u044f\u0435\u0442\u0441\u044f"),
                     L"Font.2Small", s.host ? selected_color() : text_color(), Layout::people_x + Layout::pager_width, Layout::follow_y,
                     Layout::people_width - 2 * Layout::pager_width, 1);

        result += el(s, s.host ? text(l, L"Join at:", L"\u0410\u0434\u0440\u0435\u0441:") : text(l, L"Host:", L"\u0425\u043e\u0441\u0442:"),
                     L"Font.2Small", text_color(), Layout::people_x, Layout::address_y, Layout::address_label_width, 0);
        // The host's addresses, a line each ("a:p, b:p").
        std::wstring_view addresses = s.address;
        for (int line = 0; !addresses.empty() && line < Layout::address_rows; ++line) {
            const auto comma = addresses.find(L", ");
            result += el(s, std::wstring(addresses.substr(0, comma)), L"Font.2Normal", selected_color(),
                         Layout::people_x + Layout::address_label_width, Layout::address_y + line * Layout::row_height,
                         Layout::people_width - Layout::address_label_width, 0);
            addresses = comma == std::wstring_view::npos ? std::wstring_view{} : addresses.substr(comma + 2);
        }
        // Personal mods: the host's switch and who plays with what.
        for (const PersonalRow &row : personal_rows(s))
            result += mod_row(s, s.mods[std::size_t(row.mod)], Layout::people_x, Layout::people_width, row.y);
    }

    result += el(s, status(s), L"Font.2Small", status_is_error(s) ? error_color() : text_color(), Layout::list_x,
                 Layout::status_y, Layout::width - 2 * Layout::list_x, 0);
    const std::wstring arrows = s.mods_view ? text(l, L"Arrows: page.", L"\u0421\u0442\u0440\u0435\u043b\u043a\u0438: \u0441\u0442\u0440\u0430\u043d\u0438\u0446\u0430.")
                                            : text(l, L"Arrows: map.", L"\u0421\u0442\u0440\u0435\u043b\u043a\u0438: \u043a\u0430\u0440\u0442\u0430.");
    result += el(s, s.local  ? arrows + text(l, L" S: side. 1-3: bonus. M: mods. Enter: start. Esc: leave",
                                             L" S: \u0441\u0442\u043e\u0440\u043e\u043d\u0430. 1-3: \u0431\u043e\u043d\u0443\u0441. M: \u043c\u043e\u0434\u044b. Enter: \u043d\u0430\u0447\u0430\u0442\u044c. Esc: \u0432\u044b\u0439\u0442\u0438")
                    : s.host ? arrows + text(l, L" S: side. 1-3: bonus. P: password. Enter: start. Esc: leave. Click a name: send away",
                                             L" S: \u0441\u0442\u043e\u0440\u043e\u043d\u0430. 1-3: \u0431\u043e\u043d\u0443\u0441. P: \u043f\u0430\u0440\u043e\u043b\u044c. Enter: \u043d\u0430\u0447\u0430\u0442\u044c. Esc: \u0432\u044b\u0439\u0442\u0438. \u041a\u043b\u0438\u043a \u043f\u043e \u043d\u0438\u043a\u0443: \u0432\u044b\u0433\u043d\u0430\u0442\u044c")
                             : arrows + text(l, L" S: side. 1-3: bonus. Enter: ready. Esc: leave.",
                                               L" S: сторона. 1-3: бонус. Enter: готов. Esc: выйти."),
                 L"Font.2Small", legend_color(), Layout::list_x, Layout::legend_y, Layout::width - 2 * Layout::list_x, 0);

    std::wstring primary;
    bool enabled = true;
    if (s.host) {
        primary = text(l, L"( Start )", L"( \u041d\u0430\u0447\u0430\u0442\u044c )");
        enabled = !s.preparing && can_start(s);
    }
    else {
        const bool ready = s.you > 0 && s.you < people(s) && s.people[s.you].ready;
        primary = ready ? text(l, L"( Not ready )", L"( \u041d\u0435 \u0433\u043e\u0442\u043e\u0432 )") : text(l, L"( Ready )", L"( \u0413\u043e\u0442\u043e\u0432 )");
        enabled = !s.loading && !s.map_failed && s.missing_map.empty() && !s.map_differs && offered(s, s.selected) && mods_fine(s) &&
                  map_fine(s);
    }
    int on = 0;
    for (int i = 0; i < battle_rows(s); ++i) on += s.mods[std::size_t(i)].on ? 1 : 0;  // battle mods (not the switch)
    if (s.host) result += el(s, s.mods_view ? std::wstring(text(l, L"( Maps )", L"( \u041a\u0430\u0440\u0442\u044b )"))
                                : text(l, L"( Mods: ", L"( \u041c\u043e\u0434\u044b: ") + std::to_wstring(on) + L" )",
                 L"Font.2Normal", mods_fine(s) ? selected_color() : error_color(), button_x(s, Button::Mods), Layout::buttons_y,
                 Layout::button_width, 1);
    if (s.host && !s.local)
        result += el(s, text(l, L"( Password )", L"( Пароль )"), L"Font.2Normal", selected_color(), button_x(s, Button::Password),
                     Layout::buttons_y, Layout::button_width, 1);
    result += el(s, primary, L"Font.2Normal", enabled ? selected_color() : disabled_color(), button_x(s, Button::Primary),
                 Layout::buttons_y, Layout::button_width, 1);
    result += el(s, text(l, L"( Leave )", L"( \u0412\u044b\u0439\u0442\u0438 )"), L"Font.2Normal", selected_color(), button_x(s, Button::Leave),
                 Layout::buttons_y, Layout::button_width, 1);
    // The lines are centred on their place; the window makes their bitmaps (none in tests: no line). Without a
    // network nothing is under the AI's economy: no line there.
    for (std::size_t i = 0; i < separators().size(); ++i) {
        if (s.local && (i == 5 || i == 8)) continue;
        const Line &line = separators()[i];
        result += L"|_POS:" + std::to_wstring(px(s, line.x) - (line.vertical ? 1 : 0)) + L":" +
                  std::to_wstring(px(s, line.y) - (line.vertical ? 0 : 1)) + L"|_BITMAP:" + line_bitmap(int(i)) + L":B";
    }
    return result;
}

int join_hit(int x, int y) {
    if (y < JoinLayout::buttons_y || y >= JoinLayout::buttons_y + Layout::row_height) return 0;
    if (x >= JoinLayout::connect_x && x < JoinLayout::connect_x + JoinLayout::button_width) return 1;
    if (x >= JoinLayout::back_x && x < JoinLayout::back_x + JoinLayout::button_width) return -1;
    return 0;
}

int join_hit(const JoinScreen &s, int x, int y) {
    if (!s.rooms_shown) return join_hit(x, y);
    const int first = JoinLayout::rooms_y + JoinLayout::room_step;  // under the header row
    const int row = (y - first) / JoinLayout::room_step;
    if (y >= first && row < int(std::min<std::size_t>(s.rooms.size(), JoinLayout::max_rooms)) && x >= 40 &&
        x < JoinLayout::width - 40)
        return 100 + row;
    return join_hit(x, y - JoinLayout::rooms_height);
}

std::wstring join_error_text(Language l, JoinError error) {
    switch (error) {
        case JoinError::BadAddress:
            return text(l, L"Type an address such as 192.168.1.5 or 192.168.1.5:27960",
                        L"\u0412\u0432\u0435\u0434\u0438\u0442\u0435 \u0430\u0434\u0440\u0435\u0441 \u0432\u0438\u0434\u0430 192.168.1.5 \u0438\u043b\u0438 192.168.1.5:27960");
        case JoinError::Unreachable:
            return text(l, L"Nobody answers at this address", L"\u041f\u043e \u044d\u0442\u043e\u043c\u0443 \u0430\u0434\u0440\u0435\u0441\u0443 \u043d\u0438\u043a\u0442\u043e \u043d\u0435 \u043e\u0442\u0432\u0435\u0447\u0430\u0435\u0442");
        case JoinError::Full: return text(l, L"The lobby is full", L"\u041b\u043e\u0431\u0431\u0438 \u0437\u0430\u043f\u043e\u043b\u043d\u0435\u043d\u043e");
        case JoinError::Version:
            return text(l, L"The host has another version of the game", L"\u0423 \u0445\u043e\u0441\u0442\u0430 \u0434\u0440\u0443\u0433\u0430\u044f \u0432\u0435\u0440\u0441\u0438\u044f \u0438\u0433\u0440\u044b");
        case JoinError::Build:
            return text(l, L"The host has another build of Planetary Battles Online", L"\u0423 \u0445\u043e\u0441\u0442\u0430 \u0434\u0440\u0443\u0433\u0430\u044f \u0441\u0431\u043e\u0440\u043a\u0430 Planetary Battles Online");
        case JoinError::Data:
            return text(l, L"Your Space Rangers HD files differ from the host's", L"\u0412\u0430\u0448\u0438 \u0444\u0430\u0439\u043b\u044b Space Rangers HD \u043e\u0442\u043b\u0438\u0447\u0430\u044e\u0442\u0441\u044f \u043e\u0442 \u0445\u043e\u0441\u0442\u0430");
        case JoinError::Name: return text(l, L"This name is already taken", L"\u0422\u0430\u043a\u043e\u0439 \u043d\u0438\u043a \u0443\u0436\u0435 \u0437\u0430\u043d\u044f\u0442");
        case JoinError::Started: return text(l, L"The battle has already started", L"\u0411\u043e\u0439 \u0443\u0436\u0435 \u043d\u0430\u0447\u0430\u043b\u0441\u044f");
        case JoinError::HostLeft: return text(l, L"The host closed the lobby", L"\u0425\u043e\u0441\u0442 \u0437\u0430\u043a\u0440\u044b\u043b \u043b\u043e\u0431\u0431\u0438");
        case JoinError::Lost: return text(l, L"The connection was lost", L"\u0421\u0432\u044f\u0437\u044c \u0441 \u0445\u043e\u0441\u0442\u043e\u043c \u043f\u043e\u0442\u0435\u0440\u044f\u043d\u0430");
        case JoinError::Busy:
            return text(l, L"Cannot open a lobby: is another one running on this PC?",
                        L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u043e\u0442\u043a\u0440\u044b\u0442\u044c \u043b\u043e\u0431\u0431\u0438: \u0432\u043e\u0437\u043c\u043e\u0436\u043d\u043e, \u043e\u043d\u043e \u0443\u0436\u0435 \u043e\u0442\u043a\u0440\u044b\u0442\u043e \u043d\u0430 \u044d\u0442\u043e\u043c \u041f\u041a");
        case JoinError::Password:
            return text(l, L"The host's lobby wants its password", L"\u0425\u043e\u0441\u0442\u0443 \u043d\u0443\u0436\u0435\u043d \u043f\u0430\u0440\u043e\u043b\u044c \u043b\u043e\u0431\u0431\u0438");
        case JoinError::Kicked: return text(l, L"The host sent you away from the lobby", L"\u0425\u043e\u0441\u0442 \u0432\u044b\u0433\u043d\u0430\u043b \u0432\u0430\u0441 \u0438\u0437 \u043b\u043e\u0431\u0431\u0438");
        case JoinError::None: break;
    }
    return {};
}

std::wstring join_template(const JoinScreen &s) {
    const Language l = s.language;
    const int dy = s.rooms_shown ? JoinLayout::rooms_height : 0;  // the address and buttons under the rooms
    std::wstring result = frame(px(s.scale, JoinLayout::width), px(s.scale, JoinLayout::content_height + dy));
    result += el(s.scale, text(l, L"Join a network battle", L"\u041f\u043e\u0434\u043a\u043b\u044e\u0447\u0438\u0442\u044c\u0441\u044f \u043a \u0431\u043e\u044e"), L"Font.2Ranger", text_color(), 0,
                           Layout::title_y, JoinLayout::width, 1);
    if (s.rooms_shown) {
        result += el(s.scale, text(l, L"Rooms on the internet (click one to join):", L"\u041a\u043e\u043c\u043d\u0430\u0442\u044b \u0432 \u0438\u043d\u0442\u0435\u0440\u043d\u0435\u0442\u0435 (\u0449\u0451\u043b\u043a\u043d\u0438\u0442\u0435, \u0447\u0442\u043e\u0431\u044b \u0432\u043e\u0439\u0442\u0438):"),
                     L"Font.2Small", text_color(), 40, 70, JoinLayout::width - 80, 0);
        const std::size_t shown = std::min<std::size_t>(s.rooms.size(), JoinLayout::max_rooms);
        const auto cell = [&](const std::wstring &value, const wchar_t *font, uint32_t color, int x, int right, int y) {
            result += el(s.scale, value, font, color, x, y, right - x - 6, 0);
        };
        if (shown) {
            using J = JoinLayout;
            const int y = J::rooms_y;
            cell(text(l, L"Name", L"\u041d\u0438\u043a"), L"Font.2Small", legend_color(), J::room_name_x, J::room_map_x, y);
            cell(text(l, L"Map", L"\u041a\u0430\u0440\u0442\u0430"), L"Font.2Small", legend_color(), J::room_map_x, J::room_people_x, y);
            cell(text(l, L"Players", L"\u0418\u0433\u0440\u043e\u043a\u043e\u0432"), L"Font.2Small", legend_color(), J::room_people_x,
                 J::room_password_x, y);
            cell(text(l, L"Password", L"\u041f\u0430\u0440\u043e\u043b\u044c"), L"Font.2Small", legend_color(), J::room_password_x,
                 J::room_created_x, y);
            cell(text(l, L"Made", L"\u0421\u043e\u0437\u0434\u0430\u043d\u0430"), L"Font.2Small", legend_color(), J::room_created_x,
                 J::width - 30, y);
        }
        for (std::size_t i = 0; i < shown; ++i) {
            using J = JoinLayout;
            const RoomRow &r = s.rooms[i];
            const int y = J::rooms_y + int(i + 1) * J::room_step;
            const uint32_t color = s.connecting ? disabled_color() : selected_color();
            cell(r.host, L"Font.2Small", color, J::room_name_x, J::room_map_x, y);
            cell(r.map, L"Font.2Small", color, J::room_map_x, J::room_people_x, y);
            cell(r.people, L"Font.2Small", color, J::room_people_x, J::room_password_x, y);
            cell(r.locked ? text(l, L"yes", L"\u0435\u0441\u0442\u044c") : text(l, L"no", L"\u043d\u0435\u0442"), L"Font.2Small", color,
                 J::room_password_x, J::room_created_x, y);
            cell(r.created, L"Font.2Small", color, J::room_created_x, J::width - 30, y);
        }
        if (!shown)
            result += el(s.scale, !s.searched ? text(l, L"Looking for rooms...", L"\u0418\u0449\u0435\u043c \u043a\u043e\u043c\u043d\u0430\u0442\u044b...")
                                              : text(l, L"No rooms yet: someone has to host a network battle",
                                                     L"\u041a\u043e\u043c\u043d\u0430\u0442 \u043f\u043e\u043a\u0430 \u043d\u0435\u0442: \u043a\u0442\u043e-\u0442\u043e \u0434\u043e\u043b\u0436\u0435\u043d \u0441\u043e\u0437\u0434\u0430\u0442\u044c \u0441\u0435\u0442\u0435\u0432\u043e\u0439 \u0431\u043e\u0439"),
                         L"Font.2Small", legend_color(), 40, JoinLayout::rooms_y, JoinLayout::width - 80, 0);
    }
    result += el(s.scale, s.rooms_shown ? text(l, L"Or the host's address (IP or IP:port):", L"\u0418\u043b\u0438 \u0430\u0434\u0440\u0435\u0441 \u0445\u043e\u0441\u0442\u0430 (IP \u0438\u043b\u0438 IP:\u043f\u043e\u0440\u0442):")
                                         : text(l, L"Host address (IP or IP:port):", L"\u0410\u0434\u0440\u0435\u0441 \u0445\u043e\u0441\u0442\u0430 (IP \u0438\u043b\u0438 IP:\u043f\u043e\u0440\u0442):"),
                 L"Font.2Small", text_color(), 40, 70 + dy, JoinLayout::width - 80, 0);
    // A room's eos:<id> is not typed: the field shows the room's host.
    const std::wstring shown_address = s.address.starts_with(L"eos:") ? L"" : s.address;
    result += el(s.scale, shown_address + (s.connecting ? L"" : L"_"), L"Font.2Normal", selected_color(), 40, JoinLayout::field_y + dy,
                           JoinLayout::width - 80, 0);
    result += el(s.scale, text(l, L"Digits, dots and a colon. Ctrl+V pastes.", L"\u0426\u0438\u0444\u0440\u044b, \u0442\u043e\u0447\u043a\u0438 \u0438 \u0434\u0432\u043e\u0435\u0442\u043e\u0447\u0438\u0435. Ctrl+V: \u0432\u0441\u0442\u0430\u0432\u0438\u0442\u044c."),
                           L"Font.2Small", legend_color(), 40, 122 + dy, JoinLayout::width - 80, 0);
    if (s.connecting)
        result += el(s.scale, text(l, L"Connecting...", L"\u041f\u043e\u0434\u043a\u043b\u044e\u0447\u0430\u0435\u043c\u0441\u044f..."), L"Font.2Small", text_color(), 40, JoinLayout::status_y + dy,
                               JoinLayout::width - 80, 0);
    else if (s.error != JoinError::None)
        result += el(s.scale, join_error_text(l, s.error), L"Font.2Mini", error_color(), 40, JoinLayout::status_y + dy,
                               JoinLayout::width - 80, 0);
    result += el(s.scale, text(l, L"( Connect )", L"( \u041f\u043e\u0434\u043a\u043b\u044e\u0447\u0438\u0442\u044c\u0441\u044f )"), L"Font.2Normal", s.connecting ? disabled_color() : selected_color(),
                           JoinLayout::connect_x, JoinLayout::buttons_y + dy, JoinLayout::button_width, 1);
    result += el(s.scale, text(l, L"( Back )", L"( \u041d\u0430\u0437\u0430\u0434 )"), L"Font.2Normal", selected_color(), JoinLayout::back_x,
                           JoinLayout::buttons_y + dy, JoinLayout::button_width, 1);
    return result;
}

bool password_char(wchar_t ch) { return ch > L' ' && ch != 0x7f; }

std::wstring password_template(const PasswordScreen &s) {
    const Language l = s.language;
    std::wstring result = frame(px(s.scale, JoinLayout::width), px(s.scale, JoinLayout::content_height));
    result += el(s.scale, text(l, L"Lobby password", L"\u041f\u0430\u0440\u043e\u043b\u044c \u043b\u043e\u0431\u0431\u0438"), L"Font.2Ranger", text_color(), 0, Layout::title_y,
                 JoinLayout::width, 1);
    result += el(s.scale, s.host ? text(l, L"Only those who type it come in (empty: anyone):", L"\u0412\u043e\u0439\u0434\u0443\u0442 \u0442\u043e\u043b\u044c\u043a\u043e \u0437\u043d\u0430\u044e\u0449\u0438\u0435 \u0435\u0433\u043e (\u043f\u0443\u0441\u0442\u043e: \u0432\u0441\u0435):")
                                 : text(l, L"The host's lobby has a password:", L"\u0423 \u043b\u043e\u0431\u0431\u0438 \u0445\u043e\u0441\u0442\u0430 \u0435\u0441\u0442\u044c \u043f\u0430\u0440\u043e\u043b\u044c:"),
                 L"Font.2Small", text_color(), 40, 70, JoinLayout::width - 80, 0);
    result += el(s.scale, s.password + L"_", L"Font.2Normal", selected_color(), 40, JoinLayout::field_y, JoinLayout::width - 80, 0);
    if (s.wrong)
        result += el(s.scale, text(l, L"This password is not the host's", L"\u042d\u0442\u043e \u043d\u0435 \u043f\u0430\u0440\u043e\u043b\u044c \u0445\u043e\u0441\u0442\u0430"), L"Font.2Mini", error_color(), 40,
                     JoinLayout::status_y, JoinLayout::width - 80, 0);
    else
        result += el(s.scale, text(l, L"Up to 24 characters, no spaces. Ctrl+V pastes.", L"\u0414\u043e 24 \u0437\u043d\u0430\u043a\u043e\u0432, \u0431\u0435\u0437 \u043f\u0440\u043e\u0431\u0435\u043b\u043e\u0432. Ctrl+V: \u0432\u0441\u0442\u0430\u0432\u0438\u0442\u044c."), L"Font.2Small",
                     legend_color(), 40, 122, JoinLayout::width - 80, 0);
    result += el(s.scale, s.host ? text(l, L"( Save )", L"( \u0421\u043e\u0445\u0440\u0430\u043d\u0438\u0442\u044c )") : text(l, L"( Connect )", L"( \u041f\u043e\u0434\u043a\u043b\u044e\u0447\u0438\u0442\u044c\u0441\u044f )"),
                 L"Font.2Normal", selected_color(), JoinLayout::connect_x, JoinLayout::buttons_y, JoinLayout::button_width, 1);
    result += el(s.scale, text(l, L"( Back )", L"( \u041d\u0430\u0437\u0430\u0434 )"), L"Font.2Normal", selected_color(), JoinLayout::back_x,
                 JoinLayout::buttons_y, JoinLayout::button_width, 1);
    return result;
}

int name_hit(const NameScreen &s, int x, int y) {
    if (!s.forced) return join_hit(x, y);
    const int save_x = (JoinLayout::width - JoinLayout::button_width) / 2;
    return y >= JoinLayout::buttons_y && y < JoinLayout::buttons_y + Layout::row_height && x >= save_x &&
                   x < save_x + JoinLayout::button_width
               ? 1
               : 0;
}

std::wstring name_template(const NameScreen &s) {
    const Language l = s.language;
    std::wstring result = frame(px(s.scale, JoinLayout::width), px(s.scale, JoinLayout::content_height));
    result += el(s.scale, text(l, L"Your name", L"\u0412\u0430\u0448 \u043d\u0438\u043a"), L"Font.2Ranger", text_color(), 0, Layout::title_y,
                           JoinLayout::width, 1);
    result += el(s.scale, s.forced ? text(l, L"Choose the name other players will see:", L"\u0412\u044b\u0431\u0435\u0440\u0438\u0442\u0435 \u043d\u0438\u043a, \u043a\u043e\u0442\u043e\u0440\u044b\u0439 \u0443\u0432\u0438\u0434\u044f\u0442 \u0434\u0440\u0443\u0433\u0438\u0435 \u0438\u0433\u0440\u043e\u043a\u0438:")
                                    : text(l, L"The name other players see:", L"\u041d\u0438\u043a, \u043a\u043e\u0442\u043e\u0440\u044b\u0439 \u0432\u0438\u0434\u044f\u0442 \u0434\u0440\u0443\u0433\u0438\u0435 \u0438\u0433\u0440\u043e\u043a\u0438:"),
                           L"Font.2Small", text_color(), 40, 70, JoinLayout::width - 80, 0);
    result += el(s.scale, s.name + L"_", L"Font.2Normal", selected_color(), 40, JoinLayout::field_y, JoinLayout::width - 80, 0);
    result += el(s.scale, text(l, L"2 to 16 letters, digits, _ and -", L"\u041e\u0442 2 \u0434\u043e 16 \u0437\u043d\u0430\u043a\u043e\u0432: \u0431\u0443\u043a\u0432\u044b, \u0446\u0438\u0444\u0440\u044b, _ \u0438 -"),
                           L"Font.2Small", legend_color(), 40, 122, JoinLayout::width - 80, 0);
    const bool valid = PlayerName::valid(s.name);
    result += el(s.scale, text(l, L"( Save )", L"( \u0421\u043e\u0445\u0440\u0430\u043d\u0438\u0442\u044c )"), L"Font.2Normal", valid ? selected_color() : disabled_color(),
                           s.forced ? (JoinLayout::width - JoinLayout::button_width) / 2 : JoinLayout::connect_x,
                           JoinLayout::buttons_y, JoinLayout::button_width, 1);
    if (!s.forced)
        result += el(s.scale, text(l, L"( Cancel )", L"( \u041e\u0442\u043c\u0435\u043d\u0430 )"), L"Font.2Normal", selected_color(),
                               JoinLayout::back_x, JoinLayout::buttons_y, JoinLayout::button_width, 1);
    return result;
}

std::optional<Endpoint> parse_endpoint(const std::wstring &text) {
    Endpoint e;
    if (text.starts_with(L"eos:")) {  // a person over Epic Online Services: eos:<id>[:port]
        const auto colon = text.find(L':', 4);
        if (colon != std::wstring::npos && (!parse_number(std::wstring_view(text).substr(colon + 1), 65535, e.port) || e.port == 0))
            return std::nullopt;
        const std::wstring id = text.substr(4, colon == std::wstring::npos ? std::wstring::npos : colon - 4);
        if (id.size() != 32 || !std::all_of(id.begin(), id.end(), [](wchar_t ch) { return std::iswxdigit(ch); }))
            return std::nullopt;
        for (wchar_t ch : text.substr(0, colon)) e.address += char(ch);
        return e;
    }
    std::wstring_view address = text;
    if (const auto colon = address.find(L':'); colon != std::wstring_view::npos) {
        if (!parse_number(address.substr(colon + 1), 65535, e.port) || e.port == 0) return std::nullopt;
        address = address.substr(0, colon);
    }
    int parts = 0;
    while (true) {
        const auto dot = address.find(L'.');
        int value = 0;
        const auto part = address.substr(0, dot);
        if (part.size() > 3 || !parse_number(part, 255, value)) return std::nullopt;
        ++parts;
        if (dot == std::wstring_view::npos) break;
        address = address.substr(dot + 1);
    }
    if (parts != 4) return std::nullopt;
    for (wchar_t ch : text.substr(0, text.find(L':'))) e.address += char(ch);
    return e;
}

bool address_char(wchar_t ch) { return (ch >= L'0' && ch <= L'9') || ch == L'.' || ch == L':'; }

}  // namespace LobbyModel
