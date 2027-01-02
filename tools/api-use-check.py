"""Lists what the shell's controllers (shell/ui/api_*.dil) declare that nothing calls or reads.

For each `global <Name> controller` it takes the functions, properties and signals declared, and looks
for `<Name>.<member>` in the .dil files, `ui::<Name>::<member>` / `set_<member>` in the C++, and
`on<Member>` handlers (signals) in the .dil files.

    python tools/api-use-check.py        (from the Winzee folder)
"""
import pathlib
import re

root = pathlib.Path(__file__).resolve().parent.parent
shell = root / "shell" if (root / "shell").is_dir() else root   # (Maczee keeps ui/ and src/ at its top)
dils = [p for p in (shell / "ui").glob("*.dil")]
cpps = [p for p in shell.rglob("*") if p.suffix in (".cpp", ".h", ".inl", ".mm") and not {"build", "out", "tests", "tools"} & set(p.relative_to(root).parts)]
dil_text = {p: p.read_text(encoding="utf-8", errors="replace") for p in dils}
cpp_text = "\n".join(p.read_text(encoding="utf-8", errors="replace") for p in cpps)
all_dil = "\n".join(dil_text.values())

for p in sorted(dils):
    if not p.name.startswith("api_"):
        continue
    t = dil_text[p]
    for g in re.finditer(r"global\s+(\w+)\s+controller\s*\{", t):
        name = g.group(1)
        # the global's body: to its closing brace at column 0
        end = t.find("\n}", g.end())
        body = t[g.end():end if end >= 0 else len(t)]
        unused = []
        for m in re.finditer(r"^\s*function\s+(\w+)\s*\(", body, re.M):
            f = m.group(1)
            if not re.search(r"\b" + name + r"\." + f + r"\s*\(", all_dil):
                unused.append("function " + f)
        for m in re.finditer(r"^\s*signal\s+(\w+)\s*\(", body, re.M):
            s = m.group(1)
            handler = "on" + s[0].upper() + s[1:]
            fired = re.search(r"\b" + name + r"::" + s + r"\s*\(", cpp_text)
            heard = re.search(r"\b" + handler + r"\s*:", all_dil)
            if not fired or not heard:
                unused.append(f"signal {s} ({'never fired' if not fired else 'never heard'})")
        for m in re.finditer(r"^\s*(?:readonly\s+)?property\s+[\w<>]+\s+(\w+)", body, re.M):
            pr = m.group(1)
            read = re.search(r"\b" + name + r"\." + pr + r"\b", all_dil) or re.search(
                r"\b" + name + r"::" + pr + r"\s*\(", cpp_text)
            if not read:
                unused.append("property " + pr + " (never read)")
        if unused:
            print(f"{p.name}: {name}")
            for u in unused:
                print("    " + u)
