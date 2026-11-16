import csv
import fnmatch
import math
import os
import re
from collections import OrderedDict

from . import labels as labelfmt

GROUP_KEYS = ("mesh", "draw", "pass")
PPT_LISTED = 5

INT, TEXT = int, str
COLUMNS = {
    "frame": INT, "seq": INT, "cb": TEXT, "api": TEXT, "pipeline": TEXT, "topology": TEXT,
    "ib": TEXT, "ib_off": INT, "first_index": INT, "count": INT, "instances": INT, "draw_count": INT,
    "prims_arith": INT, "occl_samples": INT, "rp": INT, "subpass": INT,
    "rp_colors": INT, "rp_depth": INT, "rp_samples": INT, "rp_w": INT, "rp_h": INT,
    "label": TEXT, "path": TEXT,
}


class Draw:
    def __init__(self, raw, path, reader):
        self.raw = raw
        for name, kind in COLUMNS.items():
            v = raw.get(name) or ""
            setattr(self, name, v if kind is TEXT else (int(v) if v else None))
        self.file = path
        self.triangles = self.prims_arith or 0
        self.visible_pixels = (self.occl_samples or 0) / (self.rp_samples or 1)
        self.has_ppt = self.prims_arith is not None and self.occl_samples is not None and self.triangles > 0
        ml = reader.mesh_label(self.label)
        if ml:
            self.mesh_labelled = True
            self.material, self.mesh, self.label_instances = ml.material, ml.mesh, ml.instances
        else:
            self.mesh_labelled = False
            self.material = ("pipeline " + self.pipeline) if self.pipeline else None
            self.mesh, self.label_instances = self.source(), None
        self.pass_name = self.find_pass(reader)

    def source(self):
        if not self.ib:
            return "(no index buffer)"
        ident = "%s+%d" % (self.ib, self.ib_off or 0)
        if self.first_index is not None:
            ident += ":%d+%d" % (self.first_index, self.count)
        return "[" + ident + "]"

    def find_pass(self, reader):
        parts = [p for p in self.path.split(" > ") if p and not reader.is_marker(p)]
        if not parts:
            if self.rp is None:
                return "(no render pass)"
            sub = (" subpass %d" % self.subpass) if self.subpass else ""
            return "rp %d%s (%s)" % (self.rp, sub, self.structure())
        if self.mesh_labelled and len(parts) >= 2:
            return parts[-2]
        return parts[-1]

    def structure(self):
        if self.rp_colors is None:
            return "unknown structure"
        if self.rp_colors == 0:
            return "depth-only %sx%s" % (self.rp_w, self.rp_h)
        return "color x%d%s %sx%s" % (self.rp_colors, " +depth" if self.rp_depth else "", self.rp_w, self.rp_h)

    def ppt(self):
        return self.visible_pixels / self.triangles if self.has_ppt else None

    def zero_pixel(self):
        return self.has_ppt and self.visible_pixels == 0

    def wasted_triangle(self, target):
        if not self.has_ppt:
            return None
        return max(0.0, self.triangles - self.visible_pixels / target)

    def wasted_percent(self, target):
        if not self.has_ppt:
            return None
        return 100.0 * self.wasted_triangle(target) / self.triangles


def load(path, fmt=None, all_forms=False):
    with open(path, newline="", encoding="utf-8") as f:
        raw = list(csv.DictReader(f))
    labels = [r.get("label") or "" for r in raw]
    reader = (fmt or labelfmt.choose(labels)).reader(labels, all_forms)
    return [Draw(r, path, reader) for r in raw]


def draw_value(r, name, target):
    derived = {
        "triangles": lambda: r.triangles,
        "visible_pixels": lambda: r.visible_pixels,
        "ppt": r.ppt,
        "wasted_triangle": lambda: r.wasted_triangle(target),
        "wasted_percent": lambda: r.wasted_percent(target),
        "pass": lambda: r.pass_name,
        "mesh": lambda: r.mesh,
        "material": lambda: r.material or "",
        "inst": lambda: r.instances or r.label_instances or 0,
        "structure": r.structure,
    }
    if name in derived:
        return derived[name]()
    if name in COLUMNS:
        return getattr(r, name)
    raise KeyError(name)


