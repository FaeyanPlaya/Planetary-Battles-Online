// MatrixGame - licensed under GPLv2 or any later version.
#include "NetBattle.hpp"
#include "BattleDelay.hpp"
#include "BattleSnapshotTransfer.hpp"
#include "GameLanguage.hpp"

#include "NetLink.hpp"
#include "BattleChat.hpp"
#include "BattleNotice.hpp"
#include "BattleHistory.hpp"
#include "BattleStats.hpp"
#include "Text/Font.hpp"
#include "BattleWait.hpp"
#include "WindowDisplay.hpp"
#include "Factions.hpp"
#include "PlayerName.hpp"
#include "GameData.hpp"
#include "MapShare.hpp"
#include "LogFolder.hpp"
#include "Mods.hpp"
#include "SettingsModel.hpp"
#include "StartupMenu.hpp"
#include "MatrixGame.h"
#include "StringConstants.hpp"
#include "CBlockPar.hpp"
#include "CFile.hpp"
#include "StandaloneRuntime.hpp"
#include "Commands.hpp"
#include "LoopPlatform.hpp"
#include "MatrixMap.hpp"
#include "MatrixLogic.hpp"
#include "MatrixObjectBuilding.hpp"
#include "MatrixObjectCannon.hpp"
#include "Interface/CInterface.h"
#include "ShaderPacks.hpp"
#include "Shooter.hpp"
#include "SimLab.hpp"
#include "SoundBridge.hpp"
#include "MatrixSoundManager.hpp"
#include "random.hpp"
#include "utils.hpp"
#include "input.hpp"
#include "3g.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <charconv>
#include <chrono>
#include <climits>
#include <cmath>
#include <ctime>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <stdexcept>
#include <stupid_logger.hpp>
#include <tuple>

namespace NetBattle {
namespace {

constexpr int hash_every_ms = 1000;
constexpr int wait_shown_after_ms = 1500;  // a shorter wait is the network's ordinary jitter
constexpr int drop_after_ms = 60000;       // a person who keeps the battle waiting so long is removed
constexpr auto announce_every = std::chrono::milliseconds(500);
constexpr auto catch_up_slice = std::chrono::milliseconds(100);  // undrawn replay between two pictures
constexpr auto catch_up_poll = std::chrono::milliseconds(10);
constexpr auto hello_wait = std::chrono::seconds(10);           // host: a connection that says nothing
constexpr auto back_load_wait = std::chrono::minutes(3);        // host: a person coming back loads the map
constexpr auto return_pause_limit = std::chrono::seconds(30);  // fall back to a live replay if a cold return is slow
constexpr int back_connect_ms = 15000;
constexpr const wchar_t *ticket_file = L"CFG\\rejoin.txt";
constexpr const wchar_t *host_ticket_file = L"CFG\\host-back.txt";
constexpr long long ticket_lifetime_s = 12 * 3600;

// Connections from the handshake to the end of the battle: the host's clients by peer index,
// or the client's host as peer 0.
std::vector<std::unique_ptr<NetLink::Connection>> g_links;
std::optional<Prepared> g_prepared;
bool g_return_to_menu = false;
std::vector<std::pair<int, std::wstring>> g_pilot_names;
std::array<std::wstring, BattleRules::side_count> g_side_pilot_names;
bool g_test_pointer = false;  // --net-test-pointer
bool g_trace_ticks = false;   // --net-trace-ticks
std::wstring g_restart_arguments;  // the lobby (or battle) to come back to; empty: the startup menu

// The host's way back (CFG\host-back.txt): its battle's start and rules, its port and key, the people's addresses.
struct HostTicket {
    int port = 0;
    int side = 0;
    std::string listen, id, key, rules, start;
    std::map<int, std::string> addresses, keys;  // by side
    std::vector<std::string> peer_keys;  // lobby order, including pilots sharing a side
};

// "<side>=<address>/<key>,..." (the people line, the host's ticket) as (side, address, key); the address "-" is `self`,
// an unknown one or key empty.
std::vector<std::tuple<int, std::string, std::string>> parse_people(std::string_view text, const std::string &self) {
    std::vector<std::tuple<int, std::string, std::string>> people;
    std::istringstream items{std::string(text)};
    std::string item;
    while (std::getline(items, item, ',')) {
        const auto eq = item.find('='), slash = item.find('/');
        if (eq == std::string::npos || slash == std::string::npos || slash < eq) continue;
        const int side = std::atoi(item.substr(0, eq).c_str());
        if (side < 1 || side > BattleRules::side_count) continue;
        std::string address = item.substr(eq + 1, slash - eq - 1), key = item.substr(slash + 1);
        if (address == "-") address = self;
        // Another PC's word: only an address (it is connected to, kept in the ticket and put on the command line of the
        // game's next start) and a key of letters and digits; anything else is not known.
        else if (!NetLink::valid_address(address) && !NetLink::eos::is(address)) address.clear();
        if (key.size() > 64 || !std::all_of(key.begin(), key.end(), [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) != 0; }))
            key.clear();
        people.emplace_back(side, std::move(address), std::move(key));
    }
    return people;
}

std::optional<HostTicket> host_ticket() {
    std::ifstream in{std::filesystem::path(host_ticket_file)};
    if (!in) return std::nullopt;
    HostTicket t;
    long long time = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "port") t.port = std::atoi(value.c_str());
        else if (key == "side") t.side = std::atoi(value.c_str());
        else if (key == "listen") t.listen = value;
        else if (key == "id") t.id = value;
        else if (key == "key") t.key = value;
        else if (key == "peer" && t.peer_keys.size() < Lobby::max_people - 1) t.peer_keys.push_back(value);
        else if (key == "rules") t.rules = value;
        else if (key == "start") t.start = value;
        else if (key == "time") time = std::atoll(value.c_str());
        else if (key == "people")
            for (auto &[side, address, person_key] : parse_people(value, "")) {
                if (!address.empty()) t.addresses[side] = address;
                if (!person_key.empty()) t.keys[side] = person_key;
            }
    }
    const long long age = static_cast<long long>(std::time(nullptr)) - time;
    if (t.port <= 0 || t.side < 1 || t.id.empty() || t.start.empty() || t.rules.empty() || age < 0 || age > ticket_lifetime_s)
        return std::nullopt;
    return t;
}

void forget_host_ticket() {
    std::error_code error;
    std::filesystem::remove(std::filesystem::path(host_ticket_file), error);
}

// The host started again (connect_host_back for run): back to a deputy as a person coming back, or rebuilding the battle
// from the first person holding it (its takeover line answered) and the others to come on its port.
struct HostBack {
    bool as_client = false;
    std::string address;  // the deputy's
    int port = 0;
    HostTicket ticket;
    std::unique_ptr<NetLink::Listener> listener;
    std::unique_ptr<NetLink::Connection> first;
    int first_side = 0, first_peer = -1, first_known = -1;
};
std::optional<HostBack> g_back;

int parse_int(std::wstring_view text, const char *what) {
    try {
        std::size_t used = 0;
        const int value = std::stoi(std::wstring(text), &used);
        if (used == text.size()) return value;
    }
    catch (const std::exception &) {
    }
    throw std::runtime_error(std::format("Invalid {} on the command line", what));
}

// "<a>,<b>" (test options).
std::pair<int, int> parse_pair(std::wstring_view text, const char *what) {
    const auto comma = text.find(L',');
    if (comma == std::wstring_view::npos) throw std::runtime_error(std::format("{} needs <ms>,<length>", what));
    return {parse_int(text.substr(0, comma), what), parse_int(text.substr(comma + 1), what)};
}

void parse_endpoint(std::wstring_view text, Options &options) {
    const auto colon = text.rfind(L':');
    if (colon != std::wstring_view::npos) {
        options.address = utils::from_wstring(text.substr(0, colon));
        text = text.substr(colon + 1);
    }
    options.port = parse_int(text, "network port");
}

std::string side_list(unsigned sides) {
    std::string out;
    for (int id = 1; id < 32; ++id)
        if (sides & (1u << id)) out += (out.empty() ? "" : ",") + std::to_string(id);
    return out;
}

unsigned parse_sides(std::string_view list) {
    unsigned sides = 0;
    while (!list.empty()) {
        const auto comma = list.find(',');
        const int side = std::atoi(std::string(list.substr(0, comma)).c_str());
        if (side > 0 && side < 32) sides |= 1u << side;
        list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
    }
    return sides;
}

// The map the host plays: the command line's, else the one chosen in the map selector.
std::wstring host_map(const Options &options, const StandaloneSettings::Values &settings) {
    std::wstring map = !options.map.empty() ? options.map : settings.map;
    if (map.empty()) map = L"desert1_3e";
    if (!std::filesystem::path(map).has_extension()) map += L".cmap";
    return map;
}

void fail(const std::string &reason) {
    if (FLAG(g_Flags, GFLAG_APPCLOSE)) return;
    lgr.error("Net: {}")(reason);
    MessageBoxA(nullptr, reason.c_str(), "Planetary Battles Online", MB_OK | MB_ICONWARNING);
}

// The way back to a client's battle, including a failure during loading.
void save_ticket(const Options &options, const Start &start) {
    if (start.key.empty()) return;
    const std::filesystem::path path(ticket_file);
    auto temporary = path;
    temporary += L".tmp";
    std::ofstream out(temporary, std::ios::trunc);
    out << std::format("host={}\nport={}\nkey={}\nside={}\nmap={}\ntime={}\n", options.address, options.port, start.key,
                       start.side, utils::from_wstring(std::filesystem::path(start.map).stem().wstring()),
                       static_cast<long long>(std::time(nullptr)));
    out.close();
    if (!out || !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        lgr.warning("Net: could not save the return ticket");
        std::error_code error;
        std::filesystem::remove(temporary, error);
    }
}

std::wstring rejoin_arguments(const std::string &address, int port, const std::wstring &name) {
    std::wstring arguments = L" --net-rejoin " + utils::to_wstring(std::format("{}:{}", address, port));
    if (!name.empty()) arguments += L" --lobby-name " + name;
    return arguments;
}

// Before the battle's data is loaded: the language chosen (GameLanguage).

struct Battle {
    Options options;
    Start start;
    Lockstep::Session session;
    std::ofstream trace;
    std::ofstream commands;  // logs\battle-commands-<stamp>.txt: this battle as a lab command replay
    std::wstring log_stamp;  // the battle's start (LogFolder::stamp), in its log files' names
    std::vector<Commands::Command> bot;
    std::size_t bot_next = 0;
    int last_time = -1;
    std::chrono::steady_clock::time_point clock;
    std::chrono::steady_clock::time_point last_advance;  // for the slow-frame note
    bool host_left_early = false;  // a client's host went before the battle was decided
    bool eos_sent = false;         // a client's eos:<id> went to the host (NetLink::eos::own_address)
    int test_turret_building = 0;  // --net-test-turret: the building it ordered turrets at
    int test_drive_robot = 0;      // --net-test-drive: the robot it drives
    int budget_ms = 0;  // game time the real clock allows this iteration
    int steps = 0;      // steps run this iteration
    bool exiting = false;
    std::deque<std::pair<int, std::string>> dumps;  // recent world dumps, for a desync report
    // The battle stream's draws after each step of the last 20 s, for a desync report: the two people's lists show the
    // step where one drew a number the other did not (a world equal in every dumped field can differ only so).
    std::deque<std::pair<int, std::uint64_t>> draws;
    bool desync_shown = false;
    bool watching_shown = false;  // this person lost or gave up and watches on
    bool watched = false;         // watched before the battle was decided
    bool decided = false;         // one side is left, or no person plays any more
    bool end_shown = false;
    unsigned gone_sides = 0;  // sides whose leaving was announced
    // The waiting window.
    using Time = std::chrono::steady_clock::time_point;
    Time stall_since{};                 // this peer could not step since; empty: it steps
    std::vector<Time> blocking_since;   // host: since when each peer keeps the battle waiting
    Time last_announce{};               // host: the last W line
    bool announced = false;             // host: the clients were told of a wait not yet over
    std::vector<Lockstep::Session::Wait> host_waits;  // client: the host's latest W line
    Time waits_at{};                    // client: when it came
    bool swallow_up = false;            // the button press was the window's: so is the release
    bool device_lost = false;           // noted: the device is lost (the battle goes on undrawn)
    // Coming back after a lost connection.
    struct Back {
        std::unique_ptr<NetLink::Connection> link;
        int peer = -1;  // the person's peer once their key was taken; -1: no hello yet
        Time since;
        bool ready = false;
        bool snapshot_offered = false;
        bool snapshot_requested = false;
        std::optional<BattleSnapshot::SnapshotSender> snapshot;
        std::string resume_key;
    };
    std::unique_ptr<NetLink::Listener> listener;  // host: people coming back
    std::vector<Back> coming_back;                 // host: their new connections, until loaded
    Time return_pause_until{};
    std::optional<BattleSnapshot::RejoinReceiver> snapshot_receiver;
    bool snapshot_applied = false;
    std::array<std::string, BattleRules::side_count> keys;  // host: each client's key, by side
    std::vector<std::string> peer_keys;  // host: each client's return key, in lockstep peer order
    bool catching = false;          // client: replaying the battle to come back into it
    Time catch_poll_at{};           // poll on real time while already-queued turns are being replayed
    Time catch_frame{};             // when this iteration's replay began
    Time caught_at{};               // client: the replay reached the last turn known then (held back from it a while)
    // The host gone (client), the battle holding: a relay is looked for, the old host's place and the deputies (every
    // other person, in side order) in turn; on a connection made the takeover line goes, its answer awaited (asking).
    struct Asking {
        std::unique_ptr<NetLink::Connection> link;
        int side = 0;  // the deputy asked; 0: the old host's place
        std::string address;
        int port = 0;
        Time since;
        bool resume = false;
    };
    std::map<int, std::string> addresses;  // each person's address by side, as the host saw them (its people line)
    std::string host_address;  // the battle's host, as this client reached it
    int base_port = 0;         // its port; a deputy listens on base_port + its side
    Time gone_since{};         // the host gone (the battle holds) since; empty: not
    int gone_host = 0;         // its side
    std::vector<int> deputies;
    std::size_t trying = 0;    // the deputy being tried
    int rounds = 0;            // times every deputy was tried
    Time trying_since{};
    std::unique_ptr<NetLink::Connector> connector;  // to the deputy tried
    Time connector_at{};
    std::unique_ptr<NetLink::Connector> to_host;    // to the old host's place
    Time to_host_at{};
    std::optional<Asking> asking;
    bool deputy = false;     // listening for the others (listener)
    Time relay_since{};      // relay: since it holds the battle in the host's place
    int gone_window = 0;     // the gone host's window is up: its BattleWait::Window::host_gone
    bool rejoin_restart = false;    // the game starts again to come back to this battle
    bool return_requested = false;  // the removed client chose to reconnect with its loaded battle
    bool resuming = false;          // catching up on a connection that kept the local battle
    bool own_gave_up = false;
    bool test_left = false;         // --net-test-leave: the Exit is issued
    bool test_history = false;      // --net-test-history: done
    // The delay during the battle (host): pings every half second, the round trips of each peer, since when a lower
    // delay would do.
    int ping_id = 0;
    Time last_poll{}, report_at{}, last_local_stall{};
    int poll_gap = 0, pump_ms = 0, frame_ms = 0, max_rtt = 0, replies = 0, spikes = 0, raises = 0;
    size_t max_queue = 0;
    Time last_ping{};
    Time host_message{};
    std::map<int, Time> pings_sent;
    BattleDelay::Recovery delay_recovery;
    Time rtt_noted{};
    // How far ahead the turns were known at least (ms), since the host's last ping. A client's pace (keep_pace): -1
    // slower, 1 faster than the real clock until then; the ms owed meanwhile; the host's spare less its own since.
    int least_lead = INT_MAX;
    int pace = 0;
    Time pace_until{};
    int pace_rest = 0;
    std::deque<int> spares;
    Time wait_from{};     // waiting for a turn since then
    Time long_wait_at{};  // the end of the last wait of 150 ms or more
    Time fps_noted{};  // the frame rate notes: since then, from that battle time, the longest frame meanwhile
    int fps_noted_at = 0;
    int slowest_frame = 0;
    int stalled_frames = 0;  // frames that waited for a turn meanwhile (a step was due, its turn not known)
    bool stalled_now = false;
    Time delay_watch_from{};  // host: the delay follows the round trips from then on
    int shown_delay = 0;  // the delay last said in a notice
    std::deque<std::tuple<Time, int, std::string>> lagged;  // --net-test-lag: lines held back, in order

    Battle(const Options &o, const Start &s, Lockstep::Session &&session)
        : options(o), start(s), session(std::move(session)) {}
};

bool russian() {
    return GameLanguage::russian();
}

void update_title(Battle &b) {
    // "Planetary Battles Online - host, side 1" in Russian, with the latest note.
    std::wstring title = L"Planetary Battles Online \u2014 ";
    title += b.session.is_host() ? L"\u0445\u043e\u0441\u0442" : L"\u043a\u043b\u0438\u0435\u043d\u0442";
    title += std::format(L", \u0441\u0442\u043e\u0440\u043e\u043d\u0430 {}", b.start.side);
    if (!b.session.started()) title += L" \u2014 \u0436\u0434\u0451\u043c \u0438\u0433\u0440\u043e\u043a\u043e\u0432";
    SetWindowTextW(g_Wnd, title.c_str());
}

void note(Battle &b, const std::string &event) {
    lgr.warning("Net: {}")(event);
    if (b.trace.is_open()) {
        b.trace << std::format("event t={} {}\n", g_MatrixMap->GetTime(), event);
        b.trace.flush();
    }
}

// Next to the trace, or in a played battle in the logs folder: comparing the two people's files shows which objects
// differ.
void write_desync_dump(Battle &b, int time) {
    const std::wstring path = b.options.trace.empty()
                                      ? LogFolder::file(std::format(L"desync-{}-{}s-side{}.txt", b.log_stamp, time / 1000, b.start.side)).wstring()
                                      : b.options.trace + std::format(L".desync-{}.txt", time);
    for (const auto &[t, dump] : b.dumps) {
        if (t != time) continue;
        std::ofstream out{std::filesystem::path(path)};
        out << std::format("side {} t={} draws={}\n", b.start.side, time, [&] {
            for (const auto &[at, n] : b.draws)
                if (at == time) return std::to_string(n);
            return std::string("?");
        }()) << dump;
        // Each step's draws where they changed (the earlier ones, then every change up to the report).
        out << "draws after each step (t count):\n";
        std::uint64_t last = ~std::uint64_t{0};
        for (const auto &[at, n] : b.draws) {
            if (n == last) continue;
            out << std::format("  {} {}\n", at, n);
            last = n;
        }
        note(b, "desync: world written to " + utils::from_wstring(path));
    }
}

void send_out(int peer, const std::string &line) {
    for (std::size_t i = 0; i < g_links.size(); ++i)
        if (g_links[i] && (peer < 0 || peer == int(i))) g_links[i]->send_line(line);
}

void route(Battle &b) {
    const auto t = std::chrono::steady_clock::now();
    const bool lag = b.options.test_lag_ms >= 0 && g_MatrixMap->GetTime() >= b.options.test_lag_ms &&
                     (b.options.test_lag_end_ms < 0 || g_MatrixMap->GetTime() < b.options.test_lag_end_ms);
    for (Lockstep::Outgoing &o : b.session.take_outgoing()) {
        if (lag || !b.lagged.empty()) b.lagged.emplace_back(t + std::chrono::milliseconds(lag ? b.options.test_lag : 0), o.peer, std::move(o.line));
        else send_out(o.peer, o.line);
    }
    while (!b.lagged.empty() && std::get<0>(b.lagged.front()) <= t) {
        send_out(std::get<1>(b.lagged.front()), std::get<2>(b.lagged.front()));
        b.lagged.pop_front();
    }
}

// Host: raise promptly on sustained application RTT; lower one turn after five stable seconds.
// Recovery requires fresh samples from every active peer and excludes pings sent during loading.
auto latency_tick() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

