#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
bench.py —— lambda2 枚举性能基准。

测几类配置的逐层耗时、集合规模与内存，并可与冻结的 v1.0.0 参考实现对拍：

  default    约束模型 + 最小层剪枝（用户默认拿到的东西）
  keep-all   约束模型 + 不剪枝（= v1.0.0 的层语义，用来量“纯代码加速”）
  exact      无剪枝模型（取消 --limit / --exp-max，只留 --max-bits 护栏）
  reference  v1.0.0 原实现（仅作速度与结果一致性的对照）

用法：
  python bench/bench.py --max-n 8 --reference         # 与 v1.0.0 对拍并给加速比
  python bench/bench.py --max-n 10 --modes default,exact
  python bench/bench.py --max-n 9 --json results.json # 机器可读结果
  python bench/bench.py --verify                      # 逐层 self_verify（慢，但能抓错）

无需第三方依赖；--json 里的字段可直接贴进 README 的性能表。
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
sys.path.insert(0, os.path.join(ROOT, "tests"))

import lambda2  # noqa: E402


def mem_mib():
    """返回 (当前工作集 MiB, 峰值工作集 MiB)；拿不到时返回 (nan, nan)。"""
    if os.name == 'nt':
        try:  # pragma: no cover - 仅 Windows 走到
            import ctypes
            from ctypes import wintypes

            class PMC(ctypes.Structure):
                _fields_ = [
                    ("cb", wintypes.DWORD),
                    ("PageFaultCount", wintypes.DWORD),
                    ("PeakWorkingSetSize", ctypes.c_size_t),
                    ("WorkingSetSize", ctypes.c_size_t),
                    ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
                    ("QuotaPagedPoolUsage", ctypes.c_size_t),
                    ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
                    ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                    ("PagefileUsage", ctypes.c_size_t),
                    ("PeakPagefileUsage", ctypes.c_size_t),
                ]

            pmc = PMC()
            pmc.cb = ctypes.sizeof(PMC)
            k32 = ctypes.windll.kernel32
            k32.GetCurrentProcess.restype = ctypes.c_void_p
            handle = k32.GetCurrentProcess()
            for name in ('K32GetProcessMemoryInfo',      # Win7+ 首选（kernel32）
                         'K232GetProcessMemoryInfo',     # 8.1+ 别名
                         'GetProcessMemoryInfo'):        # 老 psapi
                try:
                    fn = getattr(k32, name, None) or getattr(ctypes.windll.psapi, name, None)
                except (OSError, AttributeError):
                    continue
                if fn is None:
                    continue
                fn.argtypes = [ctypes.c_void_p, ctypes.POINTER(PMC), wintypes.DWORD]
                fn.restype = wintypes.BOOL
                try:
                    if fn(handle, ctypes.byref(pmc), wintypes.DWORD(pmc.cb)):
                        return (pmc.WorkingSetSize / 2**20, pmc.PeakWorkingSetSize / 2**20)
                except OSError:
                    continue
        except Exception:
            pass
    try:
        import resource
        peak = resource.getrusage(resource.RUSAGE_SELF).ru_maxrss
        peak = peak / 2**20 if sys.platform == 'darwin' else peak / 1024
        return (peak, peak)
    except Exception:
        pass
    return (float('nan'), float('nan'))


MODES = {
    "default": dict(exact=False, keep_all=False),
    "keep-all": dict(exact=False, keep_all=True),
    "exact": dict(exact=True, keep_all=False),
}


def bench_mode(mode: str, max_n: int, limit: int, exp_max: int,
               max_bits, verify: bool, quiet: bool, jobs: int = 1) -> dict:
    kwargs = dict(MODES[mode])
    per_layer = []
    t_all = time.time()
    solver = lambda2.Solver(max_n=1, val_limit=limit, exp_max=exp_max,
                            max_bits=max_bits, use_cache=False, quiet=True,
                            auto_build=False, jobs=jobs, **kwargs)
    for n in range(1, max_n + 1):
        t0 = time.time()
        solver.deepen(n)
        dt = time.time() - t0
        cur, peak = mem_mib()
        row = {"n": n, "size": len(solver.layers[n]), "nodes": len(solver.pool),
               "seconds": round(dt, 3), "cumulative": round(time.time() - t_all, 2),
               "rss_mib": round(cur, 1), "peak_rss_mib": round(peak, 1)}
        if verify:
            tv = time.time()
            row["verified"] = solver.self_verify(n)
            row["verify_seconds"] = round(time.time() - tv, 2)
        per_layer.append(row)
        if not quiet:
            print(f"    n={n:<2} |S|={row['size']:>9} 节点={row['nodes']:>9} "
                  f"{row['seconds']:>7.2f}s 累计={row['cumulative']:>7.2f}s "
                  f"RSS={row['rss_mib']:>7.1f}MiB", file=sys.stderr)
    # build_seconds 只算枚举本身；total_seconds 还含 self_verify 等附加开销，
    # 与参考实现对比必须用前者，否则 --verify 会把“加速比”污染成假数字。
    return {"mode": mode, "total_seconds": round(time.time() - t_all, 2),
            "jobs": jobs,
            "build_seconds": round(sum(r["seconds"] for r in per_layer), 2),
            "skips": dict(solver.skips), "layers": per_layer}


