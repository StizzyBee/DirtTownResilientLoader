"""
Offline patch verifier for DirtTownResilientLoader.
Run against any dirttown.exe after a Steam update to verify all dynamic hooks
resolve cleanly and optionally generate a hooks.json override entry.
"""
import argparse
import bisect
import json
import os
import pefile
import struct
import sys
import time


def analyze(exe_path: str):
    t0 = time.time()
    pe = pefile.PE(exe_path, fast_load=True)
    pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXCEPTION"]])
    with open(exe_path, "rb") as f:
        data = f.read()

    text_sec = [s for s in pe.sections if s.Name.startswith(b".text")][0]
    rdata_sec = [s for s in pe.sections if s.Name.startswith(b".rdata")][0]
    tx_va, tx_raw, tx_sz = text_sec.VirtualAddress, text_sec.PointerToRawData, text_sec.Misc_VirtualSize
    rd_va, rd_raw, rd_sz = rdata_sec.VirtualAddress, rdata_sec.PointerToRawData, rdata_sec.Misc_VirtualSize
    text = data[tx_raw:tx_raw + tx_sz]
    rdata = data[rd_raw:rd_raw + rd_sz]

    pdata = sorted((e.struct.BeginAddress, e.struct.EndAddress) for e in pe.DIRECTORY_ENTRY_EXCEPTION)
    p_starts = [p[0] for p in pdata]

    def func_of(rva):
        i = bisect.bisect_right(p_starts, rva) - 1
        if i >= 0 and pdata[i][0] <= rva < pdata[i][1]:
            return pdata[i]
        return None

    def find_string_rvas(s: bytes, exact=True):
        start = 0
        out = []
        while True:
            pos = rdata.find(s, start)
            if pos == -1:
                break
            if (pos == 0 or rdata[pos - 1] == 0) and (not exact or (pos + len(s) < len(rdata) and rdata[pos + len(s)] == 0)):
                out.append(rd_va + pos)
            start = pos + 1
        return out

    def find_lea_to(targets, fn_range=None):
        tset = set(targets)
        lo = (fn_range[0] - tx_va) if fn_range else 0
        hi = (fn_range[1] - tx_va) if fn_range else len(text)
        out = []
        pos = lo
        while True:
            pos = text.find(b"\x8d", pos, hi)
            if pos == -1:
                break
            if pos >= 1 and pos + 6 <= hi and text[pos - 1] in (0x48, 0x4C) and (text[pos + 1] & 0xC7) == 0x05:
                ins = tx_va + pos - 1
                disp = struct.unpack_from("<i", text, pos + 2)[0]
                if ins + 7 + disp in tset:
                    out.append(ins)
            pos += 1
        return out

    def find_calls_in(fn_range):
        lo, hi = fn_range[0] - tx_va, fn_range[1] - tx_va
        out = []
        pos = lo
        while True:
            pos = text.find(b"\xe8", pos, hi)
            if pos == -1:
                break
            if pos + 5 <= hi:
                site = tx_va + pos
                tgt = site + 5 + struct.unpack_from("<i", text, pos + 1)[0]
                if tx_va <= tgt < tx_va + tx_sz:
                    fn = func_of(tgt)
                    if fn and fn[0] == tgt:
                        out.append((site, tgt))
            pos += 1
        return out

    def find_callers_of(target_rva):
        out = []
        pos = 0
        while True:
            pos = text.find(b"\xe8", pos)
            if pos == -1:
                break
            if pos + 5 <= len(text):
                site = tx_va + pos
                if site + 5 + struct.unpack_from("<i", text, pos + 1)[0] == target_rva:
                    out.append(site)
            pos += 1
        return out

    def find_sig(pattern_hex, fn_range=None):
        parts = [None if pattern_hex[i:i + 2] == ".." else int(pattern_hex[i:i + 2], 16) for i in range(0, len(pattern_hex), 2)]
        ai = next(i for i, v in enumerate(parts) if v is not None)
        ab = bytes([parts[ai]])
        lo = (fn_range[0] - tx_va) if fn_range else 0
        hi = (fn_range[1] - tx_va) if fn_range else len(text)
        out = []
        pos = lo
        while True:
            pos = text.find(ab, pos, hi)
            if pos == -1:
                break
            s = pos - ai
            if s >= lo and s + len(parts) <= hi and all(v is None or text[s + k] == v for k, v in enumerate(parts)):
                out.append(tx_va + s)
            pos += 1
        return out

    def first_fn_by_str(s: bytes, exact=True, min_size=0):
        for lea in find_lea_to(find_string_rvas(s, exact)):
            fn = func_of(lea)
            if fn and fn[1] - fn[0] >= min_size:
                return fn[0]
        return 0

    out = {}
    main_loop = None
    for lea in find_lea_to(find_string_rvas(b"Bind Hold grade in Controls") or find_string_rvas(b"receiving the site, {0}%")):
        fn = func_of(lea)
        if fn and fn[1] - fn[0] > 0x4000:
            main_loop = fn
            break

    out["hudFn"] = first_fn_by_str(b"Debug dump")
    if out["hudFn"] and main_loop:
        c = [x for x in find_callers_of(out["hudFn"]) if main_loop[0] <= x < main_loop[1]]
        out["hudSite"] = c[0] if c else 0

    if main_loop:
        nomach = find_string_rvas(b"no machine has number %zu of %zu")
        for site, tgt in find_calls_in(main_loop):
            fn = func_of(tgt)
            if fn and 0x100 <= (fn[1] - fn[0]) <= 0x500 and find_lea_to(nomach, fn):
                b = text[site - tx_va - 6:site - tx_va]
                reg_map = {(0x4C, 0x89, 0xFA): 0, (0x48, 0x89, 0xFA): 1, (0x4C, 0x89, 0xE2): 2,
                           (0x48, 0x89, 0xDA): 3, (0x48, 0x89, 0xF2): 4, (0x4C, 0x89, 0xEA): 5, (0x4C, 0x89, 0xF2): 6}
                if (b[0], b[1], b[2]) in reg_map and b[3] in (0x48, 0x4C) and b[4] == 0x89:
                    out["lateFn"] = tgt
                    out["lateSite"] = site
                    out["siteReg"] = reg_map[(b[0], b[1], b[2])]
                    break
        m = find_sig("3a9c24........7417488b8c24........0fb6d3e8", main_loop)
        out["mouseSite"] = m[0] if m else 0
        cam = find_sig("e8........0fb68424........84c074190fb69424", main_loop)
        if cam:
            out["camCall"] = cam[0]
            out["camFn"] = cam[0] + 5 + struct.unpack_from("<i", text, cam[0] - tx_va + 1)[0]

    di = find_sig("4183f801744a4183f802741cc7828000000000000000c5f857c0c5fa118284000000c3")
    out["drawItem"] = di[0] if di and text[di[0] - tx_va + 0x70] == 0xC3 else 0

    for sp in find_sig("415741564154555756534883c480c5f811742440c5f8117c2450c57811442460"):
        callers = find_callers_of(sp)
        if len(callers) == 2 and func_of(callers[0]) == func_of(callers[1]):
            out["springs"] = sp
            out["springCall0"], out["springCall1"] = callers
            break

    out["cabDraw"] = first_fn_by_str(b"TO GRADE")
    if out["cabDraw"]:
        for c in find_callers_of(out["cabDraw"]):
            fn = func_of(c)
            if fn and fn[1] - fn[0] < 0x600:
                out["cabCall"] = c
                break

    sns = find_sig("488b05........488b09838858200000024889887c200000")
    if sns:
        out["set_next_size"] = sns[0]
        out["gimgui"] = sns[0] + 7 + struct.unpack_from("<i", text, sns[0] - tx_va + 3)[0]

    ini_fn = func_of(find_lea_to(find_string_rvas(b"/imgui.ini"))[0])
    cc = find_sig("488b15........4889cbb9602d0000ff15")
    if cc:
        out["create_ctx"] = cc[0]
        po = cc[0] - tx_va
        out["alloc_user"] = cc[0] + 7 + struct.unpack_from("<i", text, po + 3)[0]
        out["alloc_fn"] = (cc[0] + 15) + 6 + struct.unpack_from("<i", text, po + 17)[0]
        out["free_fn"] = out["alloc_fn"] - 8
        cfn = func_of(cc[0])[0]
        for c in find_callers_of(cfn):
            if ini_fn and ini_fn[0] <= c < ini_fn[1]:
                continue
            fn = func_of(c)
            c1 = find_sig("48894310", (c, fn[1]))
            if c1:
                out["cabChk1"] = c1[0]
                c2 = find_sig("48894308", (c1[0], fn[1]))
                if c2:
                    out["cabChk2"] = c2[0]
                break

    leas = find_lea_to(find_string_rvas(b"Dirt Town by Skyturns", exact=False))
    if leas:
        out["footLea"] = leas[0]
        mm = func_of(leas[0])
        for site, tgt in find_calls_in(mm):
            if leas[0] < site < leas[0] + 0x200 and text[tgt - tx_va:tgt - tx_va + 3] == b"\x48\x81\xec":
                out["footCall"] = site
                out["addText"] = tgt
                break

    fm = find_sig("4883ec384989ca83b9........02741031c04883c438")
    if fm:
        fo = fm[0] - tx_va
        fn = func_of(fm[0])
        out["siteSeat"] = struct.unpack_from("<I", text, fo + 0x22)[0]
        out["siteMachines"] = struct.unpack_from("<I", text, fo + 0x2D)[0]
        sp = find_sig("496392........490392........", fn)
        if sp:
            out["sitePlayer"] = struct.unpack_from("<I", text, sp[0] - tx_va + 3)[0]
            out["siteWalkers"] = struct.unpack_from("<I", text, sp[0] - tx_va + 10)[0]

    for f in find_sig("4157415641554154555756534881ec38"):
        fn = func_of(f)
        if fn and fn[1] - fn[0] >= 0x800 and find_lea_to(find_string_rvas(b"no machine has number %zu of %zu"), fn):
            vc = find_sig("c5f877ff90........", fn)
            if vc:
                out["posSlot"] = struct.unpack_from("<I", text, vc[0] - tx_va + 5)[0] // 8
            break

    out["gameOrder"] = first_fn_by_str(b"order: %s%s%s%s%s%s%s%s at tick %d")
    out["catalog"] = first_fn_by_str(b"station: lists mod item '%s' as %s")

    return out, (time.time() - t0) * 1000.0