void watch_delay(Battle &b) {
    const auto t = std::chrono::steady_clock::now();
    if (!b.session.started() || b.decided) return;
    if (b.delay_watch_from == Battle::Time{}) b.delay_watch_from = t + std::chrono::seconds(5);
    for (const auto &[peer, id] : b.session.take_pongs()) {
        const auto sent = b.pings_sent.find(id);
        if (sent == b.pings_sent.end() || sent->second < b.delay_watch_from) continue;
        const int rtt = int(std::chrono::duration_cast<std::chrono::milliseconds>(t - sent->second).count());
        ++b.replies;
        b.max_rtt = std::max(b.max_rtt, rtt);
        if (rtt >= 500) ++b.spikes;
        const bool stalled = b.last_local_stall > sent->second;
        note(b, std::format("latency rx={} peer={} app_ms={} tick={} local_stall={}", id, peer, rtt, latency_tick(), int(stalled)));
        b.delay_recovery.observe(peer, rtt, t, stalled);
        if (rtt >= 500 && t - b.rtt_noted >= std::chrono::seconds(5)) {
            note(b, std::format("slow application RTT: peer={} ping={} rtt={} ms, host longest frame={} ms, waiting frames={}",
                                peer, id, rtt, b.slowest_frame, b.stalled_frames));
            b.rtt_noted = t;
        }
    }
    if (t - b.last_ping >= std::chrono::milliseconds(500)) {
        b.last_ping = t;
        b.pings_sent[++b.ping_id] = t;
        note(b, std::format("latency tx={} tick={}", b.ping_id, latency_tick()));
        b.session.ping(b.ping_id, b.least_lead == INT_MAX ? -1 : b.least_lead);
        b.least_lead = INT_MAX;
        std::erase_if(b.pings_sent, [&](const auto &p) { return t - p.second > std::chrono::seconds(10); });
    }
    if (!BattleRules::delay_follows() || t < b.delay_watch_from) return;
    std::vector<bool> active(std::size_t(b.session.peer_count()));
    for (std::size_t i = 0; i < active.size(); ++i)
        active[i] = b.session.peer_live(int(i)) && !b.session.peer_catching_up(int(i));
    const int turn = b.start.config.turn_ms;
    const int least = b.start.delay_auto ? 2 : b.start.config.delay;
    const int now = b.session.delay();
    const auto decision = b.delay_recovery.update(now, least, turn, t, active);
    if (decision.turns != now) {
        note(b, std::format("application RTT typical={} peak={} ms, all peers fresh={}: battle delay {} -> {} ms",
                            decision.typical_ms, decision.peak_ms, decision.complete, now * turn, decision.turns * turn));
        if (decision.turns > now) ++b.raises;
        note(b, std::format("latency reason={} tick={} floor_ms={}",
                            decision.turns > now ? "median" : "stable_5of6_5s", latency_tick(), least * turn));
        b.session.set_delay(decision.turns);
    }
}

// Client: its game time keeps the turns known as far ahead as the host's. A lag on the host's lines stops a client
// while the host goes on, up to the delay's turns ahead; back to the real clock the client would stay behind and the
// host would know its turns just in time, waiting for each on any jitter (the picture in jerks while fps stays 60);
// a client ahead (as after a lag the other way) waits so itself. So each of the host's pings says how far ahead it knew
// the turns at least since the last, and the client compares that with its own least meanwhile. When the middle of
// three such differences is over 40 ms, the client runs 5% slower (the host has more to spare) or faster, as long as
// moving half the difference takes (the other half is the host's: its turns wait for the client's), then measures
// afresh. Not from a second after a wait of 150 ms or more: the time lost then is partly made up at once (loop_now's
// budget); a client ahead waits for each turn, shortly. The battle is the same: only when its steps run changes.
void keep_pace(Battle &b) {
    const auto t = std::chrono::steady_clock::now();
    const auto leads = b.session.take_host_leads();
    if (b.pace != 0) {
        if (t < b.pace_until) return;  // what was known meanwhile tells the pace, not the clock
        b.pace = 0;
        b.pace_rest = 0;
        b.spares.clear();
        b.least_lead = INT_MAX;
        return;
    }
    const bool long_wait = b.wait_from != Battle::Time{} && t - b.wait_from >= std::chrono::milliseconds(150);
    if (long_wait || t - b.long_wait_at < std::chrono::seconds(1)) {
        b.spares.clear();
        b.least_lead = INT_MAX;
        return;
    }
    for (const int lead : leads) {
        if (b.least_lead != INT_MAX) b.spares.push_back(lead - b.least_lead);
        b.least_lead = INT_MAX;
    }
    while (b.spares.size() > 3) b.spares.pop_front();
    if (b.spares.size() < 3) return;
    std::array<int, 3> last{b.spares[0], b.spares[1], b.spares[2]};
    std::sort(last.begin(), last.end());
    const int spare = last[1];
    if (std::abs(spare) <= 40) return;
    b.pace = spare > 0 ? -1 : 1;
    const int length = std::min(std::abs(spare), 1000) * 10;
    b.pace_until = t + std::chrono::milliseconds(length);
    note(b, std::format("{} the turns {} ms further ahead: {}% for {} ms", spare > 0 ? "the host knows" : "this client knows",
                        std::abs(spare), spare > 0 ? 95 : 105, length));
}

// Every peer: a notice when the battle's delay changed (the host's choice).
void show_delay(Battle &b) {
    const int delay = b.session.delay();
    if (b.shown_delay == 0) b.shown_delay = delay;
    if (delay == b.shown_delay || b.catching) return;
    b.shown_delay = delay;
    const bool ru = russian();
    BattleNotice::show(std::format(L"{} {} {}", ru ? L"Задержка боя:" : L"Battle delay:", delay * b.start.config.turn_ms, ru ? L"мс" : L"ms"));
}

std::wstring side_name(const Battle &b, int side) {
    return side >= 1 && side <= BattleRules::side_count ? b.start.names[std::size_t(side - 1)] : std::wstring();
}

std::wstring pilot_name(const Battle &b, int side, int pilot) {
    if (pilot > 0 && std::size_t(pilot) <= b.start.players.size() && b.start.players[pilot - 1].first == side)
        return b.start.players[pilot - 1].second;
    return side_name(b, side);
}

// "Player Rover (Keller)"; without a name, the faction alone.
std::wstring person_of(const Battle &b, int side, bool ru, int pilot = 0) {
    const auto name = pilot_name(b, side, pilot);
    return name.empty() ? std::wstring(Factions::name(side, ru))
                        : (ru ? L"Игрок " : L"Player ") + name + L" (" + Factions::name(side, ru) + L")";
}

void show_departure(const Battle &b, int side, int pilot, int how) {
    const bool ru = russian();
    const wchar_t *what = how == 5 ? (ru ? L"перезагружает бой из-за рассинхрона" : L"replays the battle after a desync")
                          : how == 4 ? (ru ? L"выгнан хостом из боя" : L"was kicked out by the host")
                          : how == 3 ? (ru ? L"отключён хостом" : L"was removed by the host")
                          : how == 2 ? (ru ? L"потерял связь" : L"lost the connection")
                          : how == 1 ? (ru ? L"вышел из боя" : L"left the battle")
                                     : (ru ? L"сдался" : L"gave up");
    BattleNotice::show(person_of(b, side, ru, pilot) + L" " + what);
}

std::string battle_id(const Battle &b) { return std::format("{:08x}", b.start.seed); }

std::optional<BattleSnapshot::Identity> snapshot_identity(const Battle &b) {
    auto hash = b.start.map_hash;
    if (hash.empty()) {
        // The start line can carry a short CLI map name. The map loader has
        // already resolved it to the path used by the package or filesystem.
        const auto map = MapShare::read(g_MatrixMap->MapName());
        if (!map) return std::nullopt;
        hash = MapShare::fingerprint(*map);
    }
    return BattleSnapshot::Identity{std::format("{}-{}-{}", battle_id(b), int(b.start.rules.random),
                                                     int(b.start.rules.delayed_damage_original)), GameData::build_fingerprint(),
                                    GameData::data_fingerprint(), std::move(hash)};
}

// The people's addresses and keys, for a relay in the host's place: <side>=<address>/<key>,... (this peer's own address
// "-": where the receiver reached it; unknown "?").
std::string people_text(const Battle &b) {
    std::string text;
    for (int side = 1; side <= BattleRules::side_count; ++side) {
        if (!(b.start.human_sides & (1u << side))) continue;
        const auto at = b.addresses.find(side);
        const std::string address = side == b.start.side                         ? "-"
                                    : at != b.addresses.end() && !at->second.empty() ? at->second
                                                                                     : "?";
        const std::string &key = b.keys[std::size_t(side - 1)];
        text += std::format("{}{}={}/{}", text.empty() ? "" : ",", side, address, key.empty() ? "-" : key);
    }
    return text;
}

void save_host_ticket(const Battle &b) {
    std::ofstream out{std::filesystem::path(host_ticket_file), std::ios::trunc};
    Start mine = b.start;
    mine.key.clear();
    out << std::format("port={}\nlisten={}\nid={}\nside={}\nkey={}\npeople={}\nrules={}\n{}\ntime={}\n", b.base_port,
                       b.options.address, battle_id(b), b.start.side, b.keys[std::size_t(b.start.side - 1)], people_text(b),
                       BattleRules::to_text(b.start.rules), "start=" + start_line(mine),
                       static_cast<long long>(std::time(nullptr)));
    for (const auto &key : b.peer_keys) out << "peer=" << key << '\n';
}

// people <text>: to every connection; the host keeps it in its ticket too.
void send_people(Battle &b) {
    const std::string line = "people " + people_text(b);
    for (auto &link : g_links)
        if (link) link->send_line(line);
    if (b.options.role == Role::Host && !b.own_gave_up) save_host_ticket(b);
}

void take_people(Battle &b, const std::string &line) {
    for (auto &[side, address, key] : parse_people(std::string_view(line).substr(7), b.options.address)) {
        if (!address.empty()) b.addresses[side] = address;
        if (!key.empty()) b.keys[std::size_t(side - 1)] = key;
    }
}

// Client with the host gone, listening: the first person to come makes this peer the relay in the host's place.
bool becomes_relay(Battle &b) {
    if (b.session.is_host()) return true;
    if (!b.deputy || !b.session.host_lost()) return false;
    std::vector<int> sides;
    for (int side = 1; side <= BattleRules::side_count; ++side)
        if (side != b.start.side && (b.start.human_sides & (1u << side))) sides.push_back(side);
    b.session.take_over(sides);
    g_links.clear();
    g_links.resize(sides.size());
    b.start.host_side = b.start.side;
    b.asking.reset();
    b.connector.reset();
    b.to_host.reset();
    b.relay_since = std::chrono::steady_clock::now();
    note(b, "this person relays the battle in the host's place");
    return true;
}

void refuse(NetLink::Connection &link, const std::string &reason) {
    link.send_line("refused " + reason);
    link.flush(500);
}

// Host: the first line of a connection made during the battle. Only a person who lost the connection may come
// back, with the key their start line gave them; they get the battle's start again and load it. False: refused.
bool take_back(Battle &b, Battle::Back &back, const std::string &line) {
    NetLink::Connection &link = *back.link;
    const auto hello = Lobby::parse_hello(line);
    if (!hello) {
        note(b, "a connection did not introduce itself: " + Lobby::brief(line));
        return false;
    }
    if (hello->version != Lobby::protocol_version) {
        refuse(link, std::format("version {}", Lobby::protocol_version));
        return false;
    }
    if (hello->build != GameData::build_fingerprint() || hello->data != GameData::data_fingerprint()) {
        refuse(link, hello->build != GameData::build_fingerprint() ? "build" : "data");
        return false;
    }
    if (!b.session.is_host()) {
        // A deputy with the host gone: one of this battle's people (their key, or their name) makes it the relay.
        bool ours = false;
        for (int side = 1; side <= BattleRules::side_count; ++side)
            if (side != b.start.side && (b.start.human_sides & (1u << side)) &&
                ((!hello->rejoin.empty() && b.keys[std::size_t(side - 1)] == hello->rejoin) ||
                 (!hello->name.empty() && PlayerName::same(b.start.names[std::size_t(side - 1)], hello->name))))
                ours = true;
        if (b.gone_host >= 1 && !hello->rejoin.empty() && hello->rejoin == b.keys[std::size_t(b.gone_host - 1)]) {
            note(b, "the host is back at this deputy: sent to its own place, as nobody relays here");
            refuse(link, "no relay");
            return false;
        }
        if (!ours || hello->rejoin.empty() || !becomes_relay(b)) {
            refuse(link, "started");
            return false;
        }
    }
    // A person gone from the battle with this name (they may have lost the way back: a new start of the game
    // elsewhere, a crash that took the ticket); the name stands for the key only while their side is free to take.
    int named = -1;
    for (int i = 0; i < b.session.peer_count(); ++i) {
        const int side = b.session.peer_side(i);
        if (side < 1 || side > BattleRules::side_count) continue;
        const auto player = std::size_t(i + 1);
        const auto &name = player < b.start.players.size() && b.start.players[player].first == side
                               ? b.start.players[player].second : b.start.names[std::size_t(side - 1)];
        if (!hello->name.empty() && PlayerName::same(name, hello->name) && !b.session.peer_live(i) &&
            b.session.can_rejoin(i) && !b.decided && g_MatrixMap->GetSideById(side)->GetStatus() == SS_ACTIVE)
            named = i;
    }
    if (hello->rejoin.empty()) {
        // Joining the lobby: it is a battle now. "back": they may come back to it (the lobby window does so).
        refuse(link, named >= 0 ? "started back" : "started");
        return false;
    }
    int peer = -1;
    for (int i = 0; i < b.session.peer_count(); ++i) {
        const int side = b.session.peer_side(i);
        if (side < 1 || side > BattleRules::side_count) continue;
        const auto &key = i < int(b.peer_keys.size()) ? b.peer_keys[std::size_t(i)] : b.keys[std::size_t(side - 1)];
        if (key == hello->rejoin) {
            peer = i;
            break;
        }
    }
    const bool authenticated = peer >= 0;
    if (!authenticated) peer = named;  // no key, or one of another battle
    const int side = b.session.peer_side(peer);
    const char *why = peer < 0 ? "unknown" : b.decided ? "over" : nullptr;
    if (!why && b.session.peer_live(peer)) {
        // The person is back on a new connection before the old one failed here: it has.
        note(b, std::format("side {} comes back while its old connection seemed open", side));
        b.session.lost(peer);
        g_links[std::size_t(peer)].reset();
    }
    if (!why && !b.session.can_rejoin(peer)) why = b.session.peer_kicked(peer) ? "kicked" : "left";
    if (!why && !authenticated && peer == b.session.returning_peer()) why = "unknown";
    if (!why && g_MatrixMap->GetSideById(side)->GetStatus() != SS_ACTIVE) why = "beaten";
    if (why) {
        refuse(link, std::string("rejoin ") + why);
        note(b, std::format("refused a person coming back: {}", why));
        return false;
    }
    for (Battle::Back &other : b.coming_back)
        if (&other != &back && other.peer == peer) other.peer = -2;  // an older attempt: dropped
    Start theirs = b.start;
    theirs.side = side;
    theirs.pilot = b.session.peer_pilot(peer);
    theirs.key = peer >= 0 && peer < int(b.peer_keys.size()) ? b.peer_keys[std::size_t(peer)] : b.keys[side - 1];
    const auto now = std::chrono::steady_clock::now();
    // A client that never signalled readiness can catch up from the initial
    // map state. In particular, avoid rebuilding a world only a few turns old.
    if (authenticated && b.session.peer_ready(peer) && !hello->replay_only && !b.gone_host) {
        if (b.session.pause_for_return(peer))
            b.return_pause_until = now + return_pause_limit;
        theirs.rejoin_snapshot = b.session.returning_peer() == peer;
    }
    back.snapshot_offered = theirs.rejoin_snapshot;
    link.send_line("rules " + BattleRules::to_text(b.start.rules));
    link.send_line(start_line(theirs));
    link.pump();
    back.peer = peer;
    note(b, std::format("side {} is coming back: loading the battle", side));
    const bool ru = russian();
    BattleNotice::show(person_of(b, side, ru, theirs.pilot) + (ru ? L" возвращается в бой" : L" is coming back"));
    return true;
}

// A relay (the host, a deputy or the host started again): a person whose host went comes in on a new connection with
// The preceding resume identifies the pilot even when several people share a side.
int returning_peer(const std::vector<int> &sides, const std::vector<std::string> &keys,
                   const std::string &key, int side) {
    if (key.empty() || keys.size() != sides.size()) return -1;
    const auto it = std::find(keys.begin(), keys.end(), key);
    if (it == keys.end()) return -1;
    const int peer = int(it - keys.begin());
    return sides[peer] == side ? peer : -1;
}

// takeover <battle> <side> <last whole turn>; the answer is relay <its side>, then the turns they lack. False: refused.
bool take_member(Battle &b, Battle::Back &back, const std::string &line) {
    NetLink::Connection &link = *back.link;
    std::istringstream in(line.substr(9));
    std::string id;
    int side = 0, known = -1;
    in >> id >> side >> known;
    const int seat = b.options.host_back ? returning_peer(b.start.client_sides, b.peer_keys, back.resume_key, side) : -1;
    if (id != battle_id(b) || side < 1 || side > BattleRules::side_count || b.decided ||
        (seat < 0 && (side == b.start.side || std::ranges::count(b.start.client_sides, side) > 1))) {
        refuse(link, "takeover other");
        return false;
    }
    // Two asking each other at once: the lower side is the relay.
    if (!b.session.is_host() && b.asking && b.asking->side == side && side < b.start.side) {
        refuse(link, "takeover busy");
        return false;
    }
    if (!becomes_relay(b)) {
        refuse(link, "takeover none");
        return false;
    }
    const int peer = seat >= 0 ? seat : b.session.peer_of_side(side);
    if (peer < 0 || b.session.peer_kicked(peer)) {
        refuse(link, "takeover kicked");
        return false;
    }
    if (b.session.peer_live(peer)) {  // its old connection seemed open here
        b.session.lost(peer);
        g_links[std::size_t(peer)].reset();
    }
    link.send_line(std::format("relay {}", b.start.side));
    if (const std::string address = link.remote_address(); !address.empty()) b.addresses[side] = address;
    // Route pending broadcasts to existing links before attaching a new
    // client. Its history already includes turns unlocked by releasing the pause.
    route(b);
    g_links[std::size_t(peer)] = std::move(back.link);
    b.session.member(peer, known);
    send_people(b);
    note(b, std::format("side {} is in on a new connection, at turn {}", side, known));
    return true;
}

// Resume only against the host that can authenticate this player's existing seat and already has its history.
bool take_resume(Battle &b, Battle::Back &back, const std::string &line) {
    NetLink::Connection &link = *back.link;
    if (!b.session.is_host() || b.options.host_back) {
        std::istringstream(line.substr(7)) >> back.resume_key;
        link.send_line("resume relay");  // the existing takeover exchange can recover a missing host
        link.pump();
        return false;
    }

    std::istringstream in(line.substr(7));
    std::string key, extra;
    int known = -1;
    if (!(in >> key >> known) || (in >> extra) || known < 0 || known > b.session.known_turn()) {
        refuse(link, "resume history");
        return true;
    }
    const auto found = std::find(b.peer_keys.begin(), b.peer_keys.end(), key);
    const int peer = int(found - b.peer_keys.begin());
    const int side = b.session.peer_side(peer);
    if (found == b.peer_keys.end() || !b.session.can_rejoin(peer) || b.decided || !b.session.started() ||
        g_MatrixMap->GetSideById(side)->GetStatus() != SS_ACTIVE) {
        refuse(link, "resume unavailable");
        return true;
    }

    if (b.session.peer_live(peer)) {
        b.session.lost(peer);
        g_links[std::size_t(peer)].reset();
    }
    if (b.session.returning_peer() == peer) b.session.release_return_pause();
    for (Battle::Back &other : b.coming_back)
        if (&other != &back && other.peer == peer) other.peer = -2;
    link.send_line(std::format("resumed {}", b.start.side));
    if (const std::string address = link.remote_address(); !address.empty()) b.addresses[side] = address;
    // Route pending broadcasts to existing links before attaching a new
    // client. Its history already includes turns unlocked by releasing the pause.
    route(b);
    g_links[std::size_t(peer)] = std::move(back.link);
    b.session.rejoin(peer, known);
    send_people(b);
    return true;
}

