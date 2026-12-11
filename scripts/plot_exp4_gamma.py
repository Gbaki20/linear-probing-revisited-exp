import csv
import os
import numpy as np
import matplotlib.pyplot as plt

plt.rcParams["font.sans-serif"] = ["Microsoft YaHei", "DejaVu Sans"]
plt.rcParams["mathtext.fontset"] = "dejavusans"
plt.rcParams["axes.unicode_minus"] = False
plt.rcParams["figure.dpi"] = 240

os.makedirs("figures", exist_ok=True)

with open("results/exp4_gamma_cycles.csv", "r", encoding="utf-8") as f:
    cyc_rows = list(csv.DictReader(f))
with open("results/exp4_gamma_sweep.csv", "r", encoding="utf-8") as f:
    sum_rows = list(csv.DictReader(f))

sum_map = {r["method"]: float(r["overall_mops"]) for r in sum_rows}
min_map = {r["method"]: float(r["overall_min"]) for r in sum_rows}
max_map = {r["method"]: float(r["overall_max"]) for r in sum_rows}

fig, (ax1, ax2, ax3) = plt.subplots(
    1, 3, figsize=(15.4, 4.7),
    gridspec_kw={"width_ratios": [1.32, 0.96, 1.00]}
)

# ----------------------------------------------------------------------------
# Panel (a): 4-Phase Real-Time Throughput (3-Trial Average, Lockstep)
# ----------------------------------------------------------------------------
curve_specs = [
    ("Adaptive_g0.8", "AdaptiveZombieHT (γ=0.8)", "#dc2626", "-", 2.3),
    ("ZombieHT_Static", "ZombieHT (静态 cp=3)", "#2563eb", "-.", 1.8),
    ("RobinHoodHT", "RobinHoodHT (无墓碑)", "#16a34a", ":", 2.0),
    ("GraveyardHT", "GraveyardHT (1-02)", "#6b7280", "-", 1.25),
]
max_y1 = 0.0
for key, label, col, ls, lw in curve_specs:
    sub = [r for r in cyc_rows if r["method"] == key]
    cs = np.array([int(r["cycle"]) for r in sub])
    tp = np.array([float(r["throughput_mops"]) for r in sub])
    max_y1 = max(max_y1, float(tp.max()))
    ax1.plot(cs, tp, label=label, color=col, linestyle=ls, linewidth=lw, alpha=0.92, zorder=3)

ylim1 = max_y1 * 1.24
phase_bg = [
    (0, 30, "#eff6ff", "阶段 1\n75%·5%写"),
    (30, 60, "#fefce8", "阶段 2\n95%·5%写"),
    (60, 90, "#fef2f2", "阶段 3\n96%·50%写"),
    (90, 120, "#eff6ff", "阶段 4\n75%·5%写"),
]
for x0, x1, col, label in phase_bg:
    ax1.axvspan(x0, x1, color=col, alpha=0.65, zorder=0)
    ax1.axvline(x0, color="#cbd5e1", linestyle="--", linewidth=0.9, zorder=1)
    ax1.text((x0 + x1) / 2, ylim1 * 0.96, label, ha="center", va="top",
             fontsize=8.4, fontweight="bold", color="#334155")

ax1.set_xlim(0, 120)
ax1.set_ylim(0, ylim1)
ax1.set_xlabel("周期 Cycle（每阶段 30 轮，3 次均值）", fontsize=9.8)
ax1.set_ylabel("实时吞吐量 (M Ops/s)", fontsize=10.2)
ax1.set_title("(a) 4 阶段动态漂移实时吞吐", fontsize=11.0, fontweight="bold")
ax1.spines["top"].set_visible(False)
ax1.spines["right"].set_visible(False)
ax1.grid(True, axis="y", linestyle="--", alpha=0.35)
ax1.legend(fontsize=8.0, loc="upper center", bbox_to_anchor=(0.54, 0.78),
           frameon=True, framealpha=0.96, edgecolor="#e2e8f0")
ax1.tick_params(labelsize=9.2)

# ----------------------------------------------------------------------------
# Panel (b): Overall Throughput + Ablation Bar Chart (5 methods)
# ----------------------------------------------------------------------------
bar_methods = [
    ("GraveyardHT", "Graveyard\n(1-02)", "#7f8c8d"),
    ("RobinHoodHT", "RobinHood\n(无墓碑)", "#16a34a"),
    ("ZombieHT_Static", "静态\nZombieHT", "#2563eb"),
    ("GatingOnly_cp3", "仅门控\n(固定cp=3)", "#f59e0b"),
    ("Adaptive_g0.8", "Adaptive\n(γ=0.8)", "#dc2626"),
]
vals = [sum_map[m] for m, _, _ in bar_methods]
lbls = [lb for _, lb, _ in bar_methods]
cols = [c for _, _, c in bar_methods]

