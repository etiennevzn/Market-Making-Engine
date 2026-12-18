"""Avellaneda-Stoikov parameters measured on the queue-reactive market (Model III at the paper's calibration).

The script runs qr_calib (sim/) twice: with the quotes reviewed every 100 ms (as the market maker does) and every 1 s,
then draws:
  - left: the volatility signature plot, sigma (ticks / sqrt(s)) against the horizon of the price changes;
  - right: the fill intensity lambda(delta) of a 1-lot quote at distance delta from the mid, with the exponential
    lambda(delta) = A exp(-k delta) assumed by Avellaneda-Stoikov, fitted on the 100 ms points.

Usage (from anywhere):
  python figures/plot_calib.py                  # runs qr_calib, writes figures/output/calib*.csv and calib.png
  python figures/plot_calib.py --hours 200      # longer runs, more fills far from the mid
  python figures/plot_calib.py --csv calib.csv  # only draws an existing qr_calib CSV
"""

import argparse
import csv
import math
import subprocess
import sys
from pathlib import Path

import matplotlib

matplotlib.use("Agg")   # file output only, no window
import matplotlib.pyplot as plt

FIGURES_DIR = Path(__file__).resolve().parent
REPO_ROOT = FIGURES_DIR.parent
DEFAULT_QR_CALIB = REPO_ROOT / "build-release" / "sim" / ("qr_calib.exe" if sys.platform == "win32" else "qr_calib")
OUTPUT_DIR = FIGURES_DIR / "output"

MM_REFRESH_MS = 100      # review interval of the market maker's quotes in mm_run
SLOW_REFRESH_MS = 1000
MM_RUN_DEFAULT_SIGMA = 1.0

BLUE = "#1f5fd1"
RED = "#d62728"
INK = "#333333"
MUTED = "#999999"
GRID = "#e6e6e6"


def run_qr_calib(qr_calib: Path, csv_path: Path, seed: int, hours: float, refresh_ms: int) -> None:
    if not qr_calib.exists():
        sys.exit(f"{qr_calib} not found: build the project first (cmake --build build-release) or pass --qr-calib")
    csv_path.parent.mkdir(parents=True, exist_ok=True)
    command = [str(qr_calib), "--seed", str(seed), "--hours", str(hours), "--refresh", str(refresh_ms),
               "--csv", str(csv_path)]
    print("Running", " ".join(command))
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL)


def read_csv(csv_path: Path) -> dict:
    """Returns {'sigma': [(horizon, sigma)], 'fill': [(delta, lambda, fills)], 'fit': {'k':, 'a':, 'r2':, 'points':}}."""
    data = {"sigma": [], "fill": [], "fit": {}}
    with open(csv_path, newline="") as file:
        for row in csv.DictReader(file):
            kind, x, value = row["kind"], float(row["x"]), float(row["value"])
            if kind == "sigma":
                data["sigma"].append((x, value))
            elif kind == "fill":
                data["fill"].append((x, value, int(row["count"])))
            elif kind.startswith("fit_"):
                data["fit"][kind[4:]] = value
                data["fit"]["points"] = int(x)
    return data


def style(axis) -> None:
    for side in ("top", "right"):
        axis.spines[side].set_visible(False)
    for side in ("left", "bottom"):
        axis.spines[side].set_color(MUTED)
    axis.grid(True, color=GRID, linewidth=0.8)
    axis.set_axisbelow(True)
    axis.tick_params(color=MUTED)


def plot_sigma(axis, data: dict) -> None:
    horizons = [h for h, _ in data["sigma"]]
    sigmas = [s for _, s in data["sigma"]]
    axis.plot(horizons, sigmas, color=BLUE, linewidth=2, marker="o", markersize=8, markeredgecolor="white",
              markeredgewidth=2)
    for h, s in data["sigma"]:   # few points: each one is labelled
        axis.annotate(f"{s:.3f}", (h, s), textcoords="offset points", xytext=(0, 10), ha="center", fontsize=8.5)
    axis.set_xscale("log")
    axis.set_xticks(horizons)
    axis.set_xticklabels([f"{h:g}" for h in horizons])
    axis.minorticks_off()
    low, high = min(sigmas), max(sigmas)
    axis.set_ylim(0, high * 1.25 if high > 0 else 1)
    axis.set_xlabel("horizon of the price changes (s)")
    axis.set_ylabel(r"$\sigma$ (ticks / $\sqrt{s}$)")
    axis.set_title("Volatility of the reference price")
    style(axis)


