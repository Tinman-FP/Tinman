"""Evaluates PrusaSlicer 3.0's YAML vendor presets for one printer configuration.

A PrusaSlicer 3.0 bundle (resources/presets/<repo>/<Vendor>/) holds vendor.yaml, which describes
the hardware (printer models, printer configurations such as "c1indx-8t", tools, sheets and
feeders), and preset-*.yaml files with four kinds of preset tree: printer, print, tool_print
(the per-tool print settings) and filament. A tree node has an id, maybe a name, inherits,
unconditional_inherits, a condition, values, features and child variants.

Evaluation follows PrusaSlicer 3.0.0-alpha15 (AGPLv3):
src/slic3r-shared/src/Slic3r/Biz/Preset/PresetCollectionEvaluator.cpp (eval_preset),
.../PresetEvaluator.cpp (evaluate, merged_same_presets), .../ValueMapBuilder.cpp (condition
variables), src/slic3r-domain/src/Slic3r/Domain/Preset/PresetTree.cpp (derive_name) and
src/slic3r-shared/src/Slic3r/Biz/Expr/Parser.cpp and Eval.cpp (the condition language).
"""

import copy
import json
import os
import re

import mini_yaml

KINDS = ("printer", "print", "tool_print", "filament")
HW_KINDS = ("printer", "printer_config", "tool", "sheet", "feeder")


class PresetError(ValueError):
    pass


# --- Conditions -------------------------------------------------------------------------------

_TOKEN = re.compile(r"""\s*(?:
    (?P<num>[0-9]+(?:\.[0-9]*)?(?:[eE][-+]?[0-9]+)?|\.[0-9]+)
  | (?P<str>"(?:\\.|[^"\\])*")
  | (?P<op>==|!=|<=|>=|=~|!~|&&|\|\||[()<>!+\-*/,])
  | (?P<name>[A-Za-z_][A-Za-z0-9_]*(?:\.[A-Za-z_][A-Za-z0-9_]*)*)
)""", re.X)


class _Regex:
    def __init__(self, source):
        self.source, self.re = source, re.compile(source)


_KEYWORDS = {"and": ("op", "&&"), "or": ("op", "||"), "not": ("op", "!"), "true": ("lit", True), "false": ("lit", False)}


def _tokens(text):
    """("op", "=="), ("lit", value) and ("var", "printer.model") tokens of a condition."""
    pos, out = 0, []
    while text[pos:].strip():
        if out and out[-1] in (("op", "=~"), ("op", "!~")):
            m = re.match(r"\s*/((?:\\.|[^/\\])*)/", text[pos:])
            if not m:
                raise PresetError(f"expected /regex/ in condition {text!r}")
            out.append(("lit", _Regex(m.group(1))))
            pos += m.end()
            continue
        m = _TOKEN.match(text, pos)
        if not m or m.end() == pos:
            raise PresetError(f"cannot read condition {text!r} at {text[pos:]!r}")
        pos = m.end()
        if m.group("num"):
            out.append(("lit", float(m.group("num"))))
        elif m.group("str"):
            out.append(("lit", re.sub(r"\\(.)", r"\1", m.group("str")[1:-1])))
        elif m.group("op"):
            out.append(("op", m.group("op")))
        else:
            out.append(_KEYWORDS.get(m.group("name"), ("var", m.group("name"))))
    return out


def _same_type(a, b):
    num = (int, float)
    return (isinstance(a, bool) == isinstance(b, bool)) and (
        (isinstance(a, num) and isinstance(b, num)) or type(a) is type(b))


