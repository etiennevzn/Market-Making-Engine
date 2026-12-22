"""Does it matter that the queue-reactive flow ignores the market maker's orders?

By default the queue-reactive flow (sim/QueueReactiveTraders) only sees its own orders: the market maker's quotes sit in
the book without changing the queue sizes the flow reacts to. With --qr-count-mm the flow counts them (in units of the
AES), as if they were part of the queues. This script runs mm_bench on the grid
  mode {ignore, count} x quote size {1, 5, 10} x refresh interval {10, 100, 1000 ms} x {naive-0, AS gamma 0.1, 0.3}
(30 seeds x 8 h each, ~15 min), and draws:
  - top: how much the market maker changes the market (price moves per hour, eta, sigma) against its quote size;
  - bottom left: share of picked-off volume (the mid ran over the quote within 100 ms) against the refresh interval;
  - bottom right: PnL per unit traded in every cell of the grid, ignore vs. count.

Usage (from anywhere):
  python figures/plot_mm_impact.py                        # runs the grid, writes figures/output/mm_impact.csv and .png
  python figures/plot_mm_impact.py --csv mm_impact.csv    # only draws an existing CSV
"""

import argparse
import csv
import math
import subprocess
import sys
import tempfile
from pathlib import Path

import matplotlib

matplotlib.use("Agg")   # file output only, no window
import matplotlib.pyplot as plt

FIGURES_DIR = Path(__file__).resolve().parent
REPO_ROOT = FIGURES_DIR.parent
DEFAULT_MM_BENCH = REPO_ROOT / "build-release" / "sim" / ("mm_bench.exe" if sys.platform == "win32" else "mm_bench")
OUTPUT_DIR = FIGURES_DIR / "output"

MODES = [("ignore", False), ("count", True)]
SIZES = [1, 5, 10]
REFRESH_MS = [10, 100, 1000]
CONFIGS = ["naive-0", "as-0.1", "as-0.3"]
CONFIG_LABELS = {"naive-0": "naive", "as-0.1": r"AS $\gamma$ 0.1", "as-0.3": r"AS $\gamma$ 0.3"}

# The flow alone, same protocol (mm_bench --naive-offsets 1000 --as-gammas none: quotes far from the price, never
# filled, outside the 6 queues): 30 seeds x 8 h.
NO_MM = {"moves": 131.3, "sigma": 0.165, "eta": 0.404}

ORANGE = "#f47230"    # the flow ignores the market maker (default)
BLUE = "#1f5fd1"      # the flow counts the market maker's orders
MODE_COLOURS = {0: ORANGE, 1: BLUE}
MODE_LABELS = {0: "flow ignores the MM's orders", 1: "flow counts the MM's orders"}
INK = "#333333"
MUTED = "#999999"
GRID = "#e6e6e6"


