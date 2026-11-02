import configparser
import os
import re

BUILTIN_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "labels")
FALLBACK = "generic"


class MeshLabel:
    def __init__(self, material, mesh, instances):
        self.material = material
        self.mesh = mesh
        self.instances = instances


class MeshForm:
    def __init__(self, fid, section):
        self.id = fid
        self.regex = re.compile(section["pattern"])
        self.instances = int(section["instances"]) if "instances" in section else None
        self.only_if_seen = section.get("only_if_seen")

    def read(self, label):
        m = self.regex.match(label)
        if not m:
            return None
        g = m.groupdict()
        inst = int(g["instances"]) if g.get("instances") else self.instances
        return MeshLabel(g.get("material"), g["mesh"], inst)


class LabelFormat:
    def __init__(self, path):
        cp = configparser.ConfigParser(interpolation=None)
        with open(path, encoding="utf-8") as f:
            cp.read_file(f)
        self.name = os.path.splitext(os.path.basename(path))[0]
        skip = cp.get("labels", "skip", fallback="")
        self.skip = [re.compile(p.strip()) for p in skip.splitlines() if p.strip()]
        self.forms = [MeshForm(s.split(None, 1)[1], cp[s]) for s in cp.sections() if s.startswith("mesh ")]

    def recognizes(self, labels):
        for label in labels:
            if any(f.only_if_seen is None and f.regex.match(label) for f in self.forms):
                return True
            if any(p.match(label) for p in self.skip):
                return True
        return False

    def reader(self, labels, all_forms=False):
        seen = set(f.id for f in self.forms if any(f.regex.match(label) for label in labels))
        forms = [f for f in self.forms if all_forms or f.only_if_seen is None or f.only_if_seen in seen]
        return LabelReader(self, forms)


class LabelReader:
    def __init__(self, fmt, forms):
        self.format = fmt
        self.forms = forms

    def mesh_label(self, label):
        for f in self.forms:
            ml = f.read(label or "")
            if ml:
                return ml
        return None

    def is_marker(self, label):
        return any(p.match(label) for p in self.format.skip)


def builtin():
    names = sorted(os.path.splitext(n)[0] for n in os.listdir(BUILTIN_DIR) if n.endswith(".config"))
    return [LabelFormat(os.path.join(BUILTIN_DIR, n + ".config")) for n in names]


def find(choice):
    if os.path.isfile(choice):
        return LabelFormat(choice)
    for fmt in builtin():
        if fmt.name == choice:
            return fmt
    raise SystemExit("no label format %r: give a built-in name (%s) or a .config file"
                     % (choice, ", ".join(f.name for f in builtin())))


def choose(labels):
    formats = builtin()
    for fmt in formats:
        if fmt.name != FALLBACK and fmt.recognizes(labels):
            return fmt
    return next(f for f in formats if f.name == FALLBACK)
