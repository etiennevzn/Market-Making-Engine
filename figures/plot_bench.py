"""Benchmark of the market maker on the queue-reactive market: naive vs. Avellaneda-Stoikov.

The script runs mm_bench (sim/) with its default protocol (30 seeds x 8 simulated hours, naive offsets 0, 1, 2 and
Avellaneda-Stoikov gamma from 0.01 to 3), then draws:
  - left: mean PnL per hour against risk (std of the hourly PnL), one point per configuration;
  - middle: where the PnL comes from, per configuration: spread earned on the fills vs. gains/losses on the inventory;
  - right: markouts after 0.1 s to 60 s for the naive market maker and the best Avellaneda-Stoikov configuration.

Usage (from anywhere):
  python figures/plot_bench.py                  # runs mm_bench (~1 min), writes figures/output/bench.csv and bench.png
  python figures/plot_bench.py --seeds 60       # more seeds
  python figures/plot_bench.py --csv bench.csv  # only draws an existing mm_bench CSV
"""

import argparse
import csv
import math
import subprocess
import sys
from collections import OrderedDict
from pathlib import Path

import matplotlib

matplotlib.use("Agg")   # file output only, no window
import matplotlib.pyplot as plt

FIGURES_DIR = Path(__file__).resolve().parent
REPO_ROOT = FIGURES_DIR.parent
DEFAULT_MM_BENCH = REPO_ROOT / "build-release" / "sim" / ("mm_bench.exe" if sys.platform == "win32" else "mm_bench")
OUTPUT_DIR = FIGURES_DIR / "output"

MOVES_PER_HOUR_WITHOUT_MM = 134   # qr_calib, seed 42: reference price moves per hour of the flow alone

BLUE = "#1f5fd1"      # Avellaneda-Stoikov
ORANGE = "#f47230"    # naive
AQUA = "#00b894"      # spread PnL
VIOLET = "#6a4ce2"    # inventory PnL
INK = "#333333"
MUTED = "#999999"
GRID = "#e6e6e6"

MARKOUT_HORIZONS = [("markout_0.1s", 0.1), ("markout_1s", 1.0), ("markout_10s", 10.0), ("markout_60s", 60.0)]


def run_mm_bench(mm_bench: Path, csv_path: Path, seeds: int, hours: float) -> None:
    if not mm_bench.exists():
        sys.exit(f"{mm_bench} not found: build the project first (cmake --build build-release) or pass --mm-bench")
    csv_path.parent.mkdir(parents=True, exist_ok=True)
    command = [str(mm_bench), "--seeds", str(seeds), "--hours", str(hours), "--csv", str(csv_path)]
    print("Running", " ".join(command))
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def mean(values):
    values = [v for v in values if not math.isnan(v)]
    return sum(values) / len(values) if values else float("nan")


def std_error(values):
    values = [v for v in values if not math.isnan(v)]
    if len(values) < 2:
        return 0.0
    m = sum(values) / len(values)
    return math.sqrt(sum((v - m) ** 2 for v in values) / (len(values) - 1)) / math.sqrt(len(values))


def read_csv(csv_path: Path) -> "OrderedDict[str, dict]":
    """Per configuration, in file order: strategy, offset, gamma, and the list of per-seed values of every column."""
    configs = OrderedDict()
    with open(csv_path, newline="") as file:
        for row in csv.DictReader(file):
            config = configs.setdefault(row["config"], {"strategy": row["strategy"], "offset": int(row["offset"]),
                                                        "gamma": float(row["gamma"]), "values": {}})
            for key, value in row.items():
                if key in ("config", "strategy"):
                    continue
                config["values"].setdefault(key, []).append(float(value))
    return configs


def summary(configs) -> "OrderedDict[str, dict]":
    out = OrderedDict()
    for name, c in configs.items():
        v = c["values"]
        hours = v["hours"][0]
        out[name] = {
            "strategy": c["strategy"], "offset": c["offset"], "gamma": c["gamma"],
            "fills": mean(v["fills"]),
            "pnl": mean(v["pnl_per_hour"]), "pnl_se": std_error(v["pnl_per_hour"]),
            "risk": mean(v["hourly_pnl_std"]),
            "spread": mean([x / hours for x in v["spread_pnl"]]),
            "inventory": mean([x / hours for x in v["inventory_pnl"]]),
            "spread_per_unit": mean([s / u for s, u in zip(v["spread_pnl"], v["volume"]) if u > 0]),
            "markouts": [mean(v[key]) for key, _ in MARKOUT_HORIZONS],
            "at_limit": 100 * mean(v["time_at_limit"]),
            "moves": mean(v["price_moves_per_hour"]),
            "seeds": len(v["seed"]), "hours": hours,
        }
    return out