def bench_reference(max_n: int, limit: int, exp_max: int, quiet: bool) -> dict:
    from reference_v1 import ReferenceSolver
    t0 = time.time()
    ref = ReferenceSolver(max_n=max_n, val_limit=limit, exp_max=exp_max)
    dt = time.time() - t0
    cur, peak = mem_mib()
    sizes = {n: len(ref.S[n]) for n in range(1, max_n + 1)}
    if not quiet:
        print(f"    v1.0.0  max_n={max_n}: {dt:.2f}s  RSS={cur:.1f}MiB", file=sys.stderr)
    return {"mode": "reference", "max_n": max_n, "total_seconds": round(dt, 2),
            "sizes": sizes, "rss_mib": round(cur, 1), "peak_rss_mib": round(peak, 1)}


def cross_check(mode_result: dict, ref_sizes: dict) -> list:
    """keep-all 层的规模应与 v1.0.0 一致（同 limit/exp_max 下），差异只应来自字面量修正。"""
    problems = []
    for row in mode_result["layers"]:
        n = row["n"]
        if n in ref_sizes and row["size"] != ref_sizes[n]:
            problems.append(f"n={n}: keep-all={row['size']} vs v1.0.0={ref_sizes[n]}"
                            f"（v1.0.0 因 limit 丢掉拼接字面量时，此差异属预期修正）")
    return problems


def main() -> None:
    lambda2._force_utf8()          # 必须在建解析器之前：--help 也要打印中文
    ap = argparse.ArgumentParser(description="lambda2 枚举性能基准")
    ap.add_argument("--max-n", type=int, default=8, help="被测深度（默认 8）")
    ap.add_argument("--modes", default="default,keep-all",
                    help="逗号分隔：default,keep-all,exact（默认 default,keep-all）")
    ap.add_argument("--limit", type=int, default=10**6, help="约束模型 --limit")
    ap.add_argument("--exp-max", type=int, default=20, help="约束模型 --exp-max")
    ap.add_argument("--max-bits", type=int, default=None, help="位长护栏")
    ap.add_argument("--reference", action="store_true",
                    help="额外跑 v1.0.0 对拍（慢，建议 --max-n ≤ 8）")
    ap.add_argument("--ref-max-n", type=int, default=None, help="对拍深度（默认同 --max-n）")
    ap.add_argument("--verify", action="store_true", help="每层做 self_verify")
    ap.add_argument("--jobs", type=int, default=1, help="并行进程数（测 --jobs 加速比）")
    ap.add_argument("--json", metavar="PATH", help="把结果写入 JSON 文件")
    ap.add_argument("--quiet", action="store_true", help="不打印逐层进度")
    args = ap.parse_args()

    modes = [m.strip() for m in args.modes.split(",") if m.strip()]
    unknown = [m for m in modes if m not in MODES]
    if unknown:
        ap.error(f"未知模式 {unknown}，可选：{', '.join(MODES)}")

    print(f"# lambda2 {lambda2.VERSION} 基准")
    print(f"平台 {platform.platform(terse=True)} / Python {platform.python_version()}\n")

    results = {"version": lambda2.VERSION, "python": platform.python_version(),
               "platform": platform.platform(), "limit": args.limit,
               "exp_max": args.exp_max, "max_bits": args.max_bits, "modes": {}}

    ref = None
    if args.reference:
        n_ref = args.ref_max_n or args.max_n
        print(f"## v1.0.0 参考实现（max_n={n_ref}, limit={args.limit}, "
              f"exp_max={args.exp_max}）")
        ref = bench_reference(n_ref, args.limit, args.exp_max, args.quiet)
        print(f"   耗时 {ref['total_seconds']}s\n")
        results["reference"] = ref

    for mode in modes:
        print(f"## {mode}（max_n={args.max_n}）")
        res = bench_mode(mode, args.max_n, args.limit, args.exp_max,
                         args.max_bits, args.verify, args.quiet, args.jobs)
        results["modes"][mode] = res
        print(f"   总耗时 {res['total_seconds']}s，护栏跳过 {res['skips']}\n")
        if ref is not None and mode == "keep-all":
            # 必须比同一深度：参考只跑到 ref_max_n，取新实现到该深度的累计耗时
            n_ref = ref["max_n"]
            same_depth = round(sum(r["seconds"] for r in res["layers"]
                                   if r["n"] <= n_ref), 2)
            if same_depth is None:
                print("   （参考深度超出被测深度，无法计算加速比）")
            else:
                speedup = ref["total_seconds"] / max(same_depth, 1e-9)
                print(f"   同深度 n={n_ref} 同语义（keep-all）加速比：{speedup:.1f}×"
                      f"（v1.0.0 {ref['total_seconds']}s → 新实现 {same_depth}s）")
                results["speedup"] = {"n": n_ref, "reference": ref["total_seconds"],
                                      "keep_all": same_depth,
                                      "factor": round(speedup, 2)}
            for note in cross_check(res, ref["sizes"]):
                print(f"   ⚠ {note}")
            print()

    if args.json:
        path = os.path.abspath(args.json)
        os.makedirs(os.path.dirname(path) or '.', exist_ok=True)
        with open(path, 'w', encoding='utf-8') as fh:
            json.dump(results, fh, ensure_ascii=False, indent=2)
        print(f"结果已写入 {path}")


if __name__ == "__main__":
    main()
