"""Reproduces Fig. 3 of Huang, Lehalle & Rosenbaum (2014): invariant distributions of q+-1, q+-2, q+-3 under Model I.

By default the script runs qr_hist (the queue-reactive flow of sim/) to produce the CSV, then draws the figure.
Two curves per panel, as in the paper:
  - blue: time-weighted distribution of the queue size in the SIMULATED flow (bid and ask pooled). In the paper this
    curve is estimated from real France Telecom data; here it comes from our simulation.
  - red : stationary distribution pi(n) of Model I, computed from the intensities read on Fig. 2 of the paper.
The paper's third curve (Poisson model) is not reproduced.

Usage (from anywhere):
  python figures/plot_fig3.py                        # runs qr_hist, writes figures/output/fig3.csv and fig3.png
  python figures/plot_fig3.py --seed 7 --duration 1e6
  python figures/plot_fig3.py --csv my_run.csv       # only draws an existing CSV
"""

import argparse
import csv
import subprocess
import sys
from pathlib import Path

import matplotlib

matplotlib.use("Agg")   # file output only, no window
import matplotlib.pyplot as plt

FIGURES_DIR = Path(__file__).resolve().parent
REPO_ROOT = FIGURES_DIR.parent
DEFAULT_QR_HIST = REPO_ROOT / "build-release" / "sim" / ("qr_hist.exe" if sys.platform == "win32" else "qr_hist")
OUTPUT_DIR = FIGURES_DIR / "output"

# Colours of the paper (blue = empirical, red = Model I), checked for colour-blind separation.
SIM_COLOR = "#1f5fd1"
MODEL_COLOR = "#d62728"
INK = "#333333"
GRID = "#e5e5e5"

TITLES = {1: "First limit", 2: "Second limit", 3: "Third limit"}

# What the figure shows, printed under the panels.
DESCRIPTION = (
    "Red: stationary distribution $\\pi(n)$ of Model I, computed in closed form from the intensities (no simulation).  "
    "Blue: share of time the simulated queue spends at each size.\n"
    "The two curves are computed independently and only share the intensities. Their overlap shows that the simulator "
    "reproduces Model I. It does not test the model against real market data."
)
X_MAX = 50    # axes of the paper's figure
Y_MAX = 0.2


def run_qr_hist(qr_hist: Path, csv_path: Path, seed: int, duration: float, warmup: float) -> None:
    if not qr_hist.exists():
        sys.exit(f"{qr_hist} not found: build the project first (cmake --build build-release) or pass --qr-hist")
    csv_path.parent.mkdir(parents=True, exist_ok=True)
    command = [str(qr_hist), "--seed", str(seed), "--duration", str(duration), "--warmup", str(warmup),
               "--csv", str(csv_path)]
    print("Running", " ".join(command))
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL)


def read_csv(csv_path: Path) -> dict:
    """Returns {level: {"n": [...], "pi": [...], "sim": [...]}}."""
    data = {}
    with open(csv_path, newline="") as file:
        for row in csv.DictReader(file):
            level = int(row["level"])
            series = data.setdefault(level, {"n": [], "pi": [], "sim": []})
            series["n"].append(int(row["n"]))
            series["pi"].append(float(row["pi"]))
            series["sim"].append(float(row["sim"]))
    return data


def plot(data: dict, png_path: Path, subtitle: str) -> None:
    plt.rcParams.update({"font.size": 10, "axes.edgecolor": INK, "axes.labelcolor": INK,
                         "xtick.color": INK, "ytick.color": INK, "text.color": INK})
    figure, axes = plt.subplots(1, 3, figsize=(13, 5.0), sharey=True)

    for axis, level in zip(axes, sorted(data)):
        series = data[level]
        keep = [i for i, n in enumerate(series["n"]) if n <= X_MAX]
        n = [series["n"][i] for i in keep]

        # Model I drawn as a line, the simulation as dots: the two stay distinguishable without colour.
        axis.plot(n, [series["pi"][i] for i in keep], color=MODEL_COLOR, linewidth=2, label="Model I, $\\pi(n)$")
        axis.plot(n, [series["sim"][i] for i in keep], linestyle="none", marker="o", markersize=4,
                  color=SIM_COLOR, label="Simulated flow")

        axis.set_title(TITLES.get(level, f"Level {level}"))
        axis.set_xlim(0, X_MAX)
        axis.set_ylim(0, Y_MAX)
        axis.set_xlabel("Queue Size (in AES)")
        axis.grid(True, color=GRID, linewidth=0.8)
        axis.set_axisbelow(True)
        for side in ("top", "right"):
            axis.spines[side].set_visible(False)
        axis.legend(loc="upper right", frameon=False)

    axes[0].set_ylabel("Distribution")
    figure.suptitle("Model I, invariant distributions of $q_{\\pm1}, q_{\\pm2}, q_{\\pm3}$ (simulation vs. theory)",
                    fontsize=12)
    figure.text(0.5, 0.06, DESCRIPTION, ha="center", va="bottom", fontsize=9.5, color=INK, linespacing=1.5)
    figure.text(0.5, 0.008, subtitle, ha="center", va="bottom", fontsize=8.5, color="#999999")
    figure.tight_layout(rect=(0, 0.145, 1, 0.95))

    png_path.parent.mkdir(parents=True, exist_ok=True)
    figure.savefig(png_path, dpi=200)
    print("Figure written to", png_path)


def main() -> None:
    parser = argparse.ArgumentParser(description="Reproduce Fig. 3 of the queue-reactive paper.")
    parser.add_argument("--csv", type=Path, help="draw this CSV instead of running qr_hist")
    parser.add_argument("--qr-hist", type=Path, default=DEFAULT_QR_HIST, help="path to the qr_hist executable")
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--duration", type=float, default=400_000, help="simulated seconds (default 400000)")
    parser.add_argument("--warmup", type=float, default=100)
    parser.add_argument("--out", type=Path, default=OUTPUT_DIR / "fig3.png", help="PNG to write")
    args = parser.parse_args()

    if args.csv:
        csv_path = args.csv
        subtitle = f"Simulated data from {csv_path.name}."
    else:
        csv_path = args.out.with_suffix(".csv")
        run_qr_hist(args.qr_hist, csv_path, args.seed, args.duration, args.warmup)
        subtitle = (f"Simulated queue-reactive flow, seed {args.seed}, {args.duration:,.0f} s after {args.warmup:,.0f} s "
                    f"of warm-up; bid and ask pooled. Intensities read on Fig. 2 of Huang, Lehalle & Rosenbaum (2014).")

    plot(read_csv(csv_path), args.out, subtitle)


if __name__ == "__main__":
    main()
