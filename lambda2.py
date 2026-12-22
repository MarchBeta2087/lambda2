#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
lambda2.py —— λ₂(x)：用 +、−、×、÷、乘方 以及数字拼接（22、222、…）表示 x
所需的最少 "2" 的个数。

规则约定（与定义 λ₂ 时一致）
  * 每个 "2" 计数 1 次；拼接出的 22、222… 按位数计数；
  * 括号可任意使用，不计入代价；五种运算：加、减、乘、除、乘方；
  * 乘方的指数必须是整数；0^0 与 0 的负幂禁止；
  * 同值时保留“渲染后最短”的式子（这只是展示用的择优，不影响 λ₂ 的数值）。

“严格最优”的确切含义
  默认是**约束模型**：|中间结果| ≤ --limit、|指数| ≤ --exp-max、乘方位长 ≤ --max-bits。
  在该模型内，只要 λ₂(x) ≤ --max-n，结果就是【严格最优】——对 n 个 2 的
  全部二叉拆分做完全枚举，不是启发式搜索。拼接字面量（22、222…）不受
  --limit 约束：它本身就是 n 个 2 的合法叶子，且位数被 n 卡死。
  若 x 的最短表示必须“中途”突破 --limit / --exp-max，约束模型不会找到它；
  这是模型边界而非搜索缺陷，用 --exact 放开。

  --exact 是**无剪枝模型**：取消 --limit 与 --exp-max，只保留 --max-bits
  位长护栏（默认 4096 位）。护栏每触发一次就计数一次，程序会在结束时警告，
  因为那意味着结果可能不再是无约束最优（真数学定义下 2^2^2^2^2 这类数
  根本无法在内存里展开，护栏是诚实的代价）。

层次定义（v1.1.0 起，无损）
  第 n 层只登记 λ₂ 恰好等于 n 的数（即更小的层里没出现过的值）。
  证明：若 x 的 n 个 2 的最小表示里有一棵子树用了 k 个 2、而它能用 j < k 个 2
  表示，替换后得到 x 的 n-(k-j) < n 个 2 的表示，与 λ₂(x)=n 矛盾。故任何最小
  表示的每棵子树都是最小层的成员，剪掉旧值不会漏掉任何 λ₂ 值，也不会漏掉
  λ₂=n 的最短渲染式。--keep-all 关闭该剪枝，恢复 v1.0.0 的语义
  （第 n 层 = 恰好 n 个 2 能表示的全体数，含用得更省的数）。

用法示例：
  python3 lambda2.py 11                  # 单个数（支持 3/2、-5/4、-7、0.125）
  python3 lambda2.py 0 30                # 打印区间表
  python3 lambda2.py --max-n 10 100      # 加大搜索深度
  python3 lambda2.py --jobs 16 --max-n 11 100   # 多进程（结果与单线程一致）
  python3 lambda2.py --exact 2097152     # 放开 limit/exp-max，只留位长护栏
  python3 lambda2.py --show-set 3        # 列出 λ₂ 恰好为 3 的所有数
  python3 lambda2.py --json 2222222      # 机器可读输出
  python3 lambda2.py --self-verify       # 枚举后逐值复核求值与 2 的个数
  LAMBDA2_PROFILE=1 python3 lambda2.py --max-n 11 --jobs 16  # 看每层阶段分解

许可证：MIT（见 LICENSE 文件）。
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import pickle
import re
import sys
import tempfile
import time
from array import array
from fractions import Fraction

VERSION = "1.2.0"
CACHE_FORMAT = "2"      # 层结构新增 fronts；旧缓存自动作废，不会读到半套数据
# 每层切成约这么多块：与 --jobs 无关，于是任务顺序、字典插入顺序、
# 节点 id 分配都只取决于问题本身 —— 单线程与多进程得到逐字节一致的结果，
# 也因此不需要为了“规范化顺序”再给百万级 Fraction 排序。
CHUNKS_PER_SPLIT = 16
# 环境变量开关：LAMBDA2_PROFILE=1 时打印每层「并行 / 合并 / 排序 / 落表」耗时分解
PROFILING = os.environ.get("LAMBDA2_PROFILE") == "1"
# 缓存头部的 sha256 摘要长度。用 .digest()（原始 32 字节）而不是
# .hexdigest()（64 个字符）：切片与写入必须严格对齐，否则缓存永远读不回来。
DIGEST_BYTES = 32

# ---------------------------------------------------------------------------
# 元组表达式树的规范实现（v1.0.0 的对外 API，也是括号规则的唯一真源）
# ---------------------------------------------------------------------------

# 渲染括号用的运算符优先级；ATOM 是叶子的等效优先级（永不加括号）
PREC = {'+': 1, '-': 1, '*': 2, '/': 2, '^': 3}
ATOM = 4

LEAF = 0  # 节点类型码
OPS = ('', '+', '-', '*', '/', '^')
OP_CODE = {op: i for i, op in enumerate(OPS)}
OP_PREC = (0, 1, 1, 2, 2, 3)       # 与 OPS 对齐


def render(t) -> str:
    """把元组表达式树渲染成带最少括号的字符串。叶子 ('v', 文本)，内部节点 (op, 左, 右)。"""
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


def _pad_tables():
    """由 render() 的括号规则派生“加括号所需的额外字符数”。

    返回按运算符类型码索引的两个表，供 O(1) 预测渲染长度使用；与 render()
    同源推导，故不会出现两套括号逻辑互相漂移。
    """
    left = [[0] * (ATOM + 1) for _ in OPS]
    right = [[0] * (ATOM + 1) for _ in OPS]
    for op, p in PREC.items():
        c = OP_CODE[op]
        for cp in range(1, ATOM):          # ATOM（叶子）两边都不加括号
            if cp < p or (op == '^' and cp == p):
                left[c][cp] = 2
            if cp < p or (cp == p and op != '^'):
                right[c][cp] = 2
    return left, right


PAD_L, PAD_R = _pad_tables()


