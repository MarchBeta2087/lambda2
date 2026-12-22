#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
lambda2.py —— λ₂(x)：用 +、−、×、÷、乘方 以及数字拼接（22、222、…）表示 x
所需的最少 "2" 的个数。

规则约定（与定义 λ₂ 时一致）：
  * 每个 "2" 计数 1 次；拼接出的 22、222… 按位数计数；
  * 括号可任意使用；五种运算：加、减、乘、除、乘方；
  * 乘方的指数限制为绝对值 ≤ exp_max 的整数（防止 2^2^2^… 爆炸）；
  * 绝对值超过 val_limit 的中间结果会被丢弃。对不超过 val_limit 的目标，
    在 max_n 以内的结果是【严格最优】的（对 n 个 2 的全部二叉拆分做完全
    枚举，不是启发式搜索）。

用法示例：
  python3 lambda2.py 11              # 单个数（支持分数与负数，如 3/2、-7）
  python3 lambda2.py 0 30            # 打印区间表
  python3 lambda2.py --max-n 8 100   # 加大搜索深度（更慢）
  python3 lambda2.py --show-set 3    # 列出恰好 3 个 2 能表示的所有数

许可证：MIT（见 LICENSE 文件）。
"""

from __future__ import annotations

import argparse
import os
import pickle
import sys
import tempfile
import time
from fractions import Fraction

VERSION = "1.0.0"

# 渲染括号用的运算符优先级
PREC = {'+': 1, '-': 1, '*': 2, '/': 2, '^': 3}


def render(t) -> str:
    """把表达式树渲染成带最少括号的字符串。叶子 ('v', 文本)，内部节点 (op, 左, 右)。"""
    if t[0] == 'v':
        return t[1]
    op, l, r = t
    p = PREC[op]
    ls, rs = render(l), render(r)
    if l[0] != 'v':
        lp = PREC[l[0]]
        if lp < p or (op == '^' and lp == p):
            ls = '(' + ls + ')'
    if r[0] != 'v':
        rp = PREC[r[0]]
        if rp < p or (rp == p and op != '^'):
            rs = '(' + rs + ')'
    return ls + op + rs


def evaluate(t) -> Fraction:
    if t[0] == 'v':
        return Fraction(t[1])
    op, l, r = t
    a, b = evaluate(l), evaluate(r)
    if op == '+':
        return a + b
    if op == '-':
        return a - b
    if op == '*':
        return a * b
    if op == '/':
        return a / b
    # '^'
    if b.denominator != 1:
        raise ValueError("非整数指数")
    return a ** b.numerator


class Solver:
    """完全枚举 S_n = 恰好 n 个 2 可表示的数集，并记录最优表达式树。"""

    def __init__(self, max_n: int = 7, val_limit: int = 10**6,
                 exp_max: int = 20, use_cache: bool = True):
        self.max_n = max_n
        self.val_limit = val_limit
        self.exp_max = exp_max
        self.S: list = [None] * (max_n + 1)
        self.T: list = [None] * (max_n + 1)
        if not (use_cache and self._load_cache()):
            t0 = time.time()
            self.S[1] = {Fraction(2)}
            self.T[1] = {Fraction(2): ('v', '2')}
            for n in range(2, max_n + 1):
                self._build_layer(n)
                print(f"  [枚举] n={n}: |S_{n}| = {len(self.S[n])} "
                      f"（累计 {time.time() - t0:.1f} 秒）", file=sys.stderr)
            if use_cache:
                self._save_cache()

    # ---------- 缓存 ----------

    def _cache_path(self) -> str:
        return os.path.join(tempfile.gettempdir(),
                            f"lambda2_cache_v{VERSION}.pkl")

    def _cache_meta(self):
        return {"version": VERSION, "max_n": self.max_n,
                "val_limit": self.val_limit, "exp_max": self.exp_max}

    def _load_cache(self) -> bool:
        try:
            with open(self._cache_path(), 'rb') as fh:
                payload = pickle.load(fh)
            if payload.get("meta") != self._cache_meta():
                return False
            self.S, self.T = payload["S"], payload["T"]
            return True
        except Exception:
            return False

    def _save_cache(self) -> None:
        try:
            with open(self._cache_path(), 'wb') as fh:
                pickle.dump({"meta": self._cache_meta(),
                             "S": self.S, "T": self.T}, fh,
                            protocol=pickle.HIGHEST_PROTOCOL)
        except Exception:
            pass

    @staticmethod
    def clear_cache() -> None:
        path = os.path.join(tempfile.gettempdir(),
                            f"lambda2_cache_v{VERSION}.pkl")
        if os.path.exists(path):
            os.remove(path)

    # ---------- 枚举核心 ----------

    def _consider(self, n: int, v: Fraction, tree) -> None:
        """把值 v 登记进 S_n；已有同值时保留渲染后更短的式子。"""
        old = self.T[n].get(v)
        if old is not None:
            if len(render(tree)) < len(render(old)):
                self.T[n][v] = tree
            return
        if abs(v) > self.val_limit:
            return
        self.S[n].add(v)
        self.T[n][v] = tree

    def _pow_ok(self, base: Fraction, e: int) -> bool:
        if e == 0:
            return base != 0
        if e < 0 and base == 0:
            return False
        ae = abs(e)
        # 粗粒度位长上界，挡住天文数字（2^80 ≈ 10^24，远高于 val_limit）
        return (base.numerator.bit_length() * ae <= 80
                and base.denominator.bit_length() * ae <= 80)

    def _consider_pow(self, n, base, expo, t_base, t_expo) -> None:
        if expo.denominator != 1:
            return
        e = expo.numerator
        if abs(e) > self.exp_max or not self._pow_ok(base, e):
            return
        self._consider(n, base ** e, ('^', t_base, t_expo))

    def _build_layer(self, n: int) -> None:
        self.S[n] = set()
        self.T[n] = {}
        # 拼接：n 个 2 连写
        cat = int('2' * n)
        if cat <= self.val_limit:
            self.S[n].add(Fraction(cat))
            self.T[n][Fraction(cat)] = ('v', '2' * n)
        for i in range(1, n // 2 + 1):
            j = n - i
            same = (i == j)
            for a in self.S[i]:
                ta = self.T[i][a]
                for b in self.S[j]:
                    tb = self.T[j][b]
                    self._consider(n, a + b, ('+', ta, tb))
                    self._consider(n, a * b, ('*', ta, tb))
                    self._consider(n, a - b, ('-', ta, tb))
                    if b != 0:
                        self._consider(n, a / b, ('/', ta, tb))
                    self._consider_pow(n, a, b, ta, tb)
                    if not same:
                        # 交换方向：减法、除法、乘方需要；加法和乘法也补上，
                        # 以便保留 2+2+2、22+2/2+2 这类更自然的左结合式子
                        self._consider(n, b + a, ('+', tb, ta))
                        self._consider(n, b * a, ('*', tb, ta))
                        self._consider(n, b - a, ('-', tb, ta))
                        if a != 0:
                            self._consider(n, b / a, ('/', tb, ta))
                        self._consider_pow(n, b, a, tb, ta)

    # ---------- 查询 ----------

    def solve(self, x: Fraction):
        """返回 (n, 表达式树)；找不到返回 None。"""
        x = Fraction(x)
        for n in range(1, self.max_n + 1):
            if x in self.S[n]:
                return n, self.T[n][x]
        return None

    def set_members(self, n: int):
        return sorted(self.S[n], key=lambda v: (float(v), v.denominator))


def parse_number(s: str) -> Fraction:
    try:
        return Fraction(s)
    except Exception:
        raise argparse.ArgumentTypeError(f"无法解析数字: {s!r}（支持整数、分数如 3/2、小数、负数）")


def main() -> None:
    ap = argparse.ArgumentParser(
        description="λ₂(x)：用 +、−、×、÷、乘方与拼接（22、222…）表示 x 所需的最少 2 的个数。",
        epilog="示例：python3 lambda2.py 11 | python3 lambda2.py 0 30 | "
               "python3 lambda2.py --show-set 3",
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("x", nargs="?", type=parse_number, help="目标数（默认 0）")
    ap.add_argument("y", nargs="?", type=parse_number, help="区间右端（可选，打印区间表）")
    ap.add_argument("--max-n", type=int, default=7, help="搜索的 2 的个数上限（默认 7；8 开始明显变慢）")
    ap.add_argument("--limit", type=int, default=10**6, help="中间结果绝对值上限（默认 1000000）")
    ap.add_argument("--exp-max", type=int, default=20, help="乘方指数绝对值上限（默认 20）")
    ap.add_argument("--no-cache", action="store_true", help="不使用磁盘缓存")
    ap.add_argument("--clear-cache", action="store_true", help="清除磁盘缓存后退出")
    ap.add_argument("--show-set", type=int, metavar="N", help="列出恰好 N 个 2 能表示的所有数")
    args = ap.parse_args()

    if args.clear_cache:
        Solver.clear_cache()
        print("缓存已清除。")
        return

    solver = Solver(max_n=args.max_n, val_limit=args.limit,
                    exp_max=args.exp_max, use_cache=not args.no_cache)

    if args.show_set is not None:
        n = args.show_set
        if not (1 <= n <= solver.max_n):
            ap.error(f"--show-set 需要在 1 到 --max-n={args.max_n} 之间")
        print(f"S_{n}（恰好 {n} 个 2 能表示的所有数，共 {len(solver.S[n])} 个）：")
        for v in solver.set_members(n):
            print(f"  {render(solver.T[n][v]):>24} = {v}")
        return

    if args.y is not None:
        lo, hi = args.x or Fraction(0), args.y
        lo, hi = min(lo, hi), max(lo, hi)
        print(f"{'x':>6} | {'λ₂(x)':>5} | 最优表示")
        print("-" * 40)
        x = lo
        while x <= hi:
            r = solver.solve(x)
            xs = str(x)
            if r is None:
                print(f"{xs:>6} | >{args.max_n:<4} | （可加 --max-n 加大搜索）")
            else:
                n, tree = r
                print(f"{xs:>6} | {n:>5} | {render(tree)}")
            x += 1
        return

    x = args.x if args.x is not None else Fraction(11)
    r = solver.solve(x)
    if r is None:
        print(f"在 n ≤ {args.max_n} 内找不到 {x} 的表示，即 λ₂({x}) > {args.max_n}。"
              f"可以试试 --max-n {args.max_n + 1}（会慢不少）。")
        return
    n, tree = r
    s = render(tree)
    check = evaluate(tree)
    ok = "✓" if check == x else f"✗（算出 {check}，有 bug！）"
    print(f"λ₂({x}) = {n}")
    print(f"最优表示：{s}")
    print(f"校验：{s} = {check} {ok}（共使用 {n} 个 2）")


if __name__ == "__main__":
    main()