bool finish_loaded_return(Battle &b, Battle::Back &back) {
    const int peer = back.peer;
    if (!b.session.can_rejoin(peer) || b.decided || b.session.peer_live(peer) ||
        g_MatrixMap->GetSideById(b.session.peer_side(peer))->GetStatus() != SS_ACTIVE)
        return true;

    if (back.snapshot_requested) {
        const bool paused = back.snapshot_offered && peer == b.session.returning_peer();
        if (paused) {
            const int now = g_MatrixMap->GetTime();
            if (now < b.session.return_boundary()) return false;
            if (!back.snapshot && now == b.session.return_boundary()) {
                const auto began = std::chrono::steady_clock::now();
                try {
                    const BattleSnapshot::Boundary boundary{std::uint32_t(b.session.known_turn()), std::uint32_t(now),
                        std::uint32_t(b.start.config.turn_ms), std::uint32_t(b.start.config.step_ms)};
                    if (const auto identity = snapshot_identity(b)) {
                        if (const auto snapshot = g_MatrixMap->CaptureBattleSnapshot(*identity, boundary)) {
                            back.snapshot = BattleSnapshot::SnapshotSender::prepare(*snapshot);
                            if (!back.snapshot) note(b, "return snapshot envelope could not be encoded");
                        }
                    }
                    else note(b, "return snapshot unavailable: could not fingerprint the host map");
                }
                catch (...) {
                    note(b, "return snapshot capture failed");
                }
                if (back.snapshot) {
                    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - began);
                    note(b, std::format("return snapshot prepared: {} compressed bytes in {} us",
                                        back.snapshot->compressed_size(), elapsed.count()));
                }
            }
        }
        if (paused && back.snapshot) {
            if (!back.snapshot->queue(*back.link)) return false;
            note(b, std::format("return snapshot sent: side {}, t={}", b.session.peer_side(peer),
                                b.session.return_boundary()));
        }
        else {
            back.link->send_line("snapshot-unavailable");
            note(b, "return snapshot unavailable; sending full replay");
        }
    }
    if (!back.snapshot && peer == b.session.returning_peer()) b.session.release_return_pause();

    if (const std::string address = back.link->remote_address(); !address.empty())
        b.addresses[b.session.peer_side(peer)] = address;
    // Route pending broadcasts to existing links before attaching a new
    // client. Its history already includes turns unlocked by releasing the pause.
    route(b);
    g_links[std::size_t(peer)] = std::move(back.link);
    b.session.rejoin(peer);
    send_people(b);
    return true;
}

// Host: a reserved pause includes map loading and transfer and expires independently of the connection.
void poll_coming_back(Battle &b) {
    if (!b.listener) return;
    const auto t = std::chrono::steady_clock::now();
    const int returning = b.session.returning_peer();
    if (returning >= 0 && (t >= b.return_pause_until || b.decided || !b.session.can_rejoin(returning))) {
        if (t >= b.return_pause_until) note(b, "return pause: deadline expired");
        b.session.expire_return_pause();
    }
    // (No more at once than a battle's people could be: the rest are closed, and may try again.)
    while (auto link = b.listener->accept(0))
        if (b.coming_back.size() < 16) b.coming_back.push_back({std::move(link), -1, t, false, false, false, {}, {}});
    for (std::size_t i = 0; i < b.coming_back.size();) {
        Battle::Back &back = b.coming_back[i];
        const bool open = back.link->pump();
        bool done = back.peer == -2;
        std::string line;
        while (!done && back.link->next_line(line)) {
            if (back.peer < 0 && line.starts_with("resume ")) {
                done = take_resume(b, back, line);
            }
            else if (back.peer < 0 && line.starts_with("takeover ")) {
                take_member(b, back, line);  // the connection is the peer's now, or refused
                done = true;
            }
            else if (back.peer < 0) {
                done = !take_back(b, back, line);
            }
            else if (!back.ready && (line == "ready" || line == "ready snapshot")) {
                back.ready = true;
                back.snapshot_requested = line == "ready snapshot";
            }
            else if (line == "bye") {
                done = true;
            }
        }
        if (open && !done && back.ready) done = finish_loaded_return(b, back);
        if (done || !open || t - back.since > (back.peer < 0 ? std::chrono::duration_cast<std::chrono::milliseconds>(hello_wait)
                                                              : std::chrono::duration_cast<std::chrono::milliseconds>(back_load_wait))) {
            if (back.peer >= 0 && back.peer == b.session.returning_peer() && !b.session.peer_live(back.peer))
                b.session.release_return_pause();
            b.coming_back.erase(b.coming_back.begin() + std::ptrdiff_t(i));
            continue;
        }
        ++i;
    }
}

// The host's: a client's own address over Epic Online Services. It is the one the others get for it (the people
// line): a deputy in the host's place is then reached by everyone, whether each came in over a LAN, a VPN or EOS.
void take_eos(Battle &b, int peer, const std::string &address) {
    if (b.options.role != Role::Host || !NetLink::eos::is(address)) return;
    const int side = b.session.peer_side(peer);
    // 127.x: on the host's own PC (a test's copies share one EOS identity there).
    if (side < 1 || b.addresses[side] == address || b.addresses[side].starts_with("127.")) return;
    b.addresses[side] = address;
    note(b, std::format("side {} is also at {}", side, address));
    send_people(b);
}

// A client's: its own address over EOS to the host, once the bridge told it.
void send_own_eos(Battle &b) {
    if (b.eos_sent || b.options.role != Role::Client || g_links.empty() || !g_links[0]) return;
    const std::string own = NetLink::eos::own_address();
    if (own.empty()) return;
    g_links[0]->send_line("eos " + own);
    b.eos_sent = true;
}

void retry_snapshot_as_replay(Battle &b, std::string_view reason) {
    if (b.rejoin_restart) return;
    note(b, std::format("return snapshot {}; restarting with full replay", reason));
    b.options.rejoin_replay = true;
    b.rejoin_restart = true;
    SETFLAG(g_Flags, GFLAG_EXITLOOP);
}

bool receive_snapshot(Battle &b, std::string &line) {
    using BattleSnapshot::RejoinResult;
    if ((b.snapshot_receiver || b.snapshot_applied) && line == "return-rejected") {
        retry_snapshot_as_replay(b, "failed the host's checkpoint");
        return true;
    }
    if (!b.snapshot_receiver) return false;
    const auto began = line.starts_with("history ") ? std::chrono::steady_clock::now() : Battle::Time{};
    const auto result = b.snapshot_receiver->consume(line, b.session, b.start.config, *g_MatrixMap);
    if (result == RejoinResult::ignored) return false;
    if (result == RejoinResult::waiting) return true;
    b.snapshot_receiver.reset();
    if (result == RejoinResult::invalid) retry_snapshot_as_replay(b, "could not restore the battle");
    if (result == RejoinResult::restored) {
        b.snapshot_applied = true;
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - began);
        note(b, std::format("return snapshot applied: turn {}, t={}, restored and checked in {} us",
                            b.session.known_turn(), g_MatrixMap->GetTime(), elapsed.count()));
    }
    return true;
}

void pump(Battle &b) {
    const auto begin = std::chrono::steady_clock::now();
    if (b.last_poll != Battle::Time{})
        b.poll_gap = std::max(b.poll_gap, int(std::chrono::duration_cast<std::chrono::milliseconds>(begin - b.last_poll).count()));
    if (b.last_poll != Battle::Time{} && begin - b.last_poll >= std::chrono::milliseconds(150))
        b.last_local_stall = begin;
    b.last_poll = begin;
    poll_coming_back(b);
    send_own_eos(b);
    const bool awaiting_history = b.options.rejoin && b.trace.is_open() && b.session.history_turn() < 0;
    const bool was_started = b.session.started();
    const bool was_catching = b.session.catching_up();
    const bool was_kicked = b.session.dropped() == 3;
    for (int pass = 0; pass < 2; ++pass) {  // received turns can make the host send at once
        route(b);
        for (std::size_t i = 0; i < g_links.size(); ++i) {
            auto &link = g_links[i];
            if (!link) continue;
            b.max_queue = std::max(b.max_queue, link->queued());
            const bool open = link->pump();
            std::string line;
            while (link->next_line(line)) {
                if (!b.session.is_host() && i == 0) b.host_message = begin;
                if (!b.session.is_host() && i == 0 && receive_snapshot(b, line)) {
                    if (b.rejoin_restart) break;
                    continue;
                }
                if (!b.session.is_host() && line.starts_with("ping "))
                    note(b, std::format("latency echo={} tick={}", line.substr(5, 12).substr(0, line.find(' ', 5) - 5), latency_tick()));
                if (line.starts_with("people ")) take_people(b, line);
                else if (line.starts_with("eos ")) take_eos(b, int(i), line.substr(4));
                else b.session.receive(int(i), line);
            }
            // EOS may keep the local TCP socket open indefinitely after traffic stops.
            // Only recover a running, blocked battle. Loading, returns and pause are separate states.
            if (open && !b.session.is_host() && i == 0 && !b.catching && !b.resuming &&
                !b.return_requested && !b.rejoin_restart && !b.exiting && !b.decided &&
                b.session.started() && b.session.peer_live(0) && !b.start.key.empty() &&
                BattleDelay::host_silent(b.host_message, begin) && NetLink::eos::is(b.options.address) &&
                !b.session.can_step(g_MatrixMap->GetTime())) {
                note(b, "EOS silent for 15 seconds while waiting for turns; reconnecting the loaded battle");
                b.host_message = {};
                b.session.lost(0);
                link.reset();
                // A silent bridge can outlive a crashed host. Keep our turns and use
                // watch_host_gone's retries and takeover handshake when possible.
                b.return_requested = !b.session.host_lost() || b.addresses.empty();
                b.asking.reset();
                b.to_host.reset();
                continue;
            }
            if (!open) {
                if (!b.session.is_host() && i == 0 && (b.snapshot_receiver ||
                    (b.snapshot_applied && b.session.returning_side() > 0 && b.session.catching_up())))
                    retry_snapshot_as_replay(b, "connection ended before verification");
                b.session.lost(int(i));
                link.reset();
            }
        }
    }
    route(b);
    for (std::size_t i = 0; i < g_links.size(); ++i) {
        auto &link = g_links[i];
        if (!link) continue;
        link->pump();
        if (!b.session.peer_live(int(i))) {  // removed, or the host removed this person
            link->flush(500);
            link.reset();
        }
    }
    for (Commands::Command &c : b.session.take_scheduled()) Commands::schedule(std::move(c));
    if (awaiting_history && b.session.history_turn() >= 0)
        note(b, std::format("rejoin: received history through turn {}", b.session.history_turn()));
    if (!was_kicked && b.session.dropped() == 3) forget_rejoin_ticket();
    if (b.resuming && !b.session.peer_live(0)) {
        b.resuming = false;
        if (b.session.dropped() != 3) {
            note(b, "lost the connection during resume; returning by full replay");
            b.rejoin_restart = true;
            SETFLAG(g_Flags, GFLAG_EXITLOOP);
        }
    }
    if (!b.session.is_host() && was_catching && !b.session.catching_up() &&
        b.session.peer_live(0)) {
        b.resuming = false;
        if (b.session.side_gone(b.start.side) < 0)
            Commands::set_interface_input(true);  // the teammate's side never needed a Rejoin command
    }
    for (const auto &[side, text] : b.session.take_chat()) {
        std::wstring wide;
        try {
            wide = utils::to_wstring(text);
        }
        catch (...) {
            continue;
        }
        // (What people write is theirs: no log or trace keeps it.)
        BattleChat::show(side, side_name(b, side), wide, russian());
    }
    bool title = b.session.started() != was_started;
    for (const std::string &event : b.session.take_events()) {
        note(b, event);
        title = true;
    }
    if (const int t = b.session.first_desync(); t >= 0 && !b.desync_shown) {
        b.desync_shown = true;
        BattleNotice::show(std::format(L"{} (t={} {})", russian() ? L"\u0420\u0430\u0441\u0441\u0438\u043d\u0445\u0440\u043e\u043d\u0438\u0437\u0430\u0446\u0438\u044f!" : L"Desync!",
                                       t / 1000, russian() ? L"\u0441" : L"s"),
                           0xFFFF6060);
        write_desync_dump(b, t);
        title = true;
    }
    // A desync repaired: the host (always right) has the person whose battle went apart replay it; once more at the same
    // place, or the fourth time, it is only reported.
    if (b.session.is_host()) {
        for (const auto &[peer, time] : b.session.take_desyncs()) {
            if (time != b.session.first_desync()) write_desync_dump(b, time);
            const int side = b.session.peer_side(peer);
            if (!BattleRules::auto_resync() || b.decided || !b.session.peer_live(peer)) continue;
            if (b.session.peer_resync_at(peer) == time || b.session.peer_resyncs(peer) >= 3) {
                note(b, std::format("side {} went apart at t={} again: not repaired", side, time));
                b.session.unfixed(side, time);
                continue;
            }
            b.session.resync(peer, time);
        }
    }
    for (const auto &[side, time] : b.session.take_unfixed()) {
        const bool ru = russian();
        BattleNotice::show(std::format(L"{}{}{} (t={} {})", ru ? L"Рассинхрон: " : L"Desync: ", person_of(b, side, ru),
                                       ru ? L" — исправить не удалось" : L" could not be repaired", time / 1000, ru ? L"с" : L"s"),
                           0xFFFF6060);
    }
    if (!b.session.is_host() && b.session.resync_asked() >= 0 && !b.rejoin_restart) {
        // This battle went apart from the host's: it starts again and replays the host's turns.
        note(b, std::format("resync: apart at t={}; the game starts again to replay the battle", b.session.resync_asked()));
        write_desync_dump(b, b.session.resync_asked());
        if (b.snapshot_applied) b.options.rejoin_replay = true;
        b.rejoin_restart = true;
        SETFLAG(g_Flags, GFLAG_EXITLOOP);
    }
    if (g_MatrixMap->IsSpectating() && !b.watching_shown) {
        b.watching_shown = true;
        BattleNotice::show(russian() ? L"\u0412\u044b \u043d\u0430\u0431\u043b\u044e\u0434\u0430\u0435\u0442\u0435 \u0437\u0430 \u0431\u043e\u0435\u043c. \u0412\u044b\u0439\u0442\u0438: \u041c\u0435\u043d\u044e, \u0412\u044b\u0445\u043e\u0434"
                                     : L"You are watching the battle. To leave: Menu, Exit");
    }
    if (title) update_title(b);
}

// Test: this person points a new turret at one of its buildings with a free turret place, as the build
// buttons do, or builds it at the first free place as a click does.
void test_turret(Battle &b, bool open) {
    CMatrixSideUnit *side = g_MatrixMap->GetPlayerSide();
    if (!open) {
        CMatrixBuilding *base = side->m_CannonForBuild.m_ParentBuilding;
        side->m_CannonForBuild.Delete();
        side->m_CurrentAction = NOTHING_SPECIAL;
        CPoint places[MAX_PLACES];
        if (!base || base->GetPlacesForTurrets(places) < 1) {
            note(b, std::format("test: turret put away (no free place; places {}, turrets {} of {})", base ? base->m_TurretsPlacesCnt : -1, base ? base->m_TurretsHave : -1, base ? base->m_TurretsMax : -1));
            return;
        }
        float angle = 0;
        for (int i = 0; i < base->m_TurretsPlacesCnt; ++i)
            if (base->m_TurretsPlaces[i].m_Coord == places[0]) angle = float(base->m_TurretsPlaces[i].m_Angle);
        Commands::Command command;
        command.side = side->m_Id;
        command.type = Commands::Type::BuildTurret;
        command.x = places[0].x * GLOBAL_SCALE_MOVE;
        command.y = places[0].y * GLOBAL_SCALE_MOVE;
        command.target = base->GetSimId();
        command.params = {1, g_MatrixMap->m_RN.FindInPL(places[0]), std::bit_cast<int>(angle)};
        // Twice, as a quick second click on the place still green: only one turret may come of it.
        Commands::issue(command);
        Commands::issue(command);
        b.test_turret_building = base->GetSimId();
        note(b, std::format("test: turret ordered twice at building {} (turrets {})", base->GetSimId(), base->m_TurretsHave));
        return;
    }
    for (CMatrixMapStatic *ms = CMatrixMapStatic::GetFirstLogic(); ms; ms = ms->GetNextLogic())
        if (CPoint places[MAX_PLACES]; ms->IsLiveBuilding() && ms->GetSide() == side->m_Id && ms->AsBuilding()->GetPlacesForTurrets(places) > 0) {
            side->m_ActiveObject = ms;
            side->m_CurrSel = BASE_SELECTED;
            const auto began = std::chrono::steady_clock::now();
            g_IFaceList->BeginBuildTurret(1);
            if (side->m_CannonForBuild.m_Cannon) side->m_CannonForBuild.m_Cannon->RNeed(MR_Matrix | MR_Graph);
            const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began);
            // What the preview costs every step: its search of free places.
            const auto search = std::chrono::steady_clock::now();
            for (int i = 0; i < 100; ++i) ms->AsBuilding()->GetPlacesForTurrets(places);
            const auto each = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - search) / 100;
            note(b, std::format("test: turret pointed at base {} ({} ms to load it, {} us a place search)", ms->GetSimId(),
                                took.count(), each.count()));
            return;
        }
    note(b, "test: no building with a free turret place");
}

// Test: this person enters an available robot, drives it in a fixed pattern through the same commands as the
// keys (forward, forward turning left, firing ahead while turning right, back) and leaves it.
void test_drive(Battle &b, int now) {
    CMatrixSideUnit *side = g_MatrixMap->GetPlayerSide();
    const int start = b.options.test_drive_ms, end = start + b.options.test_drive_length;
    if (now == start) {
        std::vector<CMatrixMapStatic *> available;
        for (CMatrixMapStatic *ms = CMatrixMapStatic::GetFirstLogic(); ms; ms = ms->GetNextLogic())
            if (ms->IsLiveRobot() && ms->GetSide() == side->m_Id && !ms->DrivingSide() &&
                !ms->AsRobot()->IsDisableManual() &&
                ms->AsRobot()->m_CurrState == ROBOT_SUCCESSFULLY_BUILD) {
                available.push_back(ms);
                if (!b.options.test_drive_seed) break;
            }
        if (available.empty()) {
            note(b, "test: no robot to drive");
            return;
        }
        std::mt19937 chooser(b.options.test_drive_seed);
        auto *robot = available[std::uniform_int_distribution<std::size_t>(0, available.size() - 1)(chooser)];
        b.test_drive_robot = robot->GetSimId();
        Commands::set_interface_input(false);  // the pattern, not this PC's keyboard
        side->RequestDrive(Commands::DriveAction::Enter, robot);
        note(b, std::format("test: entering robot {} (max speed {:.3f}, {} eligible)", robot->GetSimId(),
                            robot->AsRobot()->GetMaxSpeed(), available.size()));
        return;
    }
    if (!b.test_drive_robot || now < start || now > end + 2000) return;
    CMatrixMapStatic *robot = Commands::find(b.test_drive_robot);
    if (now == end) {
        side->RequestDrive(Commands::DriveAction::Leave, robot);
        Commands::set_interface_input(true);
        note(b, "test: leaving the robot");
        return;
    }
    if (now == end + 2000) {
        note(b, std::format("test: after leaving, in a robot: {}", side->IsArcadeMode() ? "yes" : "no"));
        return;
    }
    if (now > end || !robot || !robot->IsLiveRobot() || side->GetArcadedObject() != robot) {
        if (now % 1000 == 0) note(b, std::format("test: not in the robot at {} ms", now));
        return;
    }
    CMatrixRobotAI *r = robot->AsRobot();
    using namespace Commands;
    const int phase = (now - start) / 1000 % 4;
    // The Shooter: its sideways keys, and the aim going round the robot (the hull after it, the chassis by the moves).
    const bool shooter = Shooter::on();
    const int left = shooter ? DRIVE_STRAFE_LEFT : DRIVE_LEFT, right = shooter ? DRIVE_STRAFE_RIGHT : DRIVE_RIGHT;
    const int keys = DRIVE_AIMING | (phase == 0   ? DRIVE_FORWARD
                                     : phase == 1 ? DRIVE_FORWARD | left
                                     : phase == 2 ? DRIVE_FIRE | right
                                                  : DRIVE_BACKWARD);
    D3DXVECTOR3 aim(r->m_PosX + r->m_Forward.x * 150, r->m_PosY + r->m_Forward.y * 150, r->GetGeoCenter().z);
    if (shooter) {
        const float angle = float(now - start) * 0.0008f;
        aim = D3DXVECTOR3(r->m_PosX + std::cos(angle) * 200, r->m_PosY + std::sin(angle) * 200, r->GetGeoCenter().z);
    }
    side->IssueDrive(keys, aim);
    if ((now - start) % 1000 == 500)
        note(b, std::format("test: driving robot {} at {:.0f},{:.0f} (phase {}, max speed {:.3f})", r->GetSimId(), r->m_PosX,
                            r->m_PosY, phase, r->GetMaxSpeed()));
}

