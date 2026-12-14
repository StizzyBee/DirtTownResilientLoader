#pragma once
#include "kit.h"
#include "kit_bring.h"
#include <cstdint>
#include <cstring>
#include <vector>

namespace kit::spawner {
struct Row { const void* row; const char* name; const char* display; uint64_t type; std::string mod, cls; };

class StationCatalog {
    std::vector<uint8_t> snapshot;
    const uint8_t* previous = nullptr;
    uintptr_t previousSite = 0;
public:
    std::vector<Row> items;

    // Reload, Workshop and joining a host can replace the catalog without
    // changing its length. Re-read on open, and compare row pointers while open.
    void Refresh(std::uintptr_t site, LogFn Log, bool refresh = false) {
        const uint8_t* rows = nullptr; uint32_t stock = 0;
        const uint32_t n = site ? kit::bring::Catalog(&rows, &stock) : 0;
        if (!rows || !n || n > 4096) {
            items.clear();
            snapshot.clear();
            previous = nullptr;
            return;
        }
        size_t bytes = size_t(n) * 0x20;
        const bool same = previous == rows && site == previousSite && snapshot.size() == bytes &&
                          !memcmp(snapshot.data(), rows, bytes);
        if (same && !refresh) return;
        previous = rows;
        previousSite = site;
        snapshot.assign(rows, rows + bytes);
        items.clear();
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t* r = rows + i * 0x20;
            Row x{ r, *(const char* const*)r, *(const char* const*)(r + 8), *(const uint64_t*)(r + 0x18) & 0xFFFF, i < stock ? "" : "mod", "" };
            if (!x.name || !x.display || !*x.name) continue;
            if (x.type != 0x100 && x.type != 0x101 && x.type != 0x102 && x.type != 0x1) continue;
            if (i < stock && x.type == 0x100) {
                if (const auto* replacement = kit::FindSpawnerReplacement(x.name)) {
                    x.display = replacement->display.c_str();
                    x.mod = replacement->mod;
                    Log("spawner: From mods: %s (%s)", x.display, x.name);
                }
            }
            x.cls = x.name;                                  // a row's name is its kind (a mod's item: its id)
            items.push_back(x);
        }
        Log("spawner: the station's catalog: %u rows (%u from mods), %zu on the sheet", n, n > stock ? n - stock : 0, items.size());
    }
};
}  // namespace kit::spawner