class Condition:
    """A parsed condition; evaluate() takes a dict of variables such as "printer.model"."""

    LEVELS = (("||",), ("&&",), ("==", "!="), ("<=", ">=", "<", ">", "=~", "!~"), ("+", "-"), ("*", "/"))

    def __init__(self, text):
        self.text, self.toks, self.pos = text, _tokens(text), 0
        self.ast = self.parse_binary(0)
        if self.pos != len(self.toks):
            raise PresetError(f"unexpected {self.toks[self.pos][1]!r} in condition {text!r}")

    def op(self):
        tok = self.toks[self.pos] if self.pos < len(self.toks) else None
        return tok[1] if tok and tok[0] == "op" else None

    def parse_binary(self, level):
        if level == len(self.LEVELS):
            return self.parse_unary()
        node = self.parse_binary(level + 1)
        while self.op() in self.LEVELS[level]:
            op = self.op()
            self.pos += 1
            rhs = self.toks[self.pos] if op in ("=~", "!~") else None
            if rhs is not None:
                self.pos += 1
            node = ("bin", op, node, rhs or self.parse_binary(level + 1))
        return node

    def parse_unary(self):
        op = self.op()
        if op in ("!", "-", "+"):
            self.pos += 1
            return ("un", op, self.parse_unary())
        if op == "(":
            self.pos += 1
            node = self.parse_binary(0)
            if self.op() != ")":
                raise PresetError(f"missing ) in condition {self.text!r}")
            self.pos += 1
            return node
        if op is not None or self.pos >= len(self.toks):
            raise PresetError(f"unexpected {op!r} in condition {self.text!r}")
        self.pos += 1
        if self.op() == "(":
            raise PresetError(f"function calls are not supported: {self.text!r}")
        return self.toks[self.pos - 1]

    def evaluate(self, variables):
        value = self._eval(self.ast, variables)
        return value if isinstance(value, bool) else (not isinstance(value, (str, _Regex)) and bool(value))

    def _eval(self, node, v):
        if node[0] == "lit":
            return node[1]
        if node[0] == "var":
            if node[1] not in v:
                raise PresetError(f"unknown variable {node[1]!r} in condition {self.text!r}")
            return v[node[1]]
        if node[0] == "un":
            x = self._eval(node[2], v)
            return (not self._bool(x)) if node[1] == "!" else (-x if node[1] == "-" else x)
        op, lhs = node[1], self._eval(node[2], v)
        if op in ("&&", "||"):
            return self._bool(self._eval(node[3], v)) if self._bool(lhs) == (op == "&&") else op == "||"
        if op in ("=~", "!~"):
            if not isinstance(lhs, str):
                raise PresetError(f"{op} needs a string in condition {self.text!r}")
            return bool(node[3][1].re.fullmatch(lhs)) == (op == "=~")
        rhs = self._eval(node[3], v)
        if op in ("==", "!="):
            return (_same_type(lhs, rhs) and lhs == rhs) == (op == "==")
        if not _same_type(lhs, rhs) or isinstance(lhs, (str, bool)) and op in "+-*/":
            raise PresetError(f"{op} on mismatched values in condition {self.text!r}")
        return {"<": lambda: lhs < rhs, ">": lambda: lhs > rhs, "<=": lambda: lhs <= rhs, ">=": lambda: lhs >= rhs,
                "+": lambda: lhs + rhs, "-": lambda: lhs - rhs, "*": lambda: lhs * rhs, "/": lambda: lhs / rhs}[op]()

    def _bool(self, x):
        if not isinstance(x, bool):
            raise PresetError(f"expected a boolean in condition {self.text!r}, got {x!r}")
        return x


# --- Names ------------------------------------------------------------------------------------

def derive_name(name, parent):
    """PresetTree.cpp derive_name(): the child's base name, its new '@' tags, then the parent's tags."""
    if not name:
        return parent
    base, *tags = name.split("@")
    parent_tags = parent.split("@")[1:]
    return "@".join([base] + [t for t in tags if t not in parent_tags] + parent_tags)


def short_name(name):
    i = name.find("@")
    return name if i <= 0 else name[:i].rstrip(" ")


def is_public(name):
    return bool(name) and not name.startswith("*")


# --- Bundle -----------------------------------------------------------------------------------

def _as_list(v):
    return [] if v is None else v if isinstance(v, list) else [v]


def _features(spec):
    """A features block ({name: {default: x}} or {name: x}) as plain values."""
    return {k: (v.get("default") if isinstance(v, dict) else v) for k, v in (spec or {}).items()}


