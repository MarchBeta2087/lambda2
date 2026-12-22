#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
compare_render.py —— 与冻结的 v1.0.0 参考实现逐值对拍。

回答两个问题：
  1. 层集合是否一致（同 limit / exp_max 下，--keep-all 应等于 v1.0.0 的 S_n，
     差异只应来自「拼接字面量不再被 limit 吃掉」这一处修正）；
  2. 最短渲染是否劣化（期望：更长 = 0，且相当一部分值变短）。

用法：
  python bench/compare_render.py --max-n 6
  python bench/compare_render.py --max-n 8 --limit 1000000000 --exp-max 25 --list 20

退出码：发现任何「比 v1.0.0 更长」的值即返回 1（可直接进 CI）。
"""

from __future__ import annotations

import argparse
import os
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
sys.path.insert(0, os.path.join(ROOT, "tests"))

import lambda2                                   # noqa: E402
from reference_v1 import ReferenceSolver         # noqa: E402


def main() -> int:
    lambda2._force_utf8()          # 必须在建解析器之前：--help 也要打印中文
    ap = argparse.ArgumentParser(description="新实现 vs v1.0.0 逐值对拍")
    ap.add_argument("--max-n", type=int, default=6)
    ap.add_argument("--limit", type=int, default=10**9,
                    help="默认取大值，避开字面量修正带来的已知差异")
    ap.add_argument("--exp-max", type=int, default=25)
    ap.add_argument("--list", type=int, default=10, dest="show",
                    help="最多列出多少条差异样本")
    args = ap.parse_args()

    t0 = time.time()
    ref = ReferenceSolver(max_n=args.max_n, val_limit=args.limit,
                          exp_max=args.exp_max)
    t_ref = time.time() - t0
    t0 = time.time()
    keep = lambda2.Solver(max_n=args.max_n, val_limit=args.limit,
                          exp_max=args.exp_max, keep_all=True,
                          use_cache=False, quiet=True)
    t_keep = time.time() - t0

    shorter = equal = longer = 0
    missing = set()
    extra = set()
    samples = []
    for k in range(1, args.max_n + 1):
        rv, nv = set(ref.S[k]), set(keep.layers[k])
        missing |= {(k, v) for v in rv - nv}
        extra |= {(k, v) for v in nv - rv}
        for v in rv & nv:
            a = ref.best_len(k, v)
            b = len(keep.expr(keep.layers[k][v]))
            if b < a:
                shorter += 1
            elif b == a:
                equal += 1
            else:
                longer += 1
                samples.append((b - a, k, v, lambda2.render(ref.T[k][v]),
                                keep.expr(keep.layers[k][v])))
    samples.sort(reverse=True)

    print(f"n ≤ {args.max_n}（limit={args.limit}, exp_max={args.exp_max}）")
    print(f"  耗时：v1.0.0 {t_ref:.2f}s  v1.1.0 {t_keep:.2f}s"
          f"（{t_ref / max(t_keep, 1e-9):.1f}×）")
    print(f"  最短渲染：更短 {shorter}，等长 {equal}，更长 {longer}")
    print(f"  层集合：v1.1.0 独有 {len(extra)}（应为拼接字面量修正），"
          f"v1.0.0 独有 {len(missing)}（应为 0）")
    for d, k, v, a, b in samples[:args.show]:
        print(f"    +{d} n={k} {v}: v1.0.0 `{a}` → 新 `{b}`")
    for k, v in sorted(extra, key=lambda t: (t[0], abs(t[1])))[:args.show]:
        print(f"    新增 n={k} {v} = {keep.expr(keep.layers[k][v])}")
    for k, v in sorted(missing, key=lambda t: (t[0], abs(t[1])))[:args.show]:
        print(f"    丢失 n={k} {v}（v1.0.0 有，新实现没有）")
    return 1 if (longer or missing) else 0


if __name__ == "__main__":
    raise SystemExit(main())