// The first turret of a kind loaded its model and skins from the packages in the middle of the battle:
// on a slow PC that froze the battle for everyone. Every kind is loaded before the first step instead
// (the cache keeps them); a cannon outside the map's lists changes nothing in the battle.
void preload_turrets(Battle &b) {
    const auto began = std::chrono::steady_clock::now();
    for (int kind = 1; kind <= CANNON_TYPE_CNT; ++kind) {
        CMatrixCannon *cannon = HNew(g_MatrixHeap) CMatrixCannon;
        cannon->SetSide(PLAYER_SIDE);
        cannon->UnitInit(kind);
        cannon->RNeed(MR_Matrix | MR_Graph);
        HDelete(CMatrixCannon, cannon, g_MatrixHeap);
    }
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began);
    note(b, std::format("turret models loaded in {} ms", took.count()));
}

// Bookkeeping after a step that brought the game time to `now` (and once at the start).
// --net-test-shaders: the window's shaders as the test says at the start, the other way at its time (drawing only:
// the battles must stay the same).
void test_shaders(Battle &b, int now) {
    const auto &o = b.options;
    static bool started = false, flipped = false;
    if (o.test_shaders_on < 0) return;
    const bool flip = o.test_shaders_flip_ms >= 0 && now >= o.test_shaders_flip_ms;
    if (started && (flipped || !flip)) return;
    started = true;
    flipped = flip;
    ShaderPacks::Choice choice = ShaderPacks::choice();
    const bool on = (o.test_shaders_on != 0) != flip;
    if (choice.on == on) return;
    choice.on = on;
    ShaderPacks::set_choice(std::move(choice));
    note(b, std::format("test: shaders {}", on ? "on" : "off"));
}

// --net-test-shuffle: the window's shaders changed at random every so often (drawing only: the battles must stay the
// same however each window draws).
void test_shuffle(Battle &b, int now) {
    const auto &o = b.options;
    static int next_ms = 0;
    static std::uint32_t random = 0;
    if (o.test_shuffle_ms <= 0 || now < next_ms) return;
    if (random == 0) random = std::uint32_t(o.test_shuffle_seed) * 2654435761u + 1;
    next_ms = now + o.test_shuffle_ms;
    random = random * 1664525u + 1013904223u;
    if (const std::string what = ShaderPacks::shuffle_choice(random); !what.empty()) note(b, "test: shaders " + what);
}

void stepped(Battle &b, int now) {
    b.session.stepped(now);
    test_shaders(b, now);
    test_shuffle(b, now);
    BattleHistory::set_time(now);
    b.draws.emplace_back(now, random::draw_count());
    if (b.draws.size() > 2000) b.draws.pop_front();
    if (now % hash_every_ms == 0) {
        std::string dump;
        // Replaying, the world's text is wanted only near the host's present: older hashes are not compared.
        const bool old = b.catching && now < (b.session.history_turn() - 100) * b.start.config.turn_ms &&
                         now != b.options.test_dump_ms;
        const std::uint64_t hash = SimLab::world_hash(old ? nullptr : &dump);
        if (now == b.options.test_dump_ms && !b.options.trace.empty()) {
            std::ofstream{std::filesystem::path(b.options.trace + std::format(L".dump-{}.txt", now))}
                << std::format("side {} t={}\n", b.start.side, now) << dump;
        }
        b.dumps.emplace_back(now, std::move(dump));
        if (b.dumps.size() > 8) b.dumps.pop_front();
        if (b.trace.is_open()) b.trace << std::format("H {} {:016x} draws={}\n", now, hash, random::draw_count());
        b.session.hashed(now, hash);
    }
    else if (g_trace_ticks && b.trace.is_open()) {
        b.trace << std::format("H {} {:016x} draws={}\n", now, SimLab::world_hash(nullptr), random::draw_count());
    }
    if (g_trace_ticks && b.trace.is_open() && now % hash_every_ms == 0) {
        const auto &camera = g_MatrixMap->m_Camera;
        const auto &xy = camera.GetXYStrategy();
        b.trace << std::format("view {} x={} y={} angle={} fps={}\n", now, xy.x, xy.y, camera.GetAngleZ(), g_DrawFPS);
    }
    while (b.bot_next < b.bot.size() && b.bot[b.bot_next].time <= now) Commands::issue(b.bot[b.bot_next++]);
    if (now == b.options.test_crash_ms) {
        note(b, "test: the process ends here without a word");
        if (b.commands.is_open()) b.commands.flush();
        TerminateProcess(GetCurrentProcess(), 3);
    }
    // (In a replay after a resync too with --net-test-desync-again: a desync that cannot be repaired.)
    if (now == b.options.test_desync_ms && (!b.catching || b.options.test_desync_again)) random::Rnd();
    if (b.catching) return;  // replaying: the tests below already ran in the first life of this battle
    if (now == b.options.test_lost_ms) CMatrixMap::m_TestDeviceLost = true;
    if (b.options.test_lost_ms >= 0 && now == b.options.test_lost_ms + b.options.test_lost_length)
        CMatrixMap::m_TestDeviceLost = false;
    if (b.options.test_drive_ms >= 0) test_drive(b, now);
    if (now == b.options.test_turret_ms) test_turret(b, true);
    if (b.options.test_turret_ms >= 0 && now == b.options.test_turret_ms + b.options.test_turret_length)
        test_turret(b, false);
    if (b.test_turret_building && now == b.options.test_turret_ms + b.options.test_turret_length + 2000)
        for (CMatrixMapStatic *ms = CMatrixMapStatic::GetFirstLogic(); ms; ms = ms->GetNextLogic())
            if (ms->GetSimId() == b.test_turret_building && ms->IsBuilding())
                note(b, std::format("test: building {} has {} turrets", b.test_turret_building, ms->AsBuilding()->m_TurretsHave));
    if (now == b.options.test_hang_ms) {
        note(b, std::format("test: not answering for {} ms", b.options.test_hang_length));
        Sleep(DWORD(b.options.test_hang_length));  // no messages, no lines: as a hung or dragged window
    }
    if (b.options.exit_ms >= 0 && now >= b.options.exit_ms && !b.exiting) {
        b.exiting = true;
        SETFLAG(g_Flags, GFLAG_EXITLOOP);
    }
}

Loop::Clock::time_point loop_now(void *context) {
    Battle &b = *static_cast<Battle *>(context);
    // Keep polling messages and the connection without spinning while the battle is paused or drawing is unavailable.
    const bool waiting_for_return = b.session.returning_side() > 0 && !b.session.can_step(g_MatrixMap->GetTime());
    if (b.stalled_now && !b.catching && !b.session.can_step(g_MatrixMap->GetTime()))
        Sleep(1);
    else if (waiting_for_return || (CMatrixMap::m_DeviceLost && (!b.catching || !b.session.can_step(g_MatrixMap->GetTime()))))
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_ALLINPUT);
    const auto now = std::chrono::steady_clock::now();
    // Whole milliseconds only, the rest carried over: frames can be shorter than a millisecond.
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - b.clock).count();
    b.clock += std::chrono::milliseconds(elapsed);
    // A long stall (window dragged, peers waiting) is not made up for at once.
    int ms = int(std::min<long long>(elapsed, 250));
    if (b.pace != 0) {
        // keep_pace's 5%: a millisecond more or less for every 20.
        b.pace_rest += ms * b.pace;
        ms += b.pace_rest / 20;
        b.pace_rest %= 20;
    }
    b.budget_ms = std::min<int>(b.budget_ms + ms, 250);
    b.steps = 0;
    b.stalled_now = false;
    b.catch_frame = now;
    return Loop::Clock::now();
}

bool loop_poll(void *, MSG &message) {
    // The battle goes on for everyone while this window is in the background.
    SETFLAG(g_Flags, GFLAG_APPACTIVE);
    return PeekMessage(&message, NULL, 0, 0, PM_REMOVE) != FALSE;
}

// The window after the host removed this person: try to reuse the loaded battle, or leave.
void choose_after_loss(Battle &b, bool back) {
    if (b.session.dropped() == 3) back = false;  // kicked out: Exit only
    if (back) {
        if (b.return_requested) return;
        b.return_requested = true;
        b.asking.reset();
        b.to_host.reset();
    }
    else SETFLAG(g_Flags, GFLAG_EXITLOOP);
}

void ask_resume(Battle &b, std::unique_ptr<NetLink::Connection> link) {
    link->send_line(std::format("resume {} {}", b.start.key, b.session.known_turn()));
    link->pump();
    b.asking = Battle::Asking{std::move(link), 0, b.options.address, b.options.port, std::chrono::steady_clock::now(), true};
}

bool accept_resume(Battle &b, const std::string &line) {
    if (line != std::format("resumed {}", b.start.host_side) || !b.session.resume()) return false;
    g_links[0] = std::move(b.asking->link);
    b.asking.reset();
    if (b.deputy) {
        b.listener.reset();
        b.coming_back.clear();
        b.deputy = false;
    }
    b.connector.reset();
    b.to_host.reset();
    b.return_requested = false;
    b.resuming = true;
    b.catching = true;
    b.catch_poll_at = {};
    b.caught_at = {};
    b.gone_since = {};
    b.gone_window = 0;
    b.gone_sides &= ~(1u << b.start.host_side);
    CMatrixMap::m_CatchingUp = true;
    Commands::set_interface_input(false);
    CSound::Clear();
    SoundBridge::set_replay_silent(true);
    note(b, std::format("resuming the loaded battle at t={}, turn {}", g_MatrixMap->GetTime(), b.session.known_turn()));
    return true;
}

void watch_requested_return(Battle &b) {
    const auto now = std::chrono::steady_clock::now();
    if (b.asking) {
        const bool open = b.asking->link->pump();
        std::string reply;
        if (b.asking->link->next_line(reply)) {
            if (accept_resume(b, reply)) return;
        }
        else if (open && now - b.asking->since < std::chrono::seconds(5)) return;
    }
    else if (!b.start.key.empty()) {
        if (!b.to_host) {
            b.to_host = std::make_unique<NetLink::Connector>(b.options.address, b.options.port);
            b.to_host_at = now;
        }
        if (auto link = b.to_host->poll()) {
            b.to_host.reset();
            ask_resume(b, std::move(link));
            return;
        }
        if (!b.to_host->failed() && now - b.to_host_at < std::chrono::seconds(NetLink::eos::is(b.options.address) ? 20 : 3))
            return;
    }
    note(b, "the loaded battle could not resume; returning by full replay");
    b.rejoin_restart = true;
    SETFLAG(g_Flags, GFLAG_EXITLOOP);
}

// With the host gone: nobody else shares this battle any more; the others' sides pass to the AI.
void play_alone(Battle &b, const std::string &why) {
    std::vector<int> others;
    for (int side = 1; side <= BattleRules::side_count; ++side)
        if (side != b.start.side && (b.start.human_sides & (1u << side))) others.push_back(side);
    std::vector<int> teammate_pilots;
    if (b.session.pilot() != 0)
        for (std::size_t i = 0; i < b.start.players.size(); ++i)
            if (b.start.players[i].first == b.start.side)
                teammate_pilots.push_back(int(i) + 1);
    b.session.play_alone(others, teammate_pilots);
    b.listener.reset();
    b.coming_back.clear();
    b.connector.reset();
    b.to_host.reset();
    b.asking.reset();
    b.deputy = false;
    g_links.clear();
    b.gone_since = {};
    b.gone_window = 0;
    BattleWait::hide();
    note(b, "plays on alone: " + why);
}

// Client: the takeover line's answer came: relay <side>; that connection is the battle's from now on.
void follow_relay(Battle &b, int side) {
    Battle::Asking a = std::move(*b.asking);
    b.asking.reset();
    g_links.clear();
    g_links.push_back(std::move(a.link));
    b.session.follow(side);
    b.start.host_side = side;
    b.options.address = a.address;
    b.options.port = a.port;
    if (!b.options.trace.empty() || b.options.role == Role::Client) save_ticket(b.options, b.start);  // the way back
    b.connector.reset();
    b.to_host.reset();
    if (b.deputy) {
        b.listener.reset();
        b.coming_back.clear();
        b.deputy = false;
    }
    note(b, std::format("follows the relay of side {} at {}:{}", side, a.address, a.port));
}

// Client: the host gone, the battle holds; a relay is looked for: the old host's place every 3 s (it may be back, or
// never gone but for this connection), and the deputies in side order, 10 s each, round and round. A person listens for
// the others once every deputy before them was tried (the first at once): the first to come makes it the relay.
void watch_host_gone(Battle &b) {
    const auto t = std::chrono::steady_clock::now();
    if (b.return_requested) {
        watch_requested_return(b);
        return;
    }
    if (!b.session.host_lost()) {
        if (!b.session.group_holds() && b.gone_since != Battle::Time{}) {
            b.gone_since = {};
            // A member: the relay let the battle go on.
            if (!b.session.is_host() && b.session.peer_live(0)) {
                const bool ru = russian();
                BattleNotice::show(b.start.host_side == b.gone_host
                                       ? std::wstring(ru ? L"Бой продолжается" : L"The battle goes on")
                                       : (ru ? L"Бой продолжается, ходы вместо хоста передаёт " : L"The battle goes on, the turns pass through ") +
                                             person_of(b, b.start.host_side, ru));
            }
        }
        return;
    }
    if (b.gone_since == Battle::Time{}) {
        b.gone_since = t;
        b.gone_host = b.session.peer_side(0);
        // Said here at once: the relay's own word of it comes in a later turn, after the battle went on (then not said
        // again: gone_sides).
        if (!(b.gone_sides & (1u << b.gone_host)) && !b.catching) {
            b.gone_sides |= 1u << b.gone_host;
            const int how = b.session.peer_how_gone(0);
            show_departure(b, b.gone_host, 0, how == 1 ? 1 : 2);
        }
        // A battle over, not begun or without the people's addresses: nothing to hold it for.
        if (b.decided || !b.session.started() || b.addresses.empty()) {
            play_alone(b, b.decided ? "the battle is decided" : !b.session.started() ? "it had not begun" : "no addresses");
            return;
        }
        b.deputies.clear();
        for (const auto &[side, address] : b.addresses)
            if (side != b.gone_host && side != b.start.side) b.deputies.push_back(side);
        b.trying = 0;
        b.rounds = b.deputies.empty() ? 1 : 0;
        b.trying_since = t;
        b.connector.reset();
        b.to_host.reset();
        b.asking.reset();
        std::string list;
        for (int side : b.deputies) list += std::format(" {}", side);
        note(b, std::format("the host (side {}) is gone at turn {}: looking for a relay; deputies:{}", b.gone_host,
                            b.session.known_turn(), list.empty() ? " none" : list));
    }
    if (b.asking) {
        Battle::Asking &a = *b.asking;
        const bool open = a.link->pump();
        std::string line;
        bool done = false;
        while (!done && a.link->next_line(line)) {
            if (a.resume && accept_resume(b, line)) return;
            if (a.resume && line.starts_with("refused resume ") && NetLink::eos::is(a.address)) {
                note(b, "host refused the loaded battle; returning by full replay");
                b.rejoin_restart = true;
                SETFLAG(g_Flags, GFLAG_EXITLOOP);
                return;
            }
            if (a.resume && line == "resume relay") {
                a.link->send_line(std::format("takeover {} {} {}", battle_id(b), b.start.side, b.session.known_turn()));
                a.link->pump();
                a.since = t;
                a.resume = false;
                continue;
            }
            if (line.starts_with("relay ")) {
                follow_relay(b, std::atoi(line.c_str() + 6));
                return;
            }
            note(b, std::format("{} answered: {}", a.side ? std::format("side {}", a.side) : std::string("the host's place"),
                                Lobby::brief(line)));
            done = true;
        }
        if (!done && open && t - a.since < std::chrono::seconds(5)) return;  // one question at a time
        b.asking.reset();
    }
    const auto ask = [&](std::unique_ptr<NetLink::Connection> link, int side, const std::string &address, int port) {
        link->send_line(std::format("takeover {} {} {}", battle_id(b), b.start.side, b.session.known_turn()));
        link->pump();
        b.asking = Battle::Asking{std::move(link), side, address, port, t};
    };
    if (!b.to_host && t - b.to_host_at >= std::chrono::seconds(3)) {
        b.to_host = std::make_unique<NetLink::Connector>(b.host_address, b.base_port);
        b.to_host_at = t;
    }
    if (b.to_host) {
        if (auto link = b.to_host->poll()) {
            b.to_host.reset();
            if (!b.start.key.empty() && b.host_address == b.options.address && b.base_port == b.options.port)
                ask_resume(b, std::move(link));
            else ask(std::move(link), 0, b.host_address, b.base_port);
            return;
        }
        if (b.to_host->failed() || t - b.to_host_at > std::chrono::seconds(NetLink::eos::is(b.host_address) ? 20 : 3))
            b.to_host.reset();
    }
    if (!b.deputies.empty()) {
        // Over EOS a first connection to a person may take 10-20 s (NAT punch-through, else a relay).
        const bool over_eos = NetLink::eos::is(b.addresses[b.deputies[b.trying]]);
        if (t - b.trying_since >= std::chrono::seconds(over_eos ? 30 : 10)) {
            b.connector.reset();
            if (++b.trying >= b.deputies.size()) {
                b.trying = 0;
                ++b.rounds;
            }
            b.trying_since = t;
        }
        const int side = b.deputies[b.trying];
        const std::string &address = b.addresses[side];
        if (!b.connector && t - b.connector_at >= std::chrono::seconds(1)) {
            b.connector = std::make_unique<NetLink::Connector>(address, b.base_port + side);
            b.connector_at = t;
        }
        if (b.connector) {
            if (auto link = b.connector->poll()) {
                b.connector.reset();
                ask(std::move(link), side, address, b.base_port + side);
                return;
            }
            if (b.connector->failed() || t - b.connector_at > std::chrono::seconds(over_eos ? 25 : 3)) b.connector.reset();
        }
    }
    const std::size_t before = std::size_t(std::count_if(b.deputies.begin(), b.deputies.end(), [&](int s) { return s < b.start.side; }));
    if (!b.deputy && !b.options.test_no_deputy && (b.rounds > 0 || b.trying >= before)) {
        const std::string where = b.host_address.starts_with("127.") ? "127.0.0.1" : "0.0.0.0";
        auto listener = std::make_unique<NetLink::Listener>(where, b.base_port + b.start.side);
        b.deputy = true;  // (once: a port taken stays so)
        if (listener->listening()) {
            b.listener = std::move(listener);
            note(b, std::format("listening for the others on {}:{}", where, b.base_port + b.start.side));
        }
        else {
            note(b, std::format("cannot listen on {}:{}: no deputy here", where, b.base_port + b.start.side));
        }
    }
    // The host had left the battle itself (its Surrender is in the turns): nobody waits for it, the first deputy that
    // listens relays at once (the host may still come back to it).
    if (b.listener && !b.asking && b.session.side_gone(b.gone_host) >= 0) becomes_relay(b);
}

