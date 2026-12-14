// Multiplayer sessions: what the loader needs to keep every player's game the same (found by pattern in
// luau_bridge.cpp with the other site fields, so it works on every staging build).
//
// The game's own rule: the host's game owns the site, and each machine is simulated by one game, its driver's (the
// host's when nobody drives it). Its state streams from that game to the others. So:
//   - a machine is moved, put down or pushed only by the game that simulates it (SimulatedHere);
//   - machines are added through the game's own spawn (SpawnBeside, the shop's) or its order, which on a guest are
//     asked of the host and on the host tell every guest; the game's raw factory tells nobody;
//   - money, jobs, weather and the ground are the host's.
#pragma once
#include <cstdint>
namespace net {
bool Found();                                             // the session fields were found on this build
bool Online(std::uintptr_t site);                         // in a session, host or guest
int Player(std::uintptr_t site);                          // this game's player number (0 the host, 0 in single player)
bool IsHost(std::uintptr_t site);                         // single player, or the host in a session
int Simulator(std::uintptr_t site, std::uint64_t i);      // the player whose game simulates machine i (-1 unknown)
bool SimulatedHere(std::uintptr_t site, std::uint64_t i); // machine i is simulated by this game (always, alone)
int SimulatorOfMachine(std::uintptr_t site, std::uintptr_t machine);   // the same by pointer (-2 not on the site)
std::uint32_t SpawnBesideRva();                           // the game's spawn beside the player on foot (0: not found)
}
