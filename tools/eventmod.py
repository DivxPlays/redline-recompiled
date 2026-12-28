"""Build a data-only event-restriction mod for Forza Motorsport (Mega.ca2).

Mega.ca2 is a chain of 4 MiB zlib streams (each zero-padded to a 2048-byte boundary)
wrapping an AAAAC0C0 archive. Series restrictions live in `events\\<cat>\\serNNNNN.xml`
inside that archive, so placing a modified Mega.ca2 under:
    mods\\RelaxedEventRestrictions\\media\\cabs\\Mega.ca2
relaxes championship restrictions without touching recomp/*.c or runtime/*.c.

Presets (--preset, comma-separated, default: relaxed):
    none     keep restrictions unchanged (roundtrip test)
    relaxed  classup + stocksub + nostock (keeps car/family/make restrictions)
    open     clear every <Restrictions> block (no restrictions at all)
    classup  allow lower classes (D < C < B < A < S) wherever `perfclass = X` is set
    stocksub replace `maxupgrade` on `carid` cups with `perfsubclass = <stock subclass>`
    nostock  remove remaining `maxupgrade` restrictions
    nomodel  remove `carid`, `family`, `make` (uses `perfclass <> R` if empty)

Rules file (--rules FILE, applied after presets, overrides per series):
    # comment (supports perfsubclass = B2, D4..S1, GT, GTS, P1, etc.)
    spec/ser00006   perfclass = B ; perfclass = C
    club/ser00008   none
"""

import argparse
import hashlib
import os
import re
import struct
import sys
import zlib

MAGIC = 0xC0C0AAAA
CHUNK_SIZE = 4 * 1024 * 1024
ALIGN = 2048
CLASSES = ["D", "C", "B", "A", "S"]
R_SUBCLASSES = ["GT", "GTS", "P1"]

SERIES_RE = re.compile(r"^events\\([^\\]+)\\(ser\d+)\.xml$", re.IGNORECASE)
TITLE_RE = re.compile(r'<series\b[^>]*\bdisplayname="([^"]*)"')
BLOCK_RE = re.compile(r"(<Restrictions>)(.*?)(</Restrictions>)", re.DOTALL)
OR_RE = re.compile(r"<or>(.*?)</or>", re.DOTALL | re.IGNORECASE)
RESTR_RE = re.compile(
    r'<Restriction\s+Attrib="([^"]*)"\s+Func="([^"]*)"\s+Value="([^"]*)"\s*/>'
)


from ca2_archive import (unpack_ca2, pack_ca2, build_ca2_delta, make_bkg_bytes,
                         parse_archive)


def short_name(name):
    m = SERIES_RE.match(name)
    return f"{m.group(1).lower()}/{m.group(2).lower()}" if m else None


def parse_restrictions(text):
    m = BLOCK_RE.search(text)
    if not m:
        return None
    body = m.group(2)
    ors = OR_RE.findall(body)
    if ors:
        return [g for g in (RESTR_RE.findall(o) for o in ors) if g]
    items = RESTR_RE.findall(body)
    return [items] if items else []


def format_restrictions(groups):
    if not groups:
        return "\r\n\t"
    if len(groups) == 1:
        lines = [
            f'\t\t<Restriction Attrib="{a}" Func="{f}" Value="{v}" />'
            for a, f, v in groups[0]
        ]
        return "\r\n" + "\r\n".join(lines) + "\r\n\t"
    parts = []
    for grp in groups:
        lines = [
            f'\t\t<Restriction Attrib="{a}" Func="{f}" Value="{v}" />'
            for a, f, v in grp
        ]
        parts.append("\t\t<or>\r\n" + "\r\n".join(lines) + "\r\n\t\t</or>")
    return "\r\n" + "\r\n".join(parts) + "\r\n\t"


def replace_restrictions(text, groups):
    m = BLOCK_RE.search(text)
    if not m:
        sys.exit("missing <Restrictions> block in series XML")
    body = format_restrictions(groups)
    return text[: m.start(2)] + body + text[m.end(2) :]


