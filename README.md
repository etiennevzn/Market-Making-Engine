# Market Making Engine

An event-driven simulator for testing market making strategies against a real matching engine, written in C++20.

The idea behind the project is simple: instead of backtesting a quoting strategy on a stylised fill model ("my order gets filled if the price touches it"), every order goes through an actual limit order book with price-time priority, partial fills, cancellations and self-trade prevention. The market maker competes for queue position with a synthetic order flow, and its PnL comes out of the trades the book really produced.

The matching engine is my own limit order book, developed separately: **[etiennevzn/Orderbook](https://github.com/etiennevzn/Orderbook)**. A copy of it lives in [`orderbook_engine/`](orderbook_engine/), adapted to the needs of the simulator: orders carry a participant id, the engine prevents self-trades, and the wall-clock thread that prunes GoodForDay orders can be turned off so that runs stay deterministic.

## What's inside

```
market_making_engine/
├── orderbook_engine/       Limit order book & matching engine (from etiennevzn/Orderbook) + its tests
├── sim/
│   ├── Simulator.h         Discrete-event scheduler (simulated clock, microsecond resolution)
│   ├── Exchange.h          Venue wrapping the order book, broadcasts every trade to listeners
│   ├── Rng.h               Seeded RNG with hand-written transforms (same results on GCC and MSVC)
│   ├── NoiseTraders.*      Synthetic order flow: limit, marketable, informed orders, requoting
│   ├── QueueReactiveTraders.*  Queue-reactive order flow (Huang, Lehalle & Rosenbaum), Models I and III
│   ├── MarketMaker.*       The quoting strategies (naive and Avellaneda-Stoikov)
│   ├── AvellanedaStoikov.h Reservation price and optimal spread
│   ├── Portfolio.*         Position, average-cost PnL and its decomposition, markouts, drawdown, risk measures
│   ├── StatsCollector.*    Market-level statistics (spread, depth, volume)
│   ├── Scenario.*          One run of the market maker against a flow (shared by the runners and the tests)
│   ├── BenchStats.*        Mean, standard error and paired differences over seeds
│   ├── QrCalibration.*     Measures sigma and k of Avellaneda-Stoikov on the queue-reactive market
│   ├── mm_run.cpp          Command-line runner
│   ├── mm_bench.cpp        Benchmark: several configurations on the same seeds
│   ├── qr_hist.cpp, qr_price.cpp, qr_calib.cpp   Tools for the queue-reactive flow
│   └── tests/              GoogleTest suites
├── figures/                Plotting scripts (paper figures, calibration, benchmark, effect of the flow seeing the MM)
└── research_papers/        The papers the models are based on
```

### The simulation loop

Everything runs on a simulated clock. `Simulator` is a priority queue of timed callbacks: participants schedule their next action, the simulator pops events in time order (ties are broken by scheduling order) and nothing ever reads the wall clock. Combined with the RNG design described below, a given seed always produces exactly the same run, on any compiler.

### The order flow

`NoiseTraders` generates the market the strategy trades against. Each component is an independent Poisson process:

- **Limit orders** on both sides, placed at `1 + Exp(mean)` ticks from a reference price, with random sizes.
- **Marketable orders** (FillAndKill with a slippage cap) that take liquidity.
- **Cancellations**: each resting limit order expires after an exponentially distributed lifetime.
- **Price jumps**: the reference price moves up or down by a fixed number of ticks.

Two optional mechanisms make the flow less naive:

- **Informed traders**: with probability `p`, a jump is anticipated by an aggressive order sent shortly before it happens. This is what creates adverse selection for the market maker.
- **Requoting**: after a jump, each resting noise order is cancelled and replaced around the new reference price with some probability, after a random reaction delay. Without it, stale orders sit in the book until they expire and the book lags behind the "true" price.

Each feature draws from its own random generator, so turning informed flow or requoting on does not change the rest of the market. That makes comparisons between configurations meaningful: same seed, same price path, only the feature you toggled is different.

### The strategies

Both strategies live in `NaiveMarketMaker` and share the same mechanics: quotes are reviewed every `quoteInterval` (100 ms by default), a quote is only cancelled and replaced when its target price or size actually changes, and a hard inventory limit shrinks then removes the side that would push the position past `±maxPosition`. The mid used as a reference excludes the market maker's own quotes, otherwise it would end up chasing itself.

**Naive**: symmetric quotes on the first tick strictly below and above the mid, optionally pushed further out with an offset.

**Avellaneda-Stoikov**: quotes around a reservation price that is skewed by inventory, following Avellaneda & Stoikov (2008):

```
r = s - q·γ·σ²·(T - t)
δ = γ·σ²·(T - t) + (2/γ)·ln(1 + γ/k)
bid = r - δ/2,   ask = r + δ/2
```

with `s` the mid, `q` the position, `γ` the risk aversion, `σ` the volatility (ticks per √s) and `k` the decay of fill intensity with distance. The horizon `T - t` is kept constant here, which is the usual choice for a strategy that runs continuously rather than until a fixed close. Quotes are rounded to the tick and clipped so they never cross the book.

### Measuring performance

`Portfolio` listens to the exchange trade feed and recognises its own fills by order id, including passive fills on resting quotes. It reports:

- realized, unrealized and total PnL (average-cost accounting, in ticks × units)
- position statistics (final, max |pos|, average |pos|)
- max drawdown of the PnL curve
- **markouts** at 1 s and 5 s: how far the mid moved in our favour (or against us) after each fill. This is the most direct way to see adverse selection.
- a self-trade counter, which should always read 0
- the **decomposition of the PnL**. The *spread* part is what the fills earned against the mid the quotes were priced from (Σ q·(mid − price), signed by side). The *inventory* part is what holding the position earned or lost while that mid moved (Σ position·Δmid). The two add up to the total PnL exactly.
- risk measures: the standard deviation of the PnL over consecutive 1-hour windows, and the share of the time spent at the inventory limit
- markouts at 0.1 s, 1 s, 10 s and 60 s (the adverse selection profile)
- **picked-off fills**: the fills after which, 100 ms later, the mid has moved at least 1 tick against us from the mid the quote was priced from (the price ran over the quote). Their share of the volume and their PnL.

When running several seeds, `mm_run` aggregates the results and prints the mean and standard error of each metric, so you can tell a real effect from noise. On the queue-reactive market it also prints the decomposition, the risk measures and the number of price moves per hour.

## Build

Requirements: a C++20 compiler (GCC 10+, Clang 12+ or MSVC 19.29+) and CMake 3.14+. GoogleTest is fetched automatically by CMake.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

To check for memory errors, there is an option to build with AddressSanitizer (and UBSan on GCC/Clang):

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DENABLE_SANITIZERS=ON
cmake --build build-asan
```

## Running a simulation

```bash
# one seed, naive strategy, detailed report
./build/sim/mm_run

# Avellaneda-Stoikov over 50 seeds, with 30 % of jumps anticipated by informed traders
./build/sim/mm_run --strategy as --gamma 0.01 --sigma 1 --k 1.5 --informed 0.3 --seeds 50

# same market with noise traders that requote after jumps, and a faster market maker
./build/sim/mm_run --strategy as --informed 0.3 --reprice 0.5 --reaction 0.1 --quote-interval 20 --seeds 50

# export the PnL curve of a single run (one sample per second)
./build/sim/mm_run --strategy as --csv pnl.csv
```

Each run includes a 10 s warm-up during which the noise flow fills the book before the market maker starts quoting.

| Option | Description | Default |
|---|---|---|
| `--seed N` | First seed | 42 |
| `--seeds K` | Number of seeds (N, N+1, ...), results are aggregated | 1 |
| `--duration S` | Simulated seconds after warm-up | 300 |
| `--strategy S` | `naive` or `as` | naive |
| `--offset T` | Quote offset in ticks (naive only) | 0 |
| `--gamma G` | Risk aversion (AS) | 0.01 |
| `--market M` | Background flow: `noise` or `qr` (queue-reactive) | noise |
| `--theta T`, `--theta-reinit R` | Model III parameters (qr only) | 0.7, 0.85 |
| `--sigma S` | Volatility in ticks/√s (AS) | 1; on qr 0.164, measured by `qr_calib` |
| `--k K` | Fill intensity decay (AS) | 1.5; on qr 2.81, measured by `qr_calib` |
| `--jump N` | Size of a reference price jump, in ticks | 1 |
| `--informed P` | Probability that a jump is anticipated | 0 |
| `--reprice P` | Probability that a resting noise order is requoted after a jump | 0 |
| `--reaction S` | Mean reaction delay of the requoting, in seconds | 0.1 |
| `--lifetime S` | Mean lifetime of a noise limit order, in seconds | 5 |
| `--quote-interval MS` | How often the market maker reviews its quotes | 100 |
| `--quote-size N` | Lots per quote | 10 |
| `--qr-count-mm` | qr only: the flow counts the market maker's orders in its queue sizes (see the roadmap, step 3) | off |
| `--csv FILE` | Write PnL samples (single seed only) | |

On Windows with Visual Studio, executables end up in a configuration subfolder (`build/sim/Release/mm_run.exe`).

## Benchmarking strategies

`mm_bench` runs several market maker configurations on the **same seeds** and compares them:

```bash
./build/sim/mm_bench                       # default protocol, ~1 min on 8 threads
./build/sim/mm_bench --as-gammas 0.1,0.3 --naive-offsets 0 --seeds 60 --csv bench.csv
```

The default protocol uses the queue-reactive market (Model III, θ = 0.7, θ_reinit = 0.85) and runs 30 seeds of 8 simulated hours each, after a 10 min warm-up. It compares the naive strategy with offsets 0, 1 and 2 against Avellaneda-Stoikov with γ = 0.01 to 3, using σ and k from `qr_calib`.

For each configuration it prints the mean ± standard error over the seeds of:
- the PnL per hour and per unit traded, and its spread and inventory parts;
- the standard deviation of the hourly PnL and the max drawdown;
- the average |position| and the time spent at the limit;
- the 1 s markout, the share of picked-off volume and the price moves per hour.

`--quote-size` and `--qr-count-mm` work as in `mm_run`. The CSV also has, per run, the mean reversion η and the realized volatility at 10 min of the market. It also gives the seed-by-seed difference of PnL/h with a baseline (`--baseline`, by default the first configuration). The runs are spread over threads (`--jobs`), and the results do not depend on the number of threads. `--csv` writes one row per (configuration, seed). The figure is drawn by [`figures/plot_bench.py`](figures/).

Pairing the seeds helps less than one could hope. The market maker changes the flow (see the roadmap), so two configurations see different markets after a while: on the default protocol, their per-seed PnLs have a correlation of 0.45 at most.

## Tests

```bash
ctest --test-dir build --output-on-failure      # add -C Release with Visual Studio
```

There are two test suites. The order book has its own (file-based scenarios plus direct unit tests on matching, execution price, FAK/FOK and self-trade prevention). The simulator suite covers:

- the event scheduler and the RNG (ordering, reproducibility, distribution means)
- the noise flow: the book stays consistent, trades print at the resting order's price, marketable orders never leave a remainder, same seed gives the same run
- portfolio accounting: round trips, partial closes, position flips, passive fills, markouts
- the market maker: quoting around the mid, inventory limit, no self-trades, PnL consistent with position and cash, reproducibility
- Avellaneda-Stoikov: inventory skew direction and linearity, symmetry, spread limit when γ → 0
- informed flow and requoting: disabled by default, do not alter the price path, behave as configured
- the queue-reactive flow: stationary distributions, queue sizes against theory, Model III price moves and mean reversion
- the calibration and the benchmark: fill rules of the virtual probes, PnL decomposition (hand-checked and on real runs), time at the limit, picked-off fills, paired statistics, unchanged results on the noise market
- the flow counting other participants' orders: unchanged when there are none, queue sizes against the stationary distribution with foreign orders in the book, a wall at the best ask stops the price, removing the last order of a best queue moves the price

## Improvements

The main limitation of the current setup is the order flow. Arrivals and cancellations are independent Poisson processes with fixed rates: they don't react to what the book looks like. In real markets, the rate at which orders arrive or get cancelled at a given level depends heavily on the size of the queues, and this is exactly what matters for a market maker, whose fills depend on its position in the queue.

**I'm currently working on implementing the queue-reactive model** (Huang, Lehalle & Rosenbaum, *Simulating and analyzing order book data: the queue-reactive model*, 2015, in [`research_papers/`](research_papers/)). In this model, the intensities of limit orders, cancellations and market orders at each level are functions of the current queue sizes, which gives a much more realistic order flow: queues that deplete and refill the way they do on real books, and a fill probability for the market maker's quotes that actually depends on the state of the book.

Roadmap for the queue-reactive flow: Model I (fixed reference price) and **Model III** (moving reference price, parameters θ and θ_reinit, built on Model I as in the paper; `mm_run --market qr` uses the paper's calibration θ = 0.7, θ_reinit = 0.85) are done, with Fig. 3 and Fig. 10 of the paper reproduced in [`figures/`](figures/). Next, back to the **market maker**, on a market whose price now moves with the flow:

1. ~~**Calibrate Avellaneda-Stoikov on this market**~~ *(done: `sim/qr_calib`, figure in [`figures/`](figures/))*: at the paper's calibration `σ` ≈ 0.16–0.19 tick/√s depending on the horizon (instead of the hand-picked 1), and `k` ≈ 2.8 /tick, but the fill intensity is far from the exponential that Avellaneda-Stoikov assumes. Beyond the best queues a quote is only filled when the price runs over it.
2. ~~**A benchmark protocol**~~ *(done: `sim/mm_bench`, see [Benchmarking strategies](#benchmarking-strategies) and the figure in [`figures/`](figures/))*. First results:
   - Every configuration earns about 1 500 ticks × units an hour on the spread and loses most of it on its inventory.
   - Avellaneda-Stoikov with γ = 0.1 makes 423 ± 23 an hour against 282 ± 69 for the naive market maker, with a hourly PnL std of 430 against 1 050.
   - With γ ≤ 0.03 the inventory term is too weak and AS does worse than the naive market maker.
   - Quotes one tick behind the best price are almost never filled.
3. ~~**Measure the effect of a modelling choice**~~ *(done: option `--qr-count-mm`, figure `plot_mm_impact.py` in [`figures/`](figures/))*. By default the flow does not see the market maker's orders, so the reference price can move while the market maker still quotes at the old price. With `--qr-count-mm` the flow counts them: a queue size is its own orders plus the other participants' volume in AES units, rounded up. Its cancellations only apply to its own orders (rate λC(n) × own/n, as in assumption 4 of the paper), and a best queue only empties when nothing is left at that price. On a grid of 2 modes × quote sizes 1, 5, 10 × refresh 10, 100, 1000 ms × naive, AS γ 0.1 and 0.3 (30 seeds × 8 h each):
   - **Ignored** (default): 15 to 20 % of the market maker's volume is picked off (the mid is ≥ 1 tick against it 100 ms after the fill). At 10 lots this costs about 340 ticks × units an hour, as much as the whole PnL of the naive market maker. The market maker still slows the market: 80–90 price moves an hour instead of 131 for the flow alone, because a noise order partly filled by a market order still counts as one unit.
   - **Counted**: almost no pick-offs (1–4 %). The PnL per unit traded is higher in every configuration, from 2 to 10 times. With 10-lot quotes the PnL per hour is 1.5 to 2.3 times higher (naive 641 vs 282, AS γ 0.1 612 vs 423), on about a third less volume. But a quote at the best is a wall: the queue cannot empty while it is there. The price moves about 30 times an hour instead of 131, the volatility at 10 min falls from 0.165 to 0.09, and η rises from 0.40 to 0.5. The quote size makes no difference, since even a 1-lot order counts as a full unit.
   - The refresh interval hardly matters in either mode, because the price moves seldom compared with 1 s.

   So most of the adverse selection measured in step 2 comes from the flow ignoring the quotes, and counting them removes it but moves the market far from its calibration. Neither mode is the paper's market with one more participant: the flow was calibrated on queues that already contain market makers.
4. **Compare naive and Avellaneda-Stoikov**, then possibly a strategy that uses the state of the queues.

Later, possibly **Model IIb** (intensities at the best limits depending on the opposite queue, i.e. the bid/ask imbalance), which gives such a strategy a signal to work with.

Other things on the list:

- Estimate by Monte Carlo the probability that a limit order placed at the best bid is executed before the mid-price moves, as a function of the initial bid/ask queue sizes (see §2.5 and Fig. 9 of Huang, Lehalle & Rosenbaum, 2014), and compare it with the one obtained under a Poisson model.
- calibrating the flow parameters (and the AS `σ` and `k`) on real market data instead of picking them by hand
- a time-decreasing horizon `T - t` for Avellaneda-Stoikov, and comparing it with the constant-horizon version
- latency on the market maker's side (order acknowledgement and cancellation delays)
- plotting scripts for the CSV output

## References

- M. Avellaneda, S. Stoikov, *High-frequency trading in a limit order book*, Quantitative Finance, 2008.
- W. Huang, C.-A. Lehalle, M. Rosenbaum, *Simulating and analyzing order book data: the queue-reactive model*, Journal of the American Statistical Association, 2015.

## License

MIT, see [LICENSE](LICENSE).
