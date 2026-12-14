#!/usr/bin/env python3
"""A flame graph as SVG from `perf script` output on stdin: flame.py <title> < stacks > out.svg"""
import re, sys
from html import escape

WIDTH, ROW = 1200, 17


def stacks():
    frames = []
    for line in sys.stdin:
        if not line.strip():
            if frames: yield frames[::-1]
            frames = []
        elif line[0] in " \t":
            address, rest = line.split(None, 1)
            symbol, _, dso = rest.rstrip().rpartition(" (")
            name = re.sub(r"\(.*|<.*", "", symbol.split("+0x")[0]).strip() or symbol[:60]
            if address.startswith("ffff"): name = "[kernel]"  # no kernel symbols without root
            elif name == "[unknown]": name = f"[{dso.rstrip(')').rsplit('/', 1)[-1]}]"
            if not (frames and name == "[kernel]" == frames[-1]): frames.append(name)
    if frames: yield frames[::-1]


def main():
    root = {"n": 0, "kids": {}}
    for stack in stacks():
        node = root
        node["n"] += 1
        for name in stack:
            node = node["kids"].setdefault(name, {"n": 0, "kids": {}})
            node["n"] += 1
    total, boxes, deepest = root["n"], [], [0]

    def draw(node, x, depth):
        for name, kid in sorted(node["kids"].items()):
            w = WIDTH * kid["n"] / total
            if w >= 1:
                deepest[0] = max(deepest[0], depth)
                color = "#b4b2aa" if name.startswith("[kernel") else "#2a78d6" if "ieum::" in name else "#e3a857"
                text = escape(name.replace("ieum::itda::", ""))
                label = f'<text x="{x + 3:.1f}" y="{{y}}">{escape(name.replace("ieum::itda::", "")[: int(w / 6.5)])}</text>' if w > 30 else ""
                boxes.append((depth, f'<g><title>{text}: {100 * kid["n"] / total:.2f}%</title><rect x="{x:.1f}" y="{{top}}" width="{w - 0.5:.1f}" height="{ROW - 1}" fill="{color}"/>{label}</g>'))
                draw(kid, x, depth + 1)
            x += w

    draw(root, 0, 0)
    height = 40 + ROW * (deepest[0] + 1)
    print(f'<svg xmlns="http://www.w3.org/2000/svg" width="{WIDTH}" height="{height}" font-family="sans-serif" font-size="11" fill="#0b0b0b">')
    print(f'<rect width="100%" height="100%" fill="#fcfcfb"/><text x="6" y="18" font-size="14">{escape(sys.argv[1])} (파랑 itda, 회색 커널, 주황 그 밖. 폭은 CPU 시간)</text>')
    for depth, box in boxes:
        top = height - ROW * (depth + 1) - 4
        print(box.replace("{top}", str(top)).replace("{y}", str(top + 12)))
    print("</svg>")


if __name__ == "__main__": main()
