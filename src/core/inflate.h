// Raw DEFLATE (RFC 1951), after zlib's puff.c: data.pack entries (kit.cpp) and zip mods (mod_dirs.cpp).
#pragma once
#include <cstdint>
#include <cstring>
#include <string>

namespace dtz {
struct Inflate {
    const uint8_t* in; size_t n, pos = 0; uint64_t buf = 0; int cnt = 0; bool bad = false; std::string out;
    struct Huff { short count[16]; short sym[320]; };
    int Bits(int need) {
        while (cnt < need) { if (pos >= n) { bad = true; return 0; } buf |= uint64_t(in[pos++]) << cnt; cnt += 8; }
        int v = int(buf & ((1ull << need) - 1)); buf >>= need; cnt -= need; return v;
    }
    static int Build(Huff& h, const short* len, int nsym) {
        memset(h.count, 0, sizeof h.count);
        for (int s = 0; s < nsym; s++) h.count[len[s]]++;
        if (h.count[0] == nsym) return 0;
        int left = 1;
        for (int l = 1; l < 16; l++) { left <<= 1; left -= h.count[l]; if (left < 0) return left; }
        short offs[16]; offs[1] = 0;
        for (int l = 1; l < 15; l++) offs[l + 1] = offs[l] + h.count[l];
        for (int s = 0; s < nsym; s++) if (len[s]) h.sym[offs[len[s]]++] = (short)s;
        return left;
    }
    int Decode(const Huff& h) {
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; l++) {
            code |= Bits(1);
            int c = h.count[l];
            if (code - c < first) return h.sym[index + (code - first)];
            index += c; first += c; first <<= 1; code <<= 1;
            if (bad) return -1;
        }
        return -1;
    }
    bool Codes(const Huff& lc, const Huff& dc) {
        static const short lb[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
        static const short le[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
        static const short db[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
        static const short de[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
        for (;;) {
            int s = Decode(lc);
            if (s < 0 || bad) return false;
            if (s < 256) { out += char(s); continue; }
            if (s == 256) return true;
            s -= 257;
            if (s >= 29) return false;
            int len = lb[s] + Bits(le[s]);
            int d = Decode(dc);
            if (d < 0 || d >= 30) return false;
            size_t dist = size_t(db[d] + Bits(de[d]));
            if (bad || dist > out.size()) return false;
            size_t from = out.size() - dist;
            for (int i = 0; i < len; i++) out += out[from + i];
        }
    }
    bool Run() {
        for (;;) {
            int last = Bits(1), type = Bits(2);
            if (bad) return false;
            if (type == 0) {
                buf = 0; cnt = 0;                         // to the byte boundary
                if (pos + 4 > n) return false;
                unsigned len = in[pos] | (in[pos + 1] << 8), nlen = in[pos + 2] | (in[pos + 3] << 8);
                pos += 4;
                if (len != (~nlen & 0xFFFF) || pos + len > n) return false;
                out.append((const char*)in + pos, len); pos += len;
            } else if (type == 1) {
                static Huff lc, dc; static bool made = false;
                if (!made) {
                    short l[288];
                    for (int s = 0; s < 144; s++) l[s] = 8; for (int s = 144; s < 256; s++) l[s] = 9;
                    for (int s = 256; s < 280; s++) l[s] = 7; for (int s = 280; s < 288; s++) l[s] = 8;
                    Build(lc, l, 288);
                    for (int s = 0; s < 30; s++) l[s] = 5;
                    Build(dc, l, 30);
                    made = true;
                }
                if (!Codes(lc, dc)) return false;
            } else if (type == 2) {
                static const short order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
                int nlen = Bits(5) + 257, ndist = Bits(5) + 1, ncode = Bits(4) + 4;
                if (bad || nlen > 286 || ndist > 30) return false;
                short l[320] = {};
                for (int i = 0; i < ncode; i++) l[order[i]] = (short)Bits(3);
                Huff lc, dc;
                if (Build(lc, l, 19) != 0) return false;
                int i = 0;
                while (i < nlen + ndist) {
                    int s = Decode(lc);
                    if (s < 0 || bad) return false;
                    if (s < 16) { l[i++] = (short)s; continue; }
                    int len = 0, rep;
                    if (s == 16) { if (!i) return false; len = l[i - 1]; rep = 3 + Bits(2); }
                    else if (s == 17) rep = 3 + Bits(3);
                    else rep = 11 + Bits(7);
                    if (i + rep > nlen + ndist) return false;
                    while (rep--) l[i++] = (short)len;
                }
                if (!l[256]) return false;
                int e = Build(lc, l, nlen);
                if (e && (e < 0 || nlen != lc.count[0] + lc.count[1])) return false;
                e = Build(dc, l + nlen, ndist);
                if (e && (e < 0 || ndist != dc.count[0] + dc.count[1])) return false;
                if (!Codes(lc, dc)) return false;
            } else return false;
            if (last) return true;
        }
    }
};
}  // namespace dtz