# ---------------------------------------------------------------------------
# 扁平节点表
# ---------------------------------------------------------------------------

class NodePool:
    """表达式节点的并行 array 存储，附带预计算的渲染长度与 “2” 的个数。

    节点 id 从 0 递增：叶子记文本，内部节点记 (类型码, 左, 右)。
    这里刻意**不做去重**：一张几百万键的 (op,左,右) intern 字典，
    比它省下的重复节点更占内存，也更慢。
    """

    __slots__ = ("code", "left", "right", "prec", "length", "twos", "texts")

    _ARRAY_SPEC = (("code", 'b'), ("left", 'i'), ("right", 'i'),
                   ("prec", 'b'), ("length", 'i'), ("twos", 'h'))

    def __init__(self):
        self.code = array('b')
        self.left = array('i')
        self.right = array('i')
        self.prec = array('b')
        self.length = array('i')
        self.twos = array('h')
        self.texts = []

    def __len__(self) -> int:
        return len(self.code)

    def add_leaf(self, text: str) -> int:
        i = len(self.code)
        self.code.append(LEAF)
        self.left.append(-1)
        self.right.append(-1)
        self.prec.append(ATOM)
        self.length.append(len(text))
        self.twos.append(len(text))
        self.texts.append(text)
        return i

    def probe(self, code: int, lp: int, ll: int, rp: int, rl: int) -> int:
        """预测 add_node(code,l,r) 的渲染长度，不产生节点（热路径专用）。"""
        return ll + rl + 1 + PAD_L[code][lp] + PAD_R[code][rp]

    def add_node(self, code: int, l: int, r: int) -> int:
        i = len(self.code)
        self.code.append(code)
        self.left.append(l)
        self.right.append(r)
        self.prec.append(OP_PREC[code])
        self.length.append(self.length[l] + self.length[r] + 1
                           + PAD_L[code][self.prec[l]] + PAD_R[code][self.prec[r]])
        self.twos.append(self.twos[l] + self.twos[r])
        self.texts.append(None)
        return i

    def to_tuple(self, i: int):
        if self.code[i] == LEAF:
            return ('v', self.texts[i])
        return (OPS[self.code[i]], self.to_tuple(self.left[i]),
                self.to_tuple(self.right[i]))

    def render(self, i: int) -> str:
        """走元组版 render()，保证括号逻辑只有一个真源。"""
        return render(self.to_tuple(i))

    def evaluate(self, i: int) -> Fraction:
        return evaluate(self.to_tuple(i))

    # ---- pickle 支持：数组按字节存，比逐元素 pickle 小得多也快得多 ----

    def __getstate__(self):
        state = {name: getattr(self, name).tobytes() for name, _ in self._ARRAY_SPEC}
        state["texts"] = self.texts
        return state

    def __setstate__(self, state):
        for name, typecode in self._ARRAY_SPEC:
            buf = array(typecode)
            buf.frombytes(state[name])
            setattr(self, name, buf)
        self.texts = state["texts"]


# ---------------------------------------------------------------------------
# 分块枚举：单线程与进程池共用同一份代码
# ---------------------------------------------------------------------------

C_ADD, C_MUL, C_SUB, C_DIV, C_POW = (OP_CODE['+'], OP_CODE['*'], OP_CODE['-'],
                                     OP_CODE['/'], OP_CODE['^'])


def _warmup(payload):
    """进程池握手任务：跑通一次才认定池可用（受限环境里 Pipe() 会直接抛错）。"""
    return payload


REC_SLOTS = 12              # 每条记录 12 个整数槽
ALT2 = 4                    # 备选槽起始下标：≥2 占 4..7，≥3 占 8..11
ALT3 = 8


def _better4(c1, l1, r1, n1, c2, l2, r2, n2):
    """候选 1 是否优于候选 2：先比长度，再比根优先级（高者父层少括号），最后比结构。

    这是一个【全序】，不依赖“谁先到”：同层内怎么切块、几个进程跑、以什么顺序回收，
    都得到同一棵树 —— `--jobs` 前后结果逐字节一致靠的就是它。
    写成逐项短路、且直接收 4 个标量，是为了不在热路径上分配元组或键。
    """
    if n1 != n2:
        return n1 < n2
    p1 = OP_PREC[c1]
    p2 = OP_PREC[c2]
    if p1 != p2:
        return p1 > p2
    if c1 != c2:
        return c1 < c2
    if l1 != l2:
        return l1 < l2
    return r1 < r2


def _put_alt(rec, off, c, l, r, n):
    """把候选记进 rec 的阈值备选槽 off（ALT2 / ALT3）。空槽用 LEAF(0) 作哨兵，
    而真实候选永远是运算符节点（code ≥ 1），所以 0 不会被误认成有效候选。"""
    cur = rec[off]
    if cur == LEAF:
        if n <= rec[3] + 1:             # 赢不了“最短式 + 一对括号”就别占地方
            rec[off] = c
            rec[off + 1] = l
            rec[off + 2] = r
            rec[off + 3] = n
        return
    if cur == c and rec[off + 1] == l and rec[off + 2] == r:
        return                          # 同一棵树
    if _better4(c, l, r, n, cur, rec[off + 1], rec[off + 2], rec[off + 3]):
        rec[off] = c
        rec[off + 1] = l
        rec[off + 2] = r
        rec[off + 3] = n