def run_grid(mm_bench: Path, csv_path: Path, seeds: int, hours: float) -> None:
    if not mm_bench.exists():
        sys.exit(f"{mm_bench} not found: build the project first (cmake --build build-release) or pass --mm-bench")
    csv_path.parent.mkdir(parents=True, exist_ok=True)
    header, rows = None, []
    with tempfile.TemporaryDirectory() as tmp:
        cells = [(m, s, r) for m in MODES for s in SIZES for r in REFRESH_MS]
        for i, ((mode, count), size, refresh) in enumerate(cells, 1):
            part = Path(tmp) / f"{mode}_{size}_{refresh}.csv"
            command = [str(mm_bench), "--seeds", str(seeds), "--hours", str(hours), "--naive-offsets", "0",
                       "--as-gammas", "0.1,0.3", "--quote-size", str(size), "--quote-interval", str(refresh),
                       "--csv", str(part)] + (["--qr-count-mm"] if count else [])
            print(f"[{i}/{len(cells)}] {mode}, {size} lots, {refresh} ms", flush=True)
            subprocess.run(command, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            with open(part, newline="") as file:
                lines = list(csv.reader(file))
            header = lines[0]
            rows.extend(lines[1:])
    with open(csv_path, "w", newline="") as file:
        writer = csv.writer(file)
        writer.writerow(header)
        writer.writerows(rows)
    print("Grid written to", csv_path)


def mean(values):
    values = [v for v in values if not math.isnan(v)]
    return sum(values) / len(values) if values else float("nan")


def read_cells(csv_path: Path) -> dict:
    """(config, count_mm, quote_size, refresh_ms) -> {column: [per-seed values]}."""
    cells = {}
    with open(csv_path, newline="") as file:
        for row in csv.DictReader(file):
            key = (row["config"], int(row["count_mm"]), int(row["quote_size"]), int(float(row["quote_interval_ms"])))
            cell = cells.setdefault(key, {})
            for column, value in row.items():
                if column not in ("config", "strategy"):
                    cell.setdefault(column, []).append(float(value))
    return cells


def value(cells, config, mode, size, refresh, column):
    return mean(cells[(config, mode, size, refresh)][column])


def over_configs(cells, mode, size, refresh, column):
    """Mean over the three market maker configurations (they move the market by about the same amount)."""
    return mean([value(cells, c, mode, size, refresh, column) for c in CONFIGS])


def style(axis) -> None:
    for side in ("top", "right"):
        axis.spines[side].set_visible(False)
    for side in ("left", "bottom"):
        axis.spines[side].set_color(MUTED)
    axis.grid(True, color=GRID, linewidth=0.8)
    axis.set_axisbelow(True)
    axis.tick_params(color=MUTED)


def line(axis, xs, ys, mode, label=True):
    axis.plot(xs, ys, color=MODE_COLOURS[mode], linewidth=2, marker="o", markersize=8, markeredgecolor="white",
              markeredgewidth=2, label=MODE_LABELS[mode] if label else None, zorder=3)


def plot_against_size(axis, cells, column, scale, reference, reference_text, ylabel, title):
    for mode in (0, 1):
        line(axis, SIZES, [scale * over_configs(cells, mode, s, 100, column) for s in SIZES], mode)
    axis.axhline(reference, color=INK, linestyle=(0, (4, 3)), linewidth=1.2, label=reference_text)
    axis.set_xticks(SIZES)
    axis.set_xlim(0, 11)
    axis.set_ylim(0, None)
    axis.set_xlabel("quote size (lots; 1 queue unit = 10 lots)")
    axis.set_ylabel(ylabel)
    axis.set_title(title)
    style(axis)


def plot_picked_off(axis, cells):
    for mode in (0, 1):
        ys = [100 * over_configs(cells, mode, 10, r, "picked_off_share") for r in REFRESH_MS]
        line(axis, REFRESH_MS, ys, mode)
        for r, y in zip(REFRESH_MS, ys):
            cost = over_configs(cells, mode, 10, r, "picked_off_pnl") / value(cells, CONFIGS[0], mode, 10, r, "hours")
            axis.annotate(f"{cost:+.0f}/h", (r, y), textcoords="offset points", xytext=(0, 10), ha="center", fontsize=8)
    axis.set_xscale("log")
    axis.set_xticks(REFRESH_MS)
    axis.set_xticklabels([f"{r} ms" for r in REFRESH_MS])
    axis.minorticks_off()
    axis.set_xlim(6, 1700)
    axis.set_ylim(0, 25)
    axis.set_xlabel("quote refresh interval (10-lot quotes)")
    axis.set_ylabel("picked-off volume (% of the MM's volume)")
    axis.set_title("Fills run over by the price within 100 ms\n(labels: their PnL per hour)")
    axis.legend(frameon=False, fontsize=8.5, loc="center right")
    style(axis)


def plot_pnl_per_unit(axis, cells):
    """Dumbbell per (configuration, quote size), 100 ms: ignore -> count."""
    rows = [(c, s) for c in CONFIGS for s in SIZES]
    positions = list(range(len(rows)))[::-1]
    for (c, s), y in zip(rows, positions):
        xs = [value(cells, c, m, s, 100, "pnl_per_unit") for m in (0, 1)]
        axis.plot(xs, [y, y], color=GRID, linewidth=3, zorder=1)
        for m, x in zip((0, 1), xs):
            axis.plot([x], [y], linestyle="none", marker="o", markersize=8, color=MODE_COLOURS[m], markeredgecolor="white",
                      markeredgewidth=2, zorder=3, label=MODE_LABELS[m] if y == positions[0] else None)
    axis.legend(frameon=False, fontsize=8.5, loc="lower right")
    axis.set_yticks(positions)
    axis.set_yticklabels([f"{CONFIG_LABELS[c]}, {s} lot{'s' if s > 1 else ''}" for c, s in rows])
    axis.axvline(0, color=MUTED, linewidth=1)
    axis.set_xlim(0, 0.5)
    axis.set_xlabel("PnL per unit traded (ticks), quotes reviewed every 100 ms")
    axis.set_title("Market maker's PnL per unit, every configuration")
    style(axis)
    axis.grid(False, axis="y")


def plot(cells, png_path: Path, seeds: int, hours: float) -> None:
    plt.rcParams.update({"font.size": 10, "axes.labelcolor": INK, "xtick.color": INK, "ytick.color": INK,
                         "text.color": INK, "axes.edgecolor": MUTED})
    figure, axes = plt.subplots(2, 2, figsize=(14, 11))
    plot_against_size(axes[0][0], cells, "price_moves_per_hour", 1.0, NO_MM["moves"],
                      f"flow alone ({NO_MM['moves']:.0f})", "reference price moves per hour",
                      "How often the price moves")
    axes[0][0].legend(frameon=False, fontsize=8.5, loc="lower right")
    plot_against_size(axes[0][1], cells, "sigma_600s", 1.0, NO_MM["sigma"],
                      f"flow alone ({NO_MM['sigma']:.3f}; AS uses 0.164)", r"realized volatility at 10 min (ticks/$\sqrt{s}$)",
                      "Volatility")
    axes[0][1].legend(frameon=False, fontsize=8.5, loc="lower right")
    plot_picked_off(axes[1][0], cells)
    plot_pnl_per_unit(axes[1][1], cells)

    eta = {m: mean([over_configs(cells, m, s, r, "eta") for s in SIZES for r in REFRESH_MS]) for m in (0, 1)}
    description = (
        "When the flow ignores the market maker, the price can move away while its quote still sits at the old price, "
        "and 15 to 20 % of its volume is picked off.\n"
        "When the flow counts its orders, its quote is a wall: the best queue never empties while it is there, so the "
        "price moves about 4 times less often than without it, whatever the size\n"
        f"(the smallest order counts as a full unit). Mean reversion eta: {NO_MM['eta']:.2f} for the flow alone, "
        f"{eta[0]:.2f} (ignore), {eta[1]:.2f} (count). In both modes the refresh interval hardly matters.")
    figure.suptitle("Does it matter that the queue-reactive flow does not see the market maker?", fontsize=12)
    figure.text(0.5, 0.045, description, ha="center", va="bottom", fontsize=9.5, linespacing=1.5)
    figure.text(0.5, 0.012,
                f"Simulated: queue-reactive Model III (theta = 0.7, theta_reinit = 0.85), {seeds} seeds x {hours:g} h per "
                "cell, inventory limit 200; top panels and picked-off: mean over naive, AS gamma 0.1 and 0.3 "
                "(top: refresh 100 ms).", ha="center", va="bottom", fontsize=8.5, color=MUTED)
    figure.tight_layout(rect=(0, 0.1, 1, 0.96), h_pad=3)

    png_path.parent.mkdir(parents=True, exist_ok=True)
    figure.savefig(png_path, dpi=200)
    print("Figure written to", png_path)


def main() -> None:
    parser = argparse.ArgumentParser(description="Effect of the queue-reactive flow seeing the market maker's orders.")
    parser.add_argument("--csv", type=Path, help="draw this CSV instead of running the grid")
    parser.add_argument("--mm-bench", type=Path, default=DEFAULT_MM_BENCH, help="path to the mm_bench executable")
    parser.add_argument("--seeds", type=int, default=30)
    parser.add_argument("--hours", type=float, default=8)
    parser.add_argument("--out", type=Path, default=OUTPUT_DIR / "mm_impact.png", help="PNG to write")
    parser.add_argument("--run-only", action="store_true", help="run the grid, do not draw")
    args = parser.parse_args()

    if args.csv:
        csv_path = args.csv
    else:
        csv_path = args.out.with_suffix(".csv")
        run_grid(args.mm_bench, csv_path, args.seeds, args.hours)
    if args.run_only:
        return
    cells = read_cells(csv_path)
    first = next(iter(cells.values()))
    plot(cells, args.out, len(first["seed"]), first["hours"][0])


if __name__ == "__main__":
    main()
