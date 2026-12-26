// MatrixGame - licensed under GPLv2 or any later version.
#pragma once

#include "DisplaySettings.hpp"
#include "GameLanguage.hpp"
#include "UiTheme.hpp"
#include "BattleChoice.hpp"
#include "random.hpp"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace Base { class CBlockPar; }

// Player-editable options stored in CFG/standalone.txt. Display and random-generator keys keep
// the contracts of Display::resolve and RandomConfiguration::resolve; other keys fall back
// individually to their defaults.
namespace StandaloneSettings {

inline constexpr std::array fps_limits{0, 30, 60, 75, 90, 100, 120, 144, 165, 180, 200, 240, 280, 300, 360, 480, 540};

enum class Skybox { Off, Low, High };
using Theme = UiTheme::Choice;  // Theme=System|Light|Dark: this project's windows
using LanguageChoice = GameLanguage::Choice;  // Language=System|Russian|English: the texts (from the next start)
// Attribution of ablaze and shorted pulses; Original restores the original game's behaviour.
enum class DamageAttribution { Corrected, Original };
// Cached AI group counts after regrouping; Original restores the original game's behaviour.
enum class GroupCountMode { Corrected, Original };
// Place containment test used by AI bomb escape; Original restores the original game's behaviour.
enum class PlaceContainmentMode { Corrected, Original };
// Tracing of segments without X travel; Original restores the original game's behaviour.
enum class ZeroXTraceMode { Corrected, Original };

struct Values {
    Display::Settings display;
    random::Mode random = random::Mode::ParkMiller;
    int sound_volume = 100;  // Percent of the clip volume, 0-100.
    int music_volume = 100;  // Percent of the battle music volume, 0-100.
    int camera_speed = 100;  // Percent of the configured camera scroll speed.
    bool stencil_shadows = true;
    bool projected_shadows = true;
    Skybox skybox = Skybox::High;
    bool robot_shadows = true;
    bool show_pilot_names = true;
    bool render_stats = false;
    bool static_batch = true;
    bool scene_threads = true;
    bool terrain_fixes = true;
    bool smooth_normals = true;
    bool smooth_lighting = true;
    bool simple_water = false;
    bool instancing = true;
    bool occlusion = true;
    bool vsync = false;
    int max_fps = 0;  // 0 disables frame pacing.
    bool show_fps = false;  // ShowFps=: the frame rate under the battle's Menu button
    DamageAttribution delayed_damage = DamageAttribution::Corrected;
    std::wstring map;  // Remembered battle map, Matrix\Map\<name>.cmap; empty selects Config/Map.
    BattleChoice::Bonus battle_bonus = BattleChoice::Bonus::None;
    GroupCountMode group_counts = GroupCountMode::Corrected;
    PlaceContainmentMode place_containment = PlaceContainmentMode::Corrected;
    ZeroXTraceMode zero_x_trace = ZeroXTraceMode::Corrected;
    // The battle mods (Mods ids) of this person's own battles and lobbies, last chosen as a host; nullopt: never
    // chosen, the mods' own defaults (Mods=Default; Mods=None: none).
    std::optional<std::vector<std::string>> mods;
    // This person's own mods (PersonalMods=, the same forms): what they see and how they control, in every battle.
    std::optional<std::vector<std::string>> personal_mods;
    int far_view_scale = 100;
    int shadow_distance = 0, effect_distance = 0;
    bool trim_hidden = true;
    int model_detail = 1; // 0 original, 1 high, 2 medium, 3 low
    float view_scale() const { return float(far_view_scale) / 100.f; }
    int saved_designs = 20;    // SavedDesigns=: how many robot designs built are kept between battles (1-50)
    Theme theme = Theme::System;
    LanguageChoice language = LanguageChoice::System;
    bool operator==(const Values &) const = default;
};

constexpr int min_camera_speed = 25;
constexpr int max_camera_speed = 300;

struct Selection {
    Values values;
    std::vector<std::string> invalid;  // Keys that fell back to defaults.
};

Selection resolve(const Base::CBlockPar &options);
Selection load(const wchar_t *path = L"CFG\\standalone.txt");

// Rewrites the supported keys of a settings text. Comments, unknown keys, blocks and line order
// are preserved; repeated definitions of a supported key are removed and missing keys appended.
std::wstring update_text(const std::wstring &text, const Values &values);

// Replaces the file atomically. On failure the previous file is left unchanged.
bool save(const Values &values, std::string &error, const wchar_t *path = L"CFG\\standalone.txt");

const char *name(Skybox skybox);
const char *name(Theme theme);
const char *name(LanguageChoice language);
const char *name(DamageAttribution attribution);
const char *name(GroupCountMode mode);
const char *name(PlaceContainmentMode mode);
const char *name(ZeroXTraceMode mode);

}  // namespace StandaloneSettings
