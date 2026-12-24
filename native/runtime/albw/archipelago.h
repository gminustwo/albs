// Archipelago multiworlds (archipelago.cpp): whether the game played is one, and whether its client is there.
#pragma once

namespace Archipelago {
bool On();          ///< The game played was patched for a multiworld, and the client can reach it
bool Connected();   ///< The client asked something in the last seconds
}   // namespace Archipelago
