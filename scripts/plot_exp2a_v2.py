import csv
import os
import numpy as np
import matplotlib.pyplot as plt

plt.rcParams["font.sans-serif"] = ["Microsoft YaHei", "DejaVu Sans"]
plt.rcParams["mathtext.fontset"] = "dejavusans"
plt.rcParams["axes.unicode_minus"] = False
plt.rcParams["figure.dpi"] = 220

os.makedirs("figures", exist_ok=True)


def load_csv(path):
    with open(path, "r", encoding="utf-8") as f:
        return list(csv.DictReader(f))


def fmt_lat(us):
    if us >= 1000.0:
        return f"{us / 1000.0:.1f}ms"
    if us >= 100.0:
        return f"{us:.0f}us"
    return f"{us:.1f}us"


t95 = load_csv("results/exp2a_churn_throughput.csv")
t99 = load_csv("results/exp2a_99_throughput.csv")
l95 = load_csv("results/exp2a_latency_dist.csv")
l99 = load_csv("results/exp2a_99_latency.csv")

# ============================================================================
# Figure 2A-1: 95% vs 99% Load Churn Throughput (3 methods only, super clean)
# ============================================================================
methods_tput = [
    ("ZombieHT", "ZombieHT（去摊还）", "#1f77b4", "-", 2.2),
    ("RobinHoodHT", "RobinHoodHT（无墓碑）", "#d62728", "--", 2.0),
    ("GraveyardHT", "GraveyardHT（1-02）", "#2ca02c", "-", 2.0),
]

fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(12.6, 4.7))

for ax, rows, title in [
    (ax1, t95, "(a) 95% 负载（x = 20）120 轮老化吞吐"),
    (ax2, t99, "(b) 99% 负载（x = 100）120 轮老化吞吐"),
]:
    max_tp = 0.0
    for key, label, col, ls, lw in methods_tput:
        sub = [r for r in rows if r["method"] == key]
        cs = np.array([int(r["cycle"]) for r in sub])
        tp = np.array([float(r["throughput_mops"]) for r in sub])
        max_tp = max(max_tp, float(tp.max()))
        ax.plot(cs, tp, label=label, color=col, linestyle=ls, linewidth=lw, alpha=0.92)
    ax.set_xlabel("老化周期 Cycle", fontsize=10.5)
    ax.set_ylabel("吞吐量 (M Ops/s)", fontsize=10.5)
    ax.set_title(title, fontsize=11.8, fontweight="bold")
    ax.spines["top"].set_visible(False)
    ax.spines["right"].set_visible(False)
    ax.grid(True, linestyle="--", alpha=0.35)
    ax.legend(fontsize=9.5, loc="upper right", frameon=True, framealpha=0.94, edgecolor="#e2e8f0")
    ax.set_ylim(0, max_tp * 1.28)
    ax.tick_params(labelsize=10)

plt.tight_layout()
plt.savefig("figures/exp2a_throughput_95_99.png", bbox_inches="tight", facecolor="white")
plt.close()

# ============================================================================
# Figure 2A-2: Insertion Latency Distribution (3 methods only: 95% vs 99%)
# ============================================================================
lat_order = ["RobinHoodHT", "GraveyardHT", "ZombieHT"]
lat_labels = ["RobinHoodHT\n(无墓碑)", "GraveyardHT\n(1-02 原版)", "ZombieHT\n(去摊还)"]

fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(12.6, 4.7))

for ax, rows, title in [
    (ax1, l95, "(a) 95% 负载插入延迟分布（50 ops，log 刻度）"),
    (ax2, l99, "(b) 99% 负载插入延迟分布（50 ops，log 刻度）"),
]:
    ins_map = {r["method"]: r for r in rows if r["op"] == "insert"}
    p50 = [float(ins_map[m]["p50_us"]) for m in lat_order]
    mx = [float(ins_map[m]["max_us"]) for m in lat_order]

    x = np.arange(len(lat_order))
    w = 0.32
    b1 = ax.bar(x - w / 2, p50, w, label="P50 中位延迟", color="#4e79a7", edgecolor="#222222", linewidth=0.75)
    b2 = ax.bar(x + w / 2, mx, w, label="Max 最大延迟", color="#e15759", edgecolor="#222222", linewidth=0.75)

    for bars in (b1, b2):
        for bar in bars:
            h = bar.get_height()
            ax.text(
                bar.get_x() + bar.get_width() / 2.0, h * 1.15, fmt_lat(h),
                ha="center", va="bottom", fontsize=9.6, fontweight="bold", color="#111827"
            )

    ax.set_yscale("log")
    ymax = max(mx) * 3.8
    ax.set_ylim(5, ymax)
    ax.set_xticks(x)
    ax.set_xticklabels(lat_labels, fontsize=10.2)
    ax.set_ylabel("每 50 次插入延迟 (μs, log 刻度)", fontsize=10.5)
    ax.set_title(title, fontsize=11.5, fontweight="bold")
    ax.spines["top"].set_visible(False)
    ax.spines["right"].set_visible(False)
    ax.grid(True, axis="y", linestyle="--", alpha=0.35)
    ax.legend(fontsize=9.5, loc="upper left", frameon=True, framealpha=0.94, edgecolor="#e2e8f0")
    ax.tick_params(labelsize=10)

plt.tight_layout()
plt.savefig("figures/exp2a_latency_3methods.png", bbox_inches="tight", facecolor="white")
plt.close()

print("Generated exp2a_throughput_95_99.png & exp2a_latency_3methods.png!")
