#!/usr/bin/env python3
"""Configure Steam config.vdf CompatToolMapping to default to harmonydeck_proton."""

import re
import sys

TOKEN_RE = re.compile(r'\s*(?:"((?:[^"\\]|\\.)*)"|([{}])|//[^\n]*)')


def tokenize(text: str) -> list[str]:
    tokens = []
    pos = 0
    while pos < len(text):
        m = TOKEN_RE.match(text, pos)
        if not m or m.end() == pos:
            break
        pos = m.end()
        if m.group(2):
            tokens.append(m.group(2))
        elif m.group(1) is not None:
            tokens.append('"' + m.group(1) + '"')
    return tokens


def block_end(tokens: list[str], open_idx: int) -> int:
    depth = 0
    for i in range(open_idx, len(tokens)):
        if tokens[i] == "{":
            depth += 1
        elif tokens[i] == "}":
            depth -= 1
            if depth == 0:
                return i
    raise ValueError("unbalanced VDF braces")


def find_block(tokens: list[str], path: list[str]) -> int | None:
    start, end = 0, len(tokens)
    for key in path:
        want = f'"{key}"'.lower()
        found = None
        i = start
        while i + 1 < end:
            if tokens[i + 1] == "{":
                close = block_end(tokens, i + 1)
                if tokens[i].lower() == want:
                    found = i + 1
                    break
                i = close + 1
            else:
                i += 2
        if found is None:
            return None
        start, end = found + 1, block_end(tokens, found)
    return start - 1


def format_vdf(tokens: list[str]) -> str:
    out = []
    indent = 0
    i = 0
    while i < len(tokens):
        tok = tokens[i]
        if tok == "}":
            indent -= 1
            out.append("\t" * indent + "}\n")
            i += 1
        elif i + 1 < len(tokens) and tokens[i + 1] == "{":
            out.append("\t" * indent + tok + "\n")
            out.append("\t" * indent + "{\n")
            indent += 1
            i += 2
        elif i + 1 < len(tokens):
            out.append("\t" * indent + tok + "\t\t" + tokens[i + 1] + "\n")
            i += 2
        else:
            out.append("\t" * indent + tok + "\n")
            i += 1
    return "".join(out)


def set_default_compat_tool(config_vdf_path: str, tool_name: str = "harmonydeck_proton", priority: str = "250") -> None:
    with open(config_vdf_path, "r", encoding="utf-8", errors="replace") as f:
        tokens = tokenize(f.read())

    steam = find_block(tokens, ["InstallConfigStore", "Software", "Valve", "Steam"])
    if steam is None:
        raise ValueError(f"{config_vdf_path}: missing InstallConfigStore/Software/Valve/Steam block")

    steam_end = block_end(tokens, steam)
    rel_map = find_block(tokens[steam + 1 : steam_end], ["CompatToolMapping"])
    if rel_map is None:
        entry = [
            '"CompatToolMapping"', "{",
            '"0"', "{", '"name"', f'"{tool_name}"', '"config"', '""', '"priority"', f'"{priority}"', "}",
            "}",
        ]
        tokens[steam_end:steam_end] = entry
    else:
        map_open = steam + 1 + rel_map
        map_end = block_end(tokens, map_open)
        rel_zero = find_block(tokens[map_open + 1 : map_end], ["0"])
        zero_block = ['"0"', "{", '"name"', f'"{tool_name}"', '"config"', '""', '"priority"', f'"{priority}"', "}"]
        if rel_zero is None:
            tokens[map_end:map_end] = zero_block
        else:
            z_open = map_open + 1 + rel_zero
            z_end = block_end(tokens, z_open)
            tokens[z_open - 1 : z_end + 1] = zero_block

    tmp = config_vdf_path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(format_vdf(tokens))
    import os
    os.replace(tmp, config_vdf_path)


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(f"Usage: {sys.argv[0]} <config.vdf> [tool_name]", file=sys.stderr)
        sys.exit(2)
    tool = sys.argv[2] if len(sys.argv) > 2 else "harmonydeck_proton"
    set_default_compat_tool(sys.argv[1], tool)
    print(f"Configured {sys.argv[1]} default CompatToolMapping[0] = {tool}")