class Bundle:
    """Every document of one vendor folder, indexed the way PresetEvaluator::build_named_presets does."""

    def __init__(self, folder):
        self.folder = folder
        self.vendor, self.hw = None, {k: {} for k in HW_KINDS}
        self.presets = {k: [] for k in KINDS}
        names = sorted(f for f in os.listdir(folder) if f.endswith(".yaml"))
        if "vendor.yaml" not in names:
            raise PresetError(f"{folder} has no vendor.yaml")
        for fname in names:
            with open(os.path.join(folder, fname), encoding="utf-8") as fh:
                docs = mini_yaml.load_all(fh.read(), os.path.join(folder, fname))
            for doc in docs:
                kind = doc.get("kind")
                if fname == "vendor.yaml":
                    if kind == "vendor":
                        self.vendor = doc
                    elif kind in HW_KINDS:
                        self.hw[kind][str(doc["id"])] = doc
                    else:
                        raise PresetError(f"{fname}: unknown hardware kind {kind!r}")
                elif kind in KINDS:
                    doc["_file"] = fname
                    self.presets[kind].append(doc)
                else:
                    raise PresetError(f"{fname}: unknown preset kind {kind!r}")
        self.ids = {k: {} for k in KINDS}
        for kind, roots in self.presets.items():
            for root in roots:
                self._collect_ids(kind, root, [root])

    def _collect_ids(self, kind, node, path):
        node_id = node.get("id") or node.get("name")
        if node_id:
            self.ids[kind].setdefault(str(node_id), path)
        for child in node.get("variants") or []:
            self._collect_ids(kind, child, path + [child])

    @property
    def version(self):
        return str(self.vendor.get("version", ""))

    @property
    def slicer_version(self):
        """The oldest PrusaSlicer this bundle's version is for, from the vendor index that PrusaSlicer keeps
        beside the folder (<folder>.idx): the min_slic3r_version in force at the bundle's version line, as
        Index::load in PrusaSlicer's Config/Version.cpp reads it. None without an index or that line."""
        index = os.path.normpath(self.folder) + ".idx"
        if not os.path.isfile(index):
            return None
        minimum = None
        with open(index, encoding="utf-8") as fh:
            for line in fh:
                line = line.strip()
                if not line or line.startswith("#"):
                    continue
                key, eq, value = line.partition("=")
                if eq:
                    if key.strip() == "min_slic3r_version":
                        minimum = value.strip()
                elif line.split()[0] == self.version:
                    return minimum
        return None

    def vendor_features(self, group):
        feats = (self.vendor or {}).get("features") or {}
        return _features(feats.get("presets", {}).get(group) if group in ("printer", "print") else feats.get(group))

    def printer_configs(self):
        return sorted(self.hw["printer_config"])

    def hardware(self, config_id, tool_id=None):
        """Condition variables per tool, PresetEvaluator::evaluate() style: one dict per tool."""
        cfg = self.hw["printer_config"].get(config_id)
        if cfg is None:
            raise PresetError(f"no printer_config {config_id!r} in vendor.yaml; there are: {', '.join(self.printer_configs())}")
        model = self.hw["printer"][cfg["printer"]]
        printer_feats = {**_features((self.vendor.get("features") or {}).get("printer")), **_features(model.get("features"))}
        printer_feats.update(_features(cfg.get("features")))
        tool_count = int(cfg.get("tool_count") or model.get("tool_count") or 1)
        tools = [str(t["tool"]) for t in _as_list(cfg.get("tools"))]
        if tool_id is not None:
            tools = [tool_id]
        if len(tools) == 1:
            tools *= tool_count
        if len(tools) != tool_count:
            raise PresetError(f"{config_id}: {len(tools)} tools for tool_count {tool_count}")
        base = {"printer.model": model["model"]["model"], "printer.base_model": model["model"]["base_model"],
                "printer.tool_count": float(tool_count)}
        base.update({"printer." + k: v for k, v in printer_feats.items()})
        feeders = _as_list(cfg.get("feeders"))
        if feeders:
            feeder = self.hw["feeder"][feeders[0]["feeder"]]
            base.update({"feeder.model": feeder["model"]["model"], "feeder.base_model": feeder["model"]["base_model"],
                         "feeder.single_mode": False})
        else:
            base.update({"feeder.model": "", "feeder.base_model": "", "feeder.single_mode": True})
        sheet = self.hw["sheet"][cfg["sheet"]]
        base.update({"sheet." + k: v for k, v in {**self.vendor_features("sheet"), **_features(sheet.get("features"))}.items()})
        base["sheet.type"] = sheet["type"]
        per_tool = []
        for t in tools:
            tool = self.hw["tool"].get(t)
            if tool is None:
                raise PresetError(f"no tool {t!r} in vendor.yaml")
            feats = {**self.vendor_features("tool"), **_features(tool.get("features"))}
            per_tool.append({**base, **{"tool." + k: v for k, v in feats.items()}})
        for variables in per_tool:
            for k, v in list(variables.items()):
                if isinstance(v, int) and not isinstance(v, bool):
                    variables[k] = float(v)
        return {"id": config_id, "name": cfg.get("name", config_id), "model": model, "tools": tools,
                "legacy_printer_model": _as_list(cfg.get("legacy_printer_model")), "variables": per_tool}