// Relay in the host's place: the battle goes on once the others are in (or after 15 s without the late ones: they may
// still come), or the host is back; the host's side plays meanwhile as the lobby chose for a dropped person.
void watch_relay(Battle &b) {
    if (!b.session.is_host() || !b.session.holding() || b.session.rebuilding_now() || b.session.tail_awaited()) return;
    const auto t = std::chrono::steady_clock::now();
    const int old = b.session.peer_of_side(b.gone_host);
    const bool host_back = old >= 0 && b.session.peer_live(old) && !b.session.peer_catching_up(old);
    bool all_in = true;
    for (int i = 0; i < b.session.peer_count(); ++i)
        if (i != old && !b.session.peer_live(i) && b.session.side_gone(b.session.peer_side(i)) < 0) all_in = false;
    const char *why = host_back                                             ? "the host is back"
                      : !all_in && t - b.relay_since < std::chrono::seconds(15) ? nullptr
                      : old < 0                                             ? "the host has rebuilt it"
                      : all_in                                              ? "the others are in"
                                                                            : "the others did not come in 15 s";
    if (!why) return;
    note(b, std::string("the battle goes on: ") + why);
    b.session.hold(false);
    b.gone_since = {};
    const bool ru = russian();
    BattleNotice::show(old < 0 || host_back ? std::wstring(ru ? L"Бой продолжается" : L"The battle goes on")
                                            : ru ? L"Бой продолжается, ходы вместо хоста передаёте вы"
                                                 : L"The battle goes on, the turns pass through you");
}

// The gone host's window: BattleWait::Window::host_gone, 0 none. Nobody could take the host's place once two rounds
// passed (the last deputy listens only after the first; none to try: at once): then Play on alone is offered.
int host_gone_state(const Battle &b) {
    if (b.gone_since == Battle::Time{} || b.decided) return 0;
    if (b.session.host_lost()) return b.rounds >= (b.deputies.empty() ? 1 : 2) ? 3 : 1;
    if (b.session.group_holds() && !b.session.rebuilding_now()) return 2;
    return 0;
}

// Chat: Yo or a free Enter opens the line (not over a dialog or the waiting window), keys type into it, Enter sends,
// Esc drops it. True: the message was the chat's (the battle's interface does not see it).
bool chat_key(Battle &b, const MSG &m) {
    if (BattleChat::typing()) {
        if (m.message == WM_KEYDOWN) {
            if (m.wParam == VK_RETURN) {
                const std::wstring text = BattleChat::finish();
                if (!text.empty()) {
                    b.session.say(utils::from_wstring(text));
                    BattleChat::show(b.start.side, side_name(b, b.start.side), text, russian());
                }
            }
            else if (m.wParam == VK_ESCAPE) {
                BattleChat::close();
            }
            else if (m.wParam == VK_BACK) {
                BattleChat::erase_last();
            }
            else if (m.wParam == 'V' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                if (OpenClipboard(g_Wnd)) {
                    if (HANDLE data = GetClipboardData(CF_UNICODETEXT))
                        if (const auto *text = static_cast<const wchar_t *>(GlobalLock(data))) {
                            BattleChat::paste(std::wstring_view(text).substr(0, BattleChat::max_length));
                            GlobalUnlock(data);
                        }
                    CloseClipboard();
                }
            }
            else {
                // The key in the keyboard's present layout, as Unicode: the game's window is not a Unicode one, so its
                // WM_CHAR would come in the system's code page (Cyrillic lost where that is not 1251).
                BYTE keys[256]{};
                wchar_t typed[8]{};
                if (GetKeyboardState(keys)) {
                    const int n = ToUnicodeEx(UINT(m.wParam), UINT((m.lParam >> 16) & 0xff), keys, typed, 8, 0,
                                              GetKeyboardLayout(0));
                    for (int i = 0; i < n; ++i) BattleChat::type(typed[i]);  // (n < 0: a dead key, waiting for the next)
                }
            }
            return true;
        }
        return m.message == WM_CHAR || m.message == WM_SYSCHAR;  // (none come: nothing translates the keys)
    }
    const bool repeat = (m.lParam & (1 << 30)) != 0;
    // Yo (`) always; Enter when it has no other work (it enters the selected robot and leaves the driven one).
    CMatrixSideUnit *own = g_MatrixMap->GetPlayerSide();
    const bool enter_free = !own->IsRobotMode() &&
                            !(own->GetCurGroup() && (own->m_CurrSel == ROBOT_SELECTED || own->m_CurrSel == GROUP_SELECTED)) &&
                            !(Mods::switches().constructor_keys && own->m_ConstructPanel->IsActive());
    const bool opens = m.wParam == VK_OEM_3 || (m.wParam == VK_RETURN && enter_free);
    if (m.message == WM_KEYDOWN && opens && !repeat && !FLAG(g_MatrixMap->m_Flags, MMFLAG_DIALOG_MODE) &&
        !g_MatrixMap->m_DialogModeName && !BattleWait::shown() && !b.catching && !b.session.dropped() && !b.session.alone()) {
        BattleChat::open(russian());
        Input::onFocusLost();  // keys held now (a robot's) are let go
        return true;
    }
    return false;
}

void loop_dispatch(void *context, const MSG &message) {
    Battle &b = *static_cast<Battle *>(context);
    // The interface only issues commands; randoms it draws must not touch the battle's stream.
    random::CosmeticScope interface_only;
    if (message.hwnd == g_Wnd && chat_key(b, message)) return;
    // The host's Kick buttons under Tab's table: the first click asks again, the second kicks the person out for good.
    if (message.hwnd == g_Wnd && b.session.is_host() && message.message >= WM_MOUSEFIRST && message.message <= WM_MOUSELAST &&
        (BattleStats::kick_shown() || b.swallow_up)) {
        int x = static_cast<int16_t>(LOWORD(message.lParam)), y = static_cast<int16_t>(HIWORD(message.lParam));
        Display::map_mouse(message.message, x, y);
        if (message.message == WM_MOUSEMOVE) BattleStats::kick_hover(x, y);
        if (message.message == WM_LBUTTONDOWN) {
            if (const int peer = BattleStats::kick_click(x, y); peer != -1) {
                b.swallow_up = true;
                if (peer >= 0) {
                    note(b, std::format("the host kicks side {} out", b.session.peer_side(peer)));
                    b.session.kick(peer);
                }
                return;
            }
        }
        if (message.message == WM_LBUTTONUP && b.swallow_up) {
            b.swallow_up = false;
            return;
        }
    }
    if (BattleWait::shown() && message.hwnd == g_Wnd) {
        int x = static_cast<int16_t>(LOWORD(message.lParam)), y = static_cast<int16_t>(HIWORD(message.lParam));
        if (message.message >= WM_MOUSEFIRST && message.message <= WM_MOUSELAST) Display::map_mouse(message.message, x, y);
        if (message.message == WM_MOUSEMOVE) BattleWait::hover(x, y);
        if (message.message == WM_LBUTTONDOWN) {
            if (const int button = BattleWait::button_at(x, y); button >= 0) {
                b.swallow_up = true;
                if (b.gone_window) {
                    play_alone(b, "the person chose to");
                }
                else if (b.session.dropped() != 0) {
                    choose_after_loss(b, button == 0);
                }
                else if (b.session.is_host()) {
                    // Go on without them: the side passes to the AI at once, as when they lose the connection; they may come back.
                    note(b, std::format("the host removes side {}", b.session.peer_side(button)));
                    b.session.drop(button, true);
                }
                return;
            }
        }
        if (message.message == WM_LBUTTONUP && b.swallow_up) {
            b.swallow_up = false;
            return;
        }
        if (b.session.dropped() != 0 && message.message == WM_KEYDOWN &&
            (message.wParam == VK_RETURN || message.wParam == VK_ESCAPE)) {
            choose_after_loss(b, message.wParam == VK_RETURN);
            return;
        }
    }
    DispatchMessage(&message);
}

void loop_wait(void *) { MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_ALLINPUT); }

int ms_between(Battle::Time from, Battle::Time to) {
    return int(std::chrono::duration_cast<std::chrono::milliseconds>(to - from).count());
}

BattleWait::Person waited_person(const Battle &b, int side, int ms, int pilot = 0) {
    BattleWait::Person p;
    p.side = side;
    p.name = pilot_name(b, side, pilot);
    p.waited_ms = ms;
    p.loading = !b.session.started();
    return p;
}

// Whom the battle waits for, in the waiting window: the host measures every peer and tells the clients
// (W lines); a client whose host says nothing shows the host. A peer keeping the battle waiting for
// drop_after_ms is removed (the host's side, for a client: it plays on alone).
void watch_waits(Battle &b, int now) {
    const auto t = std::chrono::steady_clock::now();
    const bool ru = russian();
    const auto note_buttons = [&b] {
        // Where the buttons are, for tests that press them.
        if (!b.trace.is_open()) return;
        std::string where;
        for (const auto &r : BattleWait::button_rects()) where += std::format(" {},{},{},{}", r[0], r[1], r[2], r[3]);
        note(b, std::format("waiting window; screen {}x{}; buttons{}", g_ScreenX, g_ScreenY, where));
    };
    if (b.session.dropped()) {
        BattleWait::Window w;
        w.dropped = b.session.dropped();
        w.dropped_ai = BattleRules::dropped_ai();
        const bool first = !BattleWait::shown();
        BattleWait::show(w, ru);
        if (first) note_buttons();
        return;
    }
    if (const int side = b.session.returning_side(); side > 0) {
        b.stall_since = {};
        b.blocking_since.clear();
        BattleWait::Window w;
        w.returning = person_of(b, side, ru, b.session.returning_pilot());
        BattleWait::show(w, ru);
        return;
    }
    // The host gone, the battle holding: a relay looked for, or the battle waits for the host or everyone's word.
    if (const int state = host_gone_state(b)) {
        // The battle holds on purpose: nobody keeps it waiting meanwhile (the timers below start again after it).
        b.stall_since = {};
        b.blocking_since.clear();
        b.host_waits.clear();
        b.waits_at = {};
        BattleWait::Window w;
        w.host_gone = state;
        if (state == 2 && !b.session.is_host()) w.relay = person_of(b, b.start.host_side, ru);
        w.host_back = state == 2 && !b.session.is_host() && b.start.host_side == b.gone_host;
        w.dropped_ai = BattleRules::dropped_ai();
        w.others = !b.deputies.empty();
        const bool first = !BattleWait::shown() || b.gone_window != state;
        b.gone_window = state;
        BattleWait::show(w, ru);
        if (first) note_buttons();
        if (b.options.test_go_on && state == 3 && ms_between(b.gone_since, t) >= b.options.go_on_after_s * 1000) {
            note(b, "test: the person plays on alone");
            play_alone(b, "the person chose to");
        }
        return;
    }
    b.gone_window = 0;
    const bool stalled = !b.session.started() || !b.session.can_step(now);
    if (!stalled) b.stall_since = {};
    else if (b.stall_since == Battle::Time{}) b.stall_since = t;
    BattleWait::Window w;
    if (b.session.is_host()) {
        const std::vector<int> peers = b.session.waiting_for(now);
        b.blocking_since.resize(std::size_t(b.session.peer_count()));
        std::vector<Lockstep::Session::Wait> waits;
        int longest = 0;
        for (int i = 0; i < b.session.peer_count(); ++i) {
            Battle::Time &since = b.blocking_since[std::size_t(i)];
            if (std::find(peers.begin(), peers.end(), i) == peers.end()) {
                since = {};
                continue;
            }
            if (since == Battle::Time{}) since = t;
            const int ms = ms_between(since, t);
            if (ms < wait_shown_after_ms) continue;
            if (b.session.started() && ms >= drop_after_ms) {
                note(b, std::format("side {} did not answer for {} s: removed", b.session.peer_side(i), ms / 1000));
                b.session.drop(i, false);
                continue;
            }
            if (b.session.started() && b.options.test_remove_ms > 0 && ms >= b.options.test_remove_ms) {
                note(b, std::format("test: the host goes on without side {}", b.session.peer_side(i)));
                b.session.drop(i, true);  // as "Go on without" does
                continue;
            }
            const int side = b.session.peer_side(i), pilot = b.session.peer_pilot(i);
            waits.push_back({side, ms, pilot});
            BattleWait::Person p = waited_person(b, side, ms, pilot);
            p.peer = i;
            w.people.push_back(std::move(p));
            longest = std::max(longest, ms);
        }
        if ((!waits.empty() && t - b.last_announce >= announce_every) || (waits.empty() && b.announced)) {
            b.session.announce_waits(waits);
            b.announced = !waits.empty();
            b.last_announce = t;
        }
        w.can_remove = true;
        w.dropped_ai = BattleRules::dropped_ai();
        if (b.session.started() && !w.people.empty()) w.drop_in_ms = drop_after_ms - longest;
    }
    else {
        if (auto waits = b.session.take_waits()) {
            // Not this person: lines the host sent while this window did not answer arrive late.
            std::erase_if(*waits, [&](const auto &w) {
                return w.side == b.start.side && w.pilot == b.start.pilot;
            });
            b.host_waits = std::move(*waits);
            b.waits_at = t;
        }
        // The host's word is fresh while its W lines keep coming.
        const bool told = b.waits_at != Battle::Time{} && t - b.waits_at < std::chrono::seconds(2) && !b.host_waits.empty();
        if (stalled && told) {
            int longest = 0;
            for (const auto &[side, ms, pilot] : b.host_waits) {
                w.people.push_back(waited_person(b, side, ms, pilot));
                longest = std::max(longest, ms);
            }
            if (b.session.started()) w.drop_in_ms = drop_after_ms - longest;
        }
        else if (stalled && b.session.started()) {
            // The host itself says nothing: since the stall began or its last word, whichever is later.
            const Battle::Time since = std::max(b.stall_since, b.waits_at);
            const int ms = ms_between(since, t);
            if (ms >= drop_after_ms) {
                note(b, std::format("the host did not answer for {} s: playing on alone", ms / 1000));
                b.session.lost(0);
            }
            else if (ms >= wait_shown_after_ms) {
                BattleWait::Person p = waited_person(b, b.start.host_side, ms);
                p.host = true;
                w.people.push_back(std::move(p));
                w.drop_in_ms = drop_after_ms - ms;
            }
        }
    }
    if (w.people.empty()) {
        if (BattleWait::shown()) BattleWait::hide();
        return;
    }
    const bool first = !BattleWait::shown();
    BattleWait::show(w, ru);
    if (first) {
        if (b.trace.is_open()) {
            for (const auto &person : w.people)
                note(b, std::format("waiting for {} on side {}", utils::from_wstring(person.name), person.side));
        }
        note_buttons();
    }
}

// The battle is over for its people: one side is left, or no side a person plays is.
bool battle_decided() {
    if (g_MatrixMap->SharedTerronDestroyed()) return g_MatrixMap->m_BeforeWinCount <= 0;
    int active = 0, people = 0;
    for (int i = 0; i < g_MatrixMap->m_SideCnt; ++i) {
        const CMatrixSideUnit &side = g_MatrixMap->m_Side[i];
        if (side.m_Id < 1 || side.GetStatus() != SS_ACTIVE) continue;
        ++active;
        if (g_MatrixMap->IsHumanSide(side.m_Id) && !g_MatrixMap->IsAbsentSide(side.m_Id)) ++people;  // (away: nobody plays it)
    }
    return active <= 1 || people == 0;
}

// A person who watches (lost or gave up) sees the final statistics once the battle is decided; closing
// them ends the battle for them (back to the lobby). The winner gets there through the result dialog.
void watch_the_end(Battle &b) {
    if (!b.decided && battle_decided()) {
        b.decided = true;
        note(b, "the battle is decided");
    }
    if (!g_MatrixMap->IsSpectating()) return;
    if (!b.decided) {
        b.watched = true;
        return;
    }
    if (b.end_shown) return;
    b.end_shown = true;
    if (!b.watched && (g_ExitState == 2 || g_ExitState == 4)) {
        SETFLAG(g_Flags, GFLAG_EXITLOOP);  // this person's result and statistics have just been closed
        return;
    }
    g_ExitState = 5;  // the battle's end: the statistics' OK leaves (CMatrixMap::CloseStatistics)
    SETFLAG(g_MatrixMap->m_Flags, MMFLAG_STAT_DIALOG);
}

// A person back in the battle has replayed it (or lost the host meanwhile): the battle shows and sounds again.
void finish_catching(Battle &b, int now) {
    b.catching = false;
    CMatrixMap::m_CatchingUp = false;
    SoundBridge::set_replay_silent(false);
    BattleWait::hide();
    b.budget_ms = 0;
    b.clock = std::chrono::steady_clock::now();
    // The replay's undrawn steps were not a lost device: drawn from now on (pictures of robots made meanwhile
    // are made when first shown, as after a lost device).
    CMatrixMap::m_DeviceLost = false;
    b.device_lost = false;
    if (b.snapshot_applied) note(b, std::format("resumed the battle from a snapshot at t={}", now));
    else note(b, std::format("replayed the battle to t={}", now));
}

// Coming back: steps as fast as this PC can, undrawn, a slice of real time between two pictures of the progress
// window, until the host's history is replayed; then the host is told and the battle goes on at its pace.
bool catch_up(Battle &b, int now) {
    if (b.session.is_host()) {
        // The host started again rebuilds the battle from the turns of the people holding it, as fast as this PC can.
        const auto t = std::chrono::steady_clock::now();
        const bool can = b.session.can_step(now);
        if (can && t - b.catch_frame < catch_up_slice) {
            ++b.steps;
            return true;
        }
        bool anyone = false;
        for (int i = 0; i < b.session.peer_count(); ++i) anyone = anyone || b.session.peer_live(i);
        if (anyone) b.relay_since = t;
        if (!can && anyone && !b.session.tail_awaited()) {
            finish_catching(b, now);
            b.session.rebuilt();
            if (b.session.side_gone(b.start.side) < 0) Commands::set_interface_input(true);  // (else its Rejoin does)
            return false;
        }
        if (!anyone && t - b.relay_since > std::chrono::minutes(2)) {
            note(b, "nobody holding the battle came: it cannot be rebuilt");
            b.exiting = true;
            SETFLAG(g_Flags, GFLAG_EXITLOOP);
            return false;
        }
        BattleWait::Window w;
        const int known = b.session.known_turn();
        w.catching_up = known > 0 ? std::clamp(int(std::int64_t(now) * 100 / (std::int64_t(known) * b.start.config.turn_ms)), 0, 99) : 0;
        BattleWait::show(w, russian());
        return false;
    }
    if (!b.session.peer_live(0) || !b.session.catching_up()) {
        finish_catching(b, now);
        return false;
    }
    const bool can = b.session.can_step(now);
    if (can && b.caught_at == Battle::Time{} && std::chrono::steady_clock::now() - b.catch_frame < catch_up_slice) {
        ++b.steps;
        return true;
    }
    const int history = b.session.history_turn();
    if (!can && b.session.returning_side() > 0 && b.session.return_hash_due(now)) {
        b.session.return_hashed(now, SimLab::world_hash(nullptr));
    }
    if (!can && b.session.returning_side() > 0 && b.session.waiting_for_return_verdict()) {
        BattleWait::Window w;
        w.catching_up = 99;
        BattleWait::show(w, russian());
        return false;
    }
    if (b.caught_at != Battle::Time{} || (!can && history >= 0 && b.session.known_turn() >= history)) {
        // At the last turn known: the others are a delay of turns behind it (each closes its own turns that far
        // ahead). Going on from here this person would wait for every next turn to come and the battle would move in
        // jerks; it stands still while the others come up to it (less a turn for the way here).
        const auto t = std::chrono::steady_clock::now();
        if (b.caught_at == Battle::Time{}) {
            b.caught_at = t;
            if (b.options.rejoin && b.trace.is_open()) note(b, "rejoin: reached the last known turn");
        }
        if (t - b.caught_at < std::chrono::milliseconds((b.session.delay() - 1) * b.start.config.turn_ms)) {
            BattleWait::Window w;
            w.catching_up = 99;
            BattleWait::show(w, russian());
            return false;
        }
        b.session.caught();
        finish_catching(b, now);
        return false;
    }
    BattleWait::Window w;
    w.catching_up = history > 0 ? std::clamp(int(std::int64_t(now) * 100 / (std::int64_t(history) * b.start.config.turn_ms)), 0, 99) : 0;
    BattleWait::show(w, russian());
    return false;
}

