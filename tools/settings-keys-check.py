"""Cross-checks the settings' keys: Cfg's properties (shell/ui/globals.dil), the settings window's
table (shell/src/settings_ui.cpp kUi), keys named as text in the C++ (settings::b("..."), set_int("...")),
and Cfg.<name> read in the .dil files or ui::Cfg::<name>() in the C++.

Prints: settings with no row in the settings window, rows for no setting, keys named in C++ that Cfg
does not have, and settings nothing reads.

    python tools/settings-keys-check.py        (from the Winzee folder)
"""
import pathlib
import re
import sys

root = pathlib.Path(__file__).resolve().parent.parent
shell = root / "shell" if (root / "shell").is_dir() else root   # (Maczee keeps ui/ and src/ at its top)

text = (shell / "ui" / "globals.dil").read_text(encoding="utf-8")
cfg = text[text.index("global Cfg reflect"):]
settings, derived = [], []
for m in re.finditer(r"^\s*readonly property\s+(\w+)\s+(\w+)\s*:\s*(.*)$", cfg, re.M):
    kind, name, value = m.group(1), m.group(2), m.group(3)
    literal = re.match(r"""^(true|false|-?\d+|"[^"]*"|\w+\.\w+|IntSetting\s*\{[^}]*\})\s*(//.*)?$""", value)
    # a bound property names other properties: no literal
    (settings if literal else derived).append(name)

ui_text = (shell / "src" / "settings_ui.cpp").read_text(encoding="utf-8")
rows = re.findall(r'^\s*\{\s*"(\w+)",\s*WZ_TR_NOOP', ui_text, re.M)

print(f"{len(settings)} settings, {len(derived)} derived, {len(rows)} rows in the settings window")
print("\nSettings with no row in the settings window:")
for s in settings:
    if s not in rows:
        print("   ", s)
print("\nRows for no setting:")
for r in rows:
    if r not in settings:
        print("   ", r)
dup = sorted({r for r in rows if rows.count(r) > 1})
if dup:
    print("\nRows given twice:", ", ".join(dup))

sources = [p for p in shell.rglob("*") if p.suffix in (".cpp", ".h", ".inl", ".mm", ".dil") and not {"build", "out", "tests", "tools"} & set(p.relative_to(root).parts)]
named = {}
used = {s: 0 for s in settings + derived}
for p in sources:
    t = p.read_text(encoding="utf-8", errors="replace")
    if p.suffix != ".dil":
        for m in re.finditer(r'settings::(?:b|i|s|color|set_bool|set_int|set_text|set_color|reset|is_default|has|kind|range)'
                             r'\(\s*"(\w+)"', t):
            named.setdefault(m.group(1), []).append(p.relative_to(root).as_posix())
        for m in re.finditer(r'(?:at_default|clock_color|color)\(\s*"(\w+)"', t):
            named.setdefault(m.group(1), []).append(p.relative_to(root).as_posix())
        for m in re.finditer(r"Cfg::(\w+)\(", t):
            if m.group(1) in used:
                used[m.group(1)] += 1
    if p.name != "globals.dil":
        for m in re.finditer(r"Cfg\.(\w+)", t):
            if m.group(1) in used:
                used[m.group(1)] += 1
    else:
        # derived properties read settings by their bare names
        body = t[t.index("What the windows read"):] if "What the windows read" in t else ""
        for s in settings:
            if re.search(r"\b" + s + r"\b", body):
                used[s] += 1

print("\nKeys named as text in the C++ that Cfg does not have:")
for k, where in sorted(named.items()):
    if k not in settings:
        print("   ", k, "<-", ", ".join(sorted(set(where))))
for k in named:
    if k in used:
        used[k] += 1

print("\nSettings nothing reads (no Cfg.<name>, ui::Cfg::<name>() or key as text):")
for s in settings:
    if used[s] == 0:
        print("   ", s)
sys.exit(0)
