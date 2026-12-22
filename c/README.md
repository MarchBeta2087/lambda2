# lambda2 C 版（`c/`）

λ₂(x) 完全枚举求解器的 C11 实现：与 `lambda2.py` v1.2.0 **逐字节等价的输出**
（含进度行、护栏计数、JSON 键序、中文提示语），大整数来自
[numextend](https://github.com/MarchBeta2087/numextend)（`vendor/numextend`
子模块，v1.8.1，只编译 `bigfrac` 依赖闭包）。

## 构建

```bash
git submodule update --init          # 拉 vendor/numextend
cmake -S c -B c/build                # MinGW/MSVC/gcc/clang 均可
cmake --build c/build --config Release -j
ctest --test-dir c/build -C Release  # 单元 + 反向解析 + fuzz + 缓存 + 对拍
```

要求：CMake ≥ 3.16、C11 编译器。Windows 支持 MSVC 与 MinGW-w64；
POSIX 走 pthreads，Windows 走 Win32 线程（不依赖 `threads.h`/winpthreads）。

## 用法

命令行与 Python 版一致（`--max-n/--limit/--exp-max/--max-bits/--exact/`
`--keep-all/--show-set/--self-verify/--json/--quiet/--jobs/--no-cache/`
`--cache-dir/--clear-cache/--version`），另有两处 C 版扩展：

* `--jobs K`：Python 是进程池，C 是**线程**（每任务独占局部 store，按固定
  任务序串行合并 → 任意 K 下输出逐字节一致，测试 `difftest.py` 与
  `test_basic` 的后端等价断言钉住）。
* `--store open|chain|sorted`：层存储的三种后端——开放寻址线性探测（默认）、
  桶头+链表、缓冲增长有序数组+二分。**三者产出的层顺序、节点 id、表达式
  完全一致**（find 只影响速度，不影响遍历序），可用来做结构对比实验。

## 与 Python 的等价契约（差分测试为什么能逐字节比）

1. **运算编码一致**：`OPS = ('', '+', '-', '*', '/', '^')` 的编码直接参与
   全序 `_better4` 的并列决胜，C 侧用同一组编码。
2. **遍历序即真源**：Python dict 的插入序决定 `merged.items()` 落表顺序，
   从而决定节点 id；C 的哈希表全部保持插入序（`ent[]` 追加数组 + 可换索引）。
3. **任务切分同源**：`CHUNKS_PER_SPLIT = 16`、`step = max(256, ⌈|S_j|/16⌉)`、
   任务序（i 升序、块起点升序）、`A × B块` 的内层循环序全部复刻。
4. **护栏同源**：`|v| ≤ limit`、`|e| ≤ exp_max`、`bit_len·|e| ≤ max-bits`
   （C 用除法阈值避免溢出）、`0^0`/`0^-n` 不计数的语义逐分支对齐。
5. **负指数乘方的符号**：`bigint_bin_pow` 自带负底奇偶符号，负分母由
   `bigfrac_from_ints` 归一——**不能**再额外取负（曾因此少算两个值，
   `-1/8000`、`-1/512000000000`，差分对拍当场抓获）。

## 缓存

替代 pickle 的自有二进制格式（`lambda2c_cache_v<ver>_<指纹>.bin`，与 Python
的 `.pkl` 互不干扰）：文件 = 32 字节 sha256 摘要 + body；body 含**与 Python
同一 canonical JSON** 的参数指纹输入（`sort_keys=True` 语义）、节点池并行数组、
各层插入序键值（大整数按 2^32 肢序列化）。原子写（临时文件 + fsync + 替换），
超 400 MiB 自动放弃并出声。浅缓存可向深续算，续算结果与全冷算逐字节一致。

## 已知差异（相对 Python 版）

* `--limit/--exp-max/--max-bits/--jobs` 解析为 int64（Python 支持任意整数）。
* `--version` 打印 `lambda2c <C版版本> (对齐 lambda2.py 1.2.0)`。
* `--help` 是手写文案（Python 用 argparse 自动生成）。
* 科学计数入参（`1e3`）与 `".5"`/`"5."` 由 C 侧解析器支持（与 Python
  `Fraction()` 语义对齐）；`--`（仅两个减号）作为参数分隔符同样有效。
* `sorted` 后端在大层上会明显变慢（缓冲归并 O(n log² n)、插入移动），
  设计用途是结构对比，不是性能。

## 性能

本机（16 核 Windows，gcc 16.2 Release，`--no-cache`，累计到该层）：

| 深度 | Python 1.2.0 | lambda2c `--jobs 1` | lambda2c `--jobs 0`（16 线程） |
| --- | ---: | ---: | ---: |
| n=9 建表 | 12.7 s | 4.5 s（2.8×） | 2.1 s（6.0×） |
| n=10 建表 | 91.7 s / 997 MiB | 29.2 s / 474 MiB（3.1×） | 40.6 s* |
| n=11 建表 | 326 s / 4.7 GiB（`--jobs 16`） | — | **81.4 s / 2.6 GiB** |

\* n=10 并行数字与另一任务同跑（CPU 争抢），空载更快；n=11 行的
`--show-set 11` 全量 5,745,307 行输出与 Python 逐字节一致（见 `tests/difftest.py`
与本次对拍记录）。线程收益只有 ~1.4× 的原因与 Python 版相同：合并与落表是
结构性的串行段（且 C 的串行段已经很快，并行段占比自然下降）。
