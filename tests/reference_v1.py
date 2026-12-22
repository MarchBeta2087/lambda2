#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
reference_v1.py —— lambda2 v1.0.0 枚举算法的**冻结副本**（仅供差分测试使用）。

这个文件刻意保持“朴素”：嵌套元组表达式树 + 每次同值碰撞都调用 render() 比较长度。
它的作用是当作 oracle：

  * 证明 v1.1.0 的三项加速是【无损】的
      1) 哈希-cons 化的节点表 + O(1) 渲染长度（不再反复渲染字符串）
      2) 可交换运算（+、*）只登记更短的一棵
      3) 最小层剪枝（第 n 层只保留 λ₂ 恰好为 n 的数）
  * 锁住 v1.0.0 已知的行为差异（v1.1.0 有意修正，见 CHANGELOG）
      * 拼接字面量不再被 val_limit 丢弃（λ₂(2222222)=7 这一漏解）
      * 剪枝模式下 S_n 的定义变化

不要在这里加功能、不要优化、不要跟着主程序一起改。
"""

from __future__ import annotations

import time
from fractions import Fraction

from lambda2 import PREC, evaluate, render  # 元组树的渲染/求值规范未变

REFERENCE_VERSION = "1.0.0"


class ReferenceSolver:
    """v1.0.0 原始实现：S_n 为集合，T_n 为 值 -> 元组表达式树。"""

    def __init__(self, max_n: int = 7, val_limit: int = 10**6,
                 exp_max: int = 20, pow_bits: int = 80):
        self.max_n = max_n
        self.val_limit = val_limit
        self.exp_max = exp_max
        self.pow_bits = pow_bits
        self.S = [None] * (max_n + 1)
        self.T = [None] * (max_n + 1)
        t0 = time.time()
        self.S[1] = {Fraction(2)}
        self.T[1] = {Fraction(2): ('v', '2')}
        for n in range(2, max_n + 1):
            self._build_layer(n)
        self.elapsed = time.time() - t0

    # ---------- 与 v1.0.0 逐行等价 ----------

    def _consider(self, n: int, v: Fraction, tree) -> None:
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
        return (base.numerator.bit_length() * ae <= self.pow_bits
                and base.denominator.bit_length() * ae <= self.pow_bits)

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
        cat = int('2' * n)
        if cat <= self.val_limit:            # v1.0.0 缺陷：字面量也被 limit 吃掉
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
                        self._consider(n, b + a, ('+', tb, ta))
                        self._consider(n, b * a, ('*', tb, ta))
                        self._consider(n, b - a, ('-', tb, ta))
                        if a != 0:
                            self._consider(n, b / a, ('/', tb, ta))
                        self._consider_pow(n, b, a, tb, ta)

    # ---------- 对比辅助 ----------

    def solve(self, x: Fraction):
        x = Fraction(x)
        for n in range(1, self.max_n + 1):
            if x in self.S[n]:
                return n, self.T[n][x]
        return None

    def lambda_table(self):
        """返回 {值: (最小层 n, 该层最短渲染长度)}，用于与 v1.1.0 对齐比较。"""
        out = {}
        for n in range(1, self.max_n + 1):
            for v, tree in self.T[n].items():
                if v not in out:
                    out[v] = (n, len(render(tree)))
        return out

    def best_len(self, n: int, v: Fraction) -> int:
        return len(render(self.T[n][v]))
