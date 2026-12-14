#include "../src/resolver/pe_resolver.h"
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <vector>

static void ConsoleLog(const char* fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vprintf(fmt, a);
    putchar('\n');
    va_end(a);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        printf("Usage: test_cpp_resolver <path-to-dirttown.exe>\n");
        return 2;
    }
    std::ifstream f(argv[1], std::ios::binary);
    if (!f) {
        printf("Failed to open: %s\n", argv[1]);
        return 2;
    }
    std::vector<uint8_t> buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    auto g = resolver::Resolve(buf.data(), buf.size(), true, "25c710534b58", buf.size(), {}, {}, ConsoleLog);

    int fails = 0;
    auto chk = [&](const char* name, uint32_t got, uint32_t exp) {
        bool ok = (got == exp);
        if (!ok) fails++;
        printf("  [%s] %-14s got=0x%07X exp=0x%07X\n", ok ? "OK" : "FAIL", name, got, exp);
    };
    chk("springs", g.light.springs, 0xCDD0B0);
    chk("spring0", g.light.springCalls[0], 0xF51919);
    chk("spring1", g.light.springCalls[1], 0xF53BE0);
    chk("drawItem", g.light.drawItem, 0x38B090);
    chk("hudSite", g.light.hudSite, 0x918397);
    chk("hudFn", g.light.hudFn, 0x8F2F20);
    chk("lateSite", g.light.lateSite, 0x9121F6);
    chk("lateFn", g.light.lateFn, 0xCE8D00);
    chk("siteReg", (uint32_t)g.light.siteReg, 2);
    chk("mouseSite", g.light.mouseSite, 0x90EAE0);
    chk("cabCall", g.light.cabCall, 0x8E767A);
    chk("cabDraw", g.light.cabDraw, 0x1233130);
    chk("camCall", g.light.camCall, 0x911B58);
    chk("camFn", g.light.camFn, 0x8F2980);
    chk("cabChk1", g.light.cabChk1, 0x1232F8B);
    chk("cabChk2", g.light.cabChk2, 0x123301D);
    chk("footCall", g.light.footCall, 0x12964F5);
    chk("footLea", g.light.footLea, 0x129641D);
    chk("addText", g.light.addText, 0x183F930);
    chk("gimgui", g.imgui.gimgui, 0x21B18E8);
    chk("alloc_fn", g.imgui.alloc_fn, 0x1C35558);
    chk("free_fn", g.imgui.free_fn, 0x1C35550);
    chk("alloc_user", g.imgui.alloc_user, 0x21B1960);
    chk("set_next_size", g.imgui.set_next_size, 0x17CAC10);
    chk("create_ctx", g.imgui.create_ctx, 0x181CE4E);
    chk("machines", g.site.machines, 0x15110);
    chk("seat", g.site.seat, 0x154EC);
    chk("player", g.site.player, 0x155B4);
    chk("walkers", g.site.walkers, 0x15040);
    chk("posSlot", (uint32_t)g.site.posSlot, 28);
    chk("gameOrder", g.bring.gameOrder, 0xD55010);
    chk("catalog", g.bring.catalog, 0x50BD60);
    chk("catStockAt", g.bring.catStockAt, 0x50BEE1);
    chk("catStockCount", g.bring.catStockCount, 34);
    chk("centre", g.bring.centre, 0x1AC8200);
    chk("rot", g.bring.rot, 0x1AC8320);
    chk("foot", g.bring.foot, 0xCED700);
    chk("put", g.bring.put, 0xD00090);
    chk("ground", g.bring.ground, 0xCBD930);
    chk("station", g.bring.station, 0xCEF1C0);
    chk("beside", g.bring.beside, 0xCEF6E0);
    chk("ring", g.bring.ring, 0xCEEF50);
    chk("spawn", g.bring.spawn, 0x1055A80);
    chk("placeat", g.bring.placeat, 0xF473F0);
    chk("sendcheck", g.bring.sendcheck, 0x1050CA0);
    chk("sendback", g.bring.sendback, 0x1066AB0);
    chk("own", g.bring.own, 0xCF2B70);
    chk("freeFn", g.bring.freeFn, 0x1C0E7A0);
    chk("strdtor", g.bring.strdtor, 0x1BC7B70);

    printf("C++ resolver mismatches: %d\n", fails);
    return fails ? 1 : 0;
}
