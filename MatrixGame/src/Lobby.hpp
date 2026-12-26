// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "BattleChoice.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The lobby of a battle shared over the network: what its people see and the lines they exchange.
// The host decides the map and the AI economy and sends the whole state on every change; each
// person chooses only their own side, bonus and whether they are ready.
//
// Client to host: hello pbo <version> bonus=<name> data=<fp> build=<fp> name=<nick> [rejoin=<key>] [personal=<id:fp;...>] |
//   bonus <name> | ready 0|1 |
//   side <n> | pong <n> | mapget <hash> | bye
// (rejoin: a person back to the battle under way that lost its connection, with the key its start line gave it.)
// Host to client: lobby you=<index> ... (to_line) | refused version|build|data|full|name|kicked|started |
//   refused rejoin unknown|over|beaten|left | kicked | ping <n> | loading | rules ... | start ... | bye
// (ping: the client answers pong with the same number at once; the host measures the round trip.)
// (mapget: a client without the lobby's map file asks for it; the host answers mapfile <hash> <size>, mapdata
//  <base64> lines of MapShare::chunk_size bytes and mapend <hash>, or mapno <hash> when it cannot send that file,
//  which also stops a sending the map's change made old.)
// (data and build: GameData fingerprints of the game files and of the program; both must match.)
// (The lobby line's mods: the battle mods the host chose with the fingerprints of its folders; a person with a mod
//  missing or different cannot be ready. mappack: the map mod the host's map comes from (MapPacks), the same.)
// (personal: the person's own mods on, with their fingerprints; everyone sees them in the lobby, and the host may let
//  only built-in ones play: the battle leaves out the others (State::verified_only, Mods::verified).)
// (rules and start are NetBattle's, sent once the host has loaded the map.)
namespace Lobby {

constexpr int protocol_version = 15;
constexpr int max_people = 16;
constexpr int default_port = 27960;

// A mod: its id and the fingerprint of the folder (Mods::Mod): a battle mod the host chose, a person's own mod.
struct ModRef {
    std::string id, hash;
    bool operator==(const ModRef &) const = default;
};

struct Person {
    BattleChoice::Bonus bonus = BattleChoice::Bonus::None;
    bool ready = false;  // the host is ready whenever it starts
    int side = 0;        // the side this person chose; 0: any. Several may choose one side: the start draws.
    std::wstring name;   // PlayerName; empty: none given
    int ping = -1;       // ms, the host's measure of the round trip to this person; -1 unknown (and the host's own)
    std::vector<ModRef> personal{};  // this person's own mods on (hello)
    bool operator==(const Person &) const = default;
};


struct State {
    std::wstring map;            // Matrix\Map\<file>; empty: none chosen
    int ai_resources = 0;        // BattleRules::Rules::ai_resources
    std::vector<Person> people;  // [0] the host, then the clients in joining order
    std::string map_hash;        // the host's map file (GameData::hash_bytes), to tell a different file
    bool manual_control = true;  // BattleRules::Rules::manual_control and manual_bonus
    bool manual_bonus = true;
    int delay = 0;               // ms between a command and its execution, whole turns; 0: auto (delay_turns)
    bool dropped_ai = true;      // BattleRules::Rules::dropped_ai
    bool auto_resync = true;     // BattleRules::Rules::auto_resync
    bool delay_follows = true;   // BattleRules::Rules::delay_follows
    int auto_delay = 0;          // ms: auto's delay, measured after the people last changed (auto_delay_for); 0: measuring
    std::vector<ModRef> mods{};  // the battle's mods (BattleRules::Rules::mods)
    std::string map_pack{};      // the map's map mod, "<id>:<fingerprint>" (MapPacks::ref); empty: the game's map
    bool verified_only = false;  // the host's: only verified personal mods play (BattleRules::Rules::verified_personal)
    int player_limit = 4;        // host's lobby limit, including the host (2..max_people)
    bool cooperative = false;    // shared-side control; only the host changes it
    bool legacy_rng = false;
    bool original_damage = false;
    bool operator==(const State &) const = default;
};

// The battle's delay in turns of turn_ms: the host's choice, or on auto the one measured (auto_delay), or
// while that goes on what the pings shown give (auto_delay_for).
int delay_turns(const State &state, int turn_ms);
// Auto's delay in ms for the slowest round trip: the turn's commands go to the host and back to everyone
// (the round trip), the host gathers them a turn at a time, and 50 ms more for the frames and jitter.
// 30 ms: 200; 85 (a relay): 300; 150: 300; 160: 400; 250: 400. Two turns at least, eight at most.
int auto_delay_for(int slowest, int turn_ms);
// The round trip auto's delay is made for, of a person's sample (auto_samples of them, 500 ms apart): the middle
// one (of an even count the longer), as frames held up on either side make some long (a window still loading after
// joining: 125 ms on one computer whose usual round trip is a frame or two, 16-33 ms). A command late for its turn
// stalls the battle a moment, it does not desynchronize it. {15, 16, 250, 14, 15, 215, 17, 15}: 16; none: 0.
int typical_round_trip(std::vector<int> sample);
// The delay choices the host cycles through: auto, then 100 to 500 ms.
constexpr int delay_choices[] = {0, 200, 300, 400, 500};  // 0: auto; one turn (100) cannot step (Lockstep::usable)
int next_delay(int delay, int step);

// "lobby you=1 ai=0 manual=1 manual_bonus=1 delay=0 dropped=ai people=None:1:0:Host,AirSupport:0:3:- pings=-,85 maphash=<hex>
//  mods=pbo:<hex>,... mappack=<id>:<hex> verified=0 personal=interface:<hex>;farview:<hex>|- map=Matrix\Map\x.cmap"
// (personal: each person's own mods in people's order, | between people, - none; bonus:ready:chosen side:name, "-" for no name; the manual keys 0 or 1,
// missing: 1; delay, dropped (ai or idle), auto (auto_delay), pings, mods and mappack ("-": none) may be missing: auto, ai,
// measuring, unknown, none);
// you: the receiver's index.
std::string to_line(const State &state, int you);
struct Received {
    State state;
    int you = 0;
};
std::optional<Received> from_line(std::string_view line);

std::string hello_line(BattleChoice::Bonus bonus, const std::string &data, const std::string &build,
                       const std::wstring &name = {}, const std::string &rejoin = {},
                       const std::vector<ModRef> &personal = {}, const std::string &password = {},
                       bool replay_only = false);
// What a hello carries of a lobby's password (not the text itself); empty for none.
std::string password_hash(const std::wstring &password);
struct Hello {
    int version = 0;
    BattleChoice::Bonus bonus = BattleChoice::Bonus::None;
    std::string data, build;
    std::wstring name;  // empty or not PlayerName::valid: none
    std::string rejoin;  // the key of a person back to the battle; empty: joins the lobby
    std::vector<ModRef> personal;
    std::string password;  // password_hash; empty: none given
    bool replay_only = false;
};

// A person's own mods that this build does not vouch for (Mods::verified).
std::vector<ModRef> unverified(const Person &person);
// nullopt when the line is not a hello.
std::optional<Hello> parse_hello(std::string_view line);

// A map's path as another PC sent it (UTF-8): nullopt when it is not text a file name and the screen can hold (control
// characters, or what the interface's text templates and Windows' file names keep for themselves).
std::optional<std::wstring> map_name(std::string_view text);

// Another PC's line for the log: its first 200 bytes, without control characters.
std::string brief(std::string_view text);

// Someone in the lobby already plays under this name (PlayerName::same).
bool name_taken(const State &state, const std::wstring &name);

// Every client is ready (the host's own flag does not count).
bool clients_ready(const State &state);

}  // namespace Lobby
