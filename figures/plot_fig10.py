"""Reproduces Fig. 10 of Huang, Lehalle & Rosenbaum (2014): 10-minute volatility and mean reversion ratio of the
queue-reactive model (Model III) as functions of theta and theta_reinit.

The script runs qr_price (sim/) on a grid of (theta, theta_reinit), plus the paper's calibrated point (0.7, 0.85), then
draws two heat maps (the paper shows 3-D surfaces of the same quantities).

Usage (from anywhere):
  python figures/plot_fig10.py                     # runs qr_price, writes figures/output/fig10.csv and fig10.png
  python figures/plot_fig10.py --hours 100         # longer runs, smoother maps
  python figures/plot_fig10.py --csv my_grid.csv   # only draws an existing grid CSV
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
DEFAULT_QR_PRICE = REPO_ROOT / "build-release" / "sim" / ("qr_price.exe" if sys.platform == "win32" else "qr_price")
OUTPUT_DIR = FIGURES_DIR / "output"

GRID = "0,0.2,0.4,0.6,0.8,1"
CALIBRATION = (0.7, 0.85)          # (theta, theta_reinit) calibrated on France Telecom in the paper
PAPER_ETA_BOOK_ONLY = 0.08         # paper, section 3.1.2: eta at theta = 1, theta_reinit = 0
PAPER_ETA_EMPIRICAL = 0.39         # paper: empirical eta of France Telecom

INK = "#333333"
MUTED = "#999999"
MISSING = "#eeeeee"


def run_qr_price(qr_price: Path, csv_path: Path, grid: str, seed: int, hours: float) -> None:
    if not qr_price.exists():
        sys.exit(f"{qr_price} not found: build the project first (cmake --build build-release) or pass --qr-price")
    csv_path.parent.mkdir(parents=True, exist_ok=True)
    command = [str(qr_price), "--grid", grid, "--seed", str(seed), "--hours", str(hours), "--csv", str(csv_path)]
    print("Running", " ".join(command))
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL)


def read_csv(csv_path: Path) -> list:
    with open(csv_path, newline="") as file:
        return [{key: float(value) for key, value in row.items()} for row in csv.DictReader(file)]


def find(rows: list, theta: float, theta_reinit: float):
    for row in rows:
        if math.isclose(row["theta"], theta) and math.isclose(row["theta_reinit"], theta_reinit):
            return row
    return None


def heat_map(axis, rows: list, column: str, title: str, colormap: str, value_format: str, calibrated) -> None:
    thetas = sorted({row["theta"] for row in rows})
    reinits = sorted({row["theta_reinit"] for row in rows})

    # Cell edges halfway between the grid values, so that the calibrated point can be placed at its true coordinates.
    def edges(values):
        middles = [(a + b) / 2 for a, b in zip(values, values[1:])]
        first = values[0] - (middles[0] - values[0]) if middles else values[0] - 0.5
        last = values[-1] + (values[-1] - middles[-1]) if middles else values[-1] + 0.5
        return [first] + middles + [last]

    values = [[find(rows, t, r)[column] for r in reinits] for t in thetas]
    finite = [v for line in values for v in line if not math.isnan(v)]
    lowest, highest = min(finite), max(finite)

    colours = plt.get_cmap(colormap).copy()
    colours.set_bad(MISSING)
    masked = [[float("nan") if math.isnan(v) else v for v in line] for line in values]
    mesh = axis.pcolormesh(edges(reinits), edges(thetas), masked, cmap=colours, vmin=lowest, vmax=highest,
                           edgecolors="white", linewidth=2)
    colour_bar = axis.figure.colorbar(mesh, ax=axis, fraction=0.046, pad=0.03)
    colour_bar.outline.set_visible(False)

    # Every cell is labelled: the maps are small enough, and the values are what the reader compares with the paper.
    for i, theta in enumerate(thetas):
        for j, reinit in enumerate(reinits):
            value = values[i][j]
            if math.isnan(value):
                axis.text(reinit, theta, "n/a", ha="center", va="center", fontsize=8, color=MUTED)
                continue
            dark_cell = (value - lowest) / ((highest - lowest) or 1.0) > 0.55
            axis.text(reinit, theta, format(value, value_format), ha="center", va="center", fontsize=8.5,
                      color="white" if dark_cell else INK)

    if calibrated is not None:   # its values are given in the description under the maps
        axis.plot(CALIBRATION[1], CALIBRATION[0], marker="D", markersize=9, markerfacecolor="none",
                  markeredgecolor="#d62728", markeredgewidth=2)

    axis.set_title(title)
    axis.set_xlabel(r"$\theta^{reinit}$")
    axis.set_ylabel(r"$\theta$")
    axis.set_xticks(reinits)
    axis.set_yticks(thetas)
    for side in ("top", "right", "left", "bottom"):
        axis.spines[side].set_visible(False)
    axis.tick_params(length=0)


def plot(rows: list, calibrated, png_path: Path, subtitle: str) -> None:
    plt.rcParams.update({"font.size": 10, "axes.labelcolor": INK, "xtick.color": INK, "ytick.color": INK,
                         "text.color": INK})
    figure, axes = plt.subplots(1, 2, figsize=(13, 5.8))

    heat_map(axes[0], rows, "vol_10min_ticks", "10 min volatility (std of mid changes, ticks)", "Blues", ".2f", calibrated)
    heat_map(axes[1], rows, "eta", r"Mean reversion ratio $\eta = N_c / (2 N_a)$", "Purples", ".2f", calibrated)

    book_only = find(rows, 1.0, 0.0)
    description = [
        r"With $\theta = 0$ the reference price never moves (Model I): no $\eta$, and the volatility only comes from the "
        r"bid-ask bounce of the mid.",
    ]
    if book_only is not None:
        description.append(
            rf"Book-driven price ($\theta = 1$, $\theta^{{reinit}} = 0$): $\eta$ = {book_only['eta']:.2f}, "
            rf"paper {PAPER_ETA_BOOK_ONLY}. Redraws of the book (exogenous news) raise both the volatility and $\eta$.")
    if calibrated is not None:
        description.append(
            rf"At the paper's calibration ($\theta$ = {CALIBRATION[0]}, $\theta^{{reinit}}$ = {CALIBRATION[1]}, red "
            rf"diamond): $\eta$ = {calibrated['eta']:.2f} (France Telecom's empirical value is {PAPER_ETA_EMPIRICAL}), "
            rf"volatility {calibrated['vol_10min_ticks']:.2f} ticks.")

    figure.suptitle("Model III: volatility and mean reversion of the price vs. $\\theta$ and $\\theta^{reinit}$",
                    fontsize=12)
    figure.text(0.5, 0.065, "\n".join(description), ha="center", va="bottom", fontsize=9.5, linespacing=1.5)
    figure.text(0.5, 0.012, subtitle, ha="center", va="bottom", fontsize=8.5, color=MUTED)
    figure.tight_layout(rect=(0, 0.17, 1, 0.95))

    png_path.parent.mkdir(parents=True, exist_ok=True)
    figure.savefig(png_path, dpi=200)
    print("Figure written to", png_path)


def main() -> None:
    parser = argparse.ArgumentParser(description="Reproduce Fig. 10 of the queue-reactive paper.")
    parser.add_argument("--csv", type=Path, help="draw this grid CSV instead of running qr_price")
    parser.add_argument("--qr-price", type=Path, default=DEFAULT_QR_PRICE, help="path to the qr_price executable")
    parser.add_argument("--grid", default=GRID, help="values of theta and theta_reinit (default " + GRID + ")")
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--hours", type=float, default=50, help="simulated hours per grid point (default 50)")
    parser.add_argument("--out", type=Path, default=OUTPUT_DIR / "fig10.png", help="PNG to write")
    args = parser.parse_args()

    calibrated = None
    if args.csv:
        grid_csv = args.csv
        subtitle = f"Simulated data from {grid_csv.name}."
    else:
        grid_csv = args.out.with_suffix(".csv")
        run_qr_price(args.qr_price, grid_csv, args.grid, args.seed, args.hours)
        calibration_csv = args.out.with_name(args.out.stem + "_calibration.csv")
        run_qr_price(args.qr_price, calibration_csv, f"{CALIBRATION[0]},{CALIBRATION[1]}", args.seed, args.hours)
        calibrated = find(read_csv(calibration_csv), *CALIBRATION)
        subtitle = (f"Simulated queue-reactive flow alone (Model III on Model I), seed {args.seed}, {args.hours:g} "
                    f"simulated hours per point. Intensities read on Fig. 2 of Huang, Lehalle & Rosenbaum (2014).")

    plot(read_csv(grid_csv), calibrated, args.out, subtitle)


if __name__ == "__main__":
    main()