def load_car_subclasses(data, entries):
    files = {}
    for _, _, off, stored, size, _, _, name in entries:
        nl = name.lower()
        if nl in ("forzadb\\cardb\\performancesubclass.dat", "forzadb\\cardb\\gamecars.dat"):
            raw = data[off : off + stored]
            files[nl] = zlib.decompress(raw) if stored < size else raw
    sub = files["forzadb\\cardb\\performancesubclass.dat"]
    sub_map = {
        struct.unpack_from("<I", sub, o)[0]: sub[o + 12 : sub.find(b"\0", o + 12)].decode("latin-1")
        for o in range(0, len(sub), 28)
    }
    gc = files["forzadb\\cardb\\gamecars.dat"]
    return {
        str(struct.unpack_from("<I", gc, o)[0]): sub_map[struct.unpack_from("<I", gc, o + 0x64)[0]]
        for o in range(0, len(gc), 176)
    }


def apply_presets(groups, presets, car_subclasses=None):
    expanded_presets = []
    for p in presets:
        if p == "relaxed":
            expanded_presets.extend(["classup", "stocksub", "nostock"])
        else:
            expanded_presets.append(p)
    out = [list(g) for g in groups]
    for p in expanded_presets:
        if p == "none":
            continue
        elif p == "open":
            out = []
        elif p == "classup":
            new_out = []
            seen_grp = set()
            def add_grp(g):
                sig = tuple((a.lower(), f, v) for a, f, v in g)
                if sig not in seen_grp:
                    seen_grp.add(sig)
                    new_out.append(g)
            for grp in out:
                pc = next((i for i, (a, f, v) in enumerate(grp) if a.lower() == "perfclass" and f == "=" and v in CLASSES), None)
                ps = next((i for i, (a, f, v) in enumerate(grp) if a.lower() == "perfsubclass" and f == "=" and v in R_SUBCLASSES), None)
                if pc is not None:
                    v = grp[pc][2]
                    idx = CLASSES.index(v)
                    for lv in reversed(CLASSES[: idx + 1]):
                        g2 = list(grp)
                        g2[pc] = (grp[pc][0], "=", lv)
                        add_grp(g2)
                elif ps is not None:
                    v = grp[ps][2]
                    idx = R_SUBCLASSES.index(v)
                    for lv in reversed(R_SUBCLASSES[: idx + 1]):
                        g2 = list(grp)
                        g2[ps] = (grp[ps][0], "=", lv)
                        add_grp(g2)
                    g2 = list(grp)
                    g2[ps] = ("perfclass", "<>", "R")
                    add_grp(g2)
                else:
                    add_grp(grp)
            out = new_out
        elif p == "stocksub":
            new_out = []
            for grp in out:
                has_max = any(a.lower() == "maxupgrade" for a, _, _ in grp)
                cids = [v for a, f, v in grp if a.lower() == "carid" and f == "="]
                if has_max and cids:
                    g2 = [(a, f, v) for a, f, v in grp if a.lower() != "maxupgrade"]
                    seen = {(a.lower(), f, v) for a, f, v in g2}
                    for cid in cids:
                        if car_subclasses and cid in car_subclasses:
                            sc = car_subclasses[cid]
                            if ("perfsubclass", "=", sc) not in seen:
                                g2.append(("perfsubclass", "=", sc))
                                seen.add(("perfsubclass", "=", sc))
                    if g2:
                        new_out.append(g2)
                else:
                    new_out.append(grp)
            out = new_out
        elif p == "nostock":
            out = [g2 for g2 in ([(a, f, v) for a, f, v in grp if a.lower() != "maxupgrade"] for grp in out) if g2]
        elif p == "nomodel":
            had = len(out) > 0
            out = [g2 for g2 in ([(a, f, v) for a, f, v in grp if a.lower() not in ("carid", "family", "make")] for grp in out) if g2]
            if had and not out:
                out = [[("perfclass", "<>", "R")]]
        else:
            sys.exit(f"unknown preset: {p}")
    return out