def _offer_rec(rec, c, l, r, n):
    """把候选式 (运算符, 左节点, 右节点, 渲染长度) 就地并入一条 12 槽记录。

    记录布局：[0..3] 最短式、[4..7] 根优先级 ≥2 中最短、[8..11] ≥3 中最短。
    后两个槽是给父层省括号用的：子树放在 `*`/`/` 左边需要 ≥2、放在右边需要 ≥3。
    """
    if n > rec[3] + 1:
        return                          # 既当不上最短，也当不上免括号的备选
    if rec[0] == c and rec[1] == l and rec[2] == r:
        return                          # 同一棵树
    if _better4(c, l, r, n, rec[0], rec[1], rec[2], rec[3]):
        oc, ol, orr, on = rec[0], rec[1], rec[2], rec[3]
        rec[0], rec[1], rec[2], rec[3] = c, l, r, n
        op = OP_PREC[oc]
        if op >= 2:
            # 退位的旧最短常常是某个阈值类里唯一的候选，不记下来父层就要多一对括号
            _put_alt(rec, ALT2, oc, ol, orr, on)
            if op >= 3:
                _put_alt(rec, ALT3, oc, ol, orr, on)
    p = OP_PREC[c]
    if p >= 2 and not (c == rec[0] and l == rec[1] and r == rec[2]):
        _put_alt(rec, ALT2, c, l, r, n)
        if p >= 3:
            _put_alt(rec, ALT3, c, l, r, n)


def _offer(store, v, c, l, r, n):
    """新值直接建 12 槽记录；已有记录就地合并。"""
    rec = store.get(v)
    if rec is None:
        store[v] = [c, l, r, n, LEAF, 0, 0, 0, LEAF, 0, 0, 0]
    else:
        _offer_rec(rec, c, l, r, n)


def _combine_chunk(task):
    """枚举 A × B 的一个切片，返回 ((值列表, 12 槽整数数组), 计数)。

    模块级函数，所以能被进程池 pickle。`--limit` / `--max-bits` 在这里过滤掉，
    免得把注定丢弃的值跨进程搬回去；“更小层已表示”的判断留在父进程
    （seen 集合有百万级，不值得每个任务复制一份）。

    回传刻意做成「值列表 + 一条定宽 int 数组」而不是嵌套 dict：几百万元组对象
    的 pickle/unpickle 全落在父进程的关键路径上（实测 IPC 13.7s → 5.9s）。
    """
    A, B, same, lim, vbits, exp_cap, pow_bits = task
    t_start = time.perf_counter()
    store: dict = {}
    n_lim = n_bits = n_exp = n_pow = 0
    offer = _offer

    def ok(v):
        nonlocal n_lim, n_bits
        if lim is not None and abs(v) > lim:
            n_lim += 1
            return False
        if vbits is not None and (v.numerator.bit_length() > vbits
                                  or v.denominator.bit_length() > vbits):
            n_bits += 1
            return False
        return True

    for a, ta, lp, ll, an2, al2, an3, al3 in A:
        # a 作为左孩子，在阈值 2 / 3 / 4 下的最优形态（节点 + 含括号长度）
        if lp >= 2:
            a2n, a2l = ta, ll
        elif an2 >= 0 and al2 < ll + 2:
            a2n, a2l = an2, al2
        else:
            a2n, a2l = ta, ll + 2
        if lp >= 3:
            a3n, a3l = ta, ll
        elif an3 >= 0 and al3 < ll + 2:
            a3n, a3l = an3, al3
        else:
            a3n, a3l = ta, ll + 2
        a4n, a4l = (ta, ll) if lp == ATOM else (ta, ll + 2)
        for b, tb, rp, rl, bn2, bl2, bn3, bl3 in B:
            if rp >= 2:
                b2n, b2l = tb, rl
            elif bn2 >= 0 and bl2 < rl + 2:
                b2n, b2l = bn2, bl2
            else:
                b2n, b2l = tb, rl + 2
            if rp >= 3:
                b3n, b3l = tb, rl
            elif bn3 >= 0 and bl3 < rl + 2:
                b3n, b3l = bn3, bl3
            else:
                b3n, b3l = tb, rl + 2
            b4n, b4l = (tb, rl) if rp == ATOM else (tb, rl + 2)
            # 左阈值：+/- 为 1（恒免括号），*/ 为 2，^ 为 4（只有叶子免括号）
            # 右阈值：+/- 为 2，*/^ 为 3（^ 右结合，同优先级免括号）
            s = a + b
            if ok(s):
                lf = ll + b2l + 1
                lr = rl + a2l + 1
                if lf <= lr:
                    offer(store, s, C_ADD, ta, b2n, lf)
                else:
                    offer(store, s, C_ADD, tb, a2n, lr)
            s = a * b
            if ok(s):
                lf = a2l + b3l + 1
                lr = b2l + a3l + 1
                if lf <= lr:
                    offer(store, s, C_MUL, a2n, b3n, lf)
                else:
                    offer(store, s, C_MUL, b2n, a3n, lr)
            s = a - b
            if ok(s):
                offer(store, s, C_SUB, ta, b2n, ll + b2l + 1)
            if b != 0:
                s = a / b
                if ok(s):
                    offer(store, s, C_DIV, a2n, b3n, a2l + b3l + 1)
            if b.denominator == 1:
                e = b.numerator
                if exp_cap is not None and (e > exp_cap or -e > exp_cap):
                    n_exp += 1
                elif a != 0 or e > 0:            # 0^0 与 0 的负幂无定义
                    ae = e if e > 0 else -e
                    if (a.numerator.bit_length() * ae > pow_bits
                            or a.denominator.bit_length() * ae > pow_bits):
                        n_pow += 1
                    else:
                        s = a ** e
                        if ok(s):
                            offer(store, s, C_POW, a4n, b3n, a4l + b3l + 1)
            if not same:
                s = b - a
                if ok(s):
                    offer(store, s, C_SUB, tb, a2n, rl + a2l + 1)
                if a != 0:
                    s = b / a
                    if ok(s):
                        offer(store, s, C_DIV, b2n, a3n, b2l + a3l + 1)
                if a.denominator == 1:
                    e = a.numerator
                    if exp_cap is not None and (e > exp_cap or -e > exp_cap):
                        n_exp += 1
                    elif b != 0 or e > 0:
                        ae = e if e > 0 else -e
                        if (b.numerator.bit_length() * ae > pow_bits
                                or b.denominator.bit_length() * ae > pow_bits):
                            n_pow += 1
                        else:
                            s = b ** e
                            if ok(s):
                                offer(store, s, C_POW, b4n, a3n, b4l + a3l + 1)
    # 列式打包：值列表 + 一条 int 数组。跨进程搬运时，几百万元组的解嵌套
    # 是父进程的主要开销（实测 n=10 的 IPC 占 13.7s、合并 11.3s），
    # 而 array 的 pickle 是一段裸字节，打包在 worker 里做 —— 那是并行的。
    keys = list(store)
    flat = array('i')
    for rec in store.values():
        flat.extend(rec)
    return (keys, flat), (n_lim, n_exp, n_pow, n_bits, time.perf_counter() - t_start)


