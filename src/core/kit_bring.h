// The F10 spawner's deliveries through the game's own order, send-back and owned list (see kit_bring.cpp).
#pragma once
#include <cstddef>
#include <cstdint>

namespace resolver { struct ResolvedGame; }

// the flags an order goes with (seated or on foot), as the kit's F6 menu sent it
extern "C" std::uint32_t KitBeforeOrder(std::uintptr_t site, const char* row, std::uint32_t flags);  // -> flags to order with

namespace kit::bring {
using LogFn = void (*)(const char*, ...);
// a game build with its own mods (kit.cpp PatchLight; id = its build id): the same, from that build's table, plus the
// station's order and catalog for the spawner. false = not this build or its routines are not what was expected
bool InitPosition(std::uint8_t* ib, const char* id);
bool InitLight(std::uint8_t* ib, const char* id, LogFn log);
bool InitResolvedPosition(std::uint8_t* ib, const resolver::ResolvedGame& g);
bool InitResolvedLight(std::uint8_t* ib, const resolver::ResolvedGame& g, LogFn log);
// the station's order of a catalog row (flags: 1 bring to me, 0x10001 at the station), as the kit's F6 menu sends it
bool Order(std::uintptr_t site, const char* row, std::uint32_t flags);
// the station's catalog: rows of 0x20 bytes (name, display name, lower-case name, type: 0x100 machine, 0x101
// attachment, 0x102 trailer); the first *stock are the game's own, the rest its mods' items. Returns the count
std::uint32_t Catalog(const std::uint8_t** rows, std::uint32_t* stock);
// once per game tick (after the springs): finishes a delivery made while seated
void Tick(std::uintptr_t site);
// where you are: the driven machine's position (driven = that machine) or the figure's on foot (driven = 0)
bool Where(std::uintptr_t site, double& x, double& z, std::uintptr_t& driven);
bool FigureCentre(std::uintptr_t figure, double xyz[3]);   // a person on foot: the game's own routine for its centre
// how many machines the site has (UINT64_MAX when this cannot tell): the spawner counts before and after an order
std::uint64_t Machines(std::uintptr_t site);
// the names of the site's machines, "\n" after each (the spawner's self-test); false when this cannot tell
bool Names(std::uintptr_t site, char* out, std::size_t n);
// true when you are on foot (the spawner's self-test says so in its report)
bool OnFoot(std::uintptr_t site);
// an order brought nothing: why, in a few words for the spawner. kind 0 a machine, 1 an attachment: the game keeps one
// of each of yours, so one already out on the site is brought to you (not one you sit in or one on a machine);
// 2 a trailer or loose box. cls = the row's kind for the room check (the site's 16 buckets and beds; "" none)
void Nothing(std::uintptr_t site, const char* row, const char* cls, int kind, char* out, std::size_t n);
// "At the station" for a row of yours already out on the site (kind as for Nothing): 1 = put down at the forward
// station; 0 = none of yours out there (or no room); -1 = it stays, out says why
int Restation(std::uintptr_t site, const char* row, const char* cls, int kind, char* out, std::size_t n);
// "Bring to me" when yours of the row is already beside you (or you sit in it): another one of it, as many as you like
// (spawned as <row>_<N>, put down next to you, made yours). 1 spawned (made = its name), 0 not this case, -1 out says why
int Another(std::uintptr_t site, const char* row, const char* cls, char* made, std::size_t mn, char* out, std::size_t n);
// "Bring to me" while you sit in a machine (the game refuses its order then): yours out on the site put down beside
// your machine, else a new one spawned there and made yours. 1 done (out says what), 0 on foot, -1 out says why
int Seated(std::uintptr_t site, const char* row, const char* cls, int kind, char* made, std::size_t mn, char* out, std::size_t n);
// the game's own send-back (as the forward station board's) of your machine of this row: true when sent (or asked of
// the host); out says what happened in a few words
bool SendBack(std::uintptr_t site, const char* row, char* out, std::size_t n);
// make the row yours (the site's owned list: the forward station's board lists it under YOURS); true when it is
bool Own(std::uintptr_t site, const char* row);
bool Owned(std::uintptr_t site, const char* row);
bool Disown(std::uintptr_t site, const char* row);   // the row no longer yours (nothing leaves the site)
// machines [from, to) on the site counted as yours by the game (its send-back, the board): owner = you
void Claim(std::uintptr_t site, std::uint64_t from, std::uint64_t to);
bool ClaimRow(std::uintptr_t site, const char* row); // one of this row on the site (delivered_row first): false = none
// yours of this row on the site sent back, then the row no longer yours (off the board); out says what happened
bool Remove(std::uintptr_t site, const char* row, char* out, std::size_t n);
int MoveTo(std::uintptr_t site, const char* name, float x, float z, float yawDeg);   // world.move (luau)
}
