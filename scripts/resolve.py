#!/usr/bin/env python3
"""Resolve Alpine package dependencies from an APKINDEX file.

Usage: resolve.py APKINDEX pkg1 pkg2 ...
Prints "name version" lines in install order (deps first).
"""

import sys
from collections import OrderedDict


def parse_index(path):
    pkgs = OrderedDict()
    cur = {}
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            line = line.rstrip("\n")
            if not line:
                if cur.get("P"):
                    pkgs[cur["P"]] = cur
                cur = {}
                continue
            if len(line) < 2 or line[1] != ":":
                continue
            key, val = line[0], line[2:]
            if key in ("D", "p", "C", "i", "T"):  # list-ish fields repeat
                cur.setdefault(key, [])
                if key == "D" or key == "p":
                    cur[key].extend(val.split())
                else:
                    cur[key].append(val)
            else:
                cur[key] = val
    if cur.get("P"):
        pkgs[cur["P"]] = cur
    return pkgs


def providers(pkgs):
    """map virtual name -> real package name (prefer the real package of that name)"""
    virt = {}
    for name, pkg in pkgs.items():
        for prov in pkg.get("p", []):
            virt.setdefault(prov.split("=")[0], name)
    return virt


def resolve(pkgs, virt, roots):
    order = []
    seen = set()
    stack = list(roots)

    while stack:
        name = stack.pop()
        if name in seen:
            continue
        if name not in pkgs:
            real = virt.get(name)
            if real is None:
                sys.stderr.write("missing: %s\n" % name)
                continue
            name = real
            if name in seen:
                continue
        seen.add(name)
        order.append(name)
        for dep in pkgs[name].get("D", []):
            dep = dep.split(">=")[0].split("<=")[0].split("=")[0].split("~")[0]
            if dep and dep not in seen:
                stack.append(dep)
    return order


def main():
    if len(sys.argv) < 3:
        sys.stderr.write(__doc__)
        return 2
    pkgs = parse_index(sys.argv[1])
    virt = providers(pkgs)
    order = resolve(pkgs, virt, sys.argv[2:])
    for name in order:
        print("%s %s" % (name, pkgs[name]["V"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