# ---------------------------------------------------------------------------
# 枚举核心
# ---------------------------------------------------------------------------

class Solver:
    """完全枚举 S_n = 恰好 n 个 2 可表示的数，并记录最短渲染表达式。

    默认每层只保留 λ₂ 恰好为该层号（见模块 docstring 的无损性证明）；
    keep_all=True 时退化为 v1.0.0 的“全体可表示值”。
    """

    #: 缓存文件超过此字节数就不落盘（n≥11 的枚举结果可能有几百 MB）
    MAX_CACHE_BYTES = 400 * 1024 * 1024

    def __init__(self, max_n: int = 7, val_limit: int = 10**6,
                 exp_max: int = 20, use_cache: bool = True,
                 exact: bool = False, max_bits: int | None = None,
                 keep_all: bool = False, quiet: bool = False,
                 cache_dir: str | None = None, auto_build: bool = True,
                 jobs: int = 1):
        max_n = int(max_n)
        if max_n < 1:
            raise ValueError("max_n 至少为 1")
        self.max_n = max_n
        self.jobs = max(1, int(jobs))
        self._pool_obj = None
        self._pool_failed = False
        #: 建池后等待握手成功的上限秒数
        self.pool_startup_timeout = 120.0
        self.exact = bool(exact)
        self.keep_all = bool(keep_all)
        self.quiet = bool(quiet)
        self.cache_dir = cache_dir or os.environ.get("LAMBDA2_CACHE_DIR") or None
        if self.exact:
            # 无剪枝模型：只剩位长护栏
            self.max_bits = int(max_bits) if max_bits else 4096
            self.val_limit = None
            self.exp_max = None
            self.value_bits = self.max_bits
        else:
            # 约束模型：与 v1.0.0 默认行为一致（max_bits 只用作乘方位长护栏）
            self.max_bits = int(max_bits) if max_bits else 80
            # None = 不限；0 是字面意义的 0，不能当假值吞掉（否则 --exp-max 0
            # 会变成“指数不限”，与意图完全相反）
            self.val_limit = None if val_limit is None else int(val_limit)
            self.exp_max = None if exp_max is None else int(exp_max)
            self.value_bits = None
        if self.max_bits < 1:
            raise ValueError("--max-bits 至少为 1（想“不限”请给一个很大的值）")
        self.pow_bits = self.max_bits
        self.skips = {"limit": 0, "exp": 0, "pow": 0, "bits": 0}
        self.pool = NodePool()
        self.layers: dict = {}        # n -> {Fraction: 节点 id}
        self.fronts: dict = {}        # n -> {Fraction: [阈值2备选, 阈值3备选]}
        self.seen: set = set()        # 已出现在更小层的值（keep_all 时不使用）
        self.depth = 0
        self.build_seconds = 0.0
        self.cache_loaded = False
        self.cache_path = None
        self.cache_bytes = 0
        self._vals: dict = {}
        self._nids: dict = {}
        if auto_build:
            # 先尝试读缓存（可能只覆盖到浅一层），再无条件补齐到 max_n。
            # 写反成 “读成功就 ensure 都不调用” 会让 --max-n 加大时停在旧深度。
            if use_cache:
                self._load_cache()
            self.ensure(self.max_n, use_cache=use_cache)

    # ---------- 参数指纹与缓存 ----------

    def _params(self) -> dict:
        """决定枚举内容的全部旋钮。注意不含 max_n：浅缓存可被深运行增量续用。"""
        return {"format": CACHE_FORMAT, "version": VERSION,
                "exact": self.exact, "limit": self.val_limit,
                "exp": self.exp_max, "bits": self.max_bits,
                "keep_all": self.keep_all}

    def _cache_key(self) -> str:
        blob = json.dumps(self._params(), sort_keys=True).encode('utf-8')
        return hashlib.sha256(blob).hexdigest()[:16]

    def _cache_base(self) -> str:
        return self.cache_dir or tempfile.gettempdir()

    def _cache_path(self) -> str:
        return os.path.join(self._cache_base(),
                            f"lambda2_cache_v{VERSION}_{self._cache_key()}.pkl")

    def _load_cache(self) -> bool:
        path = self._cache_path()
        try:
            with open(path, 'rb') as fh:
                blob = fh.read()
        except OSError:
            return False
        if len(blob) < DIGEST_BYTES:
            return False
        digest, body = blob[:DIGEST_BYTES], blob[DIGEST_BYTES:]
        # 校验和只为检出“半写入/损坏”，不是安全边界：pickle 仍只应加载本机自产文件
        if digest != hashlib.sha256(body).digest():
            return False
        try:
            payload = pickle.loads(body)
        except Exception:
            return False
        try:
            if payload["params"] != self._params():
                return False
            layers = payload["layers"]
            fronts = payload.get("fronts") or {}
            pool = payload["pool"]
            if not isinstance(layers, dict) or 1 not in layers:
                return False
            self.pool = pool
            for n in sorted(layers):
                if n > self.max_n:
                    break
                self._store_layer(n, layers[n], fronts.get(n))
        except Exception:
            return False
        self.cache_loaded = True
        self.cache_bytes = len(blob)
        return self.depth >= 1

    def _save_cache(self) -> None:
        """原子写入：先写同目录临时文件 + fsync，再 os.replace 顶掉旧文件。"""
        path = self._cache_path()
        data = {"params": self._params(), "pool": self.pool,
                "layers": {n: self.layers[n] for n in self.layers if n <= self.max_n},
                "fronts": {n: self.fronts.get(n, {}) for n in self.layers
                           if n <= self.max_n}}
        try:
            body = pickle.dumps(data, protocol=pickle.HIGHEST_PROTOCOL)
        except Exception:
            return
        if len(body) + DIGEST_BYTES > self.MAX_CACHE_BYTES:
            if not self.quiet:
                print(f"  [缓存] 结果约 {len(body)/2**20:.0f} MiB，超过上限 "
                      f"{self.MAX_CACHE_BYTES//2**20} MiB，跳过写入", file=sys.stderr)
            return
        digest = hashlib.sha256(body).digest()
        tmp = None
        try:
            base = os.path.dirname(path) or '.'
            os.makedirs(base, exist_ok=True)
            fd, tmp = tempfile.mkstemp(prefix=".lambda2_", dir=base)
            with os.fdopen(fd, 'wb') as fh:
                fh.write(digest)
                fh.write(body)
                fh.flush()
                os.fsync(fh.fileno())
            os.replace(tmp, path)
            tmp = None
            self.cache_bytes = len(body) + DIGEST_BYTES
            self.cache_path = path
        except OSError as exc:
            # 缓存只是加速手段，写不进去就照常算完；但必须出声，
            # 否则用户会以为第二次运行“变慢了”是算法问题。
            if not self.quiet:
                print(f"  [缓存] 写入失败（{type(exc).__name__}: {exc}），"
                      f"本次结果未持久化；可用 --cache-dir 指定可写目录",
                      file=sys.stderr)
        finally:
            if tmp is not None:
                try:
                    os.remove(tmp)
                except OSError:
                    pass

    @staticmethod
    def clear_cache(cache_dir: str | None = None) -> int:
        base = cache_dir or os.environ.get("LAMBDA2_CACHE_DIR") or tempfile.gettempdir()
        removed = 0
        try:
            names = os.listdir(base)
        except OSError:
            return 0
        for name in names:
            if name.startswith("lambda2_cache_v") and name.endswith(".pkl"):
                try:
                    os.remove(os.path.join(base, name))
                    removed += 1
                except OSError:
                    pass
        return removed

    # ---------- 层管理 ----------

    def _store_layer(self, n: int, layer: dict, fronts: dict | None = None) -> None:
        self.layers[n] = layer
        self.fronts[n] = fronts or {}
        self._vals[n] = list(layer.keys())
        self._nids[n] = list(layer.values())
        if not self.keep_all:
            self.seen.update(layer.keys())
        if n > self.depth:
            self.depth = n

    def _packed(self, n: int) -> list:
        """把一层压成热循环直接取用的八元组：

        (值, 最短节点, 最短节点优先级, 最短长度, 阈值≥2 备选, 其长度, 阈值≥3 备选, 其长度)

        备选（front）是为**父层**准备的：一棵子树放在 '*' 或 '/' 的左边需要根
        优先级 ≥ 2 才免括号，放在 '+/-' 的右边同理，放在 '*/'/'^' 的右边需要 ≥ 3。
        每值只留“最短”一棵时，最短的那棵可能恰好是低优先级（如 '2+2'），在父层
        要多花一对括号；同时留一个“该阈值类里最短”的备选即可消除这种局部最优陷阱。
        没有备选记 -1，父层回退为“最短式 + 2 个括号字符”。
        """
        prec, length = self.pool.prec, self.pool.length
        fronts = self.fronts.get(n)
        out = []
        for v, nid in zip(self._vals[n], self._nids[n]):
            n2 = n3 = -1
            if fronts:
                f = fronts.get(v)
                if f is not None:
                    n2, n3 = f
            out.append((v, nid, prec[nid], length[nid],
                        n2, length[n2] if n2 >= 0 else 0,
                        n3, length[n3] if n3 >= 0 else 0))
        return out

    def _progress(self, n: int, elapsed: float) -> None:
        if self.quiet:
            return
        print(f"  [枚举] n={n}: |S_{n}| = {len(self.layers[n])} "
              f"（节点 {len(self.pool)}，累计 {elapsed:.1f} 秒）", file=sys.stderr)

    def ensure(self, n: int, use_cache: bool = False) -> None:
        """把枚举深度推进到 min(n, max_n)。"""
        target = min(int(n), self.max_n)
        if self.depth == 0:
            self._store_layer(1, {Fraction(2): self.pool.add_leaf('2')})
            self._progress(1, self.build_seconds)
        built_new = False
        while self.depth < target:
            t0 = time.time()
            self._build_layer(self.depth + 1)
            self.build_seconds += time.time() - t0
            built_new = True
            self._progress(self.depth, self.build_seconds)
        if built_new and use_cache:
            self._save_cache()

    def deepen(self, n: int, use_cache: bool = False) -> int:
        """把深度上限提升到 n 并补齐枚举，返回本次新增的层数。

        交互式用法（先建到 8 看看，再往深里走）与基准脚本都靠它，
        避免为了逐层计时而重复构造整个 Solver。
        """
        n = int(n)
        if n < 1:
            raise ValueError("深度至少为 1")
        if n > self.max_n:
            self.max_n = n
        before = self.depth
        self.ensure(n, use_cache=use_cache)
        return self.depth - before

    # ---------- 单层构造 ----------

    def _build_layer(self, n: int) -> None:
        pool = self.pool
        add_node = pool.add_node
        keep_all = self.keep_all
        seen = self.seen
        skips = self.skips
        cfg = (self.val_limit, self.value_bits, self.exp_max, self.pow_bits)
        prof = PROFILING

        # 1) 拼接字面量：n 个 2 连写。它是合法叶子且位数被 n 卡死，
        #    因此【不受 --limit 约束】（v1.0.0 在这里漏掉了 λ₂(2222222)=7）。
        lit = pool.add_leaf('2' * n)
        lit_val = Fraction(int('2' * n))

        # 2) 二叉拆分 i + j，切成 (split, B 片段) 任务。单线程与 --jobs 走同一个
        #    _combine_chunk：分块 + 全序比较（_better）合并不改变结果，
        #    只是换几个核去算。
        tasks = []
        for i in range(1, n // 2 + 1):
            j = n - i
            A = self._packed(i)
            B = self._packed(j)
            # 切块数与 --jobs 无关：任务顺序固定 → 合并顺序固定 → 节点 id 固定
            step = max(256, -(-len(B) // CHUNKS_PER_SPLIT))
            for start in range(0, len(B), step):
                tasks.append((A, B[start:start + step], i == j) + cfg)

        # 3) 回收各块结果：先过滤“更小层已表示”（seen 有百万级，不往子进程搬），
        #    再按全序键合并出该层的最短式与阈值备选。
        merged: dict = {}
        # 用 map 而不是 imap 收结果：实测 n=11 下 imap 要 489s、map 约 300s ——
        # 父进程的合并本就是串行的，让它跟 worker 抢那几个核只会拉长关键路径。
        # 也不在合并途中 store.clear()：把每块字典当场释放看着省内存，
        # 实测却让 n=11 从 298s 涨到 432s（几千万次对象解构全落在关键路径上）。
        t_a = time.time()
        results = self._run_tasks(tasks)
        t_b = time.time()
        t_merge = 0.0
        n_rec = n_adopt = n_offer = 0
        worker_seconds = 0.0
        nodes_before = len(pool)
        for store, counts in results:
            s1 = time.time()
            worker_seconds += counts[4]
            keys, flat = store
            n_rec += len(keys)
            skips["limit"] += counts[0]
            skips["exp"] += counts[1]
            skips["pow"] += counts[2]
            skips["bits"] += counts[3]
            off = 0
            for v in keys:
                rec = flat[off:off + REC_SLOTS]     # C 级整块拷贝：逐个下标读反而更慢
                off += REC_SLOTS
                if not keep_all and v in seen:
                    continue          # 对任何 λ₂ 值与最短式都无影响
                other = merged.get(v)
                if other is None:
                    # 首个块整条收下；后续块再逐槽合并，省掉重复的字典定位
                    merged[v] = rec
                    n_adopt += 1
                else:
                    n_offer += 1
                    _offer_rec(other, rec[0], rec[1], rec[2], rec[3])
                    if rec[ALT2] != LEAF:
                        _offer_rec(other, rec[ALT2], rec[ALT2 + 1],
                                   rec[ALT2 + 2], rec[ALT2 + 3])
                    if rec[ALT3] != LEAF:
                        _offer_rec(other, rec[ALT3], rec[ALT3 + 1],
                                   rec[ALT3 + 2], rec[ALT3 + 3])
            if prof:
                t_merge += time.time() - s1
        t_c = time.time()

        # 4) 写入节点表。
        layer: dict = {}
        fronts: dict = {}
        # 不用排序：merged 的插入顺序已由“固定任务顺序 + 块内确定性”保证规范，
        # 省掉百万级 Fraction 的排序（n=11 实测这一步就值 36 秒）。
        for v, rec in merged.items():
            node = add_node(rec[0], rec[1], rec[2])
            layer[v] = node
            a2 = a3 = -1
            if rec[ALT2] != LEAF:
                a2 = add_node(rec[ALT2], rec[ALT2 + 1], rec[ALT2 + 2])
            if rec[ALT3] != LEAF:
                a3 = add_node(rec[ALT3], rec[ALT3 + 1], rec[ALT3 + 2])
            if a2 >= 0 or a3 >= 0:
                fronts[v] = [a2, a3]
        if keep_all or lit_val not in seen:
            # 字面量的渲染长度 = n，是该值在该层的长度下限且根优先级最高，
            # 对自身值永远最优，可以直接覆盖合并结果。
            layer[lit_val] = lit
            fronts.pop(lit_val, None)
        self._store_layer(n, layer, fronts)
        if prof:
            ipc = (t_b - t_a) - worker_seconds / max(1, self.jobs)
            print(f"    [计时 n={n}] 并行枚举 {t_b - t_a:.2f}s | 合并 {t_merge:.2f}s"
                  f" | 落表 {time.time() - t_c:.2f}s"
                  f" | |S_{{{n}}}\\|={len(layer)} 任务={len(tasks)}\n"
                  f"        worker 累计 {worker_seconds:.1f}s（扣除后 IPC/调度 ≈ {ipc:.1f}s）"
                  f"，记录 {n_rec:,}｜直收 {n_adopt:,}｜二次合并 {n_offer:,}"
                  f"｜新节点 {len(pool) - nodes_before:,}", file=sys.stderr)

    def _run_tasks(self, tasks: list):
        """按 --jobs 分派任务；进程池建不出来时安静退回单线程。"""
        if self.jobs <= 1 or len(tasks) <= 1:
            return [_combine_chunk(t) for t in tasks]
        pool = self._pool()
        if pool is None:
            return [_combine_chunk(t) for t in tasks]
        return pool.map(_combine_chunk, tasks, chunksize=1)

    def _pool(self):
        """惰性建进程池并跨层复用（Windows 是 spawn，每层重建要付好几秒）。"""
        if self._pool_obj is None and not self._pool_failed:
            try:
                from multiprocessing import Pool
                obj = Pool(self.jobs)
                try:
                    # 只建池不算数：有些环境（命名管道被禁、无 /dev/shm）池能建起来，
                    # 但一提交任务就永久阻塞。先做一次带超时的握手，再收下这个池。
                    obj.map_async(_warmup, [(1,)]).get(timeout=self.pool_startup_timeout)
                except Exception:
                    obj.terminate()
                    obj.join()
                    raise
                self._pool_obj = obj
            except Exception as exc:            # 退回单线程，结果不受影响
                if not self.quiet:
                    print(f"  [并行] 进程池不可用（{type(exc).__name__}: {exc}），退回单线程",
                          file=sys.stderr)
                self._pool_failed = True
                self.jobs = 1
        return self._pool_obj

    def close(self) -> None:
        """释放进程池。父进程退出时 multiprocessing 会自动收尾，这里只是显式一点。"""
        obj, self._pool_obj = self._pool_obj, None
        if obj is not None:
            try:
                obj.terminate()
                obj.join()
            except Exception:
                pass

    # ---------- 查询 ----------

    def solve(self, x):
        """返回 (n, 节点 id)；找不到返回 None。"""
        x = Fraction(x)
        for n in range(1, min(self.max_n, self.depth) + 1):
            layer = self.layers.get(n)
            if layer and x in layer:
                return n, layer[x]
        return None

    def members(self, n: int) -> dict:
        """第 n 层的 {值: 节点 id}。"""
        return self.layers[n]

    def expr(self, node: int) -> str:
        return self.pool.render(node)

    def value(self, node: int) -> Fraction:
        return self.pool.evaluate(node)

    def set_members(self, n: int) -> list:
        """按大小排序返回第 n 层的值（v1.0.0 同名 API；排序不再绕道 float）。"""
        if n not in self.layers:
            raise IndexError(f"尚未枚举第 {n} 层（当前深度 {self.depth}）")
        return sorted(self.layers[n])

    def self_verify(self, upto: int | None = None) -> int:
        """逐值复核：求值必须等于键、“2” 的个数必须等于层号、长度预测必须兑现。"""
        upto = min(upto or self.depth, self.depth)
        checked = 0
        for n in range(1, upto + 1):
            for v, nid in self.layers[n].items():
                text = self.expr(nid)
                if self.value(nid) != v:
                    raise AssertionError(f"n={n} 求值不符：{text} != {v}")
                if self.pool.twos[nid] != n:
                    raise AssertionError(
                        f"n={n} 计数不符：{text} 用了 {self.pool.twos[nid]} 个 2")
                if len(text) != self.pool.length[nid]:
                    raise AssertionError(f"n={n} 长度预测不符：{text}")
                checked += 1
        return checked

    # ---------- 兼容 v1.0.0 的只读视图 ----------

    @property
    def S(self):
        """S[n] 支持 len()/in/迭代（v1.0.0 里是 set，这里是 dict 键视图）。"""
        return {n: layer.keys() for n, layer in self.layers.items()}

    @property
    def T(self):
        """T[n][v] 给出表达式节点 id（v1.0.0 里是元组树）。"""
        return self.layers

    @property
    def skipped(self) -> int:
        return sum(self.skips.values())


# ---------------------------------------------------------------------------
# 命令行
# ---------------------------------------------------------------------------

def parse_number(s: str) -> Fraction:
    try:
        return Fraction(s)
    except Exception:
        raise argparse.ArgumentTypeError(
            f"无法解析数字: {s!r}（支持整数、分数如 3/2 或 -5/4、小数、负数）")


# 非 UTF-8 的控制台/管道（英文 Windows 常见的 cp1252、cp437）在打印 λ₂、≤ 或中文
# 提示时会直接 UnicodeEncodeError —— 明明算对了，却崩在输出上。统一把标准流强制成
# UTF-8，实在装不下的字符降级为替换符，也不该让整个运行炸掉。
def _force_utf8() -> None:
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding='utf-8', errors='replace')
        except Exception:
            pass          # 已被替换成 StringIO（测试里重定向）等情况，忽略即可


# argparse 默认只把 "-7"、"-0.5" 认作负数位置参数，"-5/4" 会被当成选项而报错。
# 放宽为“以 -数字 或 -.数字 开头即视为位置参数”（3.9–3.13 有效；万一失效，
# 用户仍可用 `lambda2.py -- -5/4`）。
_NEGATIVE_MATCHER = re.compile(r'^-\d|^-\.\d')


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        prog="lambda2.py",
        description="λ₂(x)：用 +、−、×、÷、乘方与拼接（22、222…）表示 x 所需的最少 2 的个数。",
        epilog="示例：python3 lambda2.py 11 | python3 lambda2.py 0 30 | "
               "python3 lambda2.py --exact 2097152 | python3 lambda2.py --show-set 3",
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("x", nargs="?", type=parse_number,
                    help="目标数（默认 11；支持整数、分数如 3/2、负分数如 -5/4、小数）")
    ap.add_argument("y", nargs="?", type=parse_number, help="区间右端（可选，打印区间表）")
    ap.add_argument("--max-n", type=int, default=7,
                    help="搜索的 2 的个数上限（默认 7；实测单线程 n=8 约 1.2 秒，"
                         "n=9 约 13 秒，n=10 约 92 秒 / 1 GiB；配合 --jobs 可减半）")
    ap.add_argument("--limit", type=int, default=10**6,
                    help="约束模型下中间结果绝对值上限（默认 1000000；0 表示不限；"
                         "拼接字面量不受限）")
    ap.add_argument("--exp-max", type=int, default=20,
                    help="约束模型下乘方指数绝对值上限（默认 20；0 表示不限）")
    ap.add_argument("--max-bits", type=int, default=None, metavar="B",
                    help="乘方位长护栏；默认 80（约束模型）/ 4096（--exact）")
    ap.add_argument("--exact", action="store_true",
                    help="无剪枝模型：取消 --limit 与 --exp-max，只保留 --max-bits 护栏")
    ap.add_argument("--keep-all", action="store_true",
                    help="关闭最小层剪枝，第 n 层保留“恰好 n 个 2 能表示”的全体值（较慢）")
    ap.add_argument("--show-set", type=int, metavar="N", help="列出第 N 层的全部数")
    ap.add_argument("--self-verify", action="store_true",
                    help="枚举后逐值复核求值、2 的个数与长度预测")
    ap.add_argument("--json", action="store_true", help="以 JSON 输出（仅单值模式）")
    ap.add_argument("--quiet", action="store_true", help="不打印逐层进度")
    ap.add_argument("--jobs", type=int, default=1, metavar="K",
                    help="用 K 个进程并行构造每一层（各拆分互相独立，λ₂ 与表达式与"
                         "单线程一致）；0 表示用满 CPU，超过 CPU 数会被收敛")
    ap.add_argument("--no-cache", action="store_true", help="不使用磁盘缓存")
    ap.add_argument("--cache-dir", metavar="DIR",
                    help="缓存目录（默认系统临时目录，或环境变量 LAMBDA2_CACHE_DIR）")
    ap.add_argument("--clear-cache", action="store_true", help="清除缓存后退出")
    ap.add_argument("--version", action="version", version=f"lambda2 {VERSION}")
    try:
        ap._negative_number_matcher = _NEGATIVE_MATCHER
    except Exception:            # pragma: no cover
        pass
    return ap


def _report_skips(solver: "Solver", exact: bool) -> None:
    if not solver.skipped:
        return
    parts = ", ".join(f"{k}={v}" for k, v in solver.skips.items() if v)
    if exact:
        print(f"⚠ --exact 模式下护栏跳过 {solver.skipped} 个候选（{parts}）："
              f"\n  结果在该护栏内最优，不保证是无约束最优。可加大 --max-bits 复核。",
              file=sys.stderr)
    else:
        print(f"提示：约束模型跳过了 {solver.skipped} 个候选（{parts}）；"
              f"如需放开请用 --exact。", file=sys.stderr)


def main(argv=None) -> None:
    _force_utf8()
    ap = build_parser()
    args = ap.parse_args(argv)

    if args.clear_cache:
        print(f"已清除 {Solver.clear_cache(args.cache_dir)} 个缓存文件。")
        return

    cpus = os.cpu_count() or 1
    jobs = cpus if args.jobs <= 0 else max(1, int(args.jobs))
    if jobs > cpus:
        jobs = cpus
        if not args.quiet:
            print(f"  [并行] --jobs 超出可用 CPU，收敛到 {cpus}", file=sys.stderr)
    try:
        # CLI 里 0 约定为“不限”（与 API 的 None 对齐；API 层面 0 仍是字面 0）
        solver = Solver(max_n=args.max_n,
                        val_limit=None if args.limit == 0 else args.limit,
                        exp_max=None if args.exp_max == 0 else args.exp_max,
                        use_cache=not args.no_cache,
                        exact=args.exact, max_bits=args.max_bits,
                        keep_all=args.keep_all, quiet=args.quiet,
                        cache_dir=args.cache_dir, jobs=jobs)
    except ValueError as exc:
        ap.error(str(exc))

    if args.self_verify:
        print(f"自检通过：复核 {solver.self_verify()} 个值"
              f"（求值、2 的个数、长度预测均一致）。")

    if args.show_set is not None:
        n = args.show_set
        if not (1 <= n <= solver.depth):
            ap.error(f"--show-set 需要在 1 到当前深度 {solver.depth} 之间")
        layer = solver.layers[n]
        what = ("恰好 %d 个 2 能表示" % n) if args.keep_all else ("λ₂ 恰好等于 %d" % n)
        print(f"S_{n}（{what} 的数，共 {len(layer)} 个）：")
        if len(layer) > 20000 and not args.quiet:
            print("（数量很大，建议重定向到文件，或减小 --max-n）", file=sys.stderr)
        for v in sorted(layer):
            print(f"  {solver.expr(layer[v]):>24} = {v}")
        _report_skips(solver, args.exact)
        return

    if args.y is not None:
        lo = Fraction(0) if args.x is None else args.x
        hi = args.y
        lo, hi = min(lo, hi), max(lo, hi)
        depth = min(solver.max_n, solver.depth)
        print(f"{'x':>8} | {'λ₂(x)':>6} | 最优表示")
        print("-" * 56)
        x = lo
        while x <= hi:
            r = solver.solve(x)
            if r is None:
                print(f"{str(x):>8} | >{depth:<5} | （可加 --max-n 加大搜索）")
            else:
                n, node = r
                print(f"{str(x):>8} | {n:>6} | {solver.expr(node)}")
            x += 1
        _report_skips(solver, args.exact)
        return

    x = args.x if args.x is not None else Fraction(11)
    r = solver.solve(x)
    depth = min(solver.max_n, solver.depth)
    if args.json:
        if r is None:
            print(json.dumps({"x": str(x), "found": False, "depth": depth,
                              "exact": args.exact, "skipped": solver.skips},
                             ensure_ascii=False))
        else:
            n, node = r
            print(json.dumps({"x": str(x), "found": True, "lambda2": n,
                              "expr": solver.expr(node),
                              "value": str(solver.value(node)),
                              "twos": solver.pool.twos[node],
                              "exact": args.exact, "depth": depth,
                              "skipped": solver.skips}, ensure_ascii=False))
        _report_skips(solver, args.exact)
        return

    if r is None:
        print(f"在 n ≤ {depth} 内找不到 {x} 的表示，即 λ₂({x}) > {depth}"
              f"{'（约束模型）' if not args.exact else ''}。")
        hint = ([] if args.exact else ["试试 --exact（放开 --limit/--exp-max）"])
        hint.append(f"或加大 --max-n {depth + 1}（会慢不少）")
        print("可以 " + "；".join(hint) + "。")
        _report_skips(solver, args.exact)
        return
    n, node = r
    s = solver.expr(node)
    check = solver.value(node)
    ok = "✓" if check == x else f"✗（算出 {check}，有 bug！）"
    print(f"λ₂({x}) = {n}")
    print(f"最优表示：{s}")
    print(f"校验：{s} = {check} {ok}（共使用 {n} 个 2）")
    _report_skips(solver, args.exact)


if __name__ == "__main__":
    main()