# --- Evaluation (PresetCollectionEvaluator::eval_preset) ---------------------------------------

def _context(root_id):
    return {"root_id": root_id, "id": "", "name": "", "match_mode": "first_match", "values": {}, "features": {}}


def _override_values(dest, src):
    for k, v in src.items():
        if k.startswith("custom_parameters_") and k in dest and isinstance(v, str) and isinstance(dest[k], str):
            merged = json.loads(dest[k] or "{}")
            merged.update(json.loads(v or "{}"))
            dest[k] = json.dumps(merged)
        else:
            dest[k] = copy.deepcopy(v)


def _merged(contexts):
    out = []
    for c in contexts:
        if not any(c == o for o in out):
            out.append(c)
    return out


class Evaluator:
    def __init__(self, bundle):
        self.bundle, self._conditions = bundle, {}

    def condition(self, text, varsets):
        cond = self._conditions.get(text)
        if cond is None:
            cond = self._conditions[text] = Condition(str(text))
        return any(cond.evaluate(v) for v in varsets)

    def evaluate(self, kind, varsets, only_public=True):
        """Every preset of kind that the variables select, as {"name", "id", "values", "features", "file"}."""
        out = []
        for root in self.bundle.presets[kind]:
            try:
                contexts = self._eval(kind, root, [_context(root["id"])], varsets)
            except PresetError as e:
                raise PresetError(f"{root['_file']} preset {root.get('id')!r}: {e}") from None
            for c in contexts:
                if not only_public or is_public(c["name"]):
                    out.append({**c, "file": root["_file"]})
        return sorted(out, key=lambda c: (c["name"], c["id"]))

    def _named(self, kind, node_id):
        path = self.bundle.ids[kind].get(str(node_id))
        if path is None:
            raise PresetError(f"preset with id {node_id!r} not found")
        return path

    def _eval(self, kind, node, parents, varsets, downstream=True, skip_condition=False):
        if not skip_condition and node.get("condition") is not None and not self.condition(node["condition"], varsets):
            return []
        ret = copy.deepcopy(parents)
        for inh in _as_list(node.get("inherits")):
            path = self._named(kind, inh)
            if len(path) != 1:
                raise PresetError("only ids of top-level nodes can be used in inherits")
            ret = self._eval(kind, path[0], ret, varsets, True, skip_condition or node.get("condition") is not None)
            if not ret:
                return []
        unc_values, unc_features = {}, {}
        for unc in _as_list(node.get("unconditional_inherits")):
            for n in self._named(kind, unc):
                ctxs = self._eval(kind, n, ret, varsets, False, True)
                if len(ctxs) != 1:
                    raise PresetError(f"unconditional_inherits {unc!r} gave {len(ctxs)} presets")
                _override_values(unc_values, ctxs[0]["values"])
                unc_features.update(ctxs[0]["features"])
        node_id, name = str(node.get("id") or ""), node.get("name")
        for c in ret:
            if node_id:
                c["id"] = derive_name(node_id, c["id"])
            if name is not None:
                c["name"] = derive_name(str(name), c["name"])
                if not node_id:
                    c["id"] = derive_name(str(name), c["id"])
            if node.get("match_mode"):
                c["match_mode"] = node["match_mode"]
            _override_values(c["values"], unc_values)
            _override_values(c["values"], node.get("values") or {})
            c["features"].update(unc_features)
            c["features"].update(_features(node.get("features")))
        if not downstream:
            return _merged(ret)

        modes = {c["match_mode"] for c in ret}
        if len(modes) > 1:
            raise PresetError("mixing condition match modes between parent and child is forbidden")
        first_match = modes == {"first_match"}
        var_contexts, conditional, unconditional = [], 0, 0
        for var in node.get("variants") or []:
            if var.get("condition") is not None:
                conditional += 1
                if unconditional:
                    raise PresetError("a variant with a condition comes after one without")
                if not self.condition(var["condition"], varsets):
                    continue
            else:
                unconditional += 1
                if conditional and unconditional != 1:
                    raise PresetError("only one variant without a condition is allowed after conditional ones")
            start = _context(ret[0]["root_id"] if ret else "")
            start["match_mode"] = "first_match" if first_match else "all_matches"
            var_contexts += self._eval(kind, var, [start], varsets, True, True)
            if var.get("condition") is not None and first_match:
                break
        if not var_contexts:
            return _merged(ret)
        product = []
        for c in ret:
            for v in var_contexts:
                p = copy.deepcopy(c)
                if v["id"]:
                    p["id"] = derive_name(v["id"], p["id"])
                if v["name"]:
                    p["name"] = derive_name(v["name"], p["name"])
                p["match_mode"] = v["match_mode"]
                _override_values(p["values"], v["values"])
                p["features"].update(v["features"])
                product.append(p)
        return _merged(product)