def parse_rules_file(path):
    rules = {}
    with open(path, "r", encoding="utf-8") as f:
        for lineno, raw in enumerate(f, 1):
            line = raw.split("#", 1)[0].strip()
            if not line:
                continue
            parts = line.split(None, 1)
            if len(parts) != 2:
                sys.exit(f"{path}:{lineno}: expected '<series> <rules>'")
            key, rest = parts[0].lower(), parts[1].strip()
            if rest.lower() == "none":
                rules[key] = []
                continue
            or_parts = [p.strip() for p in rest.split("|") if p.strip()]
            groups = []
            for op in or_parts:
                items = []
                for tok in op.split(";"):
                    tok = tok.strip()
                    if not tok:
                        continue
                    m = re.match(r"^(\S+)\s*(=|<>|<=|>=|<|>)\s*(.+)$", tok)
                    if not m:
                        sys.exit(f"{path}:{lineno}: invalid rule '{tok}'")
                    a, fn, val = m.group(1), m.group(2), m.group(3).strip()
                    al = a.lower()
                    if fn not in ("=", "<", "<=", ">", "<>"):
                        sys.exit(f"{path}:{lineno}: unsupported func '{fn}'")
                    if al == "year" and fn != "<":
                        sys.exit(f"{path}:{lineno}: year only supports '<' in game UI")
                    if al == "perfclass" and fn not in ("=", "<>"):
                        sys.exit(f"{path}:{lineno}: perfclass only supports '=' or '<>' in game UI")
                    if al == "perfsubclass" and fn != "=":
                        sys.exit(f"{path}:{lineno}: perfsubclass only supports '=' in game UI")
                    if al in ("maxupgrade", "carid", "family", "make", "region", "location",
                              "drivetrain", "engineplacement", "body") and fn != "=":
                        sys.exit(f"{path}:{lineno}: {a} only supports '=' in game UI")
                    items.append((a, fn, val))
                if items:
                    groups.append(items)
            if len(groups) == 1 and "|" not in rest:
                eq_attrs = [a.lower() for a, fn, _ in groups[0] if fn == "="]
                if len(eq_attrs) > 1 and len(set(eq_attrs)) == 1:
                    groups = [[it] for it in groups[0]]
            rules[key] = groups
    return rules


def cmd_list(args):
    data = unpack_ca2(args.archive)
    _, entries = parse_archive(data)
    rows = []
    for _, _, off, stored, size, _, _, name in entries:
        sn = short_name(name)
        if not sn:
            continue
        raw = data[off : off + stored]
        xml = (zlib.decompress(raw) if stored < size else raw).decode("latin-1")
        tm = TITLE_RE.search(xml)
        title = tm.group(1) if tm else "?"
        groups = parse_restrictions(xml) or []
        rstr = " | ".join("; ".join(f"{a} {f} {v}" for a, f, v in grp) for grp in groups)
        rows.append((sn, title, rstr))
    for sn, title, rstr in sorted(rows):
        print(f"{sn} | {title} | {rstr}")