bool loop_advance(void *context) {
    Battle &b = *static_cast<Battle *>(context);
    BattleNotice::update();
    BattleChat::update();
    watch_the_end(b);
    if (b.options.role == Role::Client && !b.decided && b.session.alone()) b.host_left_early = true;
    const int now = g_MatrixMap->GetTime();
    if (const auto how = b.session.take_personal_departure(now)) {
        g_MatrixMap->FinishPersonalDeparture(*how);
        note(b, *how == 0 ? "this person surrendered" : "this person left");
    }
    // A long frame here stalls everyone: note it for lag reports.
    const auto real = std::chrono::steady_clock::now();
    if (const auto gap = std::chrono::duration_cast<std::chrono::milliseconds>(real - b.last_advance).count();
        b.last_time >= 0 && gap >= 150 && !b.catching)
        note(b, std::format("slow frame: {} ms before t={}", gap, now));
    if (b.last_time >= 0 && !b.catching)
        b.slowest_frame = std::max(b.slowest_frame,
                                   int(std::chrono::duration_cast<std::chrono::milliseconds>(real - b.last_advance).count()));
    if (b.last_time >= 0 && !b.catching)
        b.frame_ms = std::max(b.frame_ms, int(std::chrono::duration_cast<std::chrono::milliseconds>(real - b.last_advance).count()));
    b.last_advance = real;
    // Every 10 s, for lag reports: the frame rate, the longest frame and how fast the battle's time went.
    if (b.catching) b.fps_noted = {};
    else if (b.fps_noted == Battle::Time{}) {
        b.fps_noted = real;
        b.fps_noted_at = now;
    }
    else if (real - b.fps_noted >= std::chrono::seconds(10)) {
        const auto real_ms = std::chrono::duration_cast<std::chrono::milliseconds>(real - b.fps_noted).count();
        const int lead = (b.session.known_turn() + 1) * b.start.config.turn_ms - now;
        note(b, std::format("fps {}, longest frame {} ms, {} frames waited for a turn, {} ms of turns ahead, battle time "
                            "at {}% of real time",
                            g_DrawFPS, b.slowest_frame, b.stalled_frames, lead,
                            real_ms > 0 ? (now - b.fps_noted_at) * 100 / real_ms : 0));
        if (b.commands.is_open()) b.commands.flush();
        b.stalled_frames = 0;
        b.fps_noted = real;
        b.fps_noted_at = now;
        b.slowest_frame = 0;
    }
    if (now != b.last_time) {
        b.last_time = now;
        stepped(b, now);
    }
    // Future turns already in the local queue do not need a socket read for each 10 ms simulation step.
    // At the queue boundary, consume network traffic before deciding that replay has caught up.
    if (!b.catching || real >= b.catch_poll_at || !b.session.can_step(now)) {
        pump(b);
        const auto end = std::chrono::steady_clock::now();
        const auto elapsed = [](auto a, auto z) { return std::chrono::duration_cast<std::chrono::milliseconds>(z - a).count(); };
        b.pump_ms = std::max(b.pump_ms, int(elapsed(b.last_poll, end)));
        if (!b.catching && elapsed(real, end) >= 150) {
            b.last_local_stall = end;
            note(b, std::format("slow advance tick={} t={} stepped_ms={} pump_ms={}", latency_tick(), now,
                                elapsed(real, b.last_poll), elapsed(b.last_poll, end)));
        }
        if (b.session.started() && !b.catching && end >= b.report_at) {
            note(b, std::format("latency tick={} t={} poll_ms={} frame_ms={} pump_ms={} queued={} test_queue={} active={} delay_ms={}",
                                latency_tick(), now, b.poll_gap, b.frame_ms, b.pump_ms, b.max_queue, b.lagged.size(),
                                GetActiveWindow() != nullptr, b.session.delay() * b.start.config.turn_ms));
            b.report_at = end + std::chrono::seconds(1);
            b.poll_gap = b.frame_ms = b.pump_ms = 0;
            b.max_queue = 0;
        }
        if (b.catching) b.catch_poll_at = real + catch_up_poll;
    }
    if (b.session.is_host() && b.session.return_hash_due(now))
        b.session.return_hashed(now, SimLab::world_hash(nullptr));
    if (b.catching) {
        if (b.exiting || b.rejoin_restart || b.snapshot_receiver || g_MatrixMap->GetTime() != now) return false;
        return catch_up(b, now);
    }
    if (b.session.catching_up()) b.session.caught();  // a relay's member: every whole turn it lacked is in
    if (b.session.started())
        b.least_lead = std::min(b.least_lead, (b.session.known_turn() + 1) * b.start.config.turn_ms - now);
    watch_host_gone(b);
    if (b.catching || b.rejoin_restart) return false;
    watch_relay(b);
    watch_waits(b, now);
    if (b.session.is_host()) watch_delay(b);
    else keep_pace(b);
    show_delay(b);
    if (b.session.is_host()) {
        // Tab's Kick buttons: everyone in the battle, or gone and free to come back.
        std::vector<BattleStats::Kickable> people;
        for (int i = 0; i < b.session.peer_count(); ++i) {
            const int side = b.session.peer_side(i);
            const bool active = g_MatrixMap->GetSideById(side)->GetStatus() == SS_ACTIVE;
            if (b.session.peer_kicked(i) || b.session.peer_live(i) || (b.session.can_rejoin(i) && active && !b.decided)) {
                std::wstring name = b.start.names[std::size_t(side - 1) % b.start.names.size()];
                if (std::size_t(i + 1) < b.start.players.size() && b.start.players[std::size_t(i + 1)].first == side)
                    name = b.start.players[std::size_t(i + 1)].second;
                people.push_back({i, side, std::move(name), b.session.peer_kicked(i)});
            }
        }
        BattleStats::set_kickable(std::move(people));
        if (b.options.test_kick_ms >= 0 && now >= b.options.test_kick_ms && b.session.peer_count() > 0 &&
            !b.session.peer_kicked(0)) {
            note(b, std::format("test: the host kicks side {} out", b.session.peer_side(0)));
            b.session.kick(0);
        }
    }
    if (b.options.test_tab_ms >= 0 && now >= b.options.test_tab_ms && !Input::isVKeyPressed(VK_TAB)) {
        Input::onKeyDown(VK_TAB);  // as if held: the battle's own check lets go of it otherwise
        BattleStats::hold(true);
        note(b, "test: Tab held");
    }
    if (static bool told = false; b.options.test_tab_ms >= 0 && now >= b.options.test_tab_ms + 1000 && !told) {
        told = true;
        std::string rects;
        for (const auto &r : BattleStats::kick_rects()) rects += std::format(" {},{} {}x{}", r[0], r[1], r[2], r[3]);
        note(b, "test: Kick buttons at" + rects);
    }
    if (b.options.test_history_ms >= 0 && now >= b.options.test_history_ms && !b.test_history && !b.catching) {
        b.test_history = true;
        for (int i = 1; i <= 25; ++i) {
            const std::wstring text = std::format(L"{} {}", russian() ? L"Проверка истории чата" : L"Checking the chat history", i);
            b.session.say(utils::from_wstring(text));
            BattleChat::show(b.start.side, side_name(b, b.start.side), text, russian());
        }
        BattleHistory::test_open(b.options.test_history_lines);
        note(b, std::format("test: the history panel shown, scrolled {} up", BattleHistory::scroll()));
    }
    if (b.options.test_leave_ms >= 0 && now >= b.options.test_leave_ms && !b.catching) {
        if (!b.test_left) {
            b.test_left = true;
            note(b, "test: this person leaves through the menu");
            Commands::Command c;
            c.side = b.start.side;
            c.type = Commands::Type::Surrender;
            c.params = {1};  // as the menu's Exit (IssueSurrender)
            Commands::issue(c);
        }
        else if (g_ExitState == 1) {
            SETFLAG(g_Flags, GFLAG_EXITLOOP);  // past its statistics, as their OK does
        }
    }
    // Removing a person there completes turns at once (their side's Surrender among the commands): those are due
    // before the next step, as pump's are, or this peer would run them a step after everyone else.
    for (Commands::Command &c : b.session.take_scheduled()) Commands::schedule(std::move(c));
    if (const bool lost = CMatrixMap::m_DeviceLost; lost != b.device_lost) {
        b.device_lost = lost;
        note(b, lost ? "the device is lost; the battle goes on undrawn" : "the device is back");
    }
    if (b.exiting) return false;
    const int step = b.start.config.step_ms;
    const int most = b.options.fast ? 10 : 25;
    if (b.steps >= most || (!b.options.fast && b.budget_ms < step)) return false;
    if (!b.session.can_step(now)) {
        if (!b.stalled_now && b.session.started()) ++b.stalled_frames;
        b.stalled_now = true;
        if (b.wait_from == Battle::Time{}) b.wait_from = std::chrono::steady_clock::now();
        // Waiting for a peer: the time lost is not made up for later beyond one turn.
        b.budget_ms = std::min(b.budget_ms, b.start.config.turn_ms);
        return false;
    }
    if (b.wait_from != Battle::Time{}) {
        const auto t = std::chrono::steady_clock::now();
        if (t - b.wait_from >= std::chrono::milliseconds(150)) b.long_wait_at = t;
        b.wait_from = {};
    }
    b.budget_ms -= step;
    ++b.steps;
    return true;
}

std::vector<Commands::Command> load_bot(const std::wstring &path, int side) {
    std::vector<Commands::Command> bot;
    std::ifstream in{std::filesystem::path(path)};
    if (!in) throw std::runtime_error("Cannot read the bot file " + utils::from_wstring(path));
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.starts_with("C ")) continue;
        Commands::Command c;
        if (!Commands::from_line(line, c)) throw std::runtime_error("Bad bot line: " + line);
        if (c.side == side) bot.push_back(std::move(c));
    }
    std::stable_sort(bot.begin(), bot.end(), [](const auto &a, const auto &b) { return a.time < b.time; });
    return bot;
}

}  // namespace

Options parse(std::vector<std::wstring_view> &arguments) {
    Options o;
    std::vector<std::wstring_view> rest;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        const std::wstring_view a = arguments[i];
        if (!a.starts_with(L"--net-") && !a.starts_with(L"--lobby-")) {
            rest.push_back(a);
            continue;
        }
        const auto value = [&]() -> std::wstring_view {
            if (i + 1 >= arguments.size())
                throw std::runtime_error(std::format("{} needs a value", utils::from_wstring(a)));
            return arguments[++i];
        };
        if (a == L"--net-host") {
            o.role = Role::Host;
            parse_endpoint(value(), o);
        }
        else if (a == L"--net-join") {
            o.role = Role::Client;
            parse_endpoint(value(), o);
        }
        else if (a == L"--net-map") o.map = value();
        else if (a == L"--net-seed") o.seed = static_cast<std::uint32_t>(parse_int(value(), "seed"));
        else if (a == L"--net-players") o.players = std::clamp(parse_int(value(), "player count"), 2, 4);
        else if (a == L"--net-delay") o.delay = std::clamp(parse_int(value(), "delay"), 2, 20);
        else if (a == L"--net-trace") o.trace = value();
        else if (a == L"--net-trace-ticks") g_trace_ticks = true;
        else if (a == L"--net-bot") o.bot = value();
        else if (a == L"--net-exit") o.exit_ms = parse_int(value(), "exit time");
        else if (a == L"--net-wait") o.wait_s = std::max(1, parse_int(value(), "wait time"));
        else if (a == L"--net-fast") o.fast = true;
        else if (a == L"--net-check-maps") o.check_maps = true;
        else if (a == L"--net-test-pointer") g_test_pointer = true;
        else if (a == L"--net-test-desync") o.test_desync_ms = parse_int(value(), "desync time");
        else if (a == L"--net-test-lost") std::tie(o.test_lost_ms, o.test_lost_length) = parse_pair(value(), "--net-test-lost");
        else if (a == L"--net-test-hang") std::tie(o.test_hang_ms, o.test_hang_length) = parse_pair(value(), "--net-test-hang");
        else if (a == L"--net-test-turret") std::tie(o.test_turret_ms, o.test_turret_length) = parse_pair(value(), "--net-test-turret");
        else if (a == L"--net-test-drive") std::tie(o.test_drive_ms, o.test_drive_length) = parse_pair(value(), "--net-test-drive");
        else if (a == L"--net-test-drive-seed") o.test_drive_seed = parse_int(value(), "test drive seed");
        else if (a == L"--net-manual") std::tie(o.manual_control, o.manual_bonus) = parse_pair(value(), "--net-manual");
        else if (a == L"--net-rejoin") {
            o.role = Role::Client;
            o.rejoin = true;
            parse_endpoint(value(), o);
        }
        else if (a == L"--net-rejoin-key") o.rejoin_key = utils::from_wstring(value());
        else if (a == L"--net-rejoin-pause") {}  // Older test scripts opt into the current default.
        else if (a == L"--net-rejoin-replay") o.rejoin_replay = true;
        else if (a == L"--net-host-back") {
            o.role = Role::Host;
            o.host_back = true;
        }
        else if (a == L"--net-test-crash") o.test_crash_ms = parse_int(value(), "crash time");
        else if (a == L"--net-test-remove") o.test_remove_ms = parse_int(value(), "remove time");
        else if (a == L"--net-test-kick") o.test_kick_ms = parse_int(value(), "kick time");
        else if (a == L"--net-test-tab") o.test_tab_ms = parse_int(value(), "tab time");
        else if (a == L"--net-test-shaders")
            std::tie(o.test_shaders_on, o.test_shaders_flip_ms) = parse_pair(value(), "--net-test-shaders");
        else if (a == L"--net-test-shuffle")
            std::tie(o.test_shuffle_ms, o.test_shuffle_seed) = parse_pair(value(), "--net-test-shuffle");
        else if (a == L"--net-test-history") std::tie(o.test_history_ms, o.test_history_lines) = parse_pair(value(), "history");
        else if (a == L"--net-test-leave") o.test_leave_ms = parse_int(value(), "leave time");
        else if (a == L"--net-test-lag") std::tie(o.test_lag_ms, o.test_lag) = parse_pair(value(), "lag");
        else if (a == L"--net-test-lag-end") o.test_lag_end_ms = parse_int(value(), "lag end");
        else if (a == L"--net-test-desync-again") o.test_desync_again = true;
        else if (a == L"--net-test-no-deputy") o.test_no_deputy = true;
        else if (a == L"--net-test-go-on") o.test_go_on = true;
        else if (a == L"--net-go-on-after") o.go_on_after_s = std::max(0, parse_int(value(), "go-on time"));
        else if (a == L"--net-resync") {
            const std::wstring_view v = value();
            if (v != L"on" && v != L"off") throw std::runtime_error("--net-resync takes on or off");
            o.auto_resync = v == L"on" ? 1 : 0;
        }
        else if (a == L"--net-delay-follows") {
            const std::wstring_view v = value();
            if (v != L"on" && v != L"off") throw std::runtime_error("--net-delay-follows takes on or off");
            o.delay_follows = v == L"on" ? 1 : 0;
        }
        else if (a == L"--net-dropped") {
            const std::wstring v(value());
            if (v != L"ai" && v != L"idle") throw std::runtime_error("--net-dropped takes ai or idle");
            o.dropped_ai = v == L"ai" ? 1 : 0;
        }
        else if (a == L"--net-test-dump") o.test_dump_ms = parse_int(value(), "dump time");
        else if (a == L"--net-mods") o.mods = Mods::split(utils::from_wstring(value()));
        else if (a == L"--lobby-host" || a == L"--lobby-join") {
            o.role = a == L"--lobby-host" ? Role::Host : Role::Client;
            o.lobby = true;
            parse_endpoint(value(), o);
        }
        else if (a == L"--lobby-local") {
            o.lobby = true;
            o.lobby_local = true;
        }
        else if (a == L"--lobby-map") o.lobby_map = value();
        else if (a == L"--lobby-start") o.lobby_start = std::clamp(parse_int(value(), "lobby start count"), 1, Lobby::max_people);
        else if (a == L"--lobby-coop") o.lobby_coop = true;
        else if (a == L"--lobby-ready") o.lobby_ready = true;
        else if (a == L"--lobby-return") o.lobby_return = true;
        else if (a == L"--lobby-test-size") o.lobby_test_size = parse_pair(value(), "--lobby-test-size");
        else if (a == L"--lobby-side") o.lobby_side = std::clamp(parse_int(value(), "lobby side"), 1, BattleRules::side_count);
        else if (a == L"--lobby-password") {
            o.lobby_password = value();
            o.lobby_password_given = true;
        }
        else if (a == L"--lobby-name") {
            o.lobby_name = value();
            if (!PlayerName::valid(o.lobby_name)) throw std::runtime_error("Not a valid player name on the command line");
        }
        else if (a == L"--lobby-bonus") {
            o.lobby_bonus = BattleRules::parse_bonus(utils::from_wstring(value()));
            if (!o.lobby_bonus) throw std::runtime_error("Unknown bonus on the command line");
        }
        else throw std::runtime_error("Unknown argument " + utils::from_wstring(a));
    }
    arguments = std::move(rest);
    return o;
}

std::string start_line(const Start &s) {
    std::string names;
    std::string clients;
    std::string players;
    bool any = false;
    for (const int side : s.client_sides) clients += (clients.empty() ? "" : ",") + std::to_string(side);
    for (const auto &[side, name] : s.players)
        if (PlayerName::valid(name))
            players += (players.empty() ? "" : ",") + std::to_string(side) + ":" + utils::from_wstring(name);
    for (const std::wstring &name : s.names) {
        any = any || PlayerName::valid(name);
        names += (names.empty() ? "" : ",") + (PlayerName::valid(name) ? utils::from_wstring(name) : std::string("-"));
    }
    return std::format("start side={} host={} seed={} humans={} turn={} delay={} step={}{}{}{}{}{}{}{} map={}", s.side, s.host_side,
                       s.seed, side_list(s.human_sides), s.config.turn_ms, s.config.delay, s.config.step_ms,
                       any ? " names=" + names : std::string(), s.key.empty() ? std::string() : " key=" + s.key,
                       s.map_hash.empty() ? std::string() : " maphash=" + s.map_hash,
                       clients.empty() ? std::string() : " clients=" + clients,
                       players.empty() ? std::string() : " players=" + players,
                       s.pilot ? std::format(" pilot={}", s.pilot) : std::string(),
                       s.rejoin_snapshot ? " snapshot=1" : "", utils::from_wstring(s.map));
}