FILTER_RE = re.compile(r"^\s*([A-Za-z_][A-Za-z0-9_]*)\s*(<=|>=|!=|!~|=|<|>|~)\s*(.*?)\s*$")


class Filter:
    def __init__(self, text):
        m = FILTER_RE.match(text)
        if not m:
            raise SystemExit("bad --filter %r: expected <column> <op> <value>, op one of = != < <= > >= ~ !~" % text)
        self.text, self.name, self.op, self.value = text, m.group(1), m.group(2), m.group(3)
        try:
            self.number = float(self.value)
        except ValueError:
            self.number = None
        if self.op in ("<", "<=", ">", ">=") and self.number is None:
            raise SystemExit("bad --filter %r: %s needs a number" % (text, self.op))

    def match_text(self, v):
        v, pat = str(v).lower(), self.value.lower()
        return fnmatch.fnmatchcase(v, pat) if any(c in pat for c in "*?[") else pat in v

    def keep(self, r, target):
        v = draw_value(r, self.name, target)
        if self.op in ("~", "!~"):
            hit = v is not None and self.match_text(v)
            return hit if self.op == "~" else not hit
        if v is None:
            return self.op == "!="
        if isinstance(v, (int, float)) and self.number is not None:
            a, b = float(v), self.number
        else:
            a, b = str(v).lower(), self.value.lower()
            if self.op not in ("=", "!="):
                return False
        return {"=": a == b, "!=": a != b, "<": a < b, "<=": a <= b, ">": a > b, ">=": a >= b}[self.op]


def in_pass(r, needle):
    if not needle:
        return True
    if needle.startswith("struct:"):
        return needle[7:].lower() in r.structure().lower()
    return needle.lower() in r.path.lower()


class Group:
    def __init__(self, key):
        self.key = key
        self.draws = self.triangles = self.visible_pixels = 0
        self.wasted = 0.0
        self.ppts = []
        self.zero = self.zero_triangles = self.no_ppt = 0
        self.materials, self.passes = [], []

    def add(self, r, target):
        self.draws += 1
        if r.has_ppt:
            self.triangles += r.triangles
            self.visible_pixels += r.visible_pixels
            self.ppts.append(r.ppt())
            self.wasted += r.wasted_triangle(target)
            if r.zero_pixel():
                self.zero += 1
                self.zero_triangles += r.triangles
        else:
            self.no_ppt += 1
        if r.material and r.material not in self.materials:
            self.materials.append(r.material)
        if r.pass_name not in self.passes:
            self.passes.append(r.pass_name)

    def value(self, name):
        if name == "draws":
            return self.draws
        if name == "triangles":
            return self.triangles
        if name == "visible_pixels":
            return self.visible_pixels
        if name == "wasted_triangle":
            return self.wasted
        if name == "wasted_percent":
            return 100.0 * self.wasted / self.triangles if self.triangles else None
        if name == "ppt":
            return min(self.ppts) if self.ppts else None
        if name in ("mesh", "pass"):
            return self.key
        raise KeyError(name)


def group(rows, keyfn, target):
    groups = OrderedDict()
    for r in rows:
        k = keyfn(r)
        if k not in groups:
            groups[k] = Group(k)
        groups[k].add(r, target)
    return list(groups.values())


GROUP_ORDER_COLUMNS = ("wasted_triangle", "wasted_percent", "triangles", "visible_pixels", "draws", "ppt")


def parse_order(text, group_by):
    name, _, direction = text.partition(":")
    name, direction = name.strip(), direction.strip().lower()
    if direction not in ("", "asc", "desc"):
        raise SystemExit("bad --order-by %r: the direction is asc or desc" % text)
    if group_by != "draw" and name not in GROUP_ORDER_COLUMNS + (group_by,):
        raise SystemExit("--order-by %s: rows grouped by %s sort by %s" % (name, group_by, ", ".join(GROUP_ORDER_COLUMNS + (group_by,))))
    return name, direction