def plot_fills(axis, data: dict, slow) -> None:
    measured = [(d, lam) for d, lam, n in data["fill"] if n > 0]
    if slow is not None:
        slow_points = [(d, lam) for d, lam, n in slow["fill"] if n > 0]
        axis.plot([d for d, _ in slow_points], [lam for _, lam in slow_points], linestyle="none", marker="o",
                  markersize=8, markerfacecolor="white", markeredgecolor=MUTED, markeredgewidth=1.8,
                  label=f"quotes reviewed every {SLOW_REFRESH_MS / 1000:g} s", zorder=2)
    axis.plot([d for d, _ in measured], [lam for _, lam in measured], linestyle="none", marker="o", markersize=8,
              color=BLUE, markeredgecolor="white", markeredgewidth=2,
              label=f"quotes reviewed every {MM_REFRESH_MS} ms (market maker)", zorder=3)

    fit = data["fit"]
    if "k" in fit:
        deltas = [0.5 + 0.05 * i for i in range(int((max(d for d, _ in measured) - 0.5) / 0.05) + 1)]
        axis.plot(deltas, [fit["a"] * math.exp(-fit["k"] * d) for d in deltas], color=RED, linewidth=2,
                  label=rf"fit $A e^{{-k\delta}}$, k = {fit['k']:.2f} / tick", zorder=1)

    axis.set_yscale("log")
    axis.set_xlabel(r"distance $\delta$ of the quote to the mid (ticks)")
    axis.set_ylabel(r"fill intensity $\lambda(\delta)$ (fills / s)")
    axis.set_title("Fill intensity of a 1-lot quote")
    # Legend in reading order: the market maker's points, their fit, then the comparison (drawn first, underneath).
    handles, labels = axis.get_legend_handles_labels()   # plotting order: [slow], market maker, [fit]
    order = list(range(len(labels)))
    if slow is not None:
        order = order[1:] + order[:1]
    axis.legend([handles[i] for i in order], [labels[i] for i in order], frameon=False, fontsize=9, loc="upper right")
    style(axis)


def plot(data: dict, slow, png_path: Path, subtitle: str) -> None:
    plt.rcParams.update({"font.size": 10, "axes.labelcolor": INK, "xtick.color": INK, "ytick.color": INK,
                         "text.color": INK, "axes.edgecolor": MUTED})
    figure, axes = plt.subplots(1, 2, figsize=(13, 5.6))
    plot_sigma(axes[0], data)
    plot_fills(axes[1], data, slow)

    sigma = dict(data["sigma"])
    description = []
    if 1.0 in sigma and 600.0 in sigma:
        description.append(
            rf"$\sigma$ falls from {sigma[1.0]:.3f} at 1 s to {sigma[600.0]:.3f} at 10 min: the price mean-reverts "
            rf"($\eta$ < 0.5). mm_run's default $\sigma$ = {MM_RUN_DEFAULT_SIGMA:g} is "
            rf"{MM_RUN_DEFAULT_SIGMA / sigma[600.0]:.0f} times too large for this market.")
    description.append(
        r"Market orders only hit the best queues: beyond them a quote is filled only if the price reaches it before it "
        r"is moved, hence the cliff after $\delta$ = 1,")
    fit_text = ""
    if "k" in data["fit"]:
        fit_text = (rf" The exponential of Avellaneda-Stoikov fits poorly (weighted $R^2$ = {data['fit']['r2']:.2f}, "
                    rf"{data['fit']['points']} distances with 20+ fills).")
    description.append("and more fills when the quotes are reviewed less often." + fit_text)

    figure.suptitle("Avellaneda-Stoikov parameters measured on the queue-reactive market (Model III)", fontsize=12)
    figure.text(0.5, 0.065, "\n".join(description), ha="center", va="bottom", fontsize=9.5, linespacing=1.5)
    figure.text(0.5, 0.012, subtitle, ha="center", va="bottom", fontsize=8.5, color=MUTED)
    figure.tight_layout(rect=(0, 0.2, 1, 0.95))

    png_path.parent.mkdir(parents=True, exist_ok=True)
    figure.savefig(png_path, dpi=200)
    print("Figure written to", png_path)


def main() -> None:
    parser = argparse.ArgumentParser(description="Plot sigma and k of Avellaneda-Stoikov on the queue-reactive market.")
    parser.add_argument("--csv", type=Path, help="draw this qr_calib CSV instead of running qr_calib")
    parser.add_argument("--qr-calib", type=Path, default=DEFAULT_QR_CALIB, help="path to the qr_calib executable")
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--hours", type=float, default=50, help="simulated hours (default 50)")
    parser.add_argument("--out", type=Path, default=OUTPUT_DIR / "calib.png", help="PNG to write")
    args = parser.parse_args()

    slow = None
    if args.csv:
        data = read_csv(args.csv)
        subtitle = f"Simulated data from {args.csv.name}."
    else:
        main_csv = args.out.with_suffix(".csv")
        slow_csv = args.out.with_name(args.out.stem + f"_refresh{SLOW_REFRESH_MS}.csv")
        run_qr_calib(args.qr_calib, main_csv, args.seed, args.hours, MM_REFRESH_MS)
        run_qr_calib(args.qr_calib, slow_csv, args.seed, args.hours, SLOW_REFRESH_MS)
        data, slow = read_csv(main_csv), read_csv(slow_csv)
        subtitle = (f"Simulated queue-reactive flow, Model III with theta = 0.7, theta_reinit = 0.85, seed {args.seed}, "
                    f"{args.hours:g} simulated hours. Virtual 1-lot quotes priced like the naive market maker "
                    f"(offsets 0 to 4 ticks).")

    plot(data, slow, args.out, subtitle)


if __name__ == "__main__":
    main()
