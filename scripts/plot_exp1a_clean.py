import csv
import os
import numpy as np
import matplotlib.pyplot as plt

plt.rcParams["font.sans-serif"] = ["Microsoft YaHei", "DejaVu Sans"]
plt.rcParams["mathtext.fontset"] = "dejavusans"
plt.rcParams["axes.unicode_minus"] = False
plt.rcParams["figure.dpi"] = 240

os.makedirs("figures", exist_ok=True)

with open("results/exp1a_hovering.csv", "r", encoding="utf-8") as f:
    rows_hov = list(csv.DictReader(f))

styles = {
    "RobinHood_NoTomb": ("无墓碑 RobinHood", "#d62728", "o", "-"),
    "Tomb_SmallR": (r"小窗口 $R = n/(2x)$", "#ff7f0e", "s", "--"),
    "Tomb_LargeR": (r"大窗口 $R = n/\log^2 x$", "#9467bd", "^", "-."),
    "ZombieHT": ("ZombieHT", "#1f77b4", "D", "-"),
    "GraveyardHT": ("GraveyardHT", "#2ca02c", "*", "-"),
}

fig, ax = plt.subplots(figsize=(7.2, 5.1))

for method, (label, color, marker, ls) in styles.items():
    sub = [r for r in rows_hov if r["method"] == method]
    xs = np.array([float(r["x"]) for r in sub])
    ys = np.array([float(r["avg_ins_probes"]) for r in sub])
    ax.plot(
        xs, ys,
        label=label,
        color=color, marker=marker, linestyle=ls,
        linewidth=2.4, markersize=7.2,
    )

x_ref = np.linspace(5, 50, 200)
ax.plot(
    x_ref, 0.5 * (1 + x_ref**2),
    color="#333333", linestyle=":", linewidth=1.6,
    label=r"Knuth 理论曲线 $0.5(1+x^2)$",
)

ax.set_xlabel(r"空位稀缺度 $x = 1/(1-\alpha)$   （负载 80% → 98%）", fontsize=11.5)
ax.set_ylabel("平均插入探测步数", fontsize=11.5)
ax.spines["top"].set_visible(False)
ax.spines["right"].set_visible(False)
ax.grid(True, linestyle="--", alpha=0.35)
ax.legend(fontsize=10.2, loc="upper left", frameon=True, framealpha=0.95, edgecolor="#e2e8f0")
ax.tick_params(labelsize=10.5)

plt.tight_layout()
plt.savefig("figures/exp1a_scaling_clean.png", bbox_inches="tight", facecolor="white")
plt.close()
print("Generated figures/exp1a_scaling_clean.png!")