def sort_rows(items, valuefn, name, direction, tiebreak):
    have = [(valuefn(x), x) for x in items]
    with_v = [t for t in have if t[0] is not None]
    without = [t[1] for t in have if t[0] is None]
    text = any(isinstance(v, str) for v, _ in with_v)
    if not direction:
        direction = "asc" if (text or name == "ppt") else "desc"
    with_v.sort(key=lambda t: tiebreak(t[1]))
    with_v.sort(key=lambda t: (str(t[0]).lower() if text else t[0]), reverse=(direction == "desc"))
    without.sort(key=tiebreak)
    return [t[1] for t in with_v] + without, direction


def fmt_ppt(x):
    if x is None:
        return "n/a"
    if x == 0:
        return "0"
    return "%.*f" % (max(2, 1 - math.floor(math.log10(x))), x)


def fmt_ppt_list(values):
    vs = sorted(values, reverse=True)
    cells = [fmt_ppt(v) for v in vs[:PPT_LISTED]]
    if len(vs) > PPT_LISTED:
        cells.append("...")
    return ", ".join(cells) if cells else "n/a"


def fmt_wasted(x):
    return "-" if x is None else "%.0f" % x


def fmt_percent(x):
    return "-" if x is None else "%.0f%%" % x


def summary_lines(rows, sel, opts):
    target = opts["target"]
    frames = sorted(set((r.file, r.frame) for r in rows))
    head = ("frame %d" % frames[0][1]) if len(frames) == 1 else ("%d frames merged" % len(frames))
    lines = ["%s: %d draws; target PPT %g" % (head, len(rows), target)]
    if opts["filters"]:
        lines.append("filter: " + "; ".join(opts["filters"]))
    ppt = [r for r in sel if r.has_ppt]
    shown = [r for r in ppt if r.visible_pixels > 0]
    zero = [r for r in ppt if r.visible_pixels == 0]
    tris = sum(r.triangles for r in ppt)
    px = sum(r.visible_pixels for r in ppt)
    wasted = sum(r.wasted_triangle(target) for r in ppt)
    lines.append("selected: %d draws, %d triangles, %.0f visible pixels, PPT %s overall, wasted_triangle %.0f (%s)"
                 % (len(sel), tris, px, fmt_ppt(px / tris if tris else None), wasted,
                    fmt_percent(100.0 * wasted / tris if tris else None)))
    lines.append("draws with visible pixels: %d, of which PPT below %g: %d"
                 % (len(shown), target, sum(1 for r in shown if r.ppt() < target)))
    lines.append("draws with 0 visible pixels: %d (%d triangles), all counted in wasted_triangle (--filter visible_pixels=0 lists them)"
                 % (len(zero), sum(r.triangles for r in zero)))
    no_tri = sum(1 for r in sel if r.prims_arith == 0)
    no_count = sum(1 for r in sel if r.prims_arith is None)
    no_occl = sum(1 for r in sel if r.prims_arith and r.occl_samples is None)
    if no_tri or no_count or no_occl:
        lines.append("draws without PPT: %d with 0 triangles, %d without a triangle count, %d without an occlusion result"
                     % (no_tri, no_count, no_occl))
    no_samples = sum(1 for r in ppt if r.rp_samples is None)
    if no_samples:
        lines.append("draws without a sample count: %d, counted as 1 sample per pixel" % no_samples)
    if not any(r.occl_samples is not None for r in sel):
        lines.append("no occlusion results in the selected draws")
    lines.append("")
    return lines


def plural(n, word):
    return "%d %s%s" % (n, word, "" if n == 1 else "s")


def group_note(g):
    notes = []
    if g.zero:
        notes.append("%s with 0 visible pixels (%d triangles)" % (plural(g.zero, "draw"), g.zero_triangles))
    if g.no_ppt:
        notes.append("%s without PPT" % plural(g.no_ppt, "draw"))
    return "; ".join(notes)


