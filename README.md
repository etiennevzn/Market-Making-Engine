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
│   ├── MarketMaker.*       The quoting strategies (naive and Avellaneda-Stoikov)
│   ├── AvellanedaStoikov.h Reservation price and optimal spread
│   ├── Portfolio.*         Position, average-cost PnL, markouts, drawdown
│   ├── StatsCollector.*    Market-level statistics (spread, depth, volume)
│   ├── mm_run.cpp          Command-line runner
│   └── tests/              GoogleTest suites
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

When running several seeds, `mm_run` aggregates the results and prints the mean and standard error of each metric, so you can tell a real effect from noise.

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
| `--sigma S` | Volatility in ticks/√s (AS) | 1 |
| `--k K` | Fill intensity decay (AS) | 1.5 |
| `--jump N` | Size of a reference price jump, in ticks | 1 |
| `--informed P` | Probability that a jump is anticipated | 0 |
| `--reprice P` | Probability that a resting noise order is requoted after a jump | 0 |
| `--reaction S` | Mean reaction delay of the requoting, in seconds | 0.1 |
| `--lifetime S` | Mean lifetime of a noise limit order, in seconds | 5 |
| `--quote-interval MS` | How often the market maker reviews its quotes | 100 |
| `--csv FILE` | Write PnL samples (single seed only) | |

On Windows with Visual Studio, executables end up in a configuration subfolder (`build/sim/Release/mm_run.exe`).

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

## Improvements

The main limitation of the current setup is the order flow. Arrivals and cancellations are independent Poisson processes with fixed rates: they don't react to what the book looks like. In real markets, the rate at which orders arrive or get cancelled at a given level depends heavily on the size of the queues, and this is exactly what matters for a market maker, whose fills depend on its position in the queue.

**I'm currently working on implementing the queue-reactive model** (Huang, Lehalle & Rosenbaum, *Simulating and analyzing order book data: the queue-reactive model*, 2015, in [`research_papers/`](research_papers/)). In this model, the intensities of limit orders, cancellations and market orders at each level are functions of the current queue sizes, which gives a much more realistic order flow: queues that deplete and refill the way they do on real books, and a fill probability for the market maker's quotes that actually depends on the state of the book.

Roadmap for the queue-reactive flow: Model I (fixed reference price) and **Model III** (moving reference price, parameters θ and θ_reinit, built on Model I as in the paper; `mm_run --market qr` uses the paper's calibration θ = 0.7, θ_reinit = 0.85) are done, with Fig. 3 and Fig. 10 of the paper reproduced in [`figures/`](figures/). Next, back to the **market maker**, on a market whose price now moves with the flow:

1. ~~**Calibrate Avellaneda-Stoikov on this market**~~ *(done: `sim/qr_calib`, figure in [`figures/`](figures/))*: at the paper's calibration `σ` ≈ 0.16–0.19 tick/√s depending on the horizon (instead of the hand-picked 1), and `k` ≈ 2.8 /tick, but the fill intensity is far from the exponential that Avellaneda-Stoikov assumes. Beyond the best queues a quote is only filled when the price runs over it.
2. **A benchmark protocol** in `mm_run`: runs of several simulated hours (600 s is only ~20 price moves), 30+ seeds, PnL per unit traded, PnL dispersion across seeds, markouts and inventory, with sweeps over the strategy parameters (naive offset, AS `γ`).
3. **Measure the effect of a modelling choice**: the flow does not see the market maker's orders, so the reference price can move while the market maker still quotes at the old price and gets filled just before the move. Find out how much of its losses come from this, and how the quote refresh interval changes it. The calibration already shows two things here. First, about a quarter of the fills at the best limit happen when the price crosses the quote. Second, a real order changes the flow: when a market order fills it instead of a noise order, that noise order keeps part of its volume, still counts as one unit, and its queue no longer empties. Five 1-lot orders per side were enough to bring the price moves from 134 to 93 an hour.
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