def label(name: str, s: dict) -> str:
    return f"naive, offset {s['offset']}" if s["strategy"] == "naive" else rf"AS $\gamma$ = {s['gamma']:g}"


def style(axis) -> None:
    for side in ("top", "right"):
        axis.spines[side].set_visible(False)
    for side in ("left", "bottom"):
        axis.spines[side].set_color(MUTED)
    axis.grid(True, color=GRID, linewidth=0.8)
    axis.set_axisbelow(True)
    axis.tick_params(color=MUTED)


def plot_frontier(axis, stats) -> None:
    axis.axhline(0, color=MUTED, linewidth=1)
    for strategy, colour, name in (("as", BLUE, "Avellaneda-Stoikov"), ("naive", ORANGE, "naive")):
        points = [(n, s) for n, s in stats.items() if s["strategy"] == strategy and s["fills"] > 0]
        if not points:
            continue
        xs = [s["risk"] for _, s in points]
        ys = [s["pnl"] for _, s in points]
        axis.errorbar(xs, ys, yerr=[s["pnl_se"] for _, s in points], color=colour, linestyle="none", elinewidth=1.2,
                      capsize=0, zorder=2)
        axis.plot(xs, ys, color=colour, linewidth=2 if strategy == "as" else 0, marker="o", markersize=8,
                  markeredgecolor="white", markeredgewidth=2, label=name, zorder=3)
        top = max(ys)
        for (n, s), x, y in zip(points, xs, ys):
            text = rf"$\gamma$ = {s['gamma']:g}" if strategy == "as" else f"offset {s['offset']}"
            # Below-right of the point (the AS line climbs to the right, so that side stays free), except at the top
            # of the line, where it turns down: there, above the point.
            offset = (0, 9) if strategy == "as" and y == top else (8, -13)
            axis.annotate(text, (x, y), textcoords="offset points", xytext=offset, fontsize=8.5,
                          ha="center" if offset[0] == 0 else "left")
    axis.set_xlabel("risk: std of the hourly PnL (ticks x units)")
    axis.set_ylabel("mean PnL per hour (ticks x units)")
    axis.set_title("Return vs. risk")
    axis.legend(frameon=False, fontsize=9, loc="lower left")
    style(axis)


def plot_sources(axis, stats) -> None:
    names = [n for n, s in stats.items() if s["fills"] > 0]
    positions = list(range(len(names)))[::-1]   # first configuration on top
    spread = [stats[n]["spread"] for n in names]
    inventory = [stats[n]["inventory"] for n in names]
    total = [stats[n]["pnl"] for n in names]
    axis.barh(positions, spread, height=0.62, color=AQUA, edgecolor="white", linewidth=2, label="spread earned on the fills")
    axis.barh(positions, inventory, height=0.62, color=VIOLET, edgecolor="white", linewidth=2, label="gain / loss on the inventory")
    axis.plot(total, positions, linestyle="none", marker="D", markersize=7, color=INK, markeredgecolor="white",
              markeredgewidth=1.5, label="total PnL", zorder=3)
    for y, t in zip(positions, total):
        axis.annotate(f"{t:+.0f}", (t, y), textcoords="offset points", xytext=(0, 9), ha="center", fontsize=8)
    axis.axvline(0, color=MUTED, linewidth=1)
    axis.set_yticks(positions)
    axis.set_yticklabels([label(n, stats[n]) for n in names])
    axis.set_xlabel("PnL per hour (ticks x units)")
    axis.set_title("Where the PnL comes from")
    handles, labels = axis.get_legend_handles_labels()   # matplotlib lists the line first: total, spread, inventory
    order = [1, 2, 0]
    axis.legend([handles[i] for i in order], [labels[i] for i in order], frameon=False, fontsize=8.5, loc="upper center", bbox_to_anchor=(0.5, -0.13), ncol=3,
                handlelength=1.2, columnspacing=1.2)
    style(axis)
    axis.grid(False, axis="y")


