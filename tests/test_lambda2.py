#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""lambda2 测试：渲染规则、求值、护栏、CLI、缓存，以及与 v1.0.0 的差分回归。

跑法：
    python -m unittest discover -s tests -v          # 仅快测试（默认）
    LAMBDA2_SLOW=1 python -m unittest discover -s tests -v   # 加上与 v1.0.0 的对拍
    pytest -q tests                                   # 同样可用
"""

from __future__ import annotations

import io
import os
import random
import shutil
import sys
import subprocess
import unittest
import time
from contextlib import redirect_stderr, redirect_stdout
from fractions import Fraction

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import lambda2                                                    # noqa: E402
from lambda2 import evaluate, render                              # noqa: E402


def L(text):
    """元组树叶子。"""
    return ('v', text)


def slow(fn):
    return unittest.skipUnless(os.environ.get("LAMBDA2_SLOW") == "1",
                               "设 LAMBDA2_SLOW=1 才跑（与 v1.0.0 对拍，耗时数十秒）")(fn)


class ExprParser:
    """独立的递归下降解析器，用来反向验证 render() 的括号是否符合数学惯例。

    规则：+ - 左结合，* / 左结合，^ 右结合，括号任意，字面量只能是若干个 2。
    """

    def __init__(self, text):
        self.s = text
        self.i = 0

    def peek(self):
        return self.s[self.i] if self.i < len(self.s) else None

    def eat(self, ch):
        if self.peek() != ch:
            raise AssertionError(f"期望 {ch!r}，实际 {self.peek()!r} @ {self.i} in {self.s}")
        self.i += 1

    def parse(self):
        v = self.term()
        while self.peek() in ('+', '-'):
            op = self.s[self.i]
            self.i += 1
            rhs = self.term()
            v = v + rhs if op == '+' else v - rhs
        return v

    def parse_top(self):
        v = self.parse()
        if self.i != len(self.s):
            raise AssertionError(f"未吃完：{self.s[self.i:]!r}")
        return v

    def term(self):
        v = self.factor()
        while self.peek() in ('*', '/'):
            op = self.s[self.i]
            self.i += 1
            rhs = self.factor()
            v = v * rhs if op == '*' else v / rhs
        return v

    def factor(self):
        base = self.atom()
        if self.peek() == '^':
            self.i += 1
            return base ** self.factor()      # 右结合
        return base

    def atom(self):
        if self.peek() == '(':
            self.eat('(')
            v = self.parse()
            self.eat(')')
            return v
        start = self.i
        while self.peek() == '2':
            self.i += 1
        if self.i == start:
            raise AssertionError(f"无法解析 @ {self.i} in {self.s}")
        return Fraction(int('2' * (self.i - start)))


def parse_expr(text):
    return ExprParser(text).parse_top()


def random_tree(rng, depth):
    """随机生成一棵只由 2 组成的表达式树（保证求值合法）。"""
    if depth <= 0 or rng.random() < 0.25:
        return L('2' * rng.randint(1, 3))
    op = rng.choice('+-*/^')
    for _ in range(60):                 # 拒绝采样：非整数指数、0 除、天文数字都重来
        left = random_tree(rng, depth - 1)
        right = random_tree(rng, depth - 1)
        if op == '^':                   # 先卡指数大小，免得真去算 222^22222
            e = evaluate(right)
            if e.denominator != 1 or abs(e.numerator) > 12:
                continue
            if evaluate(left) == 0 and e.numerator <= 0:
                continue
        try:
            value = evaluate((op, left, right))
        except Exception:
            continue
        if (value.numerator.bit_length() > 30
                or value.denominator.bit_length() > 30):
            continue
        return (op, left, right)
    return L('2')


class TestRender(unittest.TestCase):
    """报告第 5 点：括号与优先级必须与人类数学约定一致。"""

    def test_known_bracket_cases(self):
        cases = [
            (('-', L('2'), L('2')), '2-2'),
            (('-', ('+', L('2'), L('2')), L('2')), '2+2-2'),
            (('+', L('2'), ('+', L('2'), L('2'))), '2+(2+2)'),
            (('^', L('2'), ('^', L('2'), L('2'))), '2^2^2'),
            (('^', ('^', L('2'), L('2')), L('2')), '(2^2)^2'),
            (('/', L('2'), ('*', L('2'), L('2'))), '2/(2*2)'),
            (('*', ('/', L('2'), L('2')), L('2')), '2/2*2'),
            (('-', L('2'), ('-', L('2'), L('2'))), '2-(2-2)'),
            (('*', ('+', L('2'), L('2')), L('2')), '(2+2)*2'),
            (('+', L('22'), ('/', L('2'), L('2'))), '22+2/2'),
        ]
        for tree, want in cases:
            self.assertEqual(render(tree), want)

    def test_render_roundtrip_random_trees(self):
        rng = random.Random(20261222)
        for _ in range(400):
            t = random_tree(rng, 4)
            text = render(t)
            self.assertEqual(parse_expr(text), evaluate(t), f"渲染歧义：{text}")


class TestEvaluate(unittest.TestCase):
    def test_basic_values(self):
        self.assertEqual(evaluate(('-', ('+', L('2'), L('2')), L('2'))), Fraction(2))
        self.assertEqual(evaluate(('/', L('22'), L('2'))), Fraction(11))

    def test_non_integer_exponent_raises(self):
        with self.assertRaises(ValueError):
            evaluate(('^', L('2'), ('/', L('2'), L('4'))))

    def test_pool_matches_tuple_evaluate(self):
        """节点表版本与元组版本必须给出同一个字符串和同一个值。"""
        p = lambda2.NodePool()
        a = p.add_leaf('2')
        b = p.add_leaf('22')
        n1 = p.add_node(lambda2.OP_CODE['+'], a, b)
        n2 = p.add_node(lambda2.OP_CODE['/'], n1, a)
        tree = ('/', ('+', L('2'), L('22')), L('2'))
        self.assertEqual(p.render(n2), render(tree))
        self.assertEqual(p.evaluate(n2), evaluate(tree))
        self.assertEqual(p.twos[n2], 4)
        self.assertEqual(p.length[n2], len(render(tree)))

    def test_probe_matches_add_node_and_render(self):
        """O(1) 长度预测必须与 add_node 记录、与 render 实际输出三方一致。

        这是整套加速的地基：预测错了，层内择优就会留下更长的式子。
        """
        p = lambda2.NodePool()
        leaf = p.add_leaf('2')                       # 等效优先级 ATOM
        c1 = p.add_node(lambda2.OP_CODE['+'], leaf, leaf)
        c2 = p.add_node(lambda2.OP_CODE['*'], leaf, leaf)
        c3 = p.add_node(lambda2.OP_CODE['^'], leaf, leaf)
        kids = (leaf, c1, c2, c3)
        for op in '+-*/^':
            code = lambda2.OP_CODE[op]
            for left in kids:
                for right in kids:
                    guess = p.probe(code, p.prec[left], p.length[left],
                                    p.prec[right], p.length[right])
                    nid = p.add_node(code, left, right)
                    self.assertEqual(guess, p.length[nid],
                                     f"{op} 长度预测与记录不符")
                    self.assertEqual(guess, len(p.render(nid)),
                                     f"{op} 长度预测与渲染不符")


class TestKnownLambda(unittest.TestCase):
    """报告“测试与基准方案”里点名的边界用例。"""

    @classmethod
    def setUpClass(cls):
        cls.solver = lambda2.Solver(max_n=6, use_cache=False, quiet=True)

    def test_expected_values(self):
        want = {
            '2': 1,
            '0': 2, '1': 2, '4': 2, '22': 2,
            '3': 3, '6': 3, '11': 3, '24': 3, '222': 3,
            '3/2': 4, '2/3': 4, '5': 4, '8': 3, '16': 3, '-3': 4,
            '7': 5, '-5/4': 6, '1/2': 3,
        }
        for text, n in want.items():
            x = Fraction(text)
            r = self.solver.solve(x)
            self.assertIsNotNone(r, f"{text} 在 n≤6 内没找到")
            got, node = r
            self.assertEqual(got, n, f"λ₂({text}) 期望 {n}，实得 {got}")
            expr = self.solver.expr(node)
            self.assertEqual(parse_expr(expr), x, f"{text}: {expr} 反解不等")
            self.assertEqual(self.solver.pool.twos[node], n, f"{text}: {expr} 2 的个数不对")

    def test_missing_target_returns_none(self):
        self.assertIsNone(self.solver.solve(Fraction(2097152)))

    def test_self_verify(self):
        n = self.solver.self_verify()
        self.assertGreater(n, 1000)


class TestLiteralNotPruned(unittest.TestCase):
    """v1.0.0 缺陷：拼接字面量被 val_limit 吃掉，导致 λ₂(2222222) 报成 >7。"""

    def test_six_digit_literal(self):
        s = lambda2.Solver(max_n=6, use_cache=False, quiet=True)
        r = s.solve(Fraction(222222))
        self.assertIsNotNone(r)
        self.assertEqual(r[0], 6)

    def test_seven_digit_literal(self):
        s = lambda2.Solver(max_n=7, use_cache=False, quiet=True)
        r = s.solve(Fraction(2222222))
        self.assertIsNotNone(r, "拼接字面量不该被 --limit 丢弃")
        self.assertEqual(r[0], 7)
        self.assertEqual(s.expr(r[1]), '2222222')


class TestGuards(unittest.TestCase):
    """护栏：--exp-max / --max-bits / --limit，以及 --exact 放开后的差异。"""

    def test_exp_max_zero_forbids_positive_powers(self):
        """API 层面 exp_max=0 是“只许 0 次幂”，不是“不限”（v1.1.0 修掉的 falsy 陷阱）。"""
        s = lambda2.Solver(max_n=5, exp_max=0, use_cache=False, quiet=True)
        ref = lambda2.Solver(max_n=5, use_cache=False, quiet=True)
        self.assertGreater(s.skips['exp'], 0)
        self.assertEqual(ref.solve(Fraction(16))[0], 3)    # 2^2^2
        self.assertEqual(s.solve(Fraction(16))[0], 4)      # 只剩 2*2*2*2
        self.assertEqual(s.solve(Fraction(4))[0], 2)       # 2+2 不受影响
        self.assertLess(len(s.layers[5]), len(ref.layers[5]))

    def test_tiny_bits_guard_skips_pow(self):
        a = lambda2.Solver(max_n=6, max_bits=80, use_cache=False, quiet=True)
        b = lambda2.Solver(max_n=6, max_bits=6, use_cache=False, quiet=True)
        self.assertGreater(b.skips['pow'], a.skips['pow'])
        self.assertLess(len(b.layers[6]), len(a.layers[6]))

    def test_zero_base_pow_never_added(self):
        s = lambda2.Solver(max_n=5, use_cache=False, quiet=True)
        # 0^0 与 0^-1 都不该出现；0 本身由 2-2 得到
        r = s.solve(Fraction(0))
        self.assertEqual(r[0], 2)
        self.assertEqual(s.expr(r[1]), '2-2')

    def test_exact_mode_finds_big_power_target(self):
        constrained = lambda2.Solver(max_n=5, use_cache=False, quiet=True)
        self.assertIsNone(constrained.solve(Fraction(2097152)))   # 2^21，超 --limit
        exact = lambda2.Solver(max_n=5, exact=True, use_cache=False, quiet=True)
        r = exact.solve(Fraction(2097152))
        self.assertIsNotNone(r, "--exact 应能找到 2^21 = 2^22/2")
        self.assertEqual(r[0], 4)
        self.assertEqual(parse_expr(exact.expr(r[1])), Fraction(2097152))

    def test_exact_mode_counts_guard_hits(self):
        small = lambda2.Solver(max_n=5, exact=True, max_bits=40,
                               use_cache=False, quiet=True)
        big = lambda2.Solver(max_n=5, exact=True, max_bits=4096,
                             use_cache=False, quiet=True)
        self.assertGreater(small.skips['bits'] + small.skips['pow'], 0)
        self.assertGreater(small.skipped, big.skipped)
        self.assertLess(len(small.layers[5]), len(big.layers[5]))
        # 护栏没触发时，--exact 的结果必须与放开 limit 的约束模型一致
        wide = lambda2.Solver(max_n=5, val_limit=None, exp_max=None, max_bits=4096,
                              use_cache=False, quiet=True)
        self.assertEqual({n: set(wide.layers[n]) for n in wide.layers},
                         {n: set(big.layers[n]) for n in big.layers})


class TestCLI(unittest.TestCase):
    """负分数入参（报告没发现、实测踩到的 bug）。"""

    @staticmethod
    def cli(argv):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            lambda2.main(argv)
        return out.getvalue(), err.getvalue()

    def test_negative_fraction_positional(self):
        out, _ = self.cli(['-5/4', '--max-n', '6', '--no-cache', '--quiet'])
        self.assertIn('λ₂(-5/4) = 6', out)
        self.assertIn('✓', out)

    def test_negative_fraction_after_double_dash(self):
        # "--" 之后一切都算位置参数，所以选项要写在它前面
        out, _ = self.cli(['--max-n', '6', '--no-cache', '--quiet', '--', '-3/2'])
        self.assertIn('λ₂(-3/2)', out)

    def test_negative_int_and_decimal(self):
        for token, needle in (('-7', 'λ₂(-7)'), ('-0.5', 'λ₂(-1/2)')):
            out, _ = self.cli([token, '--max-n', '6', '--no-cache', '--quiet'])
            self.assertIn(needle, out)

    def test_bad_number_exits(self):
        with self.assertRaises(SystemExit):
            self.cli(['abc', '--no-cache'])

    def test_json_output(self):
        import json
        out, _ = self.cli(['2222222', '--json', '--max-n', '7', '--no-cache', '--quiet'])
        data = json.loads(out)
        self.assertEqual(data['lambda2'], 7)
        self.assertEqual(data['expr'], '2222222')
        self.assertTrue(data['found'])

    def test_table_mode(self):
        out, _ = self.cli(['0', '5', '--max-n', '4', '--no-cache', '--quiet'])
        self.assertIn('λ₂(x)', out)
        self.assertIn('2+2', out)

    def test_show_set_semantics_note(self):
        out, _ = self.cli(['--show-set', '2', '--no-cache', '--quiet'])
        self.assertIn('λ₂ 恰好等于 2', out)
        self.assertIn('22', out)

    def test_cli_survives_non_utf8_console(self):
        """英文 Windows 的控制台/管道常是 cp1252/cp437，打印 λ₂ 曾直接崩。

        这里用最狠的 ascii 编码跑一遍真子进程：程序必须正常退出，
        表达式（纯 ASCII）必须完整可见，哪怕中文变成替换符。
        """
        env = dict(os.environ, PYTHONIOENCODING="ascii", PYTHONUTF8="0")
        proc = subprocess.run(
            [sys.executable, os.path.join(ROOT, "lambda2.py"),
             "--quiet", "--no-cache", "--max-n", "4", "11"],
            capture_output=True, text=True, encoding="ascii",
            errors="replace", env=env)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn("22/2", proc.stdout)

    def test_json_survives_non_utf8_console(self):
        env = dict(os.environ, PYTHONIOENCODING="cp1252", PYTHONUTF8="0")
        proc = subprocess.run(
            [sys.executable, os.path.join(ROOT, "lambda2.py"),
             "--quiet", "--no-cache", "--json", "--max-n", "4", "11"],
            capture_output=True, text=True, encoding="utf-8",
            errors="replace", env=env)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        import json
        data = json.loads(proc.stdout)
        self.assertEqual(data["expr"], "22/2")


class TestCache(unittest.TestCase):
    # 注意：这里不用 tempfile.mkdtemp()。在受限沙箱里，临时区下新建的
    # 子目录可能不可写（mkstemp 甚至会阻塞），而工作区子目录一定可用。
    TMP_ROOT = os.path.join(ROOT, '.cache-tests')

    def setUp(self):
        self.dir = os.path.join(
            self.TMP_ROOT, f"{os.getpid()}-{self._testMethodName}")
        try:
            os.makedirs(self.dir, exist_ok=True)
            with open(os.path.join(self.dir, '.w'), 'w') as fh:
                fh.write('x')
            os.remove(os.path.join(self.dir, '.w'))
        except OSError as exc:
            self.skipTest(f"缓存目录不可写：{exc}")

    def tearDown(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def _solve(self, **kw):
        kw.setdefault('max_n', 4)
        kw.setdefault('cache_dir', self.dir)
        kw.setdefault('quiet', True)
        return lambda2.Solver(**kw)

    def test_roundtrip_identical(self):
        a = self._solve(use_cache=False)
        b = self._solve(use_cache=True)          # 冷启动并写缓存
        self.assertTrue(b.cache_bytes > 0)
        c = self._solve(use_cache=True)          # 热启动
        self.assertTrue(c.cache_loaded)
        for n in range(1, 5):
            self.assertEqual(set(a.layers[n]), set(c.layers[n]))
            for v in a.layers[n]:
                self.assertEqual(a.expr(a.layers[n][v]), c.expr(c.layers[n][v]))
        # 不应残留 mkstemp 临时文件
        leftovers = [f for f in os.listdir(self.dir) if f.startswith('.lambda2_')]
        self.assertEqual(leftovers, [])

    def test_params_change_key(self):
        base = self._solve(use_cache=True)
        path = base._cache_path()
        self.assertIn(lambda2.VERSION, os.path.basename(path))
        variants = [dict(max_n=4), dict(val_limit=10**7), dict(exp_max=10),
                    dict(keep_all=True), dict(exact=True), dict(max_bits=120)]
        keys = set()
        for kw in variants:
            keys.add(self._solve(**kw)._cache_key())
        self.assertEqual(len(keys), len(variants), "不同参数应落在不同缓存文件上")

    def test_incremental_deepening_reuses_cache(self):
        self._solve(max_n=4, use_cache=True)
        deep = self._solve(max_n=6, use_cache=True)
        self.assertTrue(deep.cache_loaded)
        self.assertEqual(deep.depth, 6)
        fresh = self._solve(max_n=6, use_cache=False)
        for n in range(1, 7):
            self.assertEqual(set(deep.layers[n]), set(fresh.layers[n]))

    def test_corrupt_cache_is_ignored(self):
        s = self._solve(use_cache=True)
        path = s._cache_path()
        with open(path, 'r+b') as fh:
            fh.seek(40)
            fh.write(b'\x00\x01\x02\x03')
        c = self._solve(use_cache=True)
        self.assertFalse(c.cache_loaded)
        self.assertEqual(c.depth, 4)             # 照常重建出来了

    def test_truncated_cache_is_ignored(self):
        s = self._solve(use_cache=True)
        path = s._cache_path()
        with open(path, 'r+b') as fh:
            data = fh.read()
        with open(path, 'wb') as fh:
            fh.write(data[:len(data) // 2])
        c = self._solve(use_cache=True)
        self.assertFalse(c.cache_loaded)

    def test_clear_cache(self):
        self._solve(use_cache=True)
        self.assertTrue(os.listdir(self.dir))
        removed = lambda2.Solver.clear_cache(self.dir)
        self.assertGreaterEqual(removed, 1)
        self.assertEqual(os.listdir(self.dir), [])


class TestDeterminism(unittest.TestCase):
    def test_same_result_across_runs(self):
        a = lambda2.Solver(max_n=6, use_cache=False, quiet=True)
        b = lambda2.Solver(max_n=6, use_cache=False, quiet=True)
        for n in range(1, 7):
            self.assertEqual(list(a.layers[n].keys()), list(b.layers[n].keys()))
            self.assertEqual([a.expr(a.layers[n][v]) for v in a.layers[n]],
                             [b.expr(b.layers[n][v]) for v in b.layers[n]])


class _StubAsync:
    """`.get(timeout)` 的语义是：等待超过 timeout 就抛 TimeoutError。"""

    blocking = 0.05

    def get(self, timeout=None):
        time.sleep(min(self.blocking, timeout or self.blocking))
        if timeout is not None and timeout < self.blocking:
            raise TimeoutError("模拟：任务提交后无响应")
        return [1]


class _StubPool:
    """能建池、但一提交任务就卡死的进程池替身。"""

    def __init__(self, *args, **kwargs):
        pass

    def map_async(self, fn, iterable, chunksize=1):
        return _StubAsync()

    def terminate(self):
        pass

    def join(self):
        pass


class TestParallelJobs(unittest.TestCase):
    """--jobs 只该改变用时，不该改变结果。"""

    @slow
    def test_jobs_matches_single_thread(self):
        a = lambda2.Solver(max_n=7, use_cache=False, quiet=True, jobs=1)
        b = lambda2.Solver(max_n=7, use_cache=False, quiet=True, jobs=4)
        try:
            self.assertGreater(b.jobs, 1, "进程池没建起来（环境禁用？），本用例失去意义")
            for n in range(1, 8):
                self.assertEqual(list(a.layers[n].keys()), list(b.layers[n].keys()),
                                 f"n={n} 层内容或顺序不符")
                for v in a.layers[n]:
                    self.assertEqual(a.expr(a.layers[n][v]), b.expr(b.layers[n][v]),
                                     f"n={n} 值 {v} 的表达式不符")
            self.assertEqual(a.skips, b.skips, "护栏计数不符")
            # 不断言节点 id 序列：分块顺序会改变“哪些候选被记为备选”，
            # 那些被丢弃的备选节点占用的编号自然不同；层集合、表达式、
            # 长度与护栏计数才是对外有意义的不变量（上面已逐项比对）。
            self.assertEqual(len(a.layers[7]), len(b.layers[7]))
            self.assertEqual([len(a.expr(a.layers[7][v])) for v in a.layers[7]],
                             [len(b.expr(b.layers[7][v])) for v in b.layers[7]])
        finally:
            b.close()

    def test_pool_failure_falls_back_to_serial(self):
        s = lambda2.Solver(max_n=4, use_cache=False, quiet=True, jobs=2)
        try:
            self.assertEqual(s.depth, 4)
            self.assertEqual(s.solve(Fraction(11))[0], 3)
            if s.jobs == 1:                     # 池建不起来：必须安静退回单线程
                self.assertTrue(s._pool_failed)
        finally:
            s.close()
            s.close()                           # close 必须可重复调用

    def test_warmup_timeout_guard_rejects_broken_pool(self):
        """能建池但提交任务会卡死的环境，必须靠握手超时挡掉。"""
        s = lambda2.Solver(max_n=3, use_cache=False, quiet=True, jobs=2,
                           auto_build=False)
        s.pool_startup_timeout = 0.001          # 故意让握手超时
        real_pool = None
        try:
            import multiprocessing
            real_pool = multiprocessing.Pool
            multiprocessing.Pool = lambda *a, **k: _StubPool()
            self.assertIsNone(s._pool())
            self.assertTrue(s._pool_failed)
            self.assertEqual(s.jobs, 1)
            s.ensure(3)
            self.assertEqual(s.depth, 3)        # 回退后照常算完
        finally:
            if real_pool is not None:
                multiprocessing.Pool = real_pool
            s.close()


class TestDifferentialAgainstV1(unittest.TestCase):
    """证明三项优化对 λ₂ 数值与最短渲染长度都是无损的。"""

    @staticmethod
    def _ref_table(ref):
        """{值: (最小层, 该层最短渲染长度)}"""
        out = {}
        for n in range(1, ref.max_n + 1):
            for v, tree in ref.T[n].items():
                if v not in out:
                    out[v] = (n, len(render(tree)))
        return out

    @slow
    def test_keep_all_layers_equal_v1(self):
        from reference_v1 import ReferenceSolver
        n = 6
        ref = ReferenceSolver(max_n=n)
        new = lambda2.Solver(max_n=n, use_cache=False, quiet=True, keep_all=True)
        for k in range(1, n + 1):
            self.assertEqual(set(new.layers[k]), set(ref.S[k]),
                             f"keep-all 第 {k} 层与 v1.0.0 不一致")
            for v in ref.S[k]:
                self.assertLessEqual(len(new.expr(new.layers[k][v])),
                                     ref.best_len(k, v),
                                     f"{v}: 新实现渲染变长了")

    @slow
    def test_pruned_layers_equal_minimal_subset(self):
        from reference_v1 import ReferenceSolver
        n = 6
        ref = ReferenceSolver(max_n=n)
        new = lambda2.Solver(max_n=n, use_cache=False, quiet=True)   # 默认剪枝
        earlier = set()
        for k in range(1, n + 1):
            expect = set(ref.S[k]) - earlier
            self.assertEqual(set(new.layers[k]), expect, f"第 {k} 层剪枝结果不符")
            earlier |= set(ref.S[k])
        table = self._ref_table(ref)
        for v, (k, ln) in table.items():
            r = new.solve(v)
            self.assertIsNotNone(r, f"{v} 丢了")
            self.assertEqual(r[0], k, f"λ₂({v}) 变了：{k} → {r[0]}")
            self.assertLessEqual(len(new.expr(r[1])), ln, f"{v} 的渲染变长了")

    @slow
    def test_exact_matches_unconstrained_reference(self):
        from reference_v1 import ReferenceSolver
        n = 4
        bits = 4096
        ref = ReferenceSolver(max_n=n, val_limit=10**400, exp_max=10**6,
                              pow_bits=bits)
        # 参考实现没有“最小层剪枝”，所以这里必须 keep_all=True 才同语义可比
        new = lambda2.Solver(max_n=n, exact=True, max_bits=bits, keep_all=True,
                             use_cache=False, quiet=True)
        for k in range(1, n + 1):
            self.assertEqual(set(new.layers[k]), set(ref.S[k]),
                             f"--exact 第 {k} 层与无剪枝参考不一致")
            self.assertEqual(new.skips['bits'], 0)
        # 剪枝模式在 --exact 下同样必须等于“最小层”子集
        pruned = lambda2.Solver(max_n=n, exact=True, max_bits=bits,
                                use_cache=False, quiet=True)
        earlier = set()
        for k in range(1, n + 1):
            self.assertEqual(set(pruned.layers[k]), set(ref.S[k]) - earlier,
                             f"--exact 剪枝第 {k} 层不符")
            earlier |= set(ref.S[k])

    @slow
    def test_reference_reproduces_seven_digit_gap(self):
        """v1.0.0 在默认 limit 下确实找不到 2222222（这条锁住“我们修了什么”）。"""
        from reference_v1 import ReferenceSolver
        ref = ReferenceSolver(max_n=7)
        self.assertNotIn(Fraction(2222222), ref.S[7])

    @unittest.skipUnless(os.environ.get("LAMBDA2_VERY_SLOW") == "1",
                         "设 LAMBDA2_VERY_SLOW=1 才跑（v1.0.0 到 n=8，约半分钟）")
    def test_depth8_layers_and_lengths_equal_v1(self):
        """把无损性证据推到 n=8（limit 取 10^9，避开字面量修正带来的已知差异）。"""
        from reference_v1 import ReferenceSolver
        n, limit, exp = 8, 10**9, 25
        ref = ReferenceSolver(max_n=n, val_limit=limit, exp_max=exp)
        keep = lambda2.Solver(max_n=n, val_limit=limit, exp_max=exp, keep_all=True,
                              use_cache=False, quiet=True)
        prune = lambda2.Solver(max_n=n, val_limit=limit, exp_max=exp,
                               use_cache=False, quiet=True)
        earlier = set()
        for k in range(1, n + 1):
            self.assertEqual(set(keep.layers[k]), set(ref.S[k]),
                             f"keep-all 第 {k} 层规模不符")
            self.assertEqual(set(prune.layers[k]), set(ref.S[k]) - earlier,
                             f"剪枝第 {k} 层不等于最小层子集")
            earlier |= set(ref.S[k])
            for v in ref.S[k]:
                self.assertLessEqual(len(keep.expr(keep.layers[k][v])),
                                     ref.best_len(k, v),
                                     f"n={k} 值 {v} 的渲染变长了")
        # λ₂ 数值必须逐个相同
        table = self._ref_table(ref)
        self.assertTrue(table)
        for v, (k, ln) in table.items():
            r = prune.solve(v)
            self.assertIsNotNone(r, f"{v} 丢了")
            self.assertEqual(r[0], k, f"λ₂({v}) 变了：{k} → {r[0]}")
            self.assertLessEqual(len(prune.expr(r[1])), ln)


if __name__ == '__main__':
    unittest.main(verbosity=2)
