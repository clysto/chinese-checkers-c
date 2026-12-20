"""Generate the high-depth seed for expand_book.py in a fresh process per search."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess

# A ply is a single move by either player. Always store completed iterations.
PLIES = 10
MIN_DEPTH = 10
MAX_GAP = 9
BUDGETS = (120_000_000, 80_000_000, 32_000_000)


def transpose(p):
    return (p % 9) * 9 + p // 9


def reflected_move(move):
    return "-".join(str(transpose(int(p))) for p in move.split("-"))


def position(path, mirror=False):
    # Canonicalization uses actual squares, not the platform's rand() hashes.
    green = sum(1 << p for p in range(81) if p // 9 + p % 9 <= 3)
    red = sum(1 << (80 - p) for p in range(81) if green >> p & 1)
    boards = [red, green]
    for i, move in enumerate(path):
        src, dst = map(int, move.split("-"))
        if mirror:
            src, dst = transpose(src), transpose(dst)
        boards[i % 2] ^= (1 << src) | (1 << dst)
    return tuple(boards)


def forward_jump(move):
    src, dst = map(int, move.split("-"))
    return src // 9 + src % 9 - dst // 9 - dst % 9 >= 2


def run_search(path, budget):
    name = ("_".join(path) or "root") + f"-{budget}.txt"
    cache = args.cache / name if args.cache else None
    if cache and cache.exists():
        text = cache.read_text()
    else:
        text = subprocess.check_output([args.engine, str(budget), *path], text=True)
        if cache:
            cache.write_text(text)
    legal, analysis = text.splitlines()
    best, depth, score, nodes = analysis.split()
    if best not in legal.split() or int(depth) < 1:
        raise ValueError(f"Invalid analysis for {path}")
    return legal.split(), best, int(depth), int(score), int(nodes)


def analyse(path):
    result = run_search(path, BUDGETS[min(len(path), 2)])
    if result[2] < MIN_DEPTH:
        result = run_search(path, f"d{MIN_DEPTH}")
        if result[2] < MIN_DEPTH:
            raise ValueError(f"Insufficient depth for {path}")
    return result


def build(pool):
    # Cover every pair of opening moves, including play against either colour.
    # After that follow best play for every possible first move by the human.
    rows = {}
    frontier = [()]
    main = {()}
    for ply in range(PLIES):
        unique = {}
        principal = set()
        for path in frontier:
            key = min(position(path), position(path, True))
            representative = unique.setdefault(key, path)
            if path in main:
                principal.add(representative)
        paths = list(unique.values())
        print(f"ply {ply}: analysing {len(paths)} positions", flush=True)
        layer = dict(zip(paths, pool.map(analyse, paths)))
        rows.update(layer)
        frontier = []
        main = set()
        for path, (legal, best, *_) in layer.items():
            if ply < 2:
                for move in legal:
                    child = path + (move,)
                    frontier.append(child)
                    first = rows[()][1]
                    if ply == 0 or path[0] in (first, reflected_move(first)) or move == best:
                        main.add(child)
            elif path in principal:
                # Also answer alternative forward jumps after our first reply as green.
                child = path + (best,)
                frontier.append(child)
                main.add(child)
                if ply == 2 and path[1] == rows[path[:1]][1]:
                    frontier.extend(path + (m,) for m in legal if forward_jump(m))
    return rows


def bitboard(value):
    return f"BB(0x{value >> 64:05x}, 0x{value & ((1 << 64) - 1):016x})"


def deepen(rows, pool):
    # Shortlist close replies using the node-budget searches. Compare them at
    # the same depth before deciding whether to allow a choice.
    targets = {}
    for path, (legal, best, depth, _, _) in rows.items():
        if len(path) != 1:
            continue
        if depth < 14:
            targets[path] = 14
        scores = {m: -rows[path + (m,)][3] for m in legal}
        cutoff = max(scores.values()) - 15
        for m, score in scores.items():
            child = path + (m,)
            if (m == best or score >= cutoff) and rows[child][2] < 13:
                targets[child] = 13
    print(f"Checking {len(targets)} positions at fixed depth", flush=True)
    results = pool.map(lambda path: run_search(path, f"d{targets[path]}"), targets)
    for path, result in zip(targets, results):
        if result[2] < targets[path]:
            raise ValueError(f"Incomplete comparison for {path}")
        rows[path] = result


def key(path):
    return len(path), min(position(path), position(path, True))


def alternatives(rows):
    index = {key(p): row for p, row in rows.items() if len(p) <= 3}
    choices = {}
    for path, (legal, best, depth, score, _) in rows.items():
        if len(path) >= 3:
            continue
        primary = index.get(key(path + (best,)))
        if not primary or primary[2:4] != (depth - 1, -score):
            continue
        for move in legal:
            if move == best:
                continue
            reply = index.get(key(path + (move,)))
            if not reply or reply[2] != depth - 1:
                continue
            gap = score + reply[3]
            if 0 <= gap <= MAX_GAP and (path not in choices or gap < choices[path][1]):
                choices[path] = move, gap
    return choices


def extend_lines(rows, choices, pool):
    # Fill in every new main line, including continuations of the new replies.
    known = {key(path): path for path in rows}
    first = rows[()][1]
    lines = []
    for path, (_, best, *_) in rows.items():
        if len(path) != 2:
            continue
        start = path[:1]
        if (path[0] in (first, reflected_move(first)) or path[1] == rows[start][1]
                or (start in choices and path[1] == choices[start][0])):
            lines.append(path + (best,))
        if path in choices:
            lines.append(path + (choices[path][0],))
    for ply in range(3, PLIES):
        paths = dict.fromkeys(known.setdefault(key(p), p) for p in lines)
        extra = [p for p in paths if p not in rows]
        print(f"ply {ply}: extending {len(extra)} positions", flush=True)
        rows.update(zip(extra, pool.map(analyse, extra)))
        lines = [p + (rows[p][1],) for p in paths]


def c_move(move):
    return "{" + move.replace("-", ", ") + "}" if move else "{-1, -1}"


def emit(rows, choices):
    lines = ["/* Generated by tools/generate_book.py. Each row contains the ply, red and green",
             " * bitboards, best move, alternative, score gap, depth and side-to-move score. */"]
    for path in sorted(rows, key=lambda p: (len(p), position(p))):
        _, move, depth, score, _ = rows[path]
        alt, gap = choices.get(path, (None, 0))
        red, green = position(path)
        lines.append(f"  {{{len(path)}, {bitboard(red)}, {bitboard(green)}, "
                     f"{c_move(move)}, {c_move(alt)}, {gap}, {depth}, {score}}},")
    args.output.write_text("\n".join(lines) + "\n")
    depths = [r[2] for r in rows.values()]
    print(f"{len(rows)} positions, {len(choices)} with alternatives, depth {min(depths)}..{max(depths)}, "
          f"{sum(r[4] for r in rows.values()):,} nodes")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engine", type=Path, help="path to checkers_bookgen")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--cache", type=Path, help="use a fresh directory after changing the engine")
    parser.add_argument("--output", type=Path, default=Path("tools/opening_seed.inc"))
    args = parser.parse_args()
    if args.cache:
        args.cache.mkdir(parents=True, exist_ok=True)
    with ThreadPoolExecutor(args.jobs) as pool:
        rows = build(pool)
        deepen(rows, pool)
        choices = alternatives(rows)
        for path, (move, gap) in choices.items():
            print(path, rows[path][1], move, "gap", gap, flush=True)
        extend_lines(rows, choices, pool)
        emit(rows, choices)