def cmd_build(args):
    data = unpack_ca2(args.archive)
    count, entries = parse_archive(data)
    presets = [p.strip() for p in args.preset.split(",") if p.strip()]
    rules = parse_rules_file(args.rules) if args.rules else {}
    car_subclasses = load_car_subclasses(data, entries)

    known_series = {short_name(e[7]) for e in entries if short_name(e[7])}
    for k in rules:
        if k not in known_series:
            sys.exit(f"unknown series in rules file: {k}")

    out_path = args.out or os.path.join("mods", args.name, "media", "cabs", "Mega.ca2")

    by_offset = sorted(entries, key=lambda e: e[2])
    first_off = by_offset[0][2]
    prefix = bytearray(data[:first_off])

    new_blobs = {}
    modified = 0
    for e in by_offset:
        idx, h, off, stored, size, name_off, hdr, name = e
        sn = short_name(name)
        raw = data[off : off + stored]
        if sn and (presets != ["none"] or sn in rules):
            xml = (zlib.decompress(raw) if stored < size else raw).decode("latin-1")
            groups = parse_restrictions(xml)
            if groups is None:
                sys.exit(f"{sn}: missing <Restrictions> block")
            new_groups = apply_presets(groups, presets, car_subclasses)
            if sn in rules:
                new_groups = rules[sn]
            if new_groups != groups:
                new_xml = replace_restrictions(xml, new_groups)
                new_raw = new_xml.encode("latin-1")
                comp = zlib.compress(new_raw, 9)
                if len(comp) < len(new_raw):
                    new_blobs[idx] = (comp, len(comp), len(new_raw))
                else:
                    new_blobs[idx] = (new_raw, len(new_raw), len(new_raw))
                modified += 1
                continue
        new_blobs[idx] = (raw, stored, size)

    body = bytearray()
    cur_off = first_off
    total_size = 0
    for e in by_offset:
        idx = e[0]
        blob, nstored, nsize = new_blobs[idx]
        e[2] = cur_off
        e[3] = nstored
        e[4] = nsize
        body.extend(blob)
        cur_off += len(blob)
        total_size += nsize

    for e in entries:
        idx, h, off, stored, size, name_off, hdr, _ = e
        struct.pack_into("<6I", prefix, 0x12E + 24 * idx, h, off, stored, size, name_off, hdr)

    struct.pack_into("<I", prefix, 16, first_off + len(body))
    struct.pack_into("<I", prefix, 20, first_off + total_size)

    archive_bytes = bytes(prefix) + bytes(body)
    # Write a delta when it fits the original slots, otherwise a full replacement.
    out_dir = os.path.dirname(os.path.abspath(out_path))
    base_name = os.path.splitext(os.path.basename(out_path))[0]
    try:
        changed = build_ca2_delta(args.archive, archive_bytes, out_dir, base_name)
        print(f"Delta patch: {len(changed)} changed chunk(s) -> {out_dir}")
    except ValueError as e:
        print(f"Delta patch failed: {e}")
        print("Writing a complete CA2 replacement and its chunk index.")
        pack_ca2(archive_bytes, out_path)
    if not args.out:
        mod_dir = os.path.join("mods", args.name)
        readme_path = os.path.join(mod_dir, "README.md")
        rebuild = f"python tools/eventmod.py build --name {args.name} --preset {args.preset}"
        if args.name == "RelaxedEventRestrictions" and args.preset == "relaxed":
            rebuild = "python mods/RelaxedEventRestrictions/scripts/build.py"
        with open(readme_path, "w", encoding="utf-8") as rf:
            rf.write(
                f"# {args.name}\n\n"
                f"Relaxed championship/event restrictions for Redline Recompiled (`Mega.ca2`).\n\n"
                f"- **Preset:** `{args.preset}`\n"
                f"- **Modified series:** {modified}\n"
                f"- **Toggle in-game:** Main Menu -> Recomp Settings -> MODS (`{args.name}: ON/OFF`)\n"
                f"- **Rebuild:** `{rebuild}`\n"
            )
    print(f"Modified {modified} series -> {out_dir}")


def main():
    ap = argparse.ArgumentParser(description="Build a relaxed-restrictions Mega.ca2 mod")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_list = sub.add_parser("list", help="list series and their restrictions")
    p_list.add_argument("--archive", default=os.path.join("game", "media", "cabs", "Mega.ca2"))
    p_list.set_defaults(func=cmd_list)

    p_build = sub.add_parser("build", help="build a modified Mega.ca2")
    p_build.add_argument("--preset", default="relaxed", help="comma-separated: none,relaxed,open,classup,stocksub,nostock,nomodel")
    p_build.add_argument("--rules", help="path to per-series rules file")
    p_build.add_argument("--name", default="RelaxedEventRestrictions", help="mod folder name under mods/")
    p_build.add_argument("--archive", default=os.path.join("game", "media", "cabs", "Mega.ca2"))
    p_build.add_argument("--out", help="override output Mega.ca2 path")
    p_build.set_defaults(func=cmd_build)

    args = ap.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()
