import csv
import os
import numpy as np
import matplotlib.pyplot as plt
from matplotlib.colors import TwoSlopeNorm

plt.rcParams["font.sans-serif"] = ["Microsoft YaHei", "DejaVu Sans"]
plt.rcParams["mathtext.fontset"] = "dejavusans"
plt.rcParams["axes.unicode_minus"] = False
plt.rcParams["figure.dpi"] = 240

os.makedirs("figures", exist_ok=True)

with open("results/exp3_phase_diagram.csv", "r", encoding="utf-8") as f:
    rows = list(csv.DictReader(f))

lfs = sorted(list({float(r["load_factor"]) for r in rows}))
wrs = sorted(list({float(r["write_ratio"]) for r in rows}))

ratio_mat = np.zeros((len(wrs), len(lfs)))
for r in rows:
    i = wrs.index(float(r["write_ratio"]))
    j = lfs.index(float(r["load_factor"]))
    ratio_mat[i, j] = float(r["zombie_vs_rh_ratio"])

fig, ax = plt.subplots(figsize=(7.2, 5.4))

norm = TwoSlopeNorm(vmin=0.45, vcenter=1.0, vmax=max(2.65, ratio_mat.max()))
im = ax.imshow(ratio_mat, cmap="RdBu_r", norm=norm, aspect="auto", origin="lower")

# Subtle white grid lines separating cells cleanly
ax.set_xticks(np.arange(-0.5, len(lfs), 1), minor=True)
ax.set_yticks(np.arange(-0.5, len(wrs), 1), minor=True)
ax.grid(which="minor", color="white", linestyle="-", linewidth=1.8)
ax.tick_params(which="minor", bottom=False, left=False)

ax.set_xticks(range(len(lfs)))
ax.set_xticklabels([f"{int(round(v*100))}%" for v in lfs], fontsize=10.8)
ax.set_yticks(range(len(wrs)))
ax.set_yticklabels([f"{int(round(v*100))}%" for v in wrs], fontsize=10.8)
ax.set_xlabel("负载因子 α", fontsize=11.5)
ax.set_ylabel("写操作比例 ρ（更新占比）", fontsize=11.5)

for i in range(len(wrs)):
    for j in range(len(lfs)):
        val = ratio_mat[i, j]
        tag = "ZM 胜" if val >= 1.0 else "RH 胜"
        txt_color = "white" if (val < 0.68 or val > 1.75) else "#111827"
        ax.text(
            j, i, f"{val:.2f}×\n{tag}",
            ha="center", va="center",
            fontsize=9.6, fontweight="bold", color=txt_color
        )

cbar = plt.colorbar(im, ax=ax, fraction=0.046, pad=0.04)
cbar.set_label("加速比  ZombieHT / RobinHoodHT  （红 = ZM 胜，蓝 = RH 胜）", fontsize=9.8)
cbar.ax.tick_params(labelsize=9.8)

plt.tight_layout()
plt.savefig("figures/exp3_heatmap_clean.png", bbox_inches="tight", facecolor="white")
plt.close()
print("Generated figures/exp3_heatmap_clean.png!")
