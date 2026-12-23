"""Deepest stack chain from a root, from GCC -fcallgraph-info=su files (VCG), and the big frames on the way.

  python chains.py <all.ci> <root-substring> [<root-substring> ...]

Frames are each function's static stack usage as GCC reports it; dynamic (alloca, VLA) frames are marked.
Indirect calls (virtual functions, function pointers) can't be followed: a chain through one is a lower bound.
"""
import re
import sys
from collections import defaultdict

NODE = re.compile(r'node: \{ title: "([^"]*)" label: "([^"]*)"')
EDGE = re.compile(r'edge: \{ sourcename: "([^"]*)" targetname: "([^"]*)"')
BYTES = re.compile(r'(\d+) bytes \((static|dynamic[^)]*)\)')


def key(title):
    # "path/file.cpp:_Zmangled" for a function defined in that file, "_Zmangled" for a call to another file's.
    return title.rsplit(":", 1)[-1] if title.startswith("/") else title


def load(path):
    frames, names, dynamic, edges = {}, {}, set(), defaultdict(set)
    with open(path, encoding="utf-8", errors="replace") as handle:
        for line in handle:
            node = NODE.search(line)
            if node:
                title, label = node.groups()
                title = key(title)
                parts = label.split("\\n")
                names.setdefault(title, parts[0])
                size = BYTES.search(label)
                if size:
                    frames[title] = max(frames.get(title, 0), int(size.group(1)))
                    if size.group(2) != "static":
                        dynamic.add(title)
                continue
            edge = EDGE.search(line)
            if edge:
                edges[key(edge.group(1))].add(key(edge.group(2)))
    return frames, names, dynamic, edges


def deepest(root, frames, edges):
    best = {}
    on_path = set()

    def walk(node):
        if node in best:
            return best[node]
        if node in on_path:
            return (0, [])
        on_path.add(node)
        tail = (0, [])
        for child in edges.get(node, ()):
            candidate = walk(child)
            if candidate[0] > tail[0]:
                tail = candidate
        on_path.discard(node)
        result = (frames.get(node, 0) + tail[0], [node] + tail[1])
        best[node] = result
        return result

    return walk(root)


def reachable(root, edges):
    seen, stack = set(), [root]
    while stack:
        node = stack.pop()
        if node in seen:
            continue
        seen.add(node)
        stack.extend(edges.get(node, ()))
    return seen


def main():
    path, wanted = sys.argv[1], sys.argv[2:]
    frames, names, dynamic, edges = load(path)
    for want in wanted:
        roots = [t for t, n in names.items() if n == want or t == want]
        if not roots:
            print(f"{want}: not found")
            continue
        root = max(roots, key=lambda t: deepest(t, frames, edges)[0])
        total, chain = deepest(root, frames, edges)
        print(f"{want}: {total} bytes")
        for node in chain:
            mark = " (dynamic)" if node in dynamic else ""
            print(f"    {frames.get(node, 0):6d}  {names.get(node, node)[:110]}{mark}")
        big = sorted(((frames.get(n, 0), names.get(n, n)) for n in reachable(root, edges) if frames.get(n, 0) > 1024),
                     reverse=True)
        print(f"  frames over 1 KB reachable: {len(big)}")
        for size, name in big:
            print(f"    {size:6d}  {name[:110]}")


if __name__ == "__main__":
    main()
