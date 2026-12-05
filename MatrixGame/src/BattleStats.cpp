// MatrixGame - licensed under GPLv2 or any later version.
#include "BattleStats.hpp"
#include "GameLanguage.hpp"
#include "Factions.hpp"
#include "PlayerName.hpp"
#include "SettingsModel.hpp"
#include "ScreenLayout.hpp"
#include "MatrixMap.hpp"
#include "MatrixSide.hpp"
#include "StringConstants.hpp"
#include "Interface/MatrixHint.hpp"
#include "CBlockPar.hpp"
#include "3g.hpp"
#include "utils.hpp"
#include "Text/Font.hpp"

#include <algorithm>
#include <chrono>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <string_view>

namespace BattleStats {
namespace {

constexpr auto refresh_every = std::chrono::milliseconds(500);
constexpr int minimum_player_width = 150;
constexpr int cell_width = 98, cell_height = 33;  // the template's number cells
constexpr const wchar_t *keys[] = {L"_p_", L"_r_", L"_g_", L"_b_"};

std::optional<std::array<std::wstring, side_count>> g_names;
std::array<bool, side_count> g_gave_up{};
std::array<int, side_count> g_left{};  // 1 left, 2 lost the connection, 3 removed, 4 kicked out
// The host's Kick buttons: the table's last column.
std::vector<Kickable> g_kickable;
int g_kick_selected = -1, g_kick_hover = 0;
bool g_kick_confirm = false;
std::map<int, std::array<int, 4>> g_kick_rects;  // side -> its one marked cell
CMatrixHint *g_hint = nullptr;
bool g_held = false;
unsigned g_seen = 0;    // sides that took part in the battle so far
unsigned g_people = 0;  // sides a person played
std::chrono::steady_clock::time_point g_next;
int g_screen_x = 0, g_screen_y = 0;
std::unique_ptr<CBitmap> g_wide_line;  // the table's row line, as long as the wider table
int g_wide_extra = -1;                 // how much longer it is
std::map<int, CBitmap> g_tall_lines;

const wchar_t *text(bool russian, const wchar_t *english, const wchar_t *ru) { return russian ? ru : english; }

bool russian() {
    return GameLanguage::russian();
}

void release() {
    if (g_hint) g_hint->Release();
    g_hint = nullptr;
    g_kick_rects.clear();
}

// GetSideById stops the game on a side the map lacks.
CMatrixSideUnit *find_side(int id) {
    for (int i = 0; i < g_MatrixMap->m_SideCnt; ++i)
        if (g_MatrixMap->m_Side[i].m_Id == id) return &g_MatrixMap->m_Side[i];
    return nullptr;
}

void note_sides() {
    if (!g_MatrixMap || !g_MatrixMap->m_Side) return;
    for (int side = 1; side <= side_count; ++side) {
        CMatrixSideUnit *unit = find_side(side);
        if (unit && unit->GetStatus() == SS_ACTIVE) g_seen |= 1u << side;
        if (unit && unit->GetStatus() == SS_ACTIVE && g_MatrixMap->IsHumanSide(side)) g_people |= 1u << side;
    }
}

std::vector<Row> rows(bool ru) {
    std::vector<Row> out;
    const int you = g_MatrixMap->GetPlayerSide() ? g_MatrixMap->GetPlayerSide()->m_Id : 0;
    for (int side = 1; side <= side_count; ++side) {
        CMatrixSideUnit *unit = find_side(side);
        if (!unit || !(g_seen & (1u << side))) continue;
        Row r;
        r.key = g_MatrixMap->StatisticsKey(side);
        r.side = side;
        r.you = side == you;
        const bool gave_up = g_gave_up[side - 1];
        const int left = g_left[side - 1];
        const bool person = (g_people & (1u << side)) != 0;
        r.status = unit->GetStatus() != SS_ACTIVE
                       ? (!person      ? Status::Defeated
                          : left == 1 ? Status::DefeatedLeft
                          : left == 2 ? Status::DefeatedLost
                          : left == 3 ? Status::DefeatedRemoved
                          : left == 4 ? Status::DefeatedKicked
                                      : Status::DefeatedWatching)
                   : gave_up     ? (left == 1   ? Status::GaveUpLeft
                                    : left == 2 ? Status::GaveUpLost
                                    : left == 3 ? Status::GaveUpRemoved
                                    : left == 4 ? Status::GaveUpKicked
                                                : Status::GaveUpWatching)
                   : left == 1   ? Status::Left
                   : left == 2   ? Status::Lost
                   : left == 3   ? Status::Removed
                   : left == 4   ? Status::Kicked
                                 : Status::Fighting;
        if (g_names && !(*g_names)[side - 1].empty()) r.player = (*g_names)[side - 1];
        else if (!g_names && r.you) r.player = PlayerName::load();
        if (r.player.empty())
            r.player = g_MatrixMap->IsHumanSide(side) ? text(ru, L"Player", L"\u0418\u0433\u0440\u043e\u043a") : text(ru, L"AI", L"\u0418\u0418");
        r.numbers = {unit->GetStatValue(STAT_ROBOT_BUILD), unit->GetStatValue(STAT_ROBOT_KILL),
                     unit->GetStatValue(STAT_TURRET_BUILD), unit->GetStatValue(STAT_TURRET_KILL),
                     unit->GetStatValue(STAT_BUILDING_KILL)};
        out.push_back(std::move(r));
    }
    return out;
}

auto names_in(const Row &row) {
    return std::views::split(std::wstring_view(row.player), std::wstring_view(L"; "));
}

int player_column_width(const std::vector<Row> &table) {
    int width = minimum_player_width;
    if (g_D3DD) {
        const auto &font = Text::GetFont(g_D3DD, L"Font.2Small");
        for (const Row &row : table)
            for (const auto name : names_in(row))
                width = std::max(width, int(font.CalcTextWidth(std::wstring_view(name.begin(), name.end()))) + 16);
    }
    return std::min(width, std::max(minimum_player_width, g_ScreenX / 3));
}

int player_name_height(const Row &row, int width) {
    int lines = 0;
    const int usable = std::max(1, width - 16);
    const auto *font = g_D3DD ? &Text::GetFont(g_D3DD, L"Font.2Small") : nullptr;
    const int line_height = font ? int(font->GetHeight()) : 15;
    for (const auto part : names_in(row)) {
        const std::wstring_view name(part.begin(), part.end());
        const int text_width = font ? int(font->CalcTextWidth(name)) : int(name.size()) * 9;
        lines += std::max(1, (text_width + usable - 1) / usable);
    }
    // The faction name is rendered below the co-op player names in the same cell.
    return std::max(cell_height, (lines + 1) * line_height + 2);
}

std::wstring player_name_lines(const std::wstring &name) {
    std::wstring out = name;
    for (std::size_t at = 0; (at = out.find(L"; ", at)) != std::wstring::npos; at += 4)
        out.replace(at, 2, L"<br>");
    return out;
}

// The parts named Stat of the game's templates, as the end of the battle joins them.
std::wstring stat_template() {
    CBlockPar *bp = g_MatrixData->BlockGet(PAR_TEMPLATES);
    std::wstring templ;
    for (int i = 0; i < bp->ParCount(); ++i) {
        if (bp->ParGetName(i) != TEMPLATE_DIALOG_STATISTICS) continue;
        std::wstring part(bp->ParGet(i));
        if (templ.empty() == (!part.empty() && part[0] == L'|')) continue;
        templ += part;
    }
    return templ;
}

std::wstring colour_tag(std::uint32_t c) {
    return std::format(L"<color={},{},{}>", (c >> 16) & 255, (c >> 8) & 255, c & 255);
}

// The Kick column's width: a number cell and its line.
int kick_column_width(int width) {
    const CBitmap *vl = CMatrixHint::FindBitmap(L"stat_vl");
    return width + (vl ? vl->SizeX() : 0);
}

std::wstring kick_name(const Kickable &person, bool ru) {
    return person.name.empty() ? Factions::name(person.side, ru) : person.name;
}

std::wstring kick_choice(const Kickable &person, bool ru) {
    return L"‹ " + kick_name(person, ru) + L" ›";
}

int kick_text_width(const std::wstring &label) {
    return g_D3DD ? int(Text::GetFont(g_D3DD, L"Font.2Small").CalcTextWidth(label)) : int(label.size()) * 9;
}

void reset_kick() {
    g_kick_selected = -1;
    g_kick_hover = 0;
    g_kick_confirm = false;
}

// stat_hlw: stat_hl with its middle drawn on for the player column (and the Kick column).
void prepare_wide_line(int extra) {
    if (g_wide_line && g_wide_extra == extra) return;
    const CBitmap *line = CMatrixHint::FindBitmap(L"stat_hl");
    if (!line) return;
    const int w = line->SizeX(), h = line->SizeY(), half = w / 2;
    g_wide_line = std::make_unique<CBitmap>();
    g_wide_line->CreateRGBA(w + extra, h);
    g_wide_line->Copy(CPoint(0, 0), CPoint(half, h), *line, CPoint(0, 0));
    for (int x = 0; x < extra; ++x) g_wide_line->Copy(CPoint(half + x, 0), CPoint(1, h), *line, CPoint(half, 0));
    g_wide_line->Copy(CPoint(half + extra, 0), CPoint(w - half, h), *line, CPoint(half, 0));
    g_wide_extra = extra;
    CMatrixHint::SetRuntimeBitmap(L"stat_hlw", g_wide_line.get());
}

std::wstring tall_line_name(int height) {
    return L"stat_vl_" + std::to_wstring(height);
}

void prepare_tall_line(int height) {
    const CBitmap *line = CMatrixHint::FindBitmap(L"stat_vl");
    if (!line || height <= cell_height || g_tall_lines.contains(height)) return;
    auto &tall = g_tall_lines.try_emplace(height).first->second;
    const int width = line->SizeX(), original = line->SizeY(), middle = original / 2;
    const int extra = height - cell_height;
    tall.CreateRGBA(width, original + extra);
    tall.Copy(CPoint(0, 0), CPoint(width, middle), *line, CPoint(0, 0));
    for (int y = 0; y < extra; ++y)
        tall.Copy(CPoint(0, middle + y), CPoint(width, 1), *line, CPoint(0, middle));
    tall.Copy(CPoint(0, middle + extra), CPoint(width, original - middle), *line, CPoint(0, middle));
    CMatrixHint::SetRuntimeBitmap(tall_line_name(height), &tall);
}

void build() {
    const bool ru = russian();
    const std::wstring templ = stat_template();
    if (templ.empty()) return;
    const std::vector<Row> table = rows(ru);
    const int player_width = player_column_width(table);
    g_MatrixMap->PrepareStatisticsCards();
    // The host's Kick buttons in their people's rows (by the rows' keys): the template lays them out, MARK says where.
    std::vector<std::wstring> kick;
    std::vector<const Row *> marked;  // one marked cell per row, in template order
    int kick_width = cell_width;
    if (!g_kickable.empty()) {
        kick.resize(std::size(keys));
        const auto hovered = std::find_if(g_kickable.begin(), g_kickable.end(),
                                         [](const Kickable &p) { return p.side == g_kick_hover && !p.kicked; });
        const int hover = hovered == g_kickable.end() ? -1 : int(hovered - g_kickable.begin());
        const auto cells = kick_cells(g_kickable, -1, hover, ru);
        for (const Kickable &person : g_kickable)
            kick_width = std::max(kick_width, kick_text_width(kick_choice(person, ru)) + 12);
        for (std::size_t k = 0; k < std::size(keys); ++k) {
            const auto row = std::find_if(table.begin(), table.end(), [&](const Row &r) { return r.key == keys[k]; });
            if (row == table.end()) continue;
            const auto on_side = [&](const Kickable &p) { return p.side == row->side; };
            auto person = std::find_if(g_kickable.begin(), g_kickable.end(),
                                       [&](const Kickable &p) { return on_side(p) && !p.kicked; });
            if (person == g_kickable.end()) person = std::find_if(g_kickable.begin(), g_kickable.end(), on_side);
            if (person == g_kickable.end()) continue;
            kick[k] = cells[std::size_t(person - g_kickable.begin())];
            if (g_kick_selected >= 0 && g_kickable[g_kick_selected].side == row->side) {
                const Kickable &choice = g_kickable[g_kick_selected];
                const auto label = g_kick_confirm ? text(ru, L"Sure?<br>", L"Выгнать?<br>") + kick_name(choice, ru)
                                                  : kick_choice(choice, ru);
                kick[k] = colour_tag(0xFFFF9A8A) + label + L"</color>";
            }
            marked.push_back(&*row);
        }
    }
    prepare_wide_line(player_width + (kick.empty() ? 0 : kick_column_width(kick_width)));
    for (const Row &row : table) prepare_tall_line(player_name_height(row, player_width));
    CMatrixHint *built = CMatrixHint::Build(fill_template(templ, table, ru, kick, kick_width), g_MatrixData->BlockGet(PAR_REPLACE),
                                            TEMPLATE_DIALOG_STATISTICS);
    built->SetDrawScale(std::min({1.0f, float(g_ScreenX) / built->m_Width, float(g_ScreenY) / built->m_Height}));
    const auto centre = ScreenLayout::centred_dialog(g_ScreenX, g_ScreenY, built->Scaled(built->m_Width),
                                                    built->Scaled(built->m_Height));
    built->Show(centre.x, std::max(0, centre.y));
    release();
    g_hint = built;
    g_screen_x = g_ScreenX;
    g_screen_y = g_ScreenY;
    for (std::size_t m = 0; m < marked.size() && int(m) < built->GetCopyPosCnt(); ++m) {
        const auto pos = built->GetCopyPos(int(m));
        const int x = built->Scaled(pos.x), y = built->Scaled(pos.y);
        g_kick_rects[marked[m]->side] = {built->m_PosX + x, built->m_PosY + y, built->Scaled(pos.x + kick_width) - x,
                                        built->Scaled(pos.y + player_name_height(*marked[m], player_width)) - y};
    }
    g_next = std::chrono::steady_clock::now() + refresh_every;
}

}  // namespace

std::wstring fill_template(std::wstring templ, const std::vector<Row> &table, bool ru,
                           const std::vector<std::wstring> &kick, int kick_cell_width) {
    const int player_width = player_column_width(table);
    const std::wstring kick_width = kick_cell_width == cell_width ? L"" : std::format(L"|_WIDTH:{}", kick_cell_width);
    const std::wstring reset_width = kick_width.empty() ? L"" : L"|_WIDTH:98";
    // No OK button: the table goes when Tab does.
    utils::replace(templ, L"|_MOD:COPY|_BITMAP:bhole0:C", L"");
    // The rows' lines and the map's name at the right reach over the player column too.
    utils::replace(templ, L"_BITMAP:stat_hl:", L"_BITMAP:stat_hlw:");
    if (const auto planet = templ.find(L"[_planet]"); planet != std::wstring::npos) {
        const auto pos = templ.rfind(L"|_POS:", planet);
        const auto colon = pos == std::wstring::npos ? pos : templ.find(L':', pos + 6);
        if (colon != std::wstring::npos && colon < planet)
            templ.replace(pos + 6, colon - pos - 6, std::to_wstring(std::stoi(templ.substr(pos + 6, colon - pos - 6)) + player_width +
                                                              (kick.empty() ? 0 : kick_column_width(kick_cell_width))));
    }
    // The player column, right of the side's card, in the header and every row.
    if (const auto c1 = templ.find(L"|_TEXT:[stat_c1]"); c1 != std::wstring::npos) {
        const auto width = templ.rfind(L"|_WIDTH:", c1);
        if (width != std::wstring::npos)
            templ.insert(width, std::format(L"|_WIDTH:{}|_HEIGHT:33|_FONT:Font.2Normal|_TEXTP:B|_TEXT:{}|_BITMAP:stat_vl:B",
                                            player_width, text(ru, L"Player", L"\u0418\u0433\u0440\u043e\u043a")));
    }
    // The host's column of Kick buttons after the status, a cell as the others: the status no longer ends the line.
    const std::wstring status_heading = text(ru, L"Status", L"\u0421\u0442\u0430\u0442\u0443\u0441");
    if (!kick.empty())
        utils::replace(templ, L"|_TEXTP:L|_TEXT:[stat_c6]",
                       std::format(L"|_TEXTP:B|_TEXT:{}|_BITMAP:stat_vl:B{}|_TEXTP:L|_TEXT:{}{}", status_heading,
                                   kick_width, text(ru, L"Kick out?", L"Выгнать?"), reset_width));
    utils::replace(templ, L"[stat_c6]", status_heading);
    for (const wchar_t *key : keys) {
        const Row *row = nullptr;
        for (const Row &r : table)
            if (r.key == key) row = &r;
        const std::wstring cell = std::wstring(L"[") + key + L"c";
        const int height = row ? player_name_height(*row, player_width) : cell_height;
        if (const auto c1 = templ.find(L"|_TEXT:" + cell + L"1]"); c1 != std::wstring::npos && row) {
            // The name, and the faction under it, in the side's colour; then the template's own colour.
            const auto colour_at = templ.rfind(L"|_COLOR:", c1);
            const std::wstring own = colour_at == std::wstring::npos
                                         ? std::wstring(L"FFFFFFFF")
                                         : templ.substr(colour_at + 8, templ.find(L'|', colour_at + 1) - colour_at - 8);
            const std::wstring faction =
                std::wstring(Factions::name(row->side, ru)) + (row->you ? text(ru, L" (you)", L" (\u0432\u044b)") : L"");
            templ.insert(c1, std::format(L"|_WIDTH:{}|_HEIGHT:{}|_FONT:Font.2Small|_COLOR:{:08X}|_TEXT:{}<br>{}|_BITMAP:stat_vl:B|_WIDTH:98|_COLOR:{}",
                                         player_width, height, Factions::bright_colour(row->side),
                                         player_name_lines(row->player), faction, own));

        }
        for (int n = 0; n < 5; ++n)
            utils::replace(templ, cell + std::to_wstring(n + 1) + L"]", row ? std::to_wstring(row->numbers[std::size_t(n)]) : L"");
        std::wstring status;
        if (row) {
            switch (row->status) {
                case Status::Fighting: status = colour_tag(0xFF80E080) + text(ru, L"fighting", L"\u0432 \u0431\u043e\u044e") + L"</color>"; break;
                case Status::GaveUpWatching: status = text(ru, L"gave up<br>(watching)", L"\u0441\u0434\u0430\u043b\u0441\u044f<br>(\u043d\u0430\u0431\u043b\u044e\u0434\u0430\u0435\u0442)"); break;
                case Status::GaveUpLeft: status = text(ru, L"gave up<br>(left)", L"\u0441\u0434\u0430\u043b\u0441\u044f<br>(\u0432\u044b\u0448\u0435\u043b)"); break;
                case Status::GaveUpLost: status = text(ru, L"gave up<br>(connection lost)", L"\u0441\u0434\u0430\u043b\u0441\u044f<br>(\u043d\u0435\u0442 \u0441\u0432\u044f\u0437\u0438)"); break;
                case Status::GaveUpRemoved: status = text(ru, L"gave up<br>(not waited for)", L"\u0441\u0434\u0430\u043b\u0441\u044f<br>(\u043d\u0435 \u0434\u043e\u0436\u0434\u0430\u043b\u0438\u0441\u044c)"); break;
                case Status::Left: status = text(ru, L"left", L"\u0432\u044b\u0448\u0435\u043b"); break;
                case Status::Lost: status = text(ru, L"connection lost", L"\u043d\u0435\u0442 \u0441\u0432\u044f\u0437\u0438"); break;
                case Status::Removed: status = text(ru, L"not waited for", L"\u043d\u0435 \u0434\u043e\u0436\u0434\u0430\u043b\u0438\u0441\u044c"); break;
                case Status::Defeated: status = colour_tag(0xFFFF6060) + text(ru, L"defeated", L"\u0440\u0430\u0437\u0431\u0438\u0442") + L"</color>"; break;
                case Status::DefeatedWatching: status = colour_tag(0xFFFF6060) + text(ru, L"defeated", L"\u0440\u0430\u0437\u0431\u0438\u0442") + L"</color><br>" + text(ru, L"(watching)", L"(\u043d\u0430\u0431\u043b\u044e\u0434\u0430\u0435\u0442)"); break;
                case Status::DefeatedLeft: status = colour_tag(0xFFFF6060) + text(ru, L"defeated", L"\u0440\u0430\u0437\u0431\u0438\u0442") + L"</color><br>" + text(ru, L"(left)", L"(\u0432\u044b\u0448\u0435\u043b)"); break;
                case Status::DefeatedLost: status = colour_tag(0xFFFF6060) + text(ru, L"defeated", L"\u0440\u0430\u0437\u0431\u0438\u0442") + L"</color><br>" + text(ru, L"(connection lost)", L"(\u043d\u0435\u0442 \u0441\u0432\u044f\u0437\u0438)"); break;
                case Status::DefeatedRemoved: status = colour_tag(0xFFFF6060) + text(ru, L"defeated", L"\u0440\u0430\u0437\u0431\u0438\u0442") + L"</color><br>" + text(ru, L"(not waited for)", L"(\u043d\u0435 \u0434\u043e\u0436\u0434\u0430\u043b\u0438\u0441\u044c)"); break;
                case Status::Kicked: status = text(ru, L"kicked out", L"выгнан"); break;
                case Status::GaveUpKicked: status = text(ru, L"gave up<br>(kicked out)", L"сдался<br>(выгнан)"); break;
                case Status::DefeatedKicked: status = colour_tag(0xFFFF6060) + text(ru, L"defeated", L"разбит") + L"</color><br>" + text(ru, L"(kicked out)", L"(выгнан)"); break;
            }
        }
        if (!kick.empty()) {
            const std::wstring &button = kick[std::size_t(std::find(std::begin(keys), std::end(keys), key) - std::begin(keys))];
            utils::replace(templ, L"|_TEXT:" + cell + L"6]|_MOD:L",
                           L"|_TEXT:" + cell + L"6]|_BITMAP:stat_vl:B" + kick_width +
                               (button.empty() ? L"" : L"|_MOD:MARK") + L"|_TEXT:" + button + reset_width + L"|_MOD:L");
        }
        utils::replace(templ, cell + L"6]", status);
        if (height > cell_height) {
            const auto first = templ.find(std::format(L"|_BITMAP:stat_{}:B", key[1]));
            const auto last = first == std::wstring::npos ? first : templ.find(L"|_BITMAP:stat_hlw:L", first);
            if (last != std::wstring::npos) {
                auto row_template = templ.substr(first, last - first);
                utils::replace(row_template, L"|_BITMAP:stat_vl:B", L"|_BITMAP:" + tall_line_name(height) + L":B");
                templ.replace(first, last - first, row_template);
            }
        }
    }
    return templ;
}

void set_names(const std::array<std::wstring, side_count> &names) { g_names = names; }
void clear_names() { g_names.reset(); }

void set_gone(int side, int how) {
    if (side < 1 || side > side_count) return;
    if (how == 0) g_gave_up[side - 1] = true;
    else if (!g_left[side - 1] || how == 4) g_left[side - 1] = how == 5 ? 2 : how;  // a kick after leaving still shows
}

void set_back(int side) {
    if (side >= 1 && side <= side_count) g_left[side - 1] = 0;
}

// The battle's end shows the game's own statistics: Tab's would cover it.
bool end_statistics_shown() {
    const wchar *name = g_MatrixMap->m_DialogModeName;
    return FLAG(g_MatrixMap->m_Flags, MMFLAG_DIALOG_MODE | MMFLAG_STAT_DIALOG | MMFLAG_STAT_DIALOG_D) &&
           (FLAG(g_MatrixMap->m_Flags, MMFLAG_STAT_DIALOG | MMFLAG_STAT_DIALOG_D) ||
            (name && (wcscmp(name, TEMPLATE_DIALOG_STATISTICS) == 0 || wcscmp(name, TEMPLATE_DIALOG_STATISTICS_D) == 0)));
}

void hold(bool down) {
    if (down && g_MatrixMap && end_statistics_shown()) down = false;
    if (down == g_held) return;
    g_held = down;
    reset_kick();
    if (!down) release();
    else if (g_MatrixMap) {
        note_sides();
        build();
    }
}

void update() {
    note_sides();
    if (!g_held || !g_MatrixMap) return;
    if (end_statistics_shown()) {
        hold(false);
        return;
    }
    if (!g_hint || std::chrono::steady_clock::now() >= g_next || g_screen_x != g_ScreenX || g_screen_y != g_ScreenY) build();
}

void clear() {
    release();
    CMatrixHint::SetRuntimeBitmap(L"stat_hlw", nullptr);
    g_wide_line.reset();
    for (const auto &[height, line] : g_tall_lines)
        CMatrixHint::SetRuntimeBitmap(tall_line_name(height), nullptr);
    g_tall_lines.clear();
    g_held = false;
    g_seen = 0;
    g_people = 0;
    g_gave_up.fill(false);
    g_left.fill(0);
    g_kickable.clear();
    reset_kick();
}

std::vector<std::wstring> kick_cells(const std::vector<Kickable> &people, int armed, int hover, bool ru) {
    std::vector<std::wstring> cells;
    for (std::size_t i = 0; i < people.size(); ++i) {
        const std::wstring label = int(i) == armed ? text(ru, L"Sure?<br>Again", L"Точно?<br>Ещё раз")
                                                   : text(ru, L"Kick out", L"Выгнать");
        const std::uint32_t c = people[i].kicked ? 0xFF808080 : int(i) == hover || int(i) == armed ? 0xFFFF9A8A : 0xFFE05050;
        cells.push_back(colour_tag(c) + label + L"</color>");
    }
    return cells;
}

void set_kickable(std::vector<Kickable> people) {
    if (people == g_kickable) return;
    g_kickable = std::move(people);
    reset_kick();
    if (g_held && g_MatrixMap) build();
}

bool kick_shown() { return g_held && g_hint && !g_kick_rects.empty(); }

static int kick_side(int x, int y) {
    for (const auto &[side, r] : g_kick_rects)
        if (x >= r[0] && x < r[0] + r[2] && y >= r[1] && y < r[1] + r[3]) return side;
    return 0;
}

void kick_hover(int x, int y) {
    const int now = kick_side(x, y);
    if (now == g_kick_hover) return;
    g_kick_hover = now;
    if (kick_shown()) build();
}

int kick_click(int x, int y) {
    const int side = kick_side(x, y);
    if (!side) return -1;
    std::vector<int> choices;
    for (int i = 0; i < int(g_kickable.size()); ++i)
        if (g_kickable[i].side == side && !g_kickable[i].kicked) choices.push_back(i);
    if (choices.empty()) return -2;
    const auto selected = std::find(choices.begin(), choices.end(), g_kick_selected);
    if (selected == choices.end()) {
        g_kick_selected = choices.front();
        g_kick_confirm = choices.size() == 1;
        build();
        return -2;
    }
    if (g_kick_confirm) {
        const int peer = g_kickable[g_kick_selected].peer;
        reset_kick();
        return peer;
    }

    const auto &rect = g_kick_rects.at(side);
    const int centre = rect[0] + rect[2] / 2;
    const int name_width = g_hint->Scaled(kick_text_width(kick_name(g_kickable[g_kick_selected], russian())));
    if (x < centre - name_width / 2)
        g_kick_selected = selected == choices.begin() ? choices.back() : *std::prev(selected);
    else if (x >= centre + name_width / 2)
        g_kick_selected = std::next(selected) == choices.end() ? choices.front() : *std::next(selected);
    else
        g_kick_confirm = true;
    build();
    return -2;
}

std::vector<std::array<int, 4>> kick_rects() {
    std::vector<std::array<int, 4>> rects;
    for (const auto &entry : g_kick_rects) rects.push_back(entry.second);
    return rects;
}

}  // namespace BattleStats
