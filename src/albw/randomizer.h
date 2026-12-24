// The randomizer: rickfay's A Link Between Worlds Randomizer (github.com/rickfay/z17-randomizer, GPL-2.0), a program of its
// own that makes a game mod from the player's USA dump. The launcher downloads its release, runs it with the options of
// the MODS tab and puts the seed it makes in mods/game/ (native/runtime/albw/launcher.cpp). Here: its options, as its
// presets name them, and what the menu shows (overlay.cpp).
#pragma once

#include <string>
#include <vector>

namespace ALBW::Randomizer {

enum class Kind { Toggle, Choice, Number };
struct Option {
    const char* group;   ///< A heading over this row, or null
    Kind kind;
    const char* key;     ///< The setting's name in the randomizer's presets
    const char* label;
    int standard;        ///< Toggle: 0 or 1; Choice: an index; Number: the number
    int low, high;       ///< Number: its range
    const char* names;   ///< Choice: what the menu shows, '|' between them
    const char* values;  ///< Choice: what the preset says, '|' between them
    const char* note;
};

inline constexpr Option Options[] = {
    {"What gets shuffled", Kind::Choice, "logic_mode", "Logic", 0, 0, 0, "Normal|Hard|Glitched|Advanced glitched|Hell|None",
     "Normal|Hard|Glitched|AdvGlitched|Hell|NoLogic",
     "What a seed may ask of you. Normal needs no tricks or glitches. None places items anywhere: most such seeds can't be finished."},
    {nullptr, Kind::Toggle, "dungeon_prize_shuffle", "Dungeon prizes", 1, 0, 0, nullptr, nullptr,
     "The sages' portraits and the pendants, shuffled among the dungeons."},
    {nullptr, Kind::Choice, "nice_items", "Nice items", 1, 0, 0, "As in the game|Shuffled|Left out", "Vanilla|Shuffled|Off",
     "The better version of each of Ravio's items. As in the game: from Mother Maiamai."},
    {nullptr, Kind::Toggle, "super_items", "Super Lamp and Net", 1, 0, 0, nullptr, nullptr, nullptr},
    {nullptr, Kind::Toggle, "maiamai_madness", "Maiamai too", 0, 0, 0, nullptr, nullptr, "Shuffles the 100 Maiamai with the items: 100 more places to look."},
    {nullptr, Kind::Number, "maiamai_limit", "Most Maiamai needed", 50, 0, 100, nullptr, nullptr, "How many Maiamai a seed may ask you to find."},
    {nullptr, Kind::Toggle, "minigames_excluded", "No items in minigames", 1, 0, 0, nullptr, nullptr, "Nothing you need is a minigame's prize."},
    {nullptr, Kind::Toggle, "bow_of_light_in_castle", "Bow of Light in the castle", 0, 0, 0, nullptr, nullptr, "Always somewhere in Lorule Castle."},

    {"The worlds", Kind::Choice, "cracks", "Cracks", 0, 0, 0, "Closed|Open", "Closed|Open",
     "Closed: all but Hyrule Castle's wait for a new item, Quake. Open: all from the start, without Quake."},
    {nullptr, Kind::Choice, "cracksanity", "Shuffle the cracks", 0, 0, 0,
     "Off|Between the worlds|Anywhere|Between the worlds, mirrored|Anywhere, mirrored",
     "Off|CrossWorldPairs|AnyWorldPairs|MirroredCrossWorldPairs|MirroredAnyWorldPairs", "Each crack leads somewhere else."},
    {nullptr, Kind::Choice, "weather_vanes", "Weather vanes", 3, 0, 0, "The usual ones|Shuffled|Handy ones|All of Hyrule|All of Lorule|All",
     "Standard|Shuffled|Convenient|Hyrule|Lorule|All", "Which vanes Irene's broom can take you to from the start."},
    {nullptr, Kind::Choice, "keysy", "Dungeon keys", 0, 0, 0, "As in the game|No small keys|No big keys|No keys", "Off|SmallKeysy|BigKeysy|AllKeysy",
     "Removes the locked doors, and with them the keys."},
    {nullptr, Kind::Toggle, "skip_big_bomb_flower", "Skip the Big Bomb Flower", 1, 0, 0, nullptr, nullptr, "The big rocks in Lorule Field are gone."},

    {"To finish the game", Kind::Number, "lc_requirement", "Portraits for Lorule Castle", 7, 0, 7, nullptr, nullptr, nullptr},
    {nullptr, Kind::Choice, "ped_requirement", "Pendants for the Master Sword", 1, 0, 0, "Two, as in the game|All three", "Vanilla|Standard", nullptr},
    {nullptr, Kind::Choice, "trials_door", "Lorule Castle's trials", 0, 0, 0,
     "None, from inside|None, from both sides|One|Two|Three|All four",
     "OpenFromInsideOnly|OpenFromBothSides|OneTrialRequired|TwoTrialsRequired|ThreeTrialsRequired|AllTrialsRequired", nullptr},
    {nullptr, Kind::Number, "treacherous_tower_floors", "Treacherous Tower's floors", 5, 2, 66, nullptr, nullptr, nullptr},

    {"At the start", Kind::Toggle, "assured_weapon", "A weapon in Ravio's shop", 1, 0, 0, nullptr, nullptr, nullptr},
    {nullptr, Kind::Toggle, "sword_in_shop", "A sword in Ravio's shop", 0, 0, 0, nullptr, nullptr, nullptr},
    {nullptr, Kind::Toggle, "boots_in_shop", "Pegasus Boots in the shop", 0, 0, 0, nullptr, nullptr, nullptr},
    {nullptr, Kind::Toggle, "bell_in_shop", "Irene's bell in the shop", 0, 0, 0, nullptr, nullptr, nullptr},
    {nullptr, Kind::Toggle, "start_with_merge", "Merge from the start", 0, 0, 0, nullptr, nullptr, "Walk into walls without Ravio's Bracelet."},
    {nullptr, Kind::Toggle, "start_with_pouch", "The pouch from the start", 0, 0, 0, nullptr, nullptr, "Items on X too."},

    {"Harder or easier", Kind::Toggle, "swordless_mode", "No swords", 0, 0, 0, nullptr, nullptr, "Takes every sword out of the game."},
    {nullptr, Kind::Toggle, "lamp_and_net_as_weapons", "Lamp and Net are weapons", 0, 0, 0, nullptr, nullptr, "A seed may expect you to fight with them."},
    {nullptr, Kind::Toggle, "dark_rooms_lampless", "Dark rooms without the Lamp", 0, 0, 0, nullptr, nullptr, "A seed may expect you to cross them in the dark."},
    {nullptr, Kind::Toggle, "no_progression_enemies", "No helpful enemies", 0, 0, 0, nullptr, nullptr,
     "Takes out the enemies you could use instead of an item, like Bawbs for bombs."},
    {nullptr, Kind::Toggle, "purple_potion_bottles", "Bottles with Purple Potion", 1, 0, 0, nullptr, nullptr, nullptr},
    {nullptr, Kind::Toggle, "chest_size_matches_contents", "Big chests hold big items", 1, 0, 0, nullptr, nullptr, nullptr},
    {nullptr, Kind::Toggle, "night_mode", "Night", 0, 0, 0, nullptr, nullptr, "The overworld looks like nighttime."},
};
inline constexpr int OptionCount = static_cast<int>(sizeof Options / sizeof Options[0]);

inline int IndexOf(const char* key) {
    for (int i = 0; i < OptionCount; ++i)
        if (std::string(Options[i].key) == key) return i;
    return -1;
}
inline std::vector<int> Standard() {
    std::vector<int> v;
    for (const Option& o : Options) v.push_back(o.standard);
    return v;
}
/// The nth of a '|' separated list
inline std::string Nth(const char* list, int n) {
    const std::string s = list ? list : "";
    std::size_t at = 0;
    while (n-- > 0 && at != std::string::npos) at = s.find('|', at) == std::string::npos ? std::string::npos : s.find('|', at) + 1;
    return at == std::string::npos ? std::string() : s.substr(at, s.find('|', at) == std::string::npos ? std::string::npos : s.find('|', at) - at);
}
inline int CountOf(const char* list) {
    int n = list && *list ? 1 : 0;
    for (const char* p = list; p && *p; ++p) n += *p == '|';
    return n;
}
/// What the randomizer refuses together (its validate_settings), after `changed` was set: the others give way
inline void Agree(std::vector<int>& v, int changed) {
    const int weapon = IndexOf("assured_weapon"), sword = IndexOf("sword_in_shop"), boots = IndexOf("boots_in_shop"), none = IndexOf("swordless_mode");
    if (changed < 0 || !v[static_cast<std::size_t>(changed)]) return;
    const auto off = [&](int i) { v[static_cast<std::size_t>(i)] = 0; };
    if (changed == weapon) { off(sword); off(boots); }
    if (changed == sword) { off(weapon); off(none); }
    if (changed == boots) off(weapon);
    if (changed == none) off(sword);
}

struct Seed {
    std::string folder;   ///< In the game mods folder
    std::string title;    ///< "12345: (R) (Bow) (L) (Fire) (Bomb)"
};
/// What the MODS tab shows of it
struct Snapshot {
    int option = 0;       ///< 0 not offered (Android), 1 the launcher's, 2 in the game: only the seed played, 3 not with this release
    std::vector<int> values = Standard();
    int state = 0;        ///< 0 none, 1 a seed being made, 2 made, 3 failed
    float progress = -1.f;
    std::string note;     ///< Its step, the seed made, or what went wrong
    bool added = false;   ///< The state and the note are of an Archipelago game being added, not of a seed being made
    std::vector<Seed> seeds;
    std::string active;   ///< The seed played: its folder, or empty (the normal game)
    int archipelago = 0;  ///< In an Archipelago game: 1 its client isn't connected, 2 it is
};

} // namespace ALBW::Randomizer