std::optional<Start> parse_start(std::string_view line) {
    if (!line.starts_with("start ")) return std::nullopt;
    Start s;
    const auto map_at = line.find(" map=");
    if (map_at == std::string_view::npos) return std::nullopt;
    const auto map = Lobby::map_name(line.substr(map_at + 5));  // the host's line: not this PC's own text
    if (!map) return std::nullopt;
    s.map = *map;
    std::istringstream in{std::string(line.substr(6, map_at - 6))};
    std::string pair;
    int seen = 0;
    while (in >> pair) {
        const auto eq = pair.find('=');
        if (eq == std::string::npos) return std::nullopt;
        const std::string key = pair.substr(0, eq), value = pair.substr(eq + 1);
        if (key == "side") s.side = std::atoi(value.c_str());
        else if (key == "host") s.host_side = std::atoi(value.c_str());
        else if (key == "pilot") {
            const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), s.pilot);
            if (error != std::errc{} || end != value.data() + value.size() ||
                s.pilot < 0 || s.pilot > Commands::max_pilot) return std::nullopt;
            continue;
        }
        else if (key == "seed") {
            const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), s.seed);
            if (error != std::errc{} || end != value.data() + value.size()) return std::nullopt;
        }
        else if (key == "humans") s.human_sides = parse_sides(value);
        else if (key == "turn") s.config.turn_ms = std::atoi(value.c_str());
        else if (key == "delay") s.config.delay = std::atoi(value.c_str());
        else if (key == "step") s.config.step_ms = std::atoi(value.c_str());
        else if (key == "snapshot") {
            if (value != "1" || s.rejoin_snapshot) return std::nullopt;
            s.rejoin_snapshot = true;
            continue;
        }
        else if (key == "names") {  // optional
            std::string_view list = value;
            for (std::size_t side = 0; side < s.names.size() && !list.empty(); ++side) {
                const auto comma = list.find(',');
                const auto item = list.substr(0, comma);
                list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
                if (item == "-") continue;
                try {
                    s.names[side] = utils::to_wstring(item);
                }
                catch (...) {
                }
                if (!PlayerName::valid(s.names[side])) s.names[side].clear();
            }
            continue;
        }
        else if (key == "key") {  // optional
            s.key = value;
            continue;
        }
        else if (key == "maphash") {  // optional
            s.map_hash = value;
            continue;
        }
        else if (key == "clients") {  // optional; the host's roster in lobby join order
            std::string_view list = value;
            while (!list.empty()) {
                const auto comma = list.find(',');
                const auto item = list.substr(0, comma);
                int side = 0;
                const auto [end, error] = std::from_chars(item.data(), item.data() + item.size(), side);
                if (error != std::errc{} || end != item.data() + item.size() || side < 1 || side > BattleRules::side_count ||
                    s.client_sides.size() >= Lobby::max_people - 1)
                    return std::nullopt;
                s.client_sides.push_back(side);
                list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
            }
            continue;
        }
        else if (key == "players") {  // optional; (side, name) pairs in lobby order
            std::string_view list = value;
            while (!list.empty()) {
                const auto comma = list.find(',');
                const auto item = list.substr(0, comma);
                const auto colon = item.find(':');
                int side = 0;
                if (colon == std::string_view::npos || s.players.size() >= Lobby::max_people) return std::nullopt;
                const auto [end, error] = std::from_chars(item.data(), item.data() + colon, side);
                if (error != std::errc{} || end != item.data() + colon || side < 1 || side > BattleRules::side_count)
                    return std::nullopt;
                std::wstring name;
                try { name = utils::to_wstring(item.substr(colon + 1)); }
                catch (...) { return std::nullopt; }
                if (!PlayerName::valid(name)) return std::nullopt;
                s.players.emplace_back(side, std::move(name));
                list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
            }
            continue;
        }
        else continue;
        ++seen;
    }
    if (seen != 7 || s.map.empty() || s.side < 1 || s.side > BattleRules::side_count || s.config.step_ms <= 0 ||
        s.config.turn_ms <= 0 || s.config.turn_ms > 1000 || s.config.turn_ms % s.config.step_ms != 0 || s.config.delay < 1 ||
        s.config.delay > 1000 ||
        !(s.human_sides & (1u << s.side)) || s.host_side < 1 || s.host_side > BattleRules::side_count ||
        !(s.human_sides & (1u << s.host_side)))
        return std::nullopt;
    return s;
}

namespace {

// Coming back failed: report why and return to the startup menu.
void back_failed(const wchar_t *russian_text, const wchar_t *english, const std::string &log, bool keep_ticket = false) {
    if (FLAG(g_Flags, GFLAG_APPCLOSE)) return;
    lgr.error("Net: cannot come back to the battle: {}")(Lobby::brief(log));
    if (!keep_ticket) forget_rejoin_ticket();
    StartupMenu::set_reconnect_error(GameLanguage::russian() ? russian_text : english);
    after_local_battle(false);
}

// A person who lost the connection comes back: the host gives the battle's start again (the same map, seed,
// rules and side) once it knows the key; the rest comes in the battle (Lockstep's history).
std::optional<Start> connect_back(const Options &options, const StandaloneSettings::Values &settings) {
    std::string key = options.rejoin_key;
    if (key.empty())
        if (const auto ticket = rejoin_ticket()) key = ticket->key;
    if (key.empty()) key = "name";  // the host knows the person by their name (take_back)
    // After a bridge restart EOS can spend 30 s recovering the previous connection.
    // Open a fresh stream after that window even if the first CONNECT never answered.
    const bool eos = NetLink::eos::is(options.address);
    auto link = NetLink::connect(options.address, options.port, back_connect_ms);
    for (int retry = 1; eos && !link && retry <= 3 && !FLAG(g_Flags, GFLAG_APPCLOSE); ++retry) {
        lgr.warning("Net: EOS client return still unreachable, retry {}/3")(retry);
        link = NetLink::connect(options.address, options.port, back_connect_ms);
    }
    if (!link) {
        back_failed(L"Хост не отвечает. Попробуйте вернуться в бой ещё раз.",
                    L"The host is not responding. Try returning to the battle again.", "unreachable", true);
        return std::nullopt;
    }
    const std::wstring name = !options.lobby_name.empty() ? options.lobby_name : PlayerName::load();
    link->send_line(Lobby::hello_line(settings.battle_bonus, GameData::data_fingerprint(), GameData::build_fingerprint(),
                                     name, key, {}, {}, options.rejoin_replay));
    link->flush(5000);
    std::optional<BattleRules::Rules> rules;
    std::optional<Start> start;
    std::string line;
    while (!start && link->wait_line(line, back_connect_ms)) {
        if (line.starts_with("rules ")) rules = BattleRules::from_text(std::string_view(line).substr(6));
        else if (line.starts_with("start ")) start = parse_start(line);
        else if (line.starts_with("refused")) break;
    }
    if (!start || !rules) {
        const bool r = line.starts_with("refused rejoin ");
        if (r && line.ends_with("unknown"))
            back_failed(L"Хост не нашёл в бою вылетевшего игрока с вашим ником.",
                        L"The host has no player gone from the battle with your name.", line);
        else if (r && line.ends_with("over"))
            back_failed(L"Бой уже закончился.", L"The battle is over.", line);
        else if (r && line.ends_with("beaten"))
            back_failed(L"Ваша сторона уже разбита.", L"Your side is already beaten.", line);
        else if (r && line.ends_with("kicked"))
            back_failed(L"Хост выгнал вас из этого боя: вернуться нельзя.",
                        L"The host kicked you out of this battle: you cannot come back.", line);
        else if (r && line.ends_with("left"))
            back_failed(L"Вы сдались в этом бою: вернуться нельзя.",
                        L"You gave up in this battle: you cannot come back.", line);
        else if (line.starts_with("refused build") || line.starts_with("refused data") || line.starts_with("refused version"))
            back_failed(L"У хоста другая сборка игры или другие файлы.",
                        L"The host has another build or other game files.", line);
        else if (!line.starts_with("refused"))
            back_failed(L"Соединение с хостом прервалось. Попробуйте вернуться в бой ещё раз.",
                        L"Lost contact with the host. Try returning to the battle again.", "incomplete handshake", true);
        else
            back_failed(L"Этот бой уже закончился или хост играет другой.",
                        L"This battle has ended or the host plays another one.", line.empty() ? "no answer" : line);
        return std::nullopt;
    }
    start->rules = *rules;
    // A map the host gave for this battle: its copy, kept while the person may come back.
    if (!start->map_hash.empty() && !MapShare::used(start->map)) {
        // The game's packages open with the battle, after this: one of their maps is read with them open for a moment.
        const bool open_here = !Base::CFile::PackFilesOpen();
        if (open_here) {
            Base::CFile::AddPackFile(L"DATA\\robots.pkg");
            Base::CFile::OpenPackFiles();
        }
        const auto own = MapShare::read(start->map);
        if (open_here) Base::CFile::ReleasePackFiles();
        if ((!own || MapShare::fingerprint(*own) != start->map_hash) && !MapShare::use(start->map, start->map_hash)) {
            back_failed(L"На этом ПК нет карты этого боя.", L"This PC does not have the battle's map.", "no map");
            return std::nullopt;
        }
    }
    save_ticket(options, *start);
    g_links.push_back(std::move(link));
    lgr.warning("Net: coming back to the battle as side {}")(start->side);
    return start;
}

// The host started again after it went (CFG\host-back.txt): back to a deputy in its place, as a person coming back;
// with none, it waits on its port for the people holding the battle (they keep trying it) and rebuilds the battle from
// their turns.
std::optional<Start> connect_host_back(const Options &options, const StandaloneSettings::Values &settings) {
    auto ticket = host_ticket();
    std::optional<Start> start = ticket ? parse_start(ticket->start) : std::nullopt;
    const auto rules = ticket ? BattleRules::from_text(ticket->rules) : std::nullopt;
    if (!start || !rules) {
        back_failed(L"Нет боя, в который хост может вернуться.", L"There is no battle for the host to come back to.",
                    ticket ? "a damaged host ticket" : "no host ticket");
        return std::nullopt;
    }
    start->rules = *rules;
    const std::wstring name = !options.lobby_name.empty() ? options.lobby_name : PlayerName::load();
    for (const auto &[side, address] : ticket->addresses) {
        if (FLAG(g_Flags, GFLAG_APPCLOSE)) return std::nullopt;
        if (side == ticket->side) continue;
        auto link = NetLink::connect(address, ticket->port + side, NetLink::eos::is(address) ? 20000 : 1500);
        if (!link) continue;
        link->send_line(Lobby::hello_line(settings.battle_bonus, GameData::data_fingerprint(), GameData::build_fingerprint(),
                                          name, ticket->key));
        link->flush(3000);
        std::optional<BattleRules::Rules> their_rules;
        std::optional<Start> theirs;
        std::string line;
        while (!theirs && link->wait_line(line, 5000)) {
            if (line.starts_with("rules ")) their_rules = BattleRules::from_text(std::string_view(line).substr(6));
            else if (line.starts_with("start ")) theirs = parse_start(line);
            else if (line.starts_with("refused")) break;
        }
        if (!theirs || !their_rules) {
            lgr.warning("Net: side {} at {} does not take the host back: {}")(side, address, Lobby::brief(line));
            continue;
        }
        theirs->rules = *their_rules;
        g_links.push_back(std::move(link));
        g_back.emplace();
        g_back->as_client = true;
        g_back->address = address;
        g_back->port = ticket->port + side;
        g_back->ticket = std::move(*ticket);
        lgr.warning("Net: the host comes back to the deputy in its place, side {}")(side);
        return theirs;
    }
    auto listener = std::make_unique<NetLink::Listener>(ticket->listen, ticket->port);
    if (!listener->listening()) {
        back_failed(L"Порт хоста занят: вернуться в бой нельзя.", L"The host's port is taken: it cannot come back.", "cannot listen");
        return std::nullopt;
    }
    lgr.warning("Net: the host waits on {}:{} for the people holding the battle")(ticket->listen, ticket->port);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(90);
    while (std::chrono::steady_clock::now() < until && !FLAG(g_Flags, GFLAG_APPCLOSE)) {
        auto link = listener->accept(1000);
        std::string line;
        if (!link || !link->wait_line(line, 5000)) continue;
        // A client still in battle tries the live host first. After a restart we have no turn
        // history yet, so request takeover on this same connection, just as take_resume does.
        std::string resume_key;
        if (line.starts_with("resume ")) {
            std::istringstream(line.substr(7)) >> resume_key;
            link->send_line("resume relay");
            link->flush(2000);
            if (!link->wait_line(line, 5000)) continue;
        }
        if (!line.starts_with("takeover ")) continue;
        std::istringstream in(line.substr(9));
        std::string id;
        int side = 0, known = -1;
        in >> id >> side >> known;
        const int seat = returning_peer(start->client_sides, ticket->peer_keys, resume_key, side);
        if (!in || known < 0 || id != ticket->id ||
            (seat < 0 && (side == ticket->side || std::ranges::count(start->client_sides, side) > 1)) ||
            side < 1 || side > BattleRules::side_count ||
            !(start->human_sides & (1u << side))) {
            link->send_line("refused takeover other");
            link->flush(500);
            continue;
        }
        link->send_line(std::format("relay {}", ticket->side));
        link->flush(2000);
        g_back.emplace();
        g_back->ticket = std::move(*ticket);
        g_back->listener = std::move(listener);
        g_back->first = std::move(link);
        g_back->first_side = side;
        g_back->first_peer = seat;
        g_back->first_known = known;
        lgr.warning("Net: side {} holds the battle to turn {}: the host rebuilds it")(side, known);
        return start;
    }
    back_failed(L"За 90 секунд не удалось восстановить связь с игроками.",
                L"Could not reconnect to the players within 90 seconds.", "host recovery timed out");
    return std::nullopt;
}

}  // namespace

bool host_back_ticket() { return host_ticket().has_value(); }

std::optional<RejoinTicket> rejoin_ticket() {
    std::ifstream in{std::filesystem::path(ticket_file)};
    if (!in) return std::nullopt;
    RejoinTicket t;
    long long time = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "host") t.address = value;
        else if (key == "port") t.port = std::atoi(value.c_str());
        else if (key == "key") t.key = value;
        else if (key == "side") t.side = std::atoi(value.c_str());
        else if (key == "time") time = std::atoll(value.c_str());
        else if (key == "map") {
            try {
                t.map = utils::to_wstring(value);
            }
            catch (...) {
            }
        }
    }
    const long long age = static_cast<long long>(std::time(nullptr)) - time;
    if (t.address.empty() || t.port <= 0 || t.key.empty() || age < 0 || age > ticket_lifetime_s) return std::nullopt;
    return t;
}

void forget_rejoin_ticket() {
    std::error_code error;
    std::filesystem::remove(std::filesystem::path(ticket_file), error);
}

void request_rejoin(const std::wstring &name) {
    const auto ticket = rejoin_ticket();
    // The latest battle is the one to go back to: this PC's host's or a client's.
    std::error_code error;
    const bool host = host_ticket() && (!ticket || std::filesystem::last_write_time(host_ticket_file, error) >=
                                                       std::filesystem::last_write_time(ticket_file, error));
    if (!ticket && !host) return;
    g_return_to_menu = true;
    if (host) {
        g_restart_arguments = L" --net-host-back";
        if (!name.empty()) g_restart_arguments += L" --lobby-name " + name;
    }
    else {
        g_restart_arguments = rejoin_arguments(ticket->address, ticket->port, name);
    }
}

void request_rejoin_at(const std::string &address, int port, const std::wstring &name) {
    // A ticket for another battle would give the host a key it does not know: it then looks for the name.
    if (const auto ticket = rejoin_ticket(); ticket && (ticket->address != address || ticket->port != port))
        forget_rejoin_ticket();
    g_return_to_menu = true;
    g_restart_arguments = rejoin_arguments(address, port, name);
}

std::optional<Start> connect(const Options &options, const StandaloneSettings::Values &settings) {
    g_links.clear();
    if (!NetLink::startup()) {
        fail("Windows sockets are unavailable");
        return std::nullopt;
    }
    if (options.rejoin) return connect_back(options, settings);
    if (options.host_back) return connect_host_back(options, settings);
    const int wait_ms = options.wait_s * 1000;
    if (options.role == Role::Host) {
        NetLink::Listener listener(options.address, options.port);
        if (!listener.listening()) {
            fail(std::format("Cannot listen on {}:{} (is another host running?)", options.address, options.port));
            return std::nullopt;
        }
        lgr.warning("Net: hosting on {}:{}, waiting for {} more")(options.address, options.port, options.players - 1);
        Start start;
        start.map = host_map(options, settings);
        start.seed = options.seed.value_or(static_cast<std::uint32_t>(std::time(nullptr)));
        start.config.delay = options.delay > 0 ? options.delay : 2;
        start.delay_auto = options.delay <= 0;
        start.rules = StandaloneSettings::battle_rules(settings);
        start.rules.manual_control = options.manual_control != 0;
        start.rules.manual_bonus = options.manual_bonus != 0;
        start.rules.dropped_ai = options.dropped_ai != 0;
        start.rules.auto_resync = options.auto_resync != 0;
        start.rules.delay_follows = options.delay_follows != 0;
        if (options.mods) start.rules.mods = *options.mods;
        start.rules.bonus.fill(BattleChoice::Bonus::None);
        start.rules.bonus[0] = settings.battle_bonus;  // the host plays side 1
        start.side = 1;
        start.host_side = 1;
        start.human_sides = 1u << 1;
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
        while (int(g_links.size()) < options.players - 1) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now());
            auto link = left.count() > 0 ? listener.accept(int(left.count())) : nullptr;
            if (!link) {
                g_links.clear();
                fail("Nobody joined the battle in time");
                return std::nullopt;
            }
            std::string line;
            const auto hello = link->wait_line(line, 10000) ? Lobby::parse_hello(line) : std::nullopt;
            if (!hello) {
                lgr.warning("Net: a connection did not introduce itself: {}")(Lobby::brief(line));
                continue;
            }
            if (hello->version != Lobby::protocol_version) {
                link->send_line(std::format("refused version {}", Lobby::protocol_version));
                link->flush(1000);
                lgr.warning("Net: refused a client with protocol {}")(hello->version);
                continue;
            }
            if (hello->build != GameData::build_fingerprint() || hello->data != GameData::data_fingerprint()) {
                link->send_line(hello->build != GameData::build_fingerprint() ? "refused build" : "refused data");
                link->flush(1000);
                lgr.warning("Net: refused a client with other files (build {}, data {})")(hello->build, hello->data);
                continue;
            }
            const int side = int(g_links.size()) + 2;
            start.rules.bonus[side - 1] = hello->bonus;
            start.human_sides |= 1u << side;
            if (PlayerName::valid(hello->name)) start.names[std::size_t(side - 1)] = hello->name;  // (a person coming back by name)
            g_links.push_back(std::move(link));
            lgr.warning("Net: side {} joined (bonus {})")(side, BattleRules::bonus_name(hello->bonus));
        }
        return start;  // sent to the clients once the host has loaded (run)
    }

    auto link = NetLink::connect(options.address, options.port, wait_ms);
    if (!link) {
        fail(std::format("Cannot reach the host at {}:{}", options.address, options.port));
        return std::nullopt;
    }
    link->send_line(Lobby::hello_line(settings.battle_bonus, GameData::data_fingerprint(), GameData::build_fingerprint(),
                                      !options.lobby_name.empty() ? options.lobby_name : PlayerName::load()));
    link->flush(5000);
    std::optional<BattleRules::Rules> rules;
    std::optional<Start> start;
    std::string line;
    while (!start && link->wait_line(line, wait_ms)) {
        if (line.starts_with("rules ")) rules = BattleRules::from_text(std::string_view(line).substr(6));
        else if (line.starts_with("start ")) start = parse_start(line);
        else if (line.starts_with("refused")) break;
    }
    if (!start || !rules) {
        fail("The host did not start the battle: " + Lobby::brief(line));
        return std::nullopt;
    }
    start->rules = *rules;
    save_ticket(options, *start);
    g_links.push_back(std::move(link));
    return start;
}

Start lobby_start(const Lobby::State &state, const std::vector<int> &sides, const StandaloneSettings::Values &settings,
                  std::uint32_t seed, int delay) {
    Start start;
    start.map = state.map;
    start.map_hash = state.map_hash;
    start.seed = seed;
    start.config.delay = delay;
    start.delay_auto = state.delay == 0;
    start.rules = StandaloneSettings::battle_rules(settings);
    start.rules.ai_resources = state.ai_resources;
    start.rules.manual_control = state.manual_control;
    start.rules.manual_bonus = state.manual_bonus;
    start.rules.random = state.legacy_rng ? random::Mode::LegacyCRT : random::Mode::ParkMiller;
    start.rules.delayed_damage_original = state.original_damage;
    start.rules.dropped_ai = state.dropped_ai;
    start.rules.auto_resync = state.auto_resync;
    start.rules.delay_follows = state.delay_follows;
    start.rules.mods.clear();
    for (const Lobby::ModRef &mod : state.mods) start.rules.mods.push_back(mod.id);
    start.rules.verified_personal = state.verified_only;
    start.rules.bonus.fill(BattleChoice::Bonus::None);
    std::array<std::vector<BattleChoice::Bonus>, BattleRules::side_count> bonus_choices;
    for (std::size_t i = 0; i < sides.size() && i < state.people.size(); ++i) {
        const auto bonus = state.people[i].bonus;
        start.rules.bonus[sides[i] - 1] = bonus;
        if (state.cooperative) {
            auto &choices = bonus_choices[sides[i] - 1];
            if (std::ranges::find(choices, bonus) == choices.end()) choices.push_back(bonus);
        }
        if (start.names[sides[i] - 1].empty()) start.names[sides[i] - 1] = state.people[i].name;
        if (PlayerName::valid(state.people[i].name)) start.players.emplace_back(sides[i], state.people[i].name);
        start.human_sides |= 1u << sides[i];
        if (i > 0) start.client_sides.push_back(sides[i]);
    }
    // The host draws once and sends the resulting battle rules to every client.
    std::mt19937 bonus_random(seed);
    for (std::size_t side = 0; side < bonus_choices.size(); ++side) {
        const auto &choices = bonus_choices[side];
        if (choices.size() > 1)
            start.rules.bonus[side] = choices[std::uniform_int_distribution<std::size_t>(0, choices.size() - 1)(bonus_random)];
    }
    start.side = start.host_side = sides.empty() ? 1 : sides[0];
    return start;
}