def main():
    ap = argparse.ArgumentParser(description="Verify Dirt Town dynamic mod loader hooks against dirttown.exe")
    ap.add_argument("exe", help="Path to dirttown.exe")
    ap.add_argument("--json-out", help="Optional path to write hooks.json snippet")
    ap.add_argument("--game-id", default="unknown", help="12-char Dirt Town build id key for hooks.json")
    args = ap.parse_args()

    if not os.path.isfile(args.exe):
        print(f"File not found: {args.exe}", file=sys.stderr)
        sys.exit(2)

    res, ms = analyze(args.exe)
    print(f"Analyzed {args.exe} in {ms:.0f} ms")
    missing = [k for k, v in res.items() if not v and k != "siteReg"]
    for k, v in sorted(res.items()):
        print(f"  {k:16s}: {v if isinstance(v, int) and k in ('siteReg', 'posSlot') else hex(v)}")
    if missing:
        print(f"WARNING: missing keys: {', '.join(missing)}")
    if args.json_out:
        formatted = {args.game_id: {k: (v if k in ("siteReg", "posSlot") else hex(v)) for k, v in res.items()}}
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump(formatted, f, indent=2)
        print(f"Wrote {args.json_out}")
    sys.exit(1 if missing else 0)


if __name__ == "__main__":
    main()
