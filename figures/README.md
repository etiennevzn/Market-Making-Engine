# Figures

Scripts that reproduce figures of the research papers from the simulator's output.

## Fig. 3 of the queue-reactive paper (Huang, Lehalle & Rosenbaum, 2014)

```
cmake --build build-release          # builds sim/qr_hist
python figures/plot_fig3.py          # runs qr_hist, writes figures/output/fig3.csv and fig3.png
```

Options: `--seed N`, `--duration S` (simulated seconds, default 400000), `--csv FILE` to draw an existing CSV
without running the simulation, `--out FILE.png`.

Each panel shows, for one level:
- red line: the stationary distribution pi(n) of Model I, computed from the intensities read on Fig. 2 of the paper;
- blue dots: the share of time the simulated queue spends at each size (bid and ask pooled, as in the paper).

In the paper the blue curve comes from real France Telecom data; here it comes from our simulation, so the figure
checks the simulator against the theory. The paper's third curve (Poisson model) is not reproduced.

The CSV (`level,n,pi,sim_bid,sim_ask,sim`) uses `,` as separator and `.` for decimals. With a French Excel, open it
through Data > From Text/CSV and choose these settings, otherwise the numbers are not recognised.

## Fig. 10 of the same paper (Model III: moving reference price)

```
cmake --build build-release          # builds sim/qr_price
python figures/plot_fig10.py         # ~1.5 min: writes figures/output/fig10.csv, fig10_calibration.csv and fig10.png
```

Options: `--grid 0,0.25,0.5,0.75,1`, `--hours H` (simulated hours per point, default 50), `--seed N`, `--csv FILE`.

Two heat maps over (θ, θ_reinit), where the paper shows 3-D surfaces: the 10-minute volatility of the mid (std of its
10-minute changes, in ticks) and the mean reversion ratio η = N_c / (2 N_a) of the reference price (continuations over
twice the alternations). The red diamond is the paper's calibration for France Telecom (θ = 0.7, θ_reinit = 0.85).
Checks against the paper: η ≈ 0.08 for a price driven by the book alone (θ = 1, θ_reinit = 0), and η ≈ 0.39 at the
calibrated point. The paper's volatilities are in basis points of the France Telecom price; ours are in ticks
(bps = ticks × tick size / price × 10 000).

## Avellaneda-Stoikov parameters on the queue-reactive market

```
cmake --build build-release          # builds sim/qr_calib
python figures/plot_calib.py         # a few seconds: writes figures/output/calib.csv, calib_refresh1000.csv and calib.png
```

Options: `--hours H` (default 50), `--seed N`, `--csv FILE` (draws one qr_calib CSV, without the 1 s comparison).

Not a figure of the paper: it measures, on Model III at the paper's calibration (θ = 0.7, θ_reinit = 0.85), the two
market parameters of Avellaneda-Stoikov.
- Left, `σ` (ticks/√s) against the horizon of the price changes. It falls with the horizon because the price
  mean-reverts (η < 0.5).
- Right, the fill intensity λ(δ) of a 1-lot quote at distance δ from the mid, with the fit λ(δ) = A e^(−kδ). The
  quotes are virtual (they never enter the book, so the market is unchanged) and are priced and reviewed like the
  market maker's (every 100 ms). The grey circles come from the same quotes reviewed every 1 s.

Beyond the best queues, a quote is filled only when the price reaches it before it is moved: the curve is not an
exponential, and its far end depends on how often the quotes are reviewed.

CSV format: `kind,x,value,count,exposure_s`, where `kind` is one of:
- `sigma`: x = horizon in s, value = σ, count = number of price changes used;
- `fill`: x = δ, value = λ, count = number of fills, exposure_s = time spent quoted at that δ;
- `fit_k`, `fit_a`, `fit_r2`: x = number of distances used in the fit.