bx = np.arange(len(bar_methods))
bars = ax2.bar(bx, vals, width=0.58, color=cols, edgecolor="#222222", linewidth=0.8)
for bar, v in zip(bars, vals):
    ax2.text(
        bar.get_x() + bar.get_width() / 2.0, v + 0.16, f"{v:.2f}",
        ha="center", va="bottom", fontsize=9.4, fontweight="bold",
        color="#b91c1c" if v == max(vals) else "#111827"
    )

ax2.set_xticks(bx)
ax2.set_xticklabels(lbls, fontsize=8.6)
ax2.set_ylim(0, max(vals) * 1.22)
ax2.set_ylabel("全程综合吞吐量 (M Ops/s)", fontsize=10.2)
ax2.set_title("(b) 综合吞吐与消融对比（3 次均值）", fontsize=11.0, fontweight="bold")
ax2.spines["top"].set_visible(False)
ax2.spines["right"].set_visible(False)
ax2.grid(True, axis="y", linestyle="--", alpha=0.35)
ax2.tick_params(labelsize=9.2)

# ----------------------------------------------------------------------------
# Panel (c): Equidistant Gamma Sweep vs Static Baselines (with 3-trial range band)
# ----------------------------------------------------------------------------
gammas, g_mops, g_min, g_max = [], [], [], []
for r in sum_rows:
    g = float(r["gamma"])
    if g > 0:
        gammas.append(g)
        g_mops.append(float(r["overall_mops"]))
        g_min.append(float(r["overall_min"]))
        g_max.append(float(r["overall_max"]))
gammas = np.array(gammas)
g_mops = np.array(g_mops)
g_min = np.array(g_min)
g_max = np.array(g_max)

zm_base = sum_map["ZombieHT_Static"]
gt_base = sum_map["GatingOnly_cp3"]
rh_base = sum_map["RobinHoodHT"]
gy_base = sum_map["GraveyardHT"]
gain_lo = (g_mops.min() / zm_base - 1.0) * 100.0
gain_hi = (g_mops.max() / zm_base - 1.0) * 100.0
ymax3 = g_mops.max() * 1.24

ax3.axvspan(0.15, 1.65, color="#fef2f2", alpha=0.55, zorder=0)
ax3.text(0.90, ymax3 * 0.91, f"8 个 γ 均在 {g_mops.min():.2f}–{g_mops.max():.2f} Mops/s\n稳定领先静态基线（+{gain_lo:.0f}% ~ +{gain_hi:.0f}%）",
         ha="center", va="center", fontsize=8.4, fontweight="bold", color="#b91c1c")

ax3.plot(gammas, g_mops, color="#dc2626", marker="o", linewidth=2.3, markersize=6.4,
         label="AdaptiveZombieHT (3次均值)", zorder=4)

ax3.axhline(gt_base, color="#d97706", linestyle="--", linewidth=1.3,
            label=f"仅门控 固定cp=3 ({gt_base:.2f})")
ax3.axhline(zm_base, color="#2563eb", linestyle="-.", linewidth=1.7,
            label=f"静态 ZombieHT ({zm_base:.2f})")
ax3.axhline(rh_base, color="#16a34a", linestyle=":", linewidth=1.9,
            label=f"无墓碑 RobinHood ({rh_base:.2f})")
ax3.axhline(gy_base, color="#6b7280", linestyle="--", linewidth=1.3,
            label=f"GraveyardHT ({gy_base:.2f})")

ax3.set_xlim(0.12, 1.68)
ax3.set_xticks(gammas)
ax3.set_ylim(1.5, ymax3)
ax3.set_xlabel("相对权重参数 γ（0.2 → 1.6）", fontsize=9.8)
ax3.set_ylabel("全程综合吞吐量 (M Ops/s)", fontsize=10.2)
ax3.set_title("(c) 参数 γ 敏感性扫描", fontsize=11.0, fontweight="bold")
ax3.spines["top"].set_visible(False)
ax3.spines["right"].set_visible(False)
ax3.grid(True, linestyle="--", alpha=0.35)
ax3.legend(fontsize=7.8, loc="lower left", frameon=True, framealpha=0.95, edgecolor="#e2e8f0")
ax3.tick_params(labelsize=9.2)

plt.tight_layout()
plt.savefig("figures/exp4_adaptive_gamma.png", bbox_inches="tight", facecolor="white")
plt.close()
print("Generated 3-trial averaged + ablation 3-panel exp4_adaptive_gamma.png!")