void prepare(Options options, Start start, std::vector<std::unique_ptr<NetLink::Connection>> links) {
    if (options.role == Role::Client) save_ticket(options, start);
    g_links = std::move(links);
    g_prepared = Prepared{std::move(options), std::move(start)};
}

const std::optional<Prepared> &prepared() { return g_prepared; }

bool return_to_menu() { return g_return_to_menu; }

void draw_pilot_names() {
    if (g_pilot_names.empty() || !StandaloneSettings::current().show_pilot_names)
        return;

    auto *player_side = g_MatrixMap->GetPlayerSide();
    if (!player_side)
        return;

    const auto &camera = g_MatrixMap->m_Camera;
    constexpr float label_height = 11.f;
    constexpr D3DTRANSFORMSTATETYPE transforms[] = {D3DTS_WORLD, D3DTS_VIEW, D3DTS_PROJECTION};
    constexpr D3DRENDERSTATETYPE states[] = {D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_STENCILENABLE};
    D3DXMATRIX previous_transforms[std::size(transforms)];
    DWORD previous_states[std::size(states)]{};
    LPD3DXSPRITE sprite = nullptr;
    const Text::Font *font = nullptr;

    // The visible-object list can omit a unit behind terrain. Only cull the label against the camera.
    for (auto *object = CMatrixMapStatic::GetFirstLogic(); object; object = object->GetNextLogic()) {
        const int pilot = object->Pilot();
        const int side = object->GetSide();
        const bool turret = object->IsLiveCannon();
        if (side != player_side->m_Id || side < 1 || side > BattleRules::side_count ||
            pilot < 0 || !(object->IsLiveRobot() || turret) ||
            (camera.FirstPerson() && object == player_side->GetArcadedObject()))
            continue;
        const auto &name = pilot > 0 && std::size_t(pilot) <= g_pilot_names.size()
                               ? g_pilot_names[pilot - 1].second : g_side_pilot_names[side - 1];
        if (name.empty())
            continue;
        // The animated bounds shift with the chassis, hull and weapons. Anchor to the unit's world transform.
        const auto &world = object->GetMatrix();
        const D3DXVECTOR3 at(world._41, world._42, world._43 + (turret ? 44.f : 34.f));
        if (!camera.IsInFrustum(at)) continue;

        if (!sprite) {
            font = &Text::GetFont(g_D3DD, L"Font.Pilot");
            if (!*font) return;
            sprite = Text::GetWorldTextSprite(g_D3DD);
            if (!sprite) return;
            for (size_t i = 0; i < std::size(transforms); ++i)
                if (FAILED(g_D3DD->GetTransform(transforms[i], &previous_transforms[i]))) return;
            for (size_t i = 0; i < std::size(states); ++i)
                if (FAILED(g_D3DD->GetRenderState(states[i], &previous_states[i]))) return;
            if (FAILED(sprite->Begin(D3DXSPRITE_OBJECTSPACE | D3DXSPRITE_ALPHABLEND))) return;
            D3DXMATRIX identity;
            D3DXMatrixIdentity(&identity);
            g_D3DD->SetTransform(D3DTS_WORLD, &identity);
            g_D3DD->SetTransform(D3DTS_VIEW, &identity);
            g_D3DD->SetTransform(D3DTS_PROJECTION, &camera.GetProjMatrix());
            for (const auto state : states) g_D3DD->SetRenderState(state, FALSE);
        }

        // Glyphs lie in the camera's XY plane, with their Y axis pointing down.
        // The perspective matrix handles scaling continuously as the anchor moves in depth.
        D3DXVECTOR3 anchor;
        D3DXVec3TransformCoord(&anchor, &at, &camera.GetViewMatrix());
        const LONG pixels = LONG(font->GetHeight());
        const float scale = label_height / float(pixels);
        D3DXMATRIX placement;
        D3DXMatrixScaling(&placement, scale, -scale, scale);
        placement._41 = anchor.x;
        placement._42 = anchor.y;
        placement._43 = anchor.z;
        sprite->SetTransform(&placement);

        const LONG half_width = LONG(name.size()) * pixels;
        RECT area{-half_width, -pixels, half_width, 0};
        RECT shadow = area;
        OffsetRect(&shadow, 2, 2);
        const DWORD format = DT_CENTER | DT_NOCLIP | DT_SINGLELINE;
        (*font)->DrawTextW(sprite, name.c_str(), int(name.size()), &shadow, format, 0xff000000);
        (*font)->DrawTextW(sprite, name.c_str(), int(name.size()), &area, format, 0xffeeeeee);
    }
    if (sprite) {
        sprite->End();
        for (size_t i = 0; i < std::size(transforms); ++i)
            g_D3DD->SetTransform(transforms[i], &previous_transforms[i]);
        for (size_t i = 0; i < std::size(states); ++i)
            g_D3DD->SetRenderState(states[i], previous_states[i]);
    }
}

bool local_battle() { return g_prepared && g_prepared->options.role == Role::None; }

bool test_pointer() { return g_test_pointer; }

void after_local_battle(bool to_lobby) {
    g_return_to_menu = true;
    g_restart_arguments = to_lobby ? L" --lobby-local" : L"";
}

void cancel_return() {
    g_return_to_menu = false;
    g_restart_arguments.clear();
}

const std::wstring &restart_arguments() { return g_restart_arguments; }

void reset_session() {
    g_links.clear();
    g_prepared.reset();
    g_back.reset();
    g_test_pointer = false;
    g_trace_ticks = false;
    cancel_return();
}

int run(const Options &given, const Start &start) {
    // The host started again: back to the deputy in its place as a person coming back, or rebuilding the battle.
    Options options = given;
    const bool rebuild = options.host_back && g_back && !g_back->as_client;
    if (options.host_back && g_back) {
        options.role = g_back->as_client ? Role::Client : Role::Host;
        options.rejoin = g_back->as_client;
        options.address = g_back->as_client ? g_back->address : g_back->ticket.listen;
        options.port = g_back->as_client ? g_back->port : g_back->ticket.port;
    }
    std::vector<int> clients = start.client_sides;
    if (clients.empty())
        for (int side = 1; side <= BattleRules::side_count; ++side)
            if (side != start.host_side && (start.human_sides & (1u << side))) clients.push_back(side);
    auto session = rebuild                    ? Lockstep::Session::rebuilding(start.config, start.side, clients)
                   : options.role == Role::Host ? Lockstep::Session::host(start.config, start.side, clients)
                   : options.rejoin           ? Lockstep::Session::rejoining(start.config, start.side, start.host_side)
                                              : Lockstep::Session::client(start.config, start.side, start.host_side);
    if (options.role != Role::Host) session.set_pilot(start.pilot);
    auto battle = std::make_unique<Battle>(options, start, std::move(session));
    Battle &b = *battle;
    b.start.pilot = b.session.pilot();
    b.host_address = options.address;
    b.base_port = g_back ? g_back->ticket.port : options.port;
    if (g_back)
        for (const auto &[side, address] : g_back->ticket.addresses) b.addresses[side] = address;

    if (options.role == Role::Host) {
        // Each person's key: only that person may come back after losing the connection (the host's own: to a relay in its
        // place).
        std::random_device random_device;
        b.peer_keys.resize(clients.size());
        for (std::size_t i = 0; i < clients.size(); ++i) {
            b.peer_keys[i] = rebuild && g_back->ticket.peer_keys.size() == clients.size()
                                 ? g_back->ticket.peer_keys[i]
                                 : std::format("{:08x}{:08x}", random_device(), random_device());
            std::string &side_key = b.keys[std::size_t(clients[i] - 1)];
            if (side_key.empty()) side_key = b.peer_keys[i];
        }
        b.keys[std::size_t(start.side - 1)] = std::format("{:08x}{:08x}", random_device(), random_device());
        if (rebuild)
            for (const auto &[side, key] : g_back->ticket.keys) b.keys[std::size_t(side - 1)] = key;
        // The clients load only now: two processes loading a map for the first time at once would
        // both write its minimap picture to the game's cache folder.
        for (std::size_t i = 0; i < g_links.size(); ++i) {
            Start theirs = start;
            theirs.side = clients[i];
            theirs.pilot = b.session.peer_pilot(int(i));
            theirs.key = b.peer_keys[i];
            g_links[i]->send_line("rules " + BattleRules::to_text(start.rules));
            g_links[i]->send_line(start_line(theirs));
            g_links[i]->flush(5000);
            b.addresses[clients[i]] = g_links[i]->remote_address();
        }
        send_people(b);
        b.listener = rebuild ? std::move(g_back->listener) : std::make_unique<NetLink::Listener>(options.address, options.port);
        if (!b.listener->listening()) {
            note(b, std::format("cannot listen on {}:{}: nobody can come back", options.address, options.port));
            b.listener.reset();
        }
    }
    else {
        save_ticket(options, start);
    }
    if (rebuild) {
        // The first person holding the battle (its takeover answered before the battle loaded).
        g_links.resize(std::size_t(b.session.peer_count()));
        const int peer = g_back->first_peer >= 0 ? g_back->first_peer : b.session.peer_of_side(g_back->first_side);
        if (peer >= 0) {
            g_links[std::size_t(peer)] = std::move(g_back->first);
            b.session.member(peer, g_back->first_known);
            send_people(b);
        }
        b.relay_since = std::chrono::steady_clock::now();
    }
    g_back.reset();
    if (options.rejoin || rebuild) {
        // Replays the battle up to now before it is shown: undrawn, silent, without this person's orders.
        b.catching = true;
        CMatrixMap::m_CatchingUp = true;
        Commands::set_interface_input(false);
        CSound::Clear();
        SoundBridge::set_replay_silent(true);
    }

    // A shared battle: people act only through commands; nobody's menu or dialog stops it.
    Commands::set_deferred(true);
    if (g_MatrixMap->m_HumanSides != start.human_sides) g_MatrixMap->SetHumanSides(start.human_sides);
    g_MatrixMap->LeaveDialogMode();
    g_MatrixMap->Pause(false);
    g_MatrixMap->m_PauseForbidden = true;

    if (!options.trace.empty()) {
        b.trace.open(std::filesystem::path(options.trace), std::ios::trunc);
        b.trace << std::format("net-trace 1 role={} side={} map={} seed={} humans={} turn={} delay={} step={}\n",
                               options.role == Role::Host ? "host" : "client", start.side,
                               utils::from_wstring(g_MatrixMap->MapName()), start.seed, side_list(start.human_sides),
                               start.config.turn_ms, start.config.delay, start.config.step_ms);
        b.trace << "rules " << BattleRules::to_text(BattleRules::active()) << '\n';
    }
    // Every battle's commands, in the lab's replay format: a desync can then be replayed here with other
    // camera views (each battle its own file in the logs folder, named by its start).
    b.log_stamp = LogFolder::stamp();
    b.commands.open(LogFolder::file(L"battle-commands-" + b.log_stamp + L".txt"), std::ios::trunc);
    b.commands << std::format("simlab-commands 1 map={} seed={} step_ms={} human={}\n",
                              utils::from_wstring(g_MatrixMap->MapName()), start.seed, start.config.step_ms,
                              side_list(start.human_sides));
    b.commands << "rules " << BattleRules::to_text(BattleRules::active()) << '\n';
    if (!options.bot.empty()) b.bot = load_bot(options.bot, start.side);

    Commands::set_local_pilot(b.session.pilot());
    Commands::set_router([&b](Commands::Command c) {
        if (c.side == b.start.side && c.type == Commands::Type::Surrender && !c.params.empty() && c.params[0] == 0) {
            b.own_gave_up = true;
            forget_rejoin_ticket();  // surrender is final; a voluntary exit keeps the return ticket
            if (b.options.role == Role::Host) forget_host_ticket();
        }
        b.session.issue(std::move(c), g_MatrixMap->GetTime());
    });
    Commands::set_observer([&b](const Commands::Command &c) {
        if (b.trace.is_open()) b.trace << "cmd " << Commands::to_line(c) << '\n';
        if (b.commands.is_open()) b.commands << Commands::to_line(c) << '\n';
        if (c.type == Commands::Type::Surrender) BattleStats::set_gone(c.side, c.params.empty() ? 0 : c.params[0]);
        if (c.type == Commands::Type::Rejoin) {
            BattleStats::set_back(c.side);
            b.gone_sides &= ~(1u << c.side);
            const bool ru = russian();
            if (c.side == b.start.side) {
                if (b.catching || b.own_gave_up) return;
                Commands::set_interface_input(true);
                note(b, "this person commands the side again");
                BattleNotice::show(ru ? L"Вы вернулись в бой" : L"You are back in the battle");
            }
            else if (!b.catching) {
                BattleNotice::show(person_of(b, c.side, ru) + (ru ? L" вернулся в бой" : L" is back in the battle"));
            }
            return;
        }
        if (b.catching) return;
        const bool released = c.type == Commands::Type::ReleasePilot && !c.params.empty();
        if (!released && c.type != Commands::Type::Surrender) return;
        if (c.side == b.start.side && (c.pilot == 0 || c.pilot == b.session.pilot())) return;

        const int how = c.params.empty() ? 0 : c.params[0];
        const bool original_host = c.side == b.start.host_side && c.pilot == 1 && !b.session.is_host();
        if (original_host || c.pilot == 0) {
            // The loss of the host can also be detected by the transport.
            if (how >= 1 && how != 4 && (b.gone_sides & (1u << c.side))) return;
            if (original_host || how >= 1) b.gone_sides |= 1u << c.side;
        }
        show_departure(b, c.side, c.pilot, how);
    });

    std::array<std::wstring, BattleRules::side_count> shown_names = start.names;
    if (!start.players.empty()) {
        shown_names.fill({});
        for (const auto &[side, name] : start.players) {
            if (side < 1 || side > BattleRules::side_count || !PlayerName::valid(name)) continue;
            std::wstring &shown = shown_names[std::size_t(side - 1)];
            if (!shown.empty()) shown += L"; ";
            shown += name;
        }
    }
    BattleStats::set_names(shown_names);
    g_pilot_names = start.players;
    g_side_pilot_names = start.names;
    if (options.rejoin && start.rejoin_snapshot && !options.rejoin_replay) {
        if (auto identity = snapshot_identity(b)) b.snapshot_receiver.emplace(std::move(*identity));
        else note(b, "return snapshot unavailable: could not fingerprint the loaded map");
    }
    b.session.ready(b.snapshot_receiver.has_value());
    b.clock = std::chrono::steady_clock::now();
    update_title(b);
    preload_turrets(b);
    note(b, std::format("battle loaded; side {} of {}; fpcw={:#010x}", start.side, side_list(start.human_sides), _controlfp(0, 0)));

    Loop::Platform platform{&b, loop_now, loop_poll, loop_dispatch, loop_wait};
    platform.advance = loop_advance;
    platform.step_ms = start.config.step_ms;
    const int result = L3GRun(platform);

    if (b.session.is_host())
        note(b, std::format("latency summary replies={} max_ms={} over_or_equal_500={} raises={}",
                            b.replies, b.max_rtt, b.spikes, b.raises));
    note(b, "leaving");
    if (b.commands.is_open()) b.commands << std::format("end {}\n", g_MatrixMap->GetTime());
    b.commands.close();
    CMatrixMap::m_TestDeviceLost = false;
    CMatrixMap::m_DeviceLost = false;
    if (b.catching) finish_catching(b, g_MatrixMap->GetTime());
    BattleWait::clear();
    BattleNotice::clear();
    BattleChat::clear();
    BattleStats::clear();
    BattleStats::clear_names();
    g_pilot_names.clear();
    g_side_pilot_names = {};
    // A client's window closed during the battle (the cross, Alt+F4): not leaving it, so no goodbye; the host
    // sees the connection fail and the person can come back after starting the game again.
    const bool closed = options.role == Role::Client && FLAG(g_Flags, GFLAG_APPCLOSE) && !b.decided &&
                        b.session.dropped() == 0 && b.session.peer_live(0) && !b.session.alone();
    if (closed) note(b, "the window was closed: the person may come back");
    for (auto &link : g_links) {
        if (!link || b.rejoin_restart || closed) continue;  // (a goodbye would be leaving for good)
        link->send_line("bye");
        link->flush(1000);
    }
    g_links.clear();
    b.coming_back.clear();
    b.listener.reset();
    // The way back stays however this person went (the menu's Exit too) while the battle goes on, unless they gave up
    // (and watched) or the host kicked them out; with the host gone for good (its goodbye) there is nothing to come back to.
    const bool host_there = b.session.peer_live(0) || b.session.peer_how_gone(0) == 2 || b.session.dropped() != 0;
    const bool may_come_back = b.rejoin_restart || (options.role == Role::Client && !b.decided && b.session.dropped() != 3 &&
                                                    !g_MatrixMap->IsSpectating() && host_there);
    if (options.role == Role::Client && !may_come_back) forget_rejoin_ticket();
    if ((given.role == Role::Host || given.host_back) && b.decided) forget_host_ticket();
    if (b.trace.is_open()) {
        b.trace << std::format("end t={} desync={}\n", g_MatrixMap->GetTime(), b.session.first_desync());
        b.trace.close();
    }
    Commands::reset();
    // A person who started from the menu goes back there (tests and command-line battles just end):
    // to the lobby after staying to the battle's end, else to the menu. A host who closed the final
    // statistics first has gone to its lobby already; one who went before the end has not.
    // (A battle come back to is one from the menu too; tests end theirs with --net-exit.)
    g_return_to_menu = (g_prepared || ((options.rejoin || given.host_back) && options.exit_ms < 0)) && (!options.lobby || options.lobby_return) &&
                       !FLAG(g_Flags, GFLAG_APPCLOSE);
    g_restart_arguments.clear();
    if (b.rejoin_restart) {
        g_return_to_menu = true;
        g_restart_arguments = rejoin_arguments(options.address, options.port, options.lobby_name);
        if (b.options.rejoin_replay) g_restart_arguments += L" --net-rejoin-replay";
        // A test's trace, bot and end go on in the battle come back to (a resync's replay is compared there).
        if (!options.trace.empty()) g_restart_arguments += L" --net-trace \"" + options.trace + L".back\"";
        if (!options.bot.empty()) g_restart_arguments += L" --net-bot \"" + options.bot + L"\"";
        if (options.exit_ms >= 0) g_restart_arguments += std::format(L" --net-exit {}", options.exit_ms);
        if (options.test_desync_again && options.test_desync_ms >= 0)
            g_restart_arguments += std::format(L" --net-test-desync {} --net-test-desync-again", options.test_desync_ms);
        note(b, "starting again to come back");
        return result;
    }
    if (g_return_to_menu && b.decided && g_ExitState != 1 && !b.host_left_early) {
        const std::string endpoint = std::format("{}:{}", options.address, options.port);
        g_restart_arguments = options.role == Role::Host
                                  ? L" --lobby-host " + utils::to_wstring(endpoint) + L" --lobby-map \"" +
                                        std::filesystem::path(start.map).stem().wstring() + L"\""
                                  : L" --lobby-join " + utils::to_wstring(endpoint);
        if (!options.lobby_name.empty()) g_restart_arguments += L" --lobby-name " + options.lobby_name;
        g_restart_arguments += L" --lobby-return";
    }
    note(b, g_restart_arguments.empty() ? "back to the menu" : "back to the lobby");
    return result;
}

}  // namespace NetBattle
