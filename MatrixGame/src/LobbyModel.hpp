// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "Lobby.hpp"
#include "ModInfo.hpp"
#include "SettingsModel.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

// Device-independent text and geometry of the network battle screens: the lobby (a paged list of the
// installed maps, the selected map's preview, the people and their sides) and the screen where a
// person types the host's address.
namespace LobbyModel {

using SettingsModel::Language;

// The lobby is laid out on this logical grid and drawn `scale` times larger (Screen::scale): it fills the
// window, its fonts sized with it (the menu's Verdana, heavier: Font.Heavy<px>). Hits are in the grid's units.
struct Layout {
    static constexpr int width = 1070;
    static constexpr int content_height = 600;
    static constexpr int row_height = 22;
    static constexpr int first_row_y = 76;
    static constexpr int title_y = first_row_y - 2 * row_height;
    static constexpr int list_x = 40;
    static constexpr int list_width = 300;
    static constexpr int capacity_width = 30;  // the map's people, right of its name
    static constexpr int header_y = first_row_y - row_height;
    static constexpr int visible_rows = 18;
    static constexpr int pager_y = first_row_y + visible_rows * row_height;
    static constexpr int pager_width = 24;
    static constexpr int preview_x = 365;
    static constexpr int preview_y = first_row_y;
    static constexpr int preview_width = 245;
    static constexpr int caption_y = first_row_y + 10 * row_height;
    static constexpr int preview_height = caption_y - preview_y - 4;
    static constexpr int map_info_y = caption_y + 2 * row_height;
    static constexpr int manual_y = map_info_y + row_height;
    static constexpr int manual_bonus_y = manual_y + row_height;
    static constexpr int dropped_y = manual_bonus_y + row_height;
    static constexpr int resync_y = dropped_y + row_height;
    static constexpr int rng_y(bool local) { return local ? dropped_y : resync_y + row_height; }
    static constexpr int damage_y(bool local) { return rng_y(local) + row_height; }
    static constexpr int people_x = 640;
    static constexpr int people_width = 390;
    static constexpr int people_title_y = header_y;
    static constexpr int people_y = first_row_y;
    static constexpr int people_visible_rows = 4;
    static constexpr int people_pager_width = 22;
    static constexpr int people_pager_x = people_x + people_width + 4;
    static constexpr int people_pager_down_y = people_y + (people_visible_rows - 1) * row_height;
    static constexpr int player_limit_y = people_y + people_visible_rows * row_height;
    static constexpr int cooperative_y = player_limit_y + row_height;
    // People columns from people_x: name, side (this person's has < > to change it), bonus, ping, ready.
    static constexpr int side_column = 110;
    static constexpr int side_width = 112;
    static constexpr int side_arrow = 18;
    static constexpr int bonus_column = 226;
    static constexpr int bonus_width = 64;
    static constexpr int ping_column = 292;
    static constexpr int ping_width = 52;
    static constexpr int ready_column = 344;
    static constexpr int bonus_title_y = cooperative_y + row_height;
    static constexpr int bonus_y = bonus_title_y + row_height;
    static constexpr int ai_y = bonus_y + 4 * row_height;
    static constexpr int delay_y = ai_y + row_height;
    static constexpr int follow_y = delay_y + row_height;
    static constexpr int address_y = follow_y + row_height;
    static constexpr int address_label_width = 96;
    static constexpr int address_rows = 3;
    static constexpr int personal_y = address_y + address_rows * row_height;
    static constexpr int status_y = personal_y + 3 * row_height;
    static constexpr int legend_y = status_y + row_height;
    static constexpr int buttons_y = legend_y + row_height;
    static constexpr int button_step = 250;  // the bottom buttons' centres, around the window's middle
    static constexpr int button_width = 160;
    static constexpr int mod_rows = 1;  // a mod in the list: its name, its "i" and its switch (SR HD's mods menu)
    static constexpr int toggle_size = 17;  // a mod's switch, at the row's right: a round button, lit when on
    static constexpr int info_size = 20;    // its "i", left of the switch: the mod's window (ModInfo)
    static constexpr int info_x = list_x + list_width - toggle_size - 6 - info_size;
};

// A length of the grid in pixels at this scale.
int px(double scale, int value);
// The lobby's scale in a window of this size: as large as fits, never smaller than the grid.
double scale_for(int screen_width, int screen_height);

struct MapRow {
    std::wstring name;   // shown to people
    int capacity = -1;   // people the map takes (its playable sides); -1 not read yet, 0 unreadable
};

// The map list's order, chosen by its column headers.
enum class MapSort { Name, People, NameDesc, PeopleDesc };
constexpr bool by_people(MapSort order) { return order == MapSort::People || order == MapSort::PeopleDesc; }
constexpr MapSort next_sort(MapSort current, MapSort column) {
    if (column != current) return column;
    return column == MapSort::People ? MapSort::PeopleDesc : MapSort::NameDesc;
}

// A row of the lobby's mods: a battle mod (the host's installed ones; a client's, with those the host chose that it
// lacks), in the list's place; then, under the addresses (personal_rows), the host's switch "only built-in personal
// mods" (with it on, the battle leaves out the others: Mods::set_verified_only) and one row of everyone's own mods.
struct ModRow {
    std::wstring name, description;  // the people's row: its title, and a line a person: their name and mods' names
    bool on = false;  // a battle mod the host chose; the built-in switch on
    // Missing, Differs: a client's copy of a battle mod that is on; Conflict: a battle mod on with one it cannot be on
    // with (Screen::conflicts).
    enum class Problem { None, Missing, Differs, Conflict } problem = Problem::None;
    enum class Kind { Battle, Verified, People } kind = Kind::Battle;
    std::wstring author{};                         // a battle mod's, for its window
    std::vector<std::wstring> depends{}, conflicts{};  // a battle mod's: the names of what it needs and cannot be on with
    std::string id{};                                  // a battle mod's
};

// Separator lines between the lobby's parts (the game's statistics lines, stretched).
struct Line {
    int x, y, length;
    bool vertical;
};
const std::vector<Line> &separators();
std::wstring line_bitmap(int index);  // the runtime bitmap name of separators()[index]
std::wstring toggle_bitmap(bool on);   // the runtime bitmap name of a mod's switch (Layout::toggle_size square)
std::wstring info_bitmap();            // of a mod's "i" (Layout::info_size square)

// Why this PC cannot play the lobby's map.
struct MapProblem {
    enum class Kind { None, PackMissing, PackDiffers, FilesMissing };
    Kind kind = Kind::None;
    std::wstring what;  // PackMissing: the map mod's id; PackDiffers: its name; FilesMissing: the first file lacking
    int count = 0;      // FilesMissing: how many files lack (as far as counted)
    bool operator==(const MapProblem &) const = default;
};

struct Screen {
    Language language = Language::English;
    bool host = true;
    bool local = false;        // the lobby without a network: the host alone, the AI plays the other sides
    bool locked = false;       // the host's lobby has a password
    std::vector<MapRow> maps;
    MapSort sort = MapSort::Name;
    std::vector<int> order;    // the list's rows as indexes into `maps`; empty: in the order of `maps`
    int selected = -1;         // the lobby's map in `maps`; -1 none
    std::wstring missing_map;  // a client's: the host's map that this PC does not have
    bool map_differs = false;  // a client's: this PC's file of the host's map is another one
    bool preparing = false;
    int map_progress = -1;     // a client's: percent of the host's map file received while it comes (MapShare)
    bool map_failed = false;   // a client's: the host's map file could not be received
    MapProblem map_problem{};  // the map's map mod or files, on this PC
    int page = 0;
    std::vector<Lobby::Person> people;
    int player_limit = 4;
    bool cooperative = false;
    int people_page = 0;
    int you = 0;
    int ai_resources = 0;
    bool manual_control = true;
    bool manual_bonus = true;
    SettingsModel::Resolution preview{0, 0};
    std::wstring address;      // host: where others reach it; client: the host
    bool loading = false;      // a client's: the host is loading the battle
    int kick_asked = -1;       // the host's: the person whose row asks whether to send them away
    int delay = 0;             // Lobby::State::delay: ms, 0 auto
    int auto_delay = 0;        // Lobby::State::auto_delay: ms, 0 measuring
    bool legacy_rng = false;
    bool original_damage = false;
    bool dropped_ai = true;    // Lobby::State::dropped_ai
    bool auto_resync = true;   // Lobby::State::auto_resync
    bool delay_follows = true;  // Lobby::State::delay_follows
    std::vector<ModRow> mods;
    // The names of mods on that cannot be on together (the battle's, and this person's own): no start, no ready.
    std::vector<std::pair<std::wstring, std::wstring>> conflicts{};
    bool mods_view = false;    // the list shows the mods
    int mods_page = 0;
    double scale = 1;          // pixels per unit of Layout
    // The drawn width of a text in a font; empty (tests): texts are not shortened.
    std::function<int(const std::wstring &, const wchar_t *font)> text_width;
};

// The text as it fits in one line of `width` pixels: cut with "..." when longer (a hint text wraps,
// and the second line falls under the next row).
std::wstring fit(const Screen &screen, const std::wstring &text, const wchar_t *font, int width);
// A list row: in Font.2Normal when it fits, else in the smaller Font.2Small, cut only when even that is
// too long.
struct Fitted {
    std::wstring text;
    const wchar_t *font;
};
Fitted fit_row(const Screen &screen, const std::wstring &text, int width);

// A lobby is for two people at least: a map is offered when it takes everyone in, and two at least.
bool offered(const Screen &screen, int index);
// The host starts once everyone is ready; the lobby without a network, at once.
bool can_start(const Screen &screen);
// A client has every mod the host chose, the same as the host's, and no own mod the lobby refuses; the host: nobody
// has one.
bool mods_fine(const Screen &screen);
// This PC has the map's map mod (the host's) and every file the map names.
bool map_fine(const Screen &screen);
int mods_page_count(const Screen &screen);
// The battle mods' rows: the first of Screen::mods.
int battle_rows(const Screen &screen);
// The personal block under the addresses (none without a network): each row of Screen::mods (mod) at y.
struct PersonalRow {
    int mod, y;
};
std::vector<PersonalRow> personal_rows(const Screen &screen);
// The mods' page `delta` pages on from the one shown, within the list.
int mods_page_moved(const Screen &screen, int delta);
// Two people or more chose one side: the start draws who keeps it.
bool sides_coincide(const Screen &screen);
int page_count(const Screen &screen);
int page_of(int row);
// Capacity ties use ascending names in either direction. Unknown capacities always come last.
std::vector<int> map_order(const std::vector<MapRow> &maps, MapSort sort);
int row_of(const Screen &screen, int index);  // the list row showing maps[index]; -1 none

struct Hit {
    int map = -1;
    int page = 0;    // -1 or +1: a pager arrow
    int bonus = -1;
    int ai = 0;      // -1 or +1: an AI economy arrow
    int manual = 0;  // 1 the switch of direct robot control, 2 of its bonus, 3 who plays a dropped person's side
    int side = 0;    // -1 or +1: an arrow of this person's side
    int sort = -1;   // a list header: the order it chooses (MapSort)
    int action = 0;  // 1 the primary button (start, ready), -1 leave, 2 the mods' button
    bool all_mods = false;
    int mod = -1;    // the mods' list: a mod's rows (index into Screen::mods)
    bool info = false;  // with mod: its "i", which opens its window
    int person = -1; // the host: a client's name (asks whether to send them away)
    int kick = 0;    // the host, in the asking row: 1 send away, -1 not
    int delay = 0;   // -1 or +1: a delay arrow
    int player_limit = 0;  // -1 or +1: host's lobby size
    bool cooperative = false;  // host's cooperative switch
    int people_page = 0; // -1 or +1: the people list
};
Hit hit(const Screen &screen, int x, int y);
int people_page_count(const Screen &screen);
// The window a mod's "i" opens (Screen::mods[mod]).
ModInfo::Info mod_info(const Screen &screen, int mod);

std::wstring status(const Screen &screen);
bool status_is_error(const Screen &screen);
std::wstring hint_template(const Screen &screen);
// The bottom buttons: the network host's password (only theirs), the mods (the maps while they show), the primary
// action, leaving. Where one starts: button_step apart, centred in the window (two, three or four of them).
enum class Button { Password, Mods, Primary, Leave };
int button_x(const Screen &screen, Button button);

// The screen where a person types the host's address.
struct JoinLayout {
    static constexpr int width = 640;
    static constexpr int content_height = 230;
    static constexpr int field_y = 95;
    static constexpr int status_y = 150;
    static constexpr int buttons_y = 185;
    static constexpr int connect_x = 120;
    static constexpr int back_x = 300;
    static constexpr int button_width = 140;
    // With the rooms on the internet (JoinScreen::rooms_shown): their list first, the rest lower by rooms_height.
    // The rooms' table: its header row, then a row per room; columns: name, map, people, password.
    static constexpr int rooms_y = 95;
    static constexpr int room_step = 24;
    static constexpr int max_rooms = 6;
    static constexpr int rooms_height = 214;
    static constexpr int room_name_x = 40, room_map_x = 190, room_people_x = 360, room_password_x = 440,
                         room_created_x = 520;
};

// A host's room on the internet (Epic Online Services), as the join screen lists it.
struct RoomRow {
    std::wstring host, map, people;
    bool locked = false;
    std::wstring created;  // the host made it at (this PC's time, HH:MM): tells hosts of one name apart
};

enum class JoinError { None, BadAddress, Unreachable, Full, Version, Build, Data, Name, Started, HostLeft, Lost, Busy, Kicked, Password };

struct JoinScreen {
    Language language = Language::English;
    std::wstring address;
    bool connecting = false;
    JoinError error = JoinError::None;
    double scale = 1;  // drawn at the lobby's scale (scale_for); hits are in JoinLayout's units
    bool rooms_shown = false;  // this build reaches people over EOS: the rooms are listed
    bool searched = false;     // the rooms were looked for at least once
    std::vector<RoomRow> rooms;
};
std::wstring join_error_text(Language language, JoinError error);
// 1 connect, -1 back, 0 nothing (the screen without rooms; the name screen's geometry).
int join_hit(int x, int y);
// As join_hit, and 100 + i: the room i.
int join_hit(const JoinScreen &screen, int x, int y);
std::wstring join_template(const JoinScreen &screen);

// The screen where a person chooses the name others see (JoinLayout's geometry). forced: the first
// start, when there is no name yet; it cannot be left without one.
struct NameScreen {
    Language language = Language::English;
    std::wstring name;
    bool forced = false;
    double scale = 1;  // as JoinScreen's
};
// 1 save, -1 cancel, 0 nothing.
int name_hit(const NameScreen &screen, int x, int y);

// The screen of a lobby's password (JoinLayout's geometry; join_hit's buttons): the host's to set (empty: none) or
// the one a person joining types.
struct PasswordScreen {
    Language language = Language::English;
    std::wstring password;
    bool host = false;
    bool wrong = false;  // the host refused the one given
    double scale = 1;
};
std::wstring password_template(const PasswordScreen &screen);
bool password_char(wchar_t ch);
constexpr std::size_t password_length = 24;
std::wstring name_template(const NameScreen &screen);

// "a.b.c.d" or "a.b.c.d:port"; a missing port is Lobby::default_port.
struct Endpoint {
    std::string address;
    int port = Lobby::default_port;
};
std::optional<Endpoint> parse_endpoint(const std::wstring &text);
// Whether a typed character may go into the address.
bool address_char(wchar_t ch);
constexpr std::size_t address_length = 21;

}  // namespace LobbyModel
