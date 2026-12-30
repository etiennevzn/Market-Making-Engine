# Market Making Engine

An event-driven simulator for testing market making strategies against a real matching engine, written in C++20.

Instead of backtesting a quoting strategy on a stylised fill model ("my order gets filled if the price touches it"), every order goes through an actual limit order book with price-time priority, partial fills, cancellations and self-trade prevention. The market maker competes for queue position with a simulated order flow, and its PnL comes out of the trades the book really produced.

The order flow it trades against is the important part, since that is what decides when the market maker gets filled. The main flow is an implementation of the **queue-reactive model** of Huang, Lehalle & Rosenbaum (*Simulating and analyzing order book data: the queue-reactive model*, JASA 2015). In this model the arrival rates of limit orders, cancellations and market orders depend on the current size of the queues, so queues deplete and refill the way they do on real books. A simpler Poisson "noise" flow is also available.

The matching engine is my own limit order book, developed separately: **[etiennevzn/Orderbook](https://github.com/etiennevzn/Orderbook)**. A copy of it lives in [`orderbook_engine/`](orderbook_engine/), adapted to the needs of the simulator: orders carry a participant id, the engine prevents self-trades, and the wall-clock thread that prunes GoodForDay orders can be turned off so that runs stay deterministic.

## At a glance

- **Queue-reactive flow**: Model I (fixed reference price) and Model III (moving reference price) of the paper, with its Fig. 3 and Fig. 10 reproduced from the simulator's output.
- **Strategies**: a naive market maker and Avellaneda-Stoikov. Avellaneda-Stoikov uses σ and k measured on the simulated market by virtual quotes that do not disturb it.
- **Benchmark protocol**: 30 seeds × 8 simulated hours per configuration. It reports the PnL with standard errors, its decomposition into spread and inventory parts, risk measures and markouts.
- **One open modelling question.** The queue-reactive flow was calibrated on whole queues, which already contain the market makers of the real market. How should the orders of an *extra* market maker be counted? Both possible answers were measured (see [Results](#results)):
  - If the flow ignores them, 15–20 % of the market maker's volume is picked off. This is an artefact: the price moves through an order still resting at the best price.
  - If the flow counts them, the quote acts as a wall and the price moves 4 times less often than without the market maker.

![Effect of the flow seeing the market maker's orders](figures/output/mm_impact.png)

## What's inside

```
market_making_engine/
├── orderbook_engine/       Limit order book & matching engine (from etiennevzn/Orderbook) + its tests
├── sim/
│   ├── Simulator.h         Discrete-event scheduler (simulated clock, microsecond resolution)
│   ├── Exchange.h          Venue wrapping the order book, broadcasts every trade and book change to listeners
│   ├── Rng.h               Seeded RNG with hand-written transforms (same results on GCC and MSVC)
│   ├── QueueReactiveTraders.*  Queue-reactive order flow (Huang, Lehalle & Rosenbaum), Models I and III
│   ├── NoiseTraders.*      Poisson order flow: limit, marketable, informed orders, requoting
│   ├── MarketMaker.*       The quoting strategies (naive and Avellaneda-Stoikov)
│   ├── AvellanedaStoikov.h Reservation price and optimal spread
│   ├── Portfolio.*         Position, PnL and its decomposition, markouts, picked-off fills, drawdown, risk measures
│   ├── StatsCollector.*    Market-level statistics (spread, depth, volume)
│   ├── Scenario.*          One run of the market maker against a flow (shared by the runners and the tests)
│   ├── BenchStats.*        Mean, standard error and paired differences over seeds
│   ├── QrCalibration.*     Measures sigma and k of Avellaneda-Stoikov on the queue-reactive market
│   ├── mm_run.cpp          Command-line runner
│   ├── mm_bench.cpp        Benchmark: several configurations on the same seeds
│   ├── qr_hist.cpp, qr_price.cpp, qr_calib.cpp   Tools for the queue-reactive flow
│   └── tests/              GoogleTest suites
├── figures/                Plotting scripts: paper figures, calibration, benchmark, effect of the flow seeing the MM
└── research_papers/        The papers the models are based on
```

## How it works

### The simulation loop

Everything runs on a simulated clock. `Simulator` is a priority queue of timed callbacks: participants schedule their next action, and the simulator pops events in time order. Ties are broken by scheduling order, and nothing ever reads the wall clock. Combined with a seeded RNG whose transforms are written by hand, a given seed always produces exactly the same run, on any compiler.

### The queue-reactive order flow

`QueueReactiveTraders` follows the paper. The book is seen as 6 queues around a reference price: Q-1, Q-2, Q-3 on the bid side and Q1, Q2, Q3 on the ask side. A queue size is counted in AES units (average event size, 10 lots here): each event adds or removes one unit.

- **Model I**: each queue is a birth-death process. Its limit order, cancellation and market order intensities λL(n), λC(n), λM(n) depend only on its own size n. The paper estimates them point by point on France Telecom data and gives no formula. The simulator uses values read on Fig. 2 of the paper and joins them with straight lines, so every number can be checked against the figure. The stationary distribution π of each queue follows in closed form, and the tests compare the simulated queues with it.
- **Model III**: the reference price moves. When a best queue empties, the reference price moves one tick with probability θ. When it moves, the whole book is redrawn from π with probability θ_reinit, which models exogenous information. The default is the paper's calibration, θ = 0.7 and θ_reinit = 0.85.

Two departures from the paper, both documented in the code:
- market orders only hit the best queues (the paper measures at most 0.02 /s deeper);
- beyond the end of Fig. 2, the cancellation rate at level 3 keeps growing linearly, as the paper describes.

**The market maker's orders.** The market maker's orders sit in the same FIFO queues as the flow's. By default the flow only counts its own orders when it reads the queue sizes. With `--qr-count-mm` it counts the whole queue, as in the paper's measurements:
- n is its own orders plus the others' volume in AES units, rounded up;
- it only cancels its own share, at rate λC(n) × own/n, as in assumption 4 of the paper;
- a best queue only empties when nobody is left in it.

The effect of this choice is in [Results](#results).

### The noise order flow

`NoiseTraders` is the original, simpler flow. Each component is an independent Poisson process: limit orders placed at `1 + Exp(mean)` ticks from a reference price, marketable orders, cancellations after an exponential lifetime, and jumps of the reference price. Two optional mechanisms make the flow less naive:
- **informed traders**, who anticipate a jump with probability `p`;
- **requoting**, where resting orders are moved after a jump with some probability, after a reaction delay.

Each feature draws from its own random generator, so turning one on does not change the rest of the market.

### The strategies

Both strategies live in `NaiveMarketMaker` and share the same mechanics:
- quotes are reviewed every `quoteInterval` (100 ms by default);
- a quote is only cancelled and replaced when its target price or size changes;
- a hard inventory limit shrinks, then removes, the side that would push the position past `±maxPosition`;
- the reference mid excludes the market maker's own quotes, otherwise it would end up chasing itself.

**Naive**: symmetric quotes on the first tick strictly below and above the mid, optionally pushed further out with an offset.

**Avellaneda-Stoikov**: quotes around a reservation price skewed by inventory, following Avellaneda & Stoikov (2008):

```
r = s - q·γ·σ²·(T - t)
δ = γ·σ²·(T - t) + (2/γ)·ln(1 + γ/k)
bid = r - δ/2,   ask = r + δ/2
```

with `s` the mid, `q` the position, `γ` the risk aversion, `σ` the volatility (ticks per √s) and `k` the decay of the fill intensity with the distance to the mid. The horizon `T - t` is kept constant, the usual choice for a strategy that runs continuously. Quotes are rounded to the tick and clipped so they never cross the book.

### Measuring performance

`Portfolio` listens to the exchange trade feed and recognises its own fills by order id, including passive fills on resting quotes. It reports:

- realized, unrealized and total PnL (average-cost accounting, in ticks × units), max drawdown, position statistics;
- the **decomposition of the PnL**:
  - the *spread* part is what the fills earned against the mid the quotes were priced from (Σ q·(mid − price), signed by side);
  - the *inventory* part is what holding the position earned or lost while that mid moved (Σ position·Δmid);
  - the two add up to the total PnL exactly;
- **markouts** at 0.1 s, 1 s, 5 s, 10 s and 60 s: how far the mid moved for or against us after each fill, which is the most direct view of adverse selection;
- **picked-off fills**: fills after which the mid is at least 1 tick against us 100 ms later, i.e. the price ran over the quote;
- risk measures: the std of the PnL over 1-hour windows, and the time spent at the inventory limit;
- a self-trade counter, which must always read 0.

## Results

All results below are simulated, on the queue-reactive flow at the paper's calibration. They are drawn by the scripts in [`figures/`](figures/), which also describe each figure in detail.

### Reproducing the paper

| Fig. 3: queue size distributions (Model I) | Fig. 10: volatility and mean reversion (Model III) |
|---|---|
| ![Fig. 3](figures/output/fig3.png) | ![Fig. 10](figures/output/fig10.png) |

- **Fig. 3**: the simulated queues match the stationary distribution π computed from the intensities. In the paper the empirical curve comes from France Telecom data; here it comes from the simulator, so the figure checks the simulator against the theory.
- **Fig. 10**: the 10-minute volatility of the mid and the mean reversion ratio η = N_c / (2 N_a), on a grid of (θ, θ_reinit). The checks against the paper are η ≈ 0.08 when the price is driven by the book alone (θ = 1, θ_reinit = 0) and η ≈ 0.39 at the calibrated point.

### Calibrating Avellaneda-Stoikov on this market

`qr_calib` measures the two market parameters of Avellaneda-Stoikov:
- **σ**: about 0.16–0.19 tick/√s depending on the horizon. It falls with the horizon because the price mean-reverts.
- **k**: about 2.8 per tick, fitted on the fill intensity of virtual 1-lot quotes. These quotes are tracked with their FIFO priority but never sent to the book, so the market is not disturbed.

The fill intensity is far from the exponential that Avellaneda-Stoikov assumes. Market orders only hit the best queues, so a quote further away is only filled when the price runs over it.

### Naive vs. Avellaneda-Stoikov

![Benchmark](figures/output/bench.png)

`mm_bench`, 30 seeds × 8 h per configuration:
- Every configuration earns about 1 500 ticks × units an hour on the spread and loses most of it on its inventory.
- Avellaneda-Stoikov with γ = 0.1 makes 423 ± 23 an hour, against 282 ± 69 for the naive market maker, with an hourly PnL std of 430 against 1 050.
- With γ ≤ 0.03 the inventory term is too weak, and Avellaneda-Stoikov does worse than the naive market maker.
- Quotes one tick behind the best price are almost never filled.

### Does the flow need to see the market maker?

The paper's flow was measured on whole queues. A market maker added on top raises a question the model does not answer: should the flow count its orders? Both choices were run on a grid of 2 modes × quote sizes 1, 5, 10 × refresh intervals 10, 100, 1000 ms × naive, AS γ 0.1 and AS γ 0.3, with 30 seeds × 8 h per cell. The figure is at the top of this page. For reference, the flow alone gives 131 price moves an hour, σ(10 min) = 0.165 and η = 0.40.

- **The flow ignores the market maker** (default). A best queue can "empty" while the market maker's order is still in it, so the price moves through a resting order, which cannot happen on a real book.
  - 15 to 20 % of the market maker's volume is picked off.
  - With 10-lot quotes this costs about 340 ticks × units an hour, as much as the naive market maker's whole PnL.
  - The market still slows down to 80–90 moves an hour. A noise order partly filled by a market order still counts as one unit, so its queue empties less often.
- **The flow counts the market maker** (`--qr-count-mm`). The mechanics are right, and almost nothing is picked off (1–4 %).
  - The PnL per unit traded is 2 to 10 times higher.
  - But a quote that always sits at the best price is a wall: the queue cannot empty while it is there. The price moves about 30 times an hour, σ(10 min) falls to 0.09 and η rises to 0.5.
  - The quote size makes no difference, since even a 1-lot order counts as a full AES unit.
- In both modes the quote refresh interval hardly matters, because the price moves rarely compared with 1 s.

Neither mode is "the paper's market with one more participant". The first creates adverse selection that would not exist on a real book. The second adds liquidity on top of a calibration that already contains market makers, together with a strategy that never withdraws its quotes, which no real market maker does. The default stays on the first mode, and strategy comparisons should be checked in both.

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

On Windows with Visual Studio, executables end up in a configuration subfolder (`build/sim/Release/mm_run.exe`).

## Running a simulation

```bash
# queue-reactive market, Avellaneda-Stoikov with sigma and k measured by qr_calib, detailed report
./build/sim/mm_run --market qr --strategy as --gamma 0.1 --duration 3600

# same, the flow counting the market maker's orders, 20 seeds
./build/sim/mm_run --market qr --strategy as --gamma 0.1 --duration 3600 --qr-count-mm --seeds 20

# noise market, 30 % of the jumps anticipated by informed traders, 50 seeds
./build/sim/mm_run --strategy as --gamma 0.01 --sigma 1 --k 1.5 --informed 0.3 --seeds 50

# export the PnL curve of a single run (one sample per second)
./build/sim/mm_run --market qr --strategy as --csv pnl.csv
```

Each run starts with a 10 s warm-up, during which the flow fills the book before the market maker starts quoting.

| Option | Description | Default |
|---|---|---|
| `--seed N` | First seed | 42 |
| `--seeds K` | Number of seeds (N, N+1, ...), results are aggregated | 1 |
| `--duration S` | Simulated seconds after warm-up | 300 |
| `--market M` | Order flow: `noise` or `qr` (queue-reactive) | noise |
| `--theta T`, `--theta-reinit R` | Model III parameters (qr only) | 0.7, 0.85 |
| `--qr-count-mm` | qr only: the flow counts the market maker's orders in its queue sizes | off |
| `--strategy S` | `naive` or `as` | naive |
| `--offset T` | Quote offset in ticks (naive only) | 0 |
| `--gamma G` | Risk aversion (AS) | 0.01 |
| `--sigma S` | Volatility in ticks/√s (AS) | 1; on qr 0.164, measured by `qr_calib` |
| `--k K` | Fill intensity decay (AS) | 1.5; on qr 2.81, measured by `qr_calib` |
| `--quote-interval MS` | How often the market maker reviews its quotes | 100 |
| `--quote-size N` | Lots per quote | 10 |
| `--jump N` | noise only: size of a reference price jump, in ticks | 1 |
| `--informed P` | noise only: probability that a jump is anticipated | 0 |
| `--reprice P` | noise only: probability that a resting order is requoted after a jump | 0 |
| `--reaction S` | noise only: mean reaction delay of the requoting, in seconds | 0.1 |
| `--lifetime S` | noise only: mean lifetime of a limit order, in seconds | 5 |
| `--csv FILE` | Write PnL samples (single seed only) | |

With several seeds, `mm_run` prints the mean and standard error of each metric. On the queue-reactive market it also prints the PnL decomposition, the risk measures, the markout profile, the picked-off fills and the market statistics (price moves per hour, η, σ).

## Benchmarking strategies

`mm_bench` runs several market maker configurations on the **same seeds** and compares them:

```bash
./build/sim/mm_bench                       # default protocol, ~1 min on 8 threads
./build/sim/mm_bench --as-gammas 0.1,0.3 --naive-offsets 0 --seeds 60 --qr-count-mm --csv bench.csv
```

The default protocol uses the queue-reactive market (Model III, θ = 0.7, θ_reinit = 0.85) and runs 30 seeds of 8 simulated hours each, after a 10 min warm-up. It compares the naive strategy with offsets 0, 1 and 2 against Avellaneda-Stoikov with γ from 0.01 to 3, using σ and k from `qr_calib`.

For each configuration it prints the mean ± standard error over the seeds of:
- the PnL per hour and per unit traded, and its spread and inventory parts;
- the std of the hourly PnL and the max drawdown;
- the average |position| and the time spent at the limit;
- the 1 s markout, the share of picked-off volume and the price moves per hour.

It also prints, seed by seed, the difference of PnL/h with a baseline (`--baseline`, by default the first configuration).

Other options and outputs:
- `--quote-size` and `--qr-count-mm` work as in `mm_run`.
- The runs are spread over threads (`--jobs`), and the results do not depend on the number of threads.
- `--csv` writes one row per (configuration, seed), including η and σ(10 min) of the market.

Pairing the seeds helps less than one could hope. The market maker changes the flow, so two configurations see different markets after a while: on the default protocol, their per-seed PnLs have a correlation of 0.45 at most.

## Tests

```bash
ctest --test-dir build --output-on-failure      # add -C Release with Visual Studio
```

There are two test suites. The order book has its own: file-based scenarios, plus unit tests on matching, execution price, FAK/FOK and self-trade prevention. The simulator suite covers:

- the event scheduler and the RNG: ordering, reproducibility, distribution means;
- the queue-reactive flow:
  - stationary distributions, and simulated queue sizes against them;
  - Model III price moves and mean reversion;
  - with the market maker's orders counted: identical flow when there are none, queue sizes against π with foreign orders in the book, a wall at the best price stops it, removing the last order of a best queue moves the price;
- the noise flow: the book stays consistent, trades print at the resting order's price, marketable orders never leave a remainder, informed flow and requoting behave as configured;
- portfolio accounting: round trips, partial closes, position flips, passive fills, markouts, picked-off fills;
- the market maker and Avellaneda-Stoikov: quoting around the mid, inventory limit and skew, no self-trades, reproducibility;
- the calibration and the benchmark:
  - fill rules of the virtual quotes;
  - PnL decomposition, hand-checked and on real runs;
  - time at the limit and paired statistics;
  - unchanged results on the noise market.

## Limitations

- **The intensities are not calibrated on data.** They are read on Fig. 2 of the paper (France Telecom) and are the same on both sides. The results are therefore about the model at this calibration, not about a real stock (see the [Roadmap](#roadmap), step 1).
- **The extra market maker problem** described above. In both modes the market maker changes the market it is measured on.
- **Lots vs. AES units.** The book works in lots, while the model counts orders, one AES unit (10 lots) each. A flow order partly filled by a market order still counts as one full unit. In the counting mode, a market maker order of any size counts as at least one unit. Both distort the queue sizes the flow reacts to.
- **The strategies are simple.** Neither of them uses the state of the queues, and neither ever steps back from the best price when its queue is about to empty.
- **No latency** on the market maker's side: its orders and cancellations reach the book instantly.

## Roadmap

Done: the matching engine and the simulator, the noise flow, queue-reactive Models I and III with Fig. 3 and Fig. 10 reproduced, the naive and Avellaneda-Stoikov strategies, the calibration of σ and k on the simulated market, the benchmark protocol, and the study of how the flow should treat the market maker's orders.

Next:

1. **Model I estimated on real data.** Do what the paper does on France Telecom with an order book I process myself:
   - **Data**: an event-by-event message feed (submissions, cancellations, executions) and the state of the first levels, in LOBSTER-like data from Nasdaq ITCH. Only an asset with a large tick will do, i.e. one whose spread is almost always one tick, such as INTC or MSFT. The raw data is not redistributed: the repo would only hold the scripts and the aggregated results.
   - **Estimation**: rebuild the sizes of the 3 queues on each side in AES units. Estimate each intensity as the number of events while the queue is at size n, divided by the time spent at size n, as in the paper.
   - **Comparison**: compare the estimated intensities with those of Fig. 2. Redraw Fig. 3 as in the paper: the empirical queue distributions against the stationary distribution π and against the simulator.
   - **Simulation**: plug the estimated intensities into the simulator, which already takes them as curves through points, and run the market maker benchmark again on this market.
2. **Execution probability (§2.5 of the paper).** Estimate by Monte Carlo the probability that a limit order at the best price is executed before the mid moves, as a function of the bid and ask queue sizes, and compare it with a Poisson model, as in the paper. This is exactly the quantity a market maker needs to decide whether a quote is worth keeping. The study also makes explicit how the order being tracked is counted in its queue.
3. **A queue-aware strategy.** Keep a quote at the best only while its queue is large enough, step back otherwise. Use the execution probability above to set the threshold. Compare it with naive and Avellaneda-Stoikov, in both modes of the flow. Withdrawing from thin queues should also break the "wall" of the counting mode. The quote size, relative to the AES, to the inventory or to the queue, is a natural second parameter of such a strategy.
4. **Model IIb.** In this model the intensities at the best limits also depend on the opposite queue, i.e. on the bid/ask imbalance. It gives a queue-aware strategy a richer signal.
5. **Queue sizes measured in lots.** Measure each queue in lots and convert it to AES units, instead of counting orders. This removes both distortions listed in [Limitations](#limitations): partly filled orders and the rounding of the market maker's orders. In the counting mode the quote size would then matter. Then measure σ and k again with the market maker present. Random order sizes for the flow itself are not planned: the model is written in AES units, and its stationary distribution, used to check the simulator against Fig. 3, relies on every event moving a queue by exactly one unit.

Later:
- a time-decreasing horizon `T - t` for Avellaneda-Stoikov;
- latency on the market maker's side (acknowledgement and cancellation delays).

## References

- W. Huang, C.-A. Lehalle, M. Rosenbaum, *Simulating and analyzing order book data: the queue-reactive model*, Journal of the American Statistical Association, 2015.
- M. Avellaneda, S. Stoikov, *High-frequency trading in a limit order book*, Quantitative Finance, 2008.

## License

MIT, see [LICENSE](LICENSE).