def plot_markouts(axis, stats) -> None:
    naive = stats.get("naive-0")
    as_names = [n for n, s in stats.items() if s["strategy"] == "as" and s["fills"] > 0]
    best_as = max(as_names, key=lambda n: stats[n]["pnl"]) if as_names else None
    horizons = [h for _, h in MARKOUT_HORIZONS]
    for name, colour in ((best_as, BLUE), ("naive-0" if naive else None, ORANGE)):
        if name is None:
            continue
        s = stats[name]
        axis.plot(horizons, s["markouts"], color=colour, linewidth=2, marker="o", markersize=8, markeredgecolor="white",
                  markeredgewidth=2, label=label(name, s) + f" (at the fill: {s['spread_per_unit']:.2f})")
    axis.set_xscale("log")
    axis.set_xticks(horizons)
    axis.set_xticklabels([f"{h:g}" for h in horizons])
    axis.minorticks_off()
    axis.set_ylim(0, 0.6)
    axis.set_xlabel("time after the fill (s)")
    axis.set_ylabel("markout (ticks per unit, + = price moved our way)")
    axis.set_title("Markouts")
    axis.legend(frameon=False, fontsize=8.5, loc="lower left")
    style(axis)


def plot(stats, png_path: Path, subtitle: str) -> None:
    plt.rcParams.update({"font.size": 10, "axes.labelcolor": INK, "xtick.color": INK, "ytick.color": INK,
                         "text.color": INK, "axes.edgecolor": MUTED})
    figure, axes = plt.subplots(1, 3, figsize=(18, 6.6), gridspec_kw={"width_ratios": [1.1, 1.1, 0.9]})
    plot_frontier(axes[0], stats)
    plot_sources(axes[1], stats)
    plot_markouts(axes[2], stats)

    naive = stats.get("naive-0")
    as_stats = [s for s in stats.values() if s["strategy"] == "as" and s["fills"] > 0]
    no_fill = [label(n, s) for n, s in stats.items() if s["fills"] == 0]
    description = []
    if naive and as_stats:
        best = max(as_stats, key=lambda s: s["pnl"])
        description.append(
            rf"Every configuration earns about 1 500 ticks x units an hour on the spread and loses most of it on its inventory. "
            rf"With $\gamma$ $\geq$ 0.1 Avellaneda-Stoikov earns more")
        description.append(
            rf"than the naive market maker for a fraction of the risk (best: $\gamma$ = {best['gamma']:g}, "
            rf"{best['pnl']:.0f} vs {naive['pnl']:.0f} an hour); with a small $\gamma$ the inventory term is too weak "
            rf"and the position sits at its limit.")
    line = "Quotes one tick behind the best price are almost never filled"
    if no_fill:
        line += f" ({', '.join(no_fill)}: no fill, not drawn)"
    if naive:
        line += (f". The market maker also changes the market: {naive['moves']:.0f} price moves an hour with the naive one, "
                 f"about {MOVES_PER_HOUR_WITHOUT_MM} without.")
    description.append(line)

    figure.suptitle("Market making on the queue-reactive market: naive vs. Avellaneda-Stoikov", fontsize=12)
    figure.text(0.5, 0.055, "\n".join(description), ha="center", va="bottom", fontsize=9.5, linespacing=1.5)
    figure.text(0.5, 0.012, subtitle, ha="center", va="bottom", fontsize=8.5, color=MUTED)
    figure.tight_layout(rect=(0, 0.18, 1, 0.95))

    png_path.parent.mkdir(parents=True, exist_ok=True)
    figure.savefig(png_path, dpi=200)
    print("Figure written to", png_path)


def main() -> None:
    parser = argparse.ArgumentParser(description="Plot the mm_bench benchmark.")
    parser.add_argument("--csv", type=Path, help="draw this mm_bench CSV instead of running mm_bench")
    parser.add_argument("--mm-bench", type=Path, default=DEFAULT_MM_BENCH, help="path to the mm_bench executable")
    parser.add_argument("--seeds", type=int, default=30)
    parser.add_argument("--hours", type=float, default=8)
    parser.add_argument("--out", type=Path, default=OUTPUT_DIR / "bench.png", help="PNG to write")
    args = parser.parse_args()

    if args.csv:
        csv_path = args.csv
    else:
        csv_path = args.out.with_suffix(".csv")
        run_mm_bench(args.mm_bench, csv_path, args.seeds, args.hours)
    stats = summary(read_csv(csv_path))
    first = next(iter(stats.values()))
    subtitle = (f"Simulated: queue-reactive Model III (theta = 0.7, theta_reinit = 0.85), {first['seeds']} seeds x "
                f"{first['hours']:g} h per configuration, quotes of 10 lots reviewed every 100 ms, inventory limit 200; "
                f"AS sigma and k measured by qr_calib. Error bars: standard error over the seeds.")
    plot(stats, args.out, subtitle)


if __name__ == "__main__":
    main()