def resolve(bundle, config_id, tool_id=None):
    """The presets PrusaSlicer 3.0 offers for one printer configuration, with their values.

    Returns {"hardware", "printers": [...], "prints": [{..., "tool_prints": [...]}], "filaments": [...]}.
    Print and filament presets are evaluated for the first printer preset, as PrusaSlicer does
    per printer preset; vendor bundles have one printer preset per configuration.
    """
    hw = bundle.hardware(config_id, tool_id)
    ev = Evaluator(bundle)
    printers = ev.evaluate("printer", hw["variables"])
    if not printers:
        raise PresetError(f"{config_id}: no printer preset matches printer model {hw['model']['model']['model']!r}")
    printer = printers[0]
    printer["values"]["printer_model"] = (hw["legacy_printer_model"] or [hw["model"]["id"]])[0]
    print_feats = {**bundle.vendor_features("printer"), **printer["features"]}
    printer_vars = [{**v, **{"printer." + k: _num(x) for k, x in print_feats.items()}} for v in hw["variables"]]
    prints = ev.evaluate("print", printer_vars)
    for p in prints:
        pv = [{**v, **{"print." + k: _num(x) for k, x in {**bundle.vendor_features("print"), **p["features"]}.items()}}
              for v in printer_vars]
        if "layer_height" in p["values"]:
            for v in pv:
                v["print.layer_height"] = float(p["values"]["layer_height"])
        # Tool print presets are evaluated per tool; every tool here has the same tool, so use the first.
        p["tool_prints"] = ev.evaluate("tool_print", pv[:1])
        p["print_variables"] = pv[:1]
    filament_vars = prints[0]["print_variables"] if prints else printer_vars[:1]
    filaments = ev.evaluate("filament", filament_vars)
    return {"hardware": hw, "printers": printers, "printer": printer, "prints": prints, "filaments": filaments}


def _num(x):
    return float(x) if isinstance(x, int) and not isinstance(x, bool) else x