def table_lines(sel, opts):
    target, group_by, top = opts["target"], opts["group_by"], opts["top"]
    name, direction = parse_order(opts["order_by"], group_by)
    lines = []
    if group_by == "draw":
        multi = len(set(r.file for r in sel)) > 1
        try:
            rows, direction = sort_rows(sel, lambda r: draw_value(r, name, target), name, direction,
                                        lambda r: (-r.triangles, r.file, r.seq))
        except KeyError:
            raise SystemExit("--order-by %s: no such column" % name)
        lines += ["By draw (%d draws), ordered by %s %s" % (len(rows), name, direction), ""]
        lines.append("| %sseq | pass | mesh | material | inst | triangles | visible_pixels | ppt | wasted_triangle | wasted_percent |" % ("frame | " if multi else ""))
        lines.append("|%s---:|---|---|---|---:|---:|---:|---:|---:|---:|" % ("---:|" if multi else ""))
        for r in rows[:top]:
            lines.append("| %s%d | %s | %s | %s | %d | %d | %.0f | %s | %s | %s |" % (
                ("%d | " % r.frame) if multi else "", r.seq, r.pass_name, r.mesh, r.material or "",
                r.instances or r.label_instances or 0, r.triangles, r.visible_pixels, fmt_ppt(r.ppt()),
                fmt_wasted(r.wasted_triangle(target)), fmt_percent(r.wasted_percent(target))))
    else:
        keyfn = (lambda r: r.mesh) if group_by == "mesh" else (lambda r: r.pass_name)
        groups, direction = sort_rows(group(sel, keyfn, target), lambda g: g.value(name), name, direction,
                                      lambda g: (-g.wasted, -g.triangles, g.key))
        lines += ["By %s (%d rows), ordered by %s %s; ppt lists the draws' values, highest first"
                  % (group_by, len(groups), name, direction), ""]
        if group_by == "mesh":
            lines.append("| wasted_triangle | wasted_percent | triangles | visible_pixels | draws | ppt | passes | mesh | materials | note |")
            lines.append("|---:|---:|---:|---:|---:|---|---|---|---|---|")
            for g in groups[:top]:
                lines.append("| %.0f | %s | %d | %.0f | %d | %s | %s | %s | %s | %s |" % (
                    g.wasted, fmt_percent(g.value("wasted_percent")), g.triangles, g.visible_pixels, g.draws,
                    fmt_ppt_list(g.ppts), ", ".join(g.passes), g.key, ", ".join(g.materials[:3]), group_note(g)))
        else:
            lines.append("| wasted_triangle | wasted_percent | triangles | visible_pixels | draws | ppt | pass | note |")
            lines.append("|---:|---:|---:|---:|---:|---|---|---|")
            for g in groups[:top]:
                lines.append("| %.0f | %s | %d | %.0f | %d | %s | %s | %s |" % (
                    g.wasted, fmt_percent(g.value("wasted_percent")), g.triangles, g.visible_pixels, g.draws,
                    fmt_ppt_list(g.ppts), g.key, group_note(g)))
    lines.append("")
    return lines


def run_report(paths, pass_filter=None, filters=(), group_by="mesh", order_by="wasted_triangle", target=1.0, top=40,
               label_format=None, all_label_forms=False):
    if target <= 0:
        raise SystemExit("--target must be above 0")
    fmt = labelfmt.find(label_format) if label_format else None
    rows = []
    for path in paths:
        rows.extend(load(path, fmt, all_label_forms))
    parsed = [Filter(f) for f in filters]
    try:
        sel = [r for r in rows if in_pass(r, pass_filter) and all(f.keep(r, target) for f in parsed)]
    except KeyError as e:
        raise SystemExit("--filter: no column %s in %s" % (e, ", ".join(os.path.basename(p) for p in paths)))
    if not sel:
        print("no draw passes the filter; passes seen:")
        for g in group(rows, lambda r: r.pass_name, target)[:40]:
            print("  %5d draws  %s" % (g.draws, g.key))
        print("pass structure seen (use --pass struct:<substring>):")
        for g in group(rows, lambda r: r.structure(), target):
            print("  %5d draws  %s" % (g.draws, g.key))
        raise SystemExit(1)
    opts = {"target": target, "group_by": group_by, "order_by": order_by, "top": top,
            "filters": (["--pass " + pass_filter] if pass_filter else []) + [f.text for f in parsed]}
    print("\n".join(summary_lines(rows, sel, opts) + table_lines(sel, opts)))
