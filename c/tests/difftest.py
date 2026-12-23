#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""difftest.py —— C 版与 Python 版的逐字节差分对拍。

两侧同为「无缓存 + quiet」运行同一批命令行场景，stdout 全量比对：
  * --show-set N（默认 / --keep-all / --exact 三种模型）
  * 单值、区间表、--json、--self-verify、护栏警告（stderr 一并比）

用法：python c/tests/difftest.py --exe c/build/mingw/lambda2c.exe [max_n]
退出码 0 = 全部一致。
"""
import argparse
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
PY = os.path.join(ROOT, "lambda2.py")


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, shell=False)
    return r.returncode, r.stdout, r.stderr


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("max_n", nargs="?", type=int, default=7)
    args = ap.parse_args()

    cases = []
    for n in range(3, args.max_n + 1):
        cases.append(["--max-n", str(n), "--show-set", str(n)])
    cases.append(["--max-n", "7", "--keep-all", "--show-set", "7"])
    cases.append(["--max-n", "6", "--exact", "--show-set", "6"])
    cases.append(["--max-n", "6", "--exact", "--self-verify", "2097152"])
    cases.append(["11"])
    cases.append(["3/2"])
    cases.append(["-5/4"])
    cases.append(["2222222"])
    cases.append(["0", "15"])
    cases.append(["--json", "3/2"])
    cases.append(["--json", "--exact", "2097152"])
    cases.append(["--quiet", "999999"])
    cases.append(["--max-n", "4", "1/7"])

    env = dict(os.environ, PYTHONIOENCODING="utf-8")
    bad = 0
    for c in cases:
        rc1, o1, e1 = run([sys.executable, PY, "--no-cache", "--quiet"] + c)
        rc2, o2, e2 = run([args.exe, "--no-cache", "--quiet"] + c)
        if (rc1, o1, e1) != (rc2, o2, e2):
            bad += 1
            print("DIFF:", " ".join(c))
            if o1 != o2:
                l1 = o1.decode("utf-8", "replace").splitlines()
                l2 = o2.decode("utf-8", "replace").splitlines()
                for i in range(min(len(l1), len(l2))):
                    if l1[i] != l2[i]:
                        print("  line", i, "\n   py:", l1[i][:120], "\n   c :", l2[i][:120])
                        break
                else:
                    print("   len: py=%d c=%d" % (len(l1), len(l2)))
            if e1 != e2:
                print("  stderr differs:", e1[:120], "vs", e2[:120])
            if rc1 != rc2:
                print("  rc:", rc1, "vs", rc2)
        else:
            print("ok:", " ".join(c))
    print("%d/%d cases byte-identical" % (len(cases) - bad, len(cases)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
