# Linear Probing Revisited & AdaptiveZombieHT 实验复现与改进代码包

本仓库为《数据结构与算法》课程论文汇报的完整复现与改进实验代码包。

- **汇报幻灯片 PDF**：[`slides/LinearProbing-Slides.pdf`](slides/LinearProbing-Slides.pdf)
- **主论文**：Michael A. Bender, Bradley C. Kuszmaul, William Kuszmaul, *Linear Probing Revisited: Tombstones Mark the Death of Primary Clustering*, FOCS 2021.
- **后续工作**：Yuvaraj Chesetti, Benwei Shi, Jeff M. Phillips, Prashant Pandey, *Zombie Hashing: Reanimating Tombstones in a Graveyard*, SIGMOD 2025.
- **本文探索与改进**：针对动态变化的负载因子 $\alpha(t)$ 与读写比 $\rho(t)$，提出面向全周期的自适应策略 **`AdaptiveZombieHT`**（在线 4096-op 轻量监测 + 低负载蓝区门控与平滑零残留清扫 + 闭式最优墓碑间距 $c_p^*(\rho) = 2 + \sqrt{\frac{2\gamma(2-\rho)}{\rho}}$）。

---

## 目录结构与 PPT 页码对应

```text
LinearProbing-Exp-Package/
├── README.md                      # 本文档
├── .gitignore
├── Makefile                       # Linux / macOS / MSYS2 一键编译、测试、运行与出图
├── run_all.ps1                    # Windows PowerShell 一键编译、测试、运行与出图
├── slides/
│   └── LinearProbing-Slides.pdf   # 完整 15 页课程汇报幻灯片
├── src/
│   ├── hash_common.hpp            # SplitMix64 哈希、xorshift64* 随机数、纳秒计时与分位数统计
│   ├── hash_tables.hpp            # 核心实现：RobinHoodHT / TombstoneOrderedHT / GraveyardHT / ZombieHT / AdaptiveZombieHT
│   ├── test_correctness.cpp       # 11 项差异化 Fuzz + 不变量 + 高→低负载零残留清扫断言测试
│   ├── exp1_theory.cpp            # 实验 1（Slide 8）：80%–98% 悬停负载与纯插入探测步数复现
│   ├── exp2_engineering.cpp       # 实验 2-95%（Slide 9–10）：95% 负载 120 轮老化吞吐与 50-op 批延迟
│   ├── exp2a_99pct.cpp            # 实验 2-99%（Slide 9–10）：99% 极高负载 120 轮老化吞吐与 50-op 批延迟
│   ├── exp3_phase_diagram.cpp     # 实验 3（Slide 12）：6×6（负载 × 写比例）二维相图
│   └── exp4_gamma_sweep.cpp       # 实验 4（Slide 14）：4 阶段动态漂移负载 + 仅门控消融 + γ 等距扫描（3 次重复锁步）
├── scripts/
│   ├── plot_exp1a_clean.py        # 生成 figures/exp1a_scaling_clean.png（Slide 8）
│   ├── plot_exp2a_v2.py           # 生成 figures/exp2a_throughput_95_99.png & exp2a_latency_3methods.png（Slide 9–10）
│   ├── plot_exp3_clean.py         # 生成 figures/exp3_heatmap_clean.png（Slide 12）
│   └── plot_exp4_gamma.py         # 生成 figures/exp4_adaptive_gamma.png（Slide 14）
├── results/                       # 已验证的原始实验 CSV 数据（与 PPT 逐位对应）
└── figures/                       # 由 scripts/ 从 results/ 直接生成的最终图表
```

---

## 环境依赖与快速复现

- **C++ 编译器**：支持 C++17 的 `g++`（测试环境：MSYS2 UCRT64 `g++ 15.1.0`，`-O3 -std=c++17`）
- **Python 绘图**（可选，仅重绘图表需要）：Python 3.10+，`numpy`、`matplotlib`

### Windows PowerShell
```powershell
.\run_all.ps1            # 一键编译 + 11 项正确性测试 + 运行实验 1–4 + 出图
.\run_all.ps1 -TestOnly  # 仅编译并运行正确性测试
```

### Linux / macOS / MSYS2
```bash
make test     # 编译并运行全部 11 项正确性测试
make run      # 运行实验 1–4（生成 results/*.csv）
make plot     # 从 results/*.csv 重绘 figures/*.png
make all      # 一键执行 test + run + plot
```

---

## 实验结果预览（与 PPT 逐位对应）

### 实验 1：高负载插入探测步数复现（Slide 8）
- 98% 悬停负载（$x=50, N=2^{18}$）：无墓碑 `1250.5` 步 → 小窗口 `525` → 大窗口 `341` → `ZombieHT 190` → `GraveyardHT 96` 步（减少 13×）；
- 98% 纯插入：无墓碑 `1007` 步 → `GraveyardHT 92` 步（减少 10.9×）。

![Exp 1 Scaling](figures/exp1a_scaling_clean.png)

### 实验 2：95% 与 99% 高负载 120 轮老化吞吐与 50-op 插入批延迟（Slide 9–10）
- 95% 负载（$N=2^{20}$）：`ZombieHT` `2.25 Mops/s`（4.2× `Graveyard 0.53`，1.53× `RobinHood 1.48`），Max 延迟 `4.44 ms`（较 `Graveyard 69.6 ms` 降低 15.7×）；
- 99% 负载（$x=100$）：`ZombieHT` `0.833 Mops/s`（6.5× `RobinHood 0.128`，3.4× `Graveyard 0.247`），中位 `163 μs`（比 RH 低 7.2×）、Max `2.12 ms`（比 Graveyard `21.8 ms` 低 10.3×）。

![Exp 2 Throughput](figures/exp2a_throughput_95_99.png)
![Exp 2 Latency](figures/exp2a_latency_3methods.png)

### 实验 3：负载因子 × 写比例二维相图（Slide 12）
- 蓝区（$\le 85\%$ 及 $95\%\cdot 2\%$ 写）：无墓碑 `RobinHoodHT` 全面胜出；红区（$\ge 95\%$ 且写 $\ge 5\%$）：`ZombieHT` 最高提速 `2.65×`。

![Exp 3 Phase Diagram](figures/exp3_heatmap_clean.png)

### 实验 4：4 阶段动态漂移负载、消融与 $\gamma$ 扫描（Slide 14）
- 3 次重复锁步同频均值（$N=2^{19}$，轮内随机交错）：`AdaptiveZombieHT (γ=0.8)` 达 **`7.55 Mops/s`**（+59% vs `RobinHood 4.74`，+17.6% vs `静态 Zombie 6.42`，3.1× vs `Graveyard 2.45`），50-op 批 Max 延迟全区间 `528–823 μs`（vs `Graveyard 24.6 ms`）；
- 消融验证：主力增益来自蓝区门控与平滑清扫（仅门控固定 $c_p=3$ 达 `7.40`），$c_p^*(\rho)$ 在高负载读多阶段 2 额外提速 `+5.1%`（重建工作量降 `48.8%`），8 个 $\gamma \in [0.2, 1.6]$ 稳居 `7.40–7.55 Mops/s`。

![Exp 4 Adaptive Gamma](figures/exp4_adaptive_gamma.png)
