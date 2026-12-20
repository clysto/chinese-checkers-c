"""Expand both colours' human responses without changing any seeded AI decisions.

Run from the project root, e.g. python3 tools/expand_book.py build/checkers_bookgen
--jobs 16 --out analysis. Rerun the same command to resume. The seed stays
separate from src/opening_data.inc so a new depth can recompute the expansion.
Output is ordered by (ply, red, green) for binary search.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass
from functools import lru_cache
import hashlib
from pathlib import Path
import re
from subprocess import check_output
from time import monotonic, strftime

from generate_book import bitboard, c_move, position, reflected_move, transpose


@dataclass(frozen=True)
class Row:
    ply: int
    red: int
    green: int
    move: str
    alt: str | None
    gap: int
    depth: int
    score: int

    def line(self):
        return (f"  {{{self.ply}, {bitboard(self.red)}, {bitboard(self.green)}, "
                f"{c_move(self.move)}, {c_move(self.alt)}, {self.gap}, {self.depth}, {self.score}}},")


def mirror(bits):
    return sum(1 << transpose(i) for i in range(81) if bits >> i & 1)


def read_seed(source):
    rows = {}
    for line in source.read_text().splitlines():
        if not line.lstrip().startswith('{'):
            continue
        ply, rh, rl, gh, gl, src, dst, a, b, gap, depth, score = (
            int(n, 0) for n in re.findall(r'0x[0-9a-f]+|-?\d+', line))
        red, green = rh << 64 | rl, gh << 64 | gl
        row = Row(ply, red, green, f'{src}-{dst}', None if a < 0 else f'{a}-{b}', gap, depth, score)
        k = ply, min((red, green), (mirror(red), mirror(green)))
        if k in rows or row.line() != line:
            raise ValueError(f"Invalid or duplicate seed: {line}")
        rows[k] = row
    if (0, position(())) not in rows:
        raise ValueError("Missing initial position")
    return rows


@lru_cache(None)
def board(path):
    return position(path)


@lru_cache(None)
def key(path):
    return len(path), min(board(path), position(path, True))


def repeats(path):
    # opening_lookup rejects the second occurrence of any position.
    return any(board(path[:i]) == board(path) for i in range(len(path) - 2, -1, -2))


def atomic_write(path, text):
    tmp = path.with_suffix(path.suffix + '.tmp')
    tmp.write_text(text)
    tmp.replace(path)


def duration(seconds):
    minutes, seconds = divmod(int(seconds), 60)
    return f'{minutes // 60:02d}:{minutes % 60:02d}:{seconds:02d}'


class Expansion:
    def __init__(self, args):
        self.args = args
        self.rows = read_seed(args.seed)
        self.seed_count = len(self.rows)
        self.nodes = 0
        self.started = monotonic()
        self.legal = {}
        # Keep each depth separate. A deeper run of the same executable can
        # optionally supply finished positions without changing either cache.
        tag = hashlib.sha256(args.engine.read_bytes()).hexdigest()[:16]
        self.cache = args.out / f'cache-{tag}-d{args.depth}'
        if args.reuse_cache:
            found = re.fullmatch(f'cache-{tag}-d([0-9]+)', args.reuse_cache.name)
            if not args.reuse_cache.is_dir() or not found or not args.depth < int(found[1]) <= 24:
                raise ValueError('Expected a deeper cache from the same engine')
            self.reuse_depth = int(found[1])
        self.cache.mkdir(parents=True, exist_ok=True)

    def analyse(self, path):
        cache = self.cache / ('_'.join(path) + '.txt')
        expected = self.args.depth
        if self.args.reuse_cache:
            deeper = self.args.reuse_cache / cache.name
            if deeper.is_file():
                cache, expected = deeper, self.reuse_depth
        hit = cache.exists()
        if hit:
            text = cache.read_text()
        else:
            text = check_output([self.args.engine, f'd{self.args.depth}', *path], text=True)
        legal, result = text.splitlines()
        best, depth, score, nodes = result.split()
        if best not in legal.split() or int(depth) != expected or int(nodes) < 1:
            raise ValueError(f"Invalid analysis: {path} {result}")
        if not hit:
            atomic_write(cache, text)
        row = Row(len(path), *board(path), best, None, 0, int(depth), int(score))
        return row, legal.split(), int(nodes), hit

    def fill(self, pool, label, paths):
        unique = {}
        for path in paths:
            if key(path) not in self.rows:
                unique.setdefault(key(path), path)
        total = len(unique)
        print(f'\n{label} | new positions {total:,} | book {len(self.rows):,}', flush=True)
        if not total:
            return
        start = last = monotonic()
        tasks = {pool.submit(self.analyse, p): p for p in unique.values()}
        cached = 0
        for done, future in enumerate(as_completed(tasks), 1):
            path = tasks[future]
            row, moves, nodes, hit = future.result()
            self.rows[key(path)] = row
            self.legal[path] = moves
            self.nodes += nodes
            cached += int(hit)
            now = monotonic()
            if done == total or done == 1 or now - last >= 15:
                rate = (done - cached) / max(now - start, .001)
                eta = duration((total - done) / rate) if rate else '--:--:--'
                print(f'{strftime("%H:%M:%S")} {label} {done:,}/{total:,} ({done/total:.1%}) '
                      f'cached {cached:,} | {rate*60:.1f} pos/min | stage ETA {eta} | '
                      f'total {len(self.rows):,} | elapsed {duration(now-self.started)}', flush=True)
                last = now

    def replies(self, path):
        row = self.rows[key(path)]
        flip = (row.red, row.green) != board(path)
        for move in (row.move, row.alt):
            if move:
                yield reflected_move(move) if flip else move

    def children(self, path):
        if path not in self.legal:
            self.legal[path] = check_output([self.args.engine, '0', *path], text=True).split()
        return [path + (m,) for m in self.legal[path] if not repeats(path + (m,))]

    def write(self, filename):
        rows = sorted(self.rows.values(), key=lambda r: (r.ply, r.red, r.green))
        text = ['/* Generated by tools/expand_book.py. Each row contains the ply, red and green',
                ' * bitboards, best move, alternative, score gap, depth and side-to-move score. */']
        atomic_write(self.args.out / filename, '\n'.join(text + [r.line() for r in rows]) + '\n')

    def build(self, pool):
        print(f'Seed {self.seed_count} | depth {self.args.depth} | workers {self.args.jobs} | '
              f'width {self.args.width} | cache {self.cache}', flush=True)
        # Both possible AI colours. A true flag marks lines eligible for the
        # deeper beam. Canonical transpositions inherit the stronger flag.
        front = [{(): True}, {(move,): True for move in self.replies(())}]
        for turn in range(1, 6):
            for human in (0, 1):
                label = f'{"Red" if not human else "Green"} human #{turn}'
                paths = front[human]
                self.fill(pool, label + ' setup', paths)
                if human and turn == 5:  # The original ten-ply horizon.
                    continue
                groups = {p: self.children(p) for p in paths}
                self.fill(pool, label + ' replies', (p for group in groups.values() for p in group))
                self.write('checkpoint.inc')
                if turn == 5:
                    continue
                next_layer = {}
                for parent, candidates in groups.items():
                    if turn >= 3 and not paths[parent]:
                        continue
                    # Smaller score for the AI means a better human move.
                    # Rank only to allocate DEEPER coverage, never to change
                    # the AI's choice. Always carry the seeded main move too.
                    ranked = sorted(candidates, key=lambda p: (self.rows[key(p)].score, p))
                    preferred = set(ranked[:self.args.width])
                    preferred.update(parent + (m,) for m in self.replies(parent))
                    for child in candidates:
                        strong = turn == 1 or child in preferred
                        if turn >= 3 and not strong:
                            continue
                        for reply in self.replies(child):
                            path = child + (reply,)
                            if repeats(path):
                                continue
                            k = key(path)
                            if k not in next_layer or strong:
                                next_layer[k] = path, strong
                front[human] = dict(next_layer.values())
        self.write('opening_data.inc')
        for ply in range(10):
            layer = [r for r in self.rows.values() if r.ply == ply]
            print(f'ply {ply}: {len(layer):,} canonical positions, min depth {min(r.depth for r in layer)}')
        print(f'Generated {len(self.rows):,} rows ({self.seed_count} original), '
              f'{self.nodes:,} nodes, elapsed {duration(monotonic()-self.started)}', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('engine', type=Path)
    parser.add_argument('--seed', type=Path, default=Path('tools/opening_seed.inc'))
    parser.add_argument('--out', type=Path, default=Path('build/book-expanded'))
    parser.add_argument('--jobs', type=int, default=4)
    parser.add_argument('--depth', type=int, default=8)
    parser.add_argument('--reuse-cache', type=Path, help='read-only cache from a deeper run')
    parser.add_argument('--width', type=int, default=2, help='deeper continuations per human turn')
    args = parser.parse_args()
    if args.jobs < 1 or not 8 <= args.depth <= 24 or args.width < 1:
        parser.error('positive jobs and width, depth 8..24 required')
    if args.seed.resolve() == (args.out / 'opening_data.inc').resolve():
        parser.error('output would overwrite the input book')
    with ThreadPoolExecutor(args.jobs) as pool:
        Expansion(args).build(pool)
