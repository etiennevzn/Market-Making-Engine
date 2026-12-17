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
