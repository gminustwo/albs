// The randomizer (launcher.cpp), as the menu's host asks for it (overlay_host.cpp): rickfay's A Link Between Worlds
// Randomizer fetched, run on the player's dump, and its seeds kept as game mods.
#pragma once

#include <string>
#include "albw/randomizer.h"

unsigned albw_randomizer_changes(void);                               ///< Raised as the snapshot changes
bool albw_randomizer_snapshot(ALBW::Randomizer::Snapshot& out);        ///< True: the seeds or the one played changed since the last call
void albw_randomizer_options(const std::string& values);              ///< Kept in settings.ini [randomizer]
void albw_randomizer_make(const std::string& seed);
void albw_randomizer_cancel(void);
void albw_randomizer_use(const std::string& folder);
void albw_randomizer_page(void);
void albw_archipelago_add(void);                                       ///< Archipelago: the zip its add-on made, chosen and added as a seed
void albw_archipelago_page(void);
