# Mudae Sphere Games — Strategy Evaluation Framework

A testing and evaluation framework for the four Mudae `/sphere` mini-games:
**harvest (oh)**, **chest (oc)**, **quest (oq)**, and **trace (ot)**.

Submit a strategy, run the evaluator, and see how it compares against others on the leaderboard.

---

## Table of Contents

- [Submitting a Strategy](#submitting-a-strategy)
- [Strategy Interface](#strategy-interface)
- [Leaderboards](#leaderboards)
- [Building](#building)
- [Board Data](#board-data)
- [External Data Files](#external-data-files)
- [Game Rules](#game-rules)

---

## Submitting a Strategy

1. Create a file in `strategies/<game>/` (e.g. `strategies/oc/my_strategy.py`).
2. Subclass the appropriate ABC from `interface/strategy.py` (Python), inherit from the base class in `interface/strategy.h` (C++), or extend the class in `interface/strategy.js` (JS).
3. Implement `next_click`. Optionally implement `init_evaluation_run` and `init_game_payload`.
4. Iterate freely — run the evaluator as many times as you like. After each run, the script prints EV and stats then asks:
   ```bash
   python scripts/evaluate.py --game oc --strategy strategies/oc/my_strategy.py
   ```
   ```
   Commit this result? [y/N]
   ```
5. Answer `y` to record the result. This makes **two commits** automatically:
   - **Commit 1** — `strategy: oc my_strategy.py` — commits the strategy file so it has a stable hash. Skipped if the file is already committed and unmodified.
   - **Commit 2** — `scores: oc my_strategy.py ev=78.43` — writes a scores artifact to `scores/oc/<timestamp>_<commit>_<basename>.json` and commits it. If the result enters the top 5, `leaderboards/oc.json` and `README.md` are also updated and included in the same commit.

   The scores artifact records the timestamp, strategy commit hash, filename, all harness stats, and run parameters. It is always written when you commit regardless of leaderboard placement.

   Use `--yes` to skip the interactive prompt (e.g. in CI).

The evaluator builds the harness binary automatically if it is not already built or is out of date. For C++ strategies, it also compiles your `.cpp` to a `.so` automatically.

---

## Strategy Interface

All strategies implement three methods:

```
init_evaluation_run()                       → run_state       [optional]
init_game_payload(meta, run_state)          → game_state      [optional]
next_click(board, meta, state)              → (row, col, next_state)
```

- **`board`:** fixed array of exactly **25 cells**, one per grid position. Each cell is `{row, col, color, clicked}`:
  - `color` — Mudae emoji name (e.g. `"spR"`, `"spT"`). `"spU"` means the cell is covered/unknown.
  - `clicked` — `false` = cell is still interactable; `true` = cell has been clicked (disabled, do not re-click).
  - Common combinations: `{color:"spU", clicked:false}` = normal covered cell; `{color:"spR", clicked:false}` = passively revealed (e.g. oq 4th-purple auto-reveal); `{color:"spP", clicked:true}` = purple already clicked.
- **`meta`:** game-specific metadata dict (see per-game docs below).
- **`state`:** whatever you returned from the previous `next_click` call (or `init_game_payload`). Use `None`/`null`/`{}` if stateless.
- **Return:** `(row, col, next_state)` — the cell to click and your updated state. Do **not** return a cell where `board[row*5+col].clicked` is `true`.

The harness calls `init_evaluation_run()` once before all games begin (use it for expensive board-independent precomputation), then `init_game_payload()` once per game (use it to reset per-game state), then `next_click()` on every click decision. Both init methods are optional — default implementations are provided.

### Per-game metadata keys

| Game | `meta` keys |
|------|-------------|
| oh | `clicks_left` (int), `max_clicks` (int, always 5), `game_seed` (int) |
| oc | `clicks_left` (int), `max_clicks` (int, always 5) |
| oq | `clicks_left` (int), `max_clicks` (int, always 7), `purples_found` (int) |
| ot | `n_colors` (int), `ships_hit` (int), `blues_used` (int), `max_clicks` (int, always 4) |

### Python example

```python
# strategies/oc/my_strategy.py
import random
from interface.strategy import OCStrategy

class MyOCStrategy(OCStrategy):
    def next_click(self, board, meta, state):
        clicked = {(c["row"], c["col"]) for c in board if c["clicked"]}
        unclicked = [(r, c) for r in range(5) for c in range(5)
                     if (r, c) not in clicked]
        row, col = random.choice(unclicked)
        return row, col, state
```

### C++ example

```cpp
// strategies/oc/my_strategy.cpp
#include "../../interface/strategy.h"
using namespace sphere;

class MyOCStrategy : public OCStrategy {
public:
    void next_click(const std::vector<Cell>& board,
                    const std::string& meta_json,
                    const std::string& state_json,
                    ClickResult& out) override {
        for (const Cell& c : board) {
            if (!c.clicked) { out.row = c.row; out.col = c.col; return; }
        }
    }
};

extern "C" sphere::StrategyBase* create_strategy() { return new MyOCStrategy(); }
extern "C" void destroy_strategy(sphere::StrategyBase* s) { delete s; }
extern "C" const char* strategy_init_evaluation_run(void*)                                { return "{}"; }
extern "C" const char* strategy_init_game_payload(void*, const char*, const char* s)      { return s; }
extern "C" const char* strategy_next_click(void* inst,
    const char* board_json, const char* meta_json, const char* state_json)
{
    // Parse board_json, call next_click, return JSON result
    // See strategies/oc/global_state.cpp for a complete example
    static char buf[64];
    ClickResult out;
    // ... (parsing omitted for brevity)
    snprintf(buf, sizeof(buf), "{\"row\":%d,\"col\":%d,\"state\":{}}", out.row, out.col);
    return buf;
}
```

### JavaScript example

```js
// strategies/oc/my_strategy.js
const { OCStrategy, register } = require("../../interface/strategy.js");

class MyOCStrategy extends OCStrategy {
  nextClick(board, meta, gameState) {
    const clicked = new Set(board.filter(c => c.clicked).map(c => c.row * 5 + c.col));
    for (let r = 0; r < 5; r++)
      for (let c = 0; c < 5; c++)
        if (!clicked.has(r * 5 + c)) return { row: r, col: c, gameState };
    return { row: 0, col: 0, gameState };
  }
}

register(new MyOCStrategy());
```

> See the `strategies/` directory for complete working examples in all three languages.

---

## Leaderboards

The top 5 strategies per game, ranked by expected value (EV). Updated automatically when you commit a run via the post-run prompt.

<!-- LEADERBOARD_START -->
### /sphere harvest (oh)

| Rank | Strategy | EV | Stdev | EV (no chest) | Stdev (no chest) | OC Rate | Avg Clicks | Commit | Date |
|------|----------|----|-------|---------------|------------------|---------|------------|--------|------|
| 1 | `colblitz_bellman.cpp` | 235.72 | 152.83 | 155.41 | 89.92 | 23.30% | 5.83 | `8f4e3b5` | 2026-09-30 |
| 2 | `load_data.py` | 196.29 | 103.15 | 175.68 | 74.29 | 5.98% | — | `da54712` | 2026-04-25 |

<details>
<summary>Per-tower-level breakdown (levels 1–10 = cells initially revealed)</summary>

**EV per tower level**

| Strategy | L1 | L2 | L3 | L4 | L5 | L6 | L7 | L8 | L9 | L10 |
|----------|------|------|------|------|------|------|------|------|------|------|
| `colblitz_bellman.cpp` | 177.67 | 183.06 | 188.62 | 194.24 | 200.30 | 206.04 | 212.37 | 218.09 | 225.58 | 235.72 |
| `load_data.py` | — | — | — | — | — | — | — | — | — | — |

**OC Rate per tower level**

| Strategy | L1 | L2 | L3 | L4 | L5 | L6 | L7 | L8 | L9 | L10 |
|----------|------|------|------|------|------|------|------|------|------|------|
| `colblitz_bellman.cpp` | 10.94% | 11.46% | 12.03% | 12.66% | 13.39% | 14.33% | 15.62% | 17.57% | 19.90% | 23.30% |
| `load_data.py` | — | — | — | — | — | — | — | — | — | — |

**Avg Clicks per tower level**

| Strategy | L1 | L2 | L3 | L4 | L5 | L6 | L7 | L8 | L9 | L10 |
|----------|------|------|------|------|------|------|------|------|------|------|
| `colblitz_bellman.cpp` | 5.51 | 5.54 | 5.58 | 5.62 | 5.65 | 5.69 | 5.72 | 5.76 | 5.80 | 5.83 |
| `load_data.py` | — | — | — | — | — | — | — | — | — | — |

</details>

<details>
<summary>Performance</summary>

| Strategy | Games/CPU-s | Setup CPU-s | Harness wall-s | Threads | CPU |
|----------|-------------|-------------|----------------|---------|-----|
| `colblitz_bellman.cpp` | 21041 | 0.03 | 198.1 | 24 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `load_data.py` | 628 | 0.00 | 19.9 | 8 | 12th Gen Intel(R) Core(TM) i3-12100 |

</details>

### /sphere chest (oc)

| Rank | Strategy | EV | Stdev | Red Rate | Commit | Date |
|------|----------|----|-------|-------|--------|------|
| 1 | `colblitz_bellman.cpp` | 344.73 | 57.97 | 99.98% | `8f4e3b5` | 2026-04-25 |
| 2 | `kelinimo_adaptive_ev.js` | 332.34 | 61.17 | 99.95% | `98cc571` | 2026-04-25 |
| 3 | `svessinn_solver.js` | 317.39 | 72.49 | 98.82% | `fb02619` | 2026-04-25 |

<details>
<summary>Performance</summary>

| Strategy | Games/CPU-s | Setup CPU-s | Harness wall-s | Threads | CPU |
|----------|-------------|-------------|----------------|---------|-----|
| `colblitz_bellman.cpp` | 225 | 5.95 | 9.7 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `kelinimo_adaptive_ev.js` | 1463 | 0.04 | 0.6 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `svessinn_solver.js` | 1376 | — | 0.6 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |

</details>

### /sphere quest (oq)

| Rank | Strategy | EV | Stdev | Red Rate | Avg Clicks | Commit | Date |
|------|----------|----|-------|-------|------------|--------|------|
| 1 | `colblitz_v4.cpp` | 356.31 | 45.92 | 98.10% | 9.98 | `0ae66ae` | 2026-09-24 |
| 2 | `zavex_ev.js` | 355.95 | 45.75 | 98.12% | 9.98 | `bb90da3` | 2026-09-24 |
| 3 | `zavex_wr.js` | 352.44 | 44.32 | 98.96% | 9.99 | `bb90da3` | 2026-09-24 |
| 4 | `zavex_book_heuristic.js` | 350.86 | 44.04 | 98.96% | — | `da54712` | 2026-04-25 |
| 5 | `zavex_book_heuristic.js` | 350.86 | 44.04 | 98.96% | 9.98 | `bb90da3` | 2026-09-24 |
| 6 | `kelinimo_adaptive_ev.js` | 348.03 | 50.85 | 96.20% | 9.95 | `7ac88d8` | 2026-09-24 |
| 7 | `gap22_backtrack_solver.js` | 346.59 | 58.72 | 92.66% | 9.92 | `daf7d9b` | 2026-09-24 |
| 8 | `colblitz_mixed_gini.cpp` | 342.56 | 52.18 | 95.35% | 9.95 | `37b0f7f` | 2026-09-24 |
| 9 | `svessinn_solver.js` | 301.53 | 79.95 | 71.89% | 9.92 | `da54712` | 2026-09-24 |

<details>
<summary>Performance</summary>

| Strategy | Games/CPU-s | Setup CPU-s | Harness wall-s | Threads | CPU |
|----------|-------------|-------------|----------------|---------|-----|
| `colblitz_v4.cpp` | 950 | 19.25 | 19.8 | 24 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `zavex_ev.js` | 637 | 2.17 | 3.0 | 24 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `zavex_wr.js` | 628 | 2.18 | 3.0 | 24 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `zavex_book_heuristic.js` | 919 | 1.91 | 2.6 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `zavex_book_heuristic.js` | 632 | 2.32 | 3.2 | 24 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `kelinimo_adaptive_ev.js` | 38 | 0.06 | 14.0 | 24 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `gap22_backtrack_solver.js` | 222 | 0.05 | 2.4 | 24 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `colblitz_mixed_gini.cpp` | 575 | 0.00 | 0.9 | 24 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `svessinn_solver.js` | 20 | 0.07 | 25.8 | 24 | 13th Gen Intel(R) Core(TM) i7-13700K |

</details>

### /sphere trace (ot)

> **Note:** `kelinimo_expectimax_fast.cpp`, `svessinn_solver_fast.cpp`, and `zavex_heuristic_fast.cpp` are C++ ports of their original JS strategies with minor performance tweaks. They are not algorithmically identical to the JS originals — scores may differ slightly due to floating-point arithmetic differences and tiebreak ordering.

> **Theoretical ceiling:** A perfect game collects every cell on the board. Per-color perfect-game SP and the empirically-weighted ceiling (using mode frequencies from `data/trace_board_stats.json`, 1177 observed games; 9-color has 0 observed occurrences and receives a token weight of 1):
>
> | Mode | Perfect-game SP | Count | Rate | E[SP] per var-rare cell |
> |------|:--------------:|:-----:|:----:|:-----------------------:|
> | 6-color | ~811 SP | 870 | 73.85% | ~85 SP (spL/spD only) |
> | 7-color | ~1159 SP | 276 | 23.43% | ~135 SP |
> | 8-color | ~1706 SP | 31 | 2.63% | ~184 SP |
> | 9-color | ~2240 SP | 0 (token: 1) | ~0% | ~208 SP (all four always) |
>
> **Overall empirical ceiling: ~917 SP.** The expected SP per var-rare cell differs by mode because higher modes draw more rare slots, making spR and spW increasingly likely. 6-color can only draw spL or spD; 9-color always has all four (spL + spD + spR + spW = 830 SP across 8 cells = 207.5 SP/cell).

**Aggregate (empirically weighted EV — weights from observed mode frequencies in real play)**

| Rank | Strategy | Agg EV | Commit | Date |
|------|----------|--------|--------|------|
| 1 | `colblitz_v11_20260923.cpp` | 835.83 | `f11d3e7` | 2026-09-24 |
| 2 | `colblitz_v11_20260624.cpp` | 834.65 | `1fdce3a` | 2026-06-25 |
| 3 | `colblitz_v11_symfix_p2weights.cpp` | 831.94 | `dc817aa` | 2026-05-28 |
| 4 | `colblitz_v10_bdp_cb_ct.cpp` | 825.63 | `88eca60` | 2026-05-13 |
| 5 | `colblitz_v8_heuristics_stateless.cpp` | 816.59 | `80f3ee9` | 2026-05-13 |
| 6 | `colblitz_v10_bdp_cb_ct_higgs.cpp` | 801.76 | `2902d22` | 2026-05-30 |
| 7 | `zavex_heuristic_fast.cpp` | 787.10 | `c09e6cd` | 2026-05-12 |
| 8 | `zavex_heuristic_fast_20260506.cpp` | 784.97 | `12b7a92` | 2026-05-12 |
| 9 | `zavex_heuristic_fast_20260501.cpp` | 784.80 | `afb81c6` | 2026-05-12 |
| 10 | `zavex_heuristic_fast_higgs.cpp` | 770.10 | `2902d22` | 2026-05-30 |
| 11 | `kelinimo_expectimax_fast.cpp` | 745.99 | `12b7a92` | 2026-05-13 |
| 12 | `tksglass_safe_20260624.cpp` | 714.11 | `d3c5aa6` | 2026-06-24 |
| 13 | `tksglass_aggressive_20260624.cpp` | 688.03 | `d3c5aa6` | 2026-06-24 |
| 14 | `tksglass_5.cpp` | 669.64 | `25f4aef` | 2026-05-12 |
| 15 | `svessinn_solver_fast_v2.cpp` | 636.11 | `7f36310` | 2026-05-12 |

<details>
<summary>Per-color variant breakdown</summary>

**6-color variant**

| Rank | Strategy | EV | Stdev EV | Perfect% | All Ships% | 50/50 Loss% | Avg Clicks | Stdev Clicks | Avg Ship Clicks | Stdev Ship Clicks | Commit | Date |
|------|----------|----|----------|----------|------------|-------------|------------|--------------|-----------------|-------------------|--------|------|
| 1 | `colblitz_v11_20260923.cpp` | 739.94 | 90.82 | 26.97% | 65.11% | 28.29% | 21.57 | 31.35 | 13.18 | 1.52 | `f11d3e7` | 2026-09-24 |
| 2 | `colblitz_v11_20260624.cpp` | 739.49 | 91.24 | 26.97% | 65.00% | 28.39% | 21.56 | 31.34 | 13.17 | 1.53 | `1fdce3a` | 2026-06-25 |
| 3 | `colblitz_v11_symfix_p2weights.cpp` | 738.37 | 91.99 | 26.68% | 64.33% | 28.99% | 21.54 | 31.32 | 13.16 | 1.52 | `dc817aa` | 2026-05-28 |
| 4 | `colblitz_v10_bdp_cb_ct.cpp` | 733.54 | 92.08 | 26.19% | 60.71% | 31.55% | 21.44 | 31.18 | 13.13 | 1.45 | `88eca60` | 2026-05-13 |
| 5 | `colblitz_v8_heuristics_stateless.cpp` | 726.04 | 100.47 | 26.63% | 58.95% | 33.42% | 21.41 | 31.15 | 13.03 | 1.57 | `80f3ee9` | 2026-05-13 |
| 6 | `colblitz_v10_bdp_cb_ct_higgs.cpp` | 718.14 | 109.02 | 25.39% | 56.82% | 35.38% | 21.23 | 30.97 | 12.82 | 1.88 | `2902d22` | 2026-05-30 |
| 7 | `zavex_heuristic_fast.cpp` | 708.32 | 121.33 | 21.81% | 53.48% | 36.93% | 21.26 | 31.01 | 12.62 | 2.12 | `c09e6cd` | 2026-05-12 |
| 8 | `zavex_heuristic_fast_20260501.cpp` | 703.63 | 119.68 | 20.28% | 51.44% | 40.00% | 21.06 | 30.72 | 12.68 | 1.88 | `afb81c6` | 2026-05-12 |
| 9 | `zavex_heuristic_fast_20260506.cpp` | 703.63 | 119.68 | 20.28% | 51.44% | 40.00% | 21.06 | 30.72 | 12.68 | 1.88 | `12b7a92` | 2026-05-12 |
| 10 | `zavex_heuristic_fast_higgs.cpp` | 697.36 | 128.44 | 19.89% | 50.79% | 38.56% | 20.88 | 30.57 | 12.40 | 2.31 | `2902d22` | 2026-05-30 |
| 11 | `kelinimo_expectimax_fast.cpp` | 655.72 | 116.33 | 6.86% | 33.96% | 50.63% | 17.34 | 25.62 | 11.79 | 2.25 | `12b7a92` | 2026-05-13 |
| 12 | `tksglass_safe_20260624.cpp` | 632.04 | 127.12 | 7.53% | 32.25% | 57.96% | 18.02 | 26.47 | 12.17 | 1.79 | `d3c5aa6` | 2026-06-24 |
| 13 | `tksglass_5.cpp` | 601.50 | 141.02 | 8.17% | 23.39% | 62.37% | 17.76 | 26.31 | 11.47 | 2.13 | `25f4aef` | 2026-05-12 |
| 14 | `tksglass_aggressive_20260624.cpp` | 600.97 | 126.13 | 2.69% | 29.04% | 58.61% | 16.59 | 24.16 | 12.06 | 1.68 | `d3c5aa6` | 2026-06-24 |
| 15 | `svessinn_solver_fast_v2.cpp` | 563.42 | 176.69 | 3.45% | 24.74% | 65.71% | 17.40 | 25.95 | 10.66 | 3.00 | `7f36310` | 2026-05-12 |

**7-color variant**

| Rank | Strategy | EV | Stdev EV | Perfect% | All Ships% | 50/50 Loss% | Avg Clicks | Stdev Clicks | Avg Ship Clicks | Stdev Ship Clicks | Commit | Date |
|------|----------|----|----------|----------|------------|-------------|------------|--------------|-----------------|-------------------|--------|------|
| 1 | `colblitz_v11_20260923.cpp` | 1046.59 | 308.73 | 10.30% | 50.66% | 39.28% | 20.25 | 29.38 | 14.70 | 1.83 | `f11d3e7` | 2026-09-24 |
| 2 | `colblitz_v11_20260624.cpp` | 1043.52 | 309.12 | 10.26% | 49.60% | 40.13% | 20.20 | 29.32 | 14.66 | 1.85 | `1fdce3a` | 2026-06-25 |
| 3 | `colblitz_v11_symfix_p2weights.cpp` | 1038.99 | 307.41 | 10.35% | 49.54% | 39.58% | 20.24 | 29.36 | 14.68 | 1.82 | `dc817aa` | 2026-05-28 |
| 4 | `colblitz_v10_bdp_cb_ct.cpp` | 1028.77 | 305.73 | 10.34% | 45.53% | 42.25% | 20.22 | 29.33 | 14.62 | 1.77 | `88eca60` | 2026-05-13 |
| 5 | `colblitz_v8_heuristics_stateless.cpp` | 1013.91 | 308.08 | 10.38% | 42.85% | 44.42% | 20.14 | 29.23 | 14.48 | 1.85 | `80f3ee9` | 2026-05-13 |
| 6 | `colblitz_v10_bdp_cb_ct_higgs.cpp` | 983.10 | 317.92 | 11.83% | 39.94% | 48.81% | 20.12 | 29.37 | 14.14 | 2.36 | `2902d22` | 2026-05-30 |
| 7 | `zavex_heuristic_fast_20260506.cpp` | 958.82 | 314.89 | 3.46% | 34.35% | 48.41% | 18.94 | 27.57 | 13.93 | 2.16 | `12b7a92` | 2026-05-12 |
| 8 | `zavex_heuristic_fast_20260501.cpp` | 958.08 | 315.06 | 3.44% | 34.26% | 48.37% | 18.93 | 27.55 | 13.93 | 2.17 | `afb81c6` | 2026-05-12 |
| 9 | `zavex_heuristic_fast.cpp` | 955.34 | 316.03 | 3.33% | 33.60% | 47.73% | 18.85 | 27.46 | 13.84 | 2.22 | `c09e6cd` | 2026-05-12 |
| 10 | `kelinimo_expectimax_fast.cpp` | 943.24 | 322.01 | 2.90% | 27.26% | 53.25% | 17.79 | 26.13 | 13.13 | 2.72 | `12b7a92` | 2026-05-13 |
| 11 | `zavex_heuristic_fast_higgs.cpp` | 929.36 | 317.96 | 5.00% | 29.49% | 55.65% | 19.12 | 28.00 | 13.54 | 2.59 | `2902d22` | 2026-05-30 |
| 12 | `tksglass_safe_20260624.cpp` | 887.81 | 319.78 | 3.30% | 27.60% | 59.09% | 18.38 | 26.88 | 13.48 | 2.52 | `d3c5aa6` | 2026-06-24 |
| 13 | `tksglass_aggressive_20260624.cpp` | 874.45 | 318.42 | 0.82% | 28.15% | 57.30% | 17.73 | 25.76 | 13.56 | 2.25 | `d3c5aa6` | 2026-06-24 |
| 14 | `tksglass_5.cpp` | 810.71 | 309.14 | 3.53% | 14.55% | 66.78% | 17.43 | 25.59 | 12.65 | 2.33 | `25f4aef` | 2026-05-12 |
| 15 | `svessinn_solver_fast_v2.cpp` | 792.40 | 346.68 | 2.96% | 20.77% | 62.46% | 17.47 | 25.98 | 12.01 | 3.44 | `7f36310` | 2026-05-12 |

**8-color variant**

| Rank | Strategy | EV | Stdev EV | Perfect% | All Ships% | 50/50 Loss% | Avg Clicks | Stdev Clicks | Avg Ship Clicks | Stdev Ship Clicks | Commit | Date |
|------|----------|----|----------|----------|------------|-------------|------------|--------------|-----------------|-------------------|--------|------|
| 1 | `colblitz_v11_20260923.cpp` | 1606.05 | 407.48 | 5.56% | 60.84% | 30.17% | 21.46 | 30.86 | 17.06 | 1.60 | `f11d3e7` | 2026-09-24 |
| 2 | `colblitz_v11_20260624.cpp` | 1601.30 | 408.61 | 5.51% | 59.14% | 31.79% | 21.41 | 30.79 | 17.01 | 1.63 | `1fdce3a` | 2026-06-25 |
| 3 | `colblitz_v11_symfix_p2weights.cpp` | 1570.98 | 417.72 | 6.35% | 57.32% | 33.37% | 21.44 | 30.85 | 16.96 | 1.68 | `dc817aa` | 2026-05-28 |
| 4 | `colblitz_v10_bdp_cb_ct.cpp` | 1557.57 | 416.41 | 5.88% | 53.73% | 36.58% | 21.33 | 30.70 | 16.89 | 1.67 | `88eca60` | 2026-05-13 |
| 5 | `colblitz_v8_heuristics_stateless.cpp` | 1557.05 | 415.43 | 5.71% | 52.91% | 37.32% | 21.34 | 30.70 | 16.88 | 1.65 | `80f3ee9` | 2026-05-13 |
| 6 | `colblitz_v10_bdp_cb_ct_higgs.cpp` | 1490.67 | 441.36 | 8.24% | 45.58% | 42.70% | 21.13 | 30.54 | 16.46 | 2.17 | `2902d22` | 2026-05-30 |
| 7 | `kelinimo_expectimax_fast.cpp` | 1477.84 | 449.47 | 2.29% | 36.14% | 42.39% | 19.93 | 28.97 | 15.70 | 2.72 | `12b7a92` | 2026-05-13 |
| 8 | `zavex_heuristic_fast_20260501.cpp` | 1475.46 | 454.10 | 0.06% | 40.69% | 39.14% | 20.08 | 29.05 | 16.02 | 2.41 | `afb81c6` | 2026-05-12 |
| 9 | `zavex_heuristic_fast_20260506.cpp` | 1475.46 | 454.10 | 0.06% | 40.69% | 39.14% | 20.08 | 29.05 | 16.02 | 2.41 | `12b7a92` | 2026-05-12 |
| 10 | `zavex_heuristic_fast.cpp` | 1474.75 | 454.78 | 0.05% | 40.69% | 39.07% | 20.06 | 29.03 | 16.00 | 2.43 | `c09e6cd` | 2026-05-12 |
| 11 | `tksglass_safe_20260624.cpp` | 1424.41 | 472.82 | 0.42% | 42.77% | 41.90% | 20.14 | 29.14 | 16.09 | 2.44 | `d3c5aa6` | 2026-06-24 |
| 12 | `tksglass_aggressive_20260624.cpp` | 1424.41 | 472.82 | 0.42% | 42.77% | 41.90% | 20.14 | 29.14 | 16.09 | 2.44 | `d3c5aa6` | 2026-06-24 |
| 13 | `zavex_heuristic_fast_higgs.cpp` | 1370.42 | 473.39 | 0.33% | 31.93% | 46.74% | 19.64 | 28.57 | 15.45 | 2.82 | `2902d22` | 2026-05-30 |
| 14 | `tksglass_5.cpp` | 1285.46 | 461.53 | 4.33% | 19.75% | 54.98% | 19.42 | 28.28 | 15.02 | 2.58 | `25f4aef` | 2026-05-12 |
| 15 | `svessinn_anti_teal_20260427.cpp` | 1276.66 | 521.39 | 1.33% | 31.68% | 45.69% | 18.87 | 27.80 | 14.61 | 3.72 | `eb519d2` | 2026-05-12 |

**9-color variant**

| Rank | Strategy | EV | Stdev EV | Perfect% | All Ships% | 50/50 Loss% | Avg Clicks | Stdev Clicks | Avg Ship Clicks | Stdev Ship Clicks | Commit | Date |
|------|----------|----|----------|----------|------------|-------------|------------|--------------|-----------------|-------------------|--------|------|
| 1 | `colblitz_v11_20260923.cpp` | 2212.03 | 69.39 | 3.15% | 85.02% | 11.10% | 23.79 | 34.03 | 19.75 | 0.73 | `f11d3e7` | 2026-09-24 |
| 2 | `colblitz_v11_20260624.cpp` | 2209.57 | 73.31 | 3.11% | 83.27% | 12.68% | 23.77 | 33.99 | 19.73 | 0.75 | `1fdce3a` | 2026-06-25 |
| 3 | `colblitz_v11_symfix_p2weights.cpp` | 2191.13 | 130.85 | 2.60% | 81.42% | 15.02% | 23.73 | 33.94 | 19.69 | 0.83 | `dc817aa` | 2026-05-28 |
| 4 | `colblitz_v10_bdp_cb_ct.cpp` | 2187.01 | 130.49 | 3.35% | 79.23% | 17.31% | 23.72 | 33.93 | 19.68 | 0.76 | `88eca60` | 2026-05-13 |
| 5 | `colblitz_v8_heuristics_stateless.cpp` | 2186.87 | 129.48 | 4.19% | 78.97% | 17.65% | 23.73 | 33.94 | 19.68 | 0.78 | `80f3ee9` | 2026-05-13 |
| 6 | `zavex_heuristic_fast_20260501.cpp` | 2167.46 | 172.56 | 0.40% | 72.12% | 17.95% | 23.38 | 33.51 | 19.38 | 1.39 | `afb81c6` | 2026-05-12 |
| 7 | `zavex_heuristic_fast_20260506.cpp` | 2167.46 | 172.56 | 0.40% | 72.12% | 17.95% | 23.38 | 33.51 | 19.38 | 1.39 | `12b7a92` | 2026-05-12 |
| 8 | `kelinimo_expectimax_fast.cpp` | 2154.78 | 196.23 | 2.62% | 65.84% | 21.62% | 23.27 | 33.37 | 19.23 | 1.56 | `12b7a92` | 2026-05-13 |
| 9 | `tksglass_safe_20260624.cpp` | 2153.03 | 203.95 | 0.52% | 73.11% | 19.07% | 23.48 | 33.62 | 19.48 | 1.21 | `d3c5aa6` | 2026-06-24 |
| 10 | `tksglass_aggressive_20260624.cpp` | 2153.03 | 203.95 | 0.52% | 73.11% | 19.07% | 23.48 | 33.62 | 19.48 | 1.21 | `d3c5aa6` | 2026-06-24 |
| 11 | `colblitz_v10_bdp_cb_ct_higgs.cpp` | 2152.02 | 193.08 | 7.44% | 72.16% | 23.92% | 23.59 | 33.78 | 19.49 | 1.12 | `2902d22` | 2026-05-30 |
| 12 | `svessinn_anti_teal_20260427.cpp` | 2051.48 | 375.91 | 2.72% | 64.28% | 23.56% | 22.78 | 32.91 | 18.74 | 2.71 | `eb519d2` | 2026-05-12 |
| 13 | `svessinn_solver_fast_v2.cpp` | 1990.24 | 427.53 | 7.92% | 57.84% | 26.77% | 22.48 | 32.58 | 18.36 | 3.03 | `7f36310` | 2026-05-12 |
| 14 | `svessinn_blue_focus_20260427.cpp` | 1990.24 | 427.53 | 7.92% | 57.84% | 26.77% | 22.48 | 32.58 | 18.36 | 3.03 | `eb519d2` | 2026-05-12 |
| 15 | `svessinn_solver_fast.cpp` | 1950.95 | 457.04 | 7.10% | 52.73% | 30.07% | 22.19 | 32.25 | 18.08 | 3.27 | `c09e6cd` | 2026-05-12 |

</details>

<details>
<summary>Performance</summary>

| Strategy | Games/CPU-s | Setup CPU-s | Harness wall-s | Threads | CPU |
|----------|-------------|-------------|----------------|---------|-----|
| `colblitz_v11_20260923.cpp` | 262 | 95.74 | 5126.2 | 24 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `colblitz_v11_20260624.cpp` | 1135 | 95.68 | 1489.1 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `colblitz_v11_symfix_p2weights.cpp` | 1101 | 101.06 | 1537.2 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `colblitz_v10_bdp_cb_ct.cpp` | 1486 | 112.85 | 1176.8 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `colblitz_v8_heuristics_stateless.cpp` | 1417 | 2.26 | 1117.9 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `colblitz_v10_bdp_cb_ct_higgs.cpp` | 1628 | 112.52 | 1083.8 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `zavex_heuristic_fast.cpp` | 2445 | 0.00 | 646.8 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `zavex_heuristic_fast_20260506.cpp` | 1283 | 0.00 | 1232.7 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `zavex_heuristic_fast_20260501.cpp` | 1286 | 0.00 | 1229.3 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `zavex_heuristic_fast_higgs.cpp` | 2741 | 0.00 | 577.0 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `kelinimo_expectimax_fast.cpp` | 141 | 131.01 | 11368.7 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `tksglass_safe_20260624.cpp` | 485 | 0.00 | 3259.3 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `tksglass_aggressive_20260624.cpp` | 481 | 0.00 | 3289.2 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `tksglass_5.cpp` | 1613 | 0.00 | 980.2 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |
| `svessinn_solver_fast_v2.cpp` | 2180 | 0.00 | 725.5 | 20 | 13th Gen Intel(R) Core(TM) i7-13700K |

</details>

<!-- LEADERBOARD_END -->

---

## Building

### Prerequisites

| Dependency | Version | Purpose |
|------------|---------|---------|
| `g++` | GCC 11+ | Compiling harness and C++ strategies |
| `liblzma-dev` | any | Board file decompression |
| Python | 3.11+ | Python strategy bridge (pybind11 via Python C API) |
| Python headers | matching Python version | `python3-dev` / `python3.11-dev` |
| Node.js | 16+ | JavaScript strategy bridge |
| OpenMP | optional | Parallel ot evaluation (`-fopenmp`) |

Install on Debian/Ubuntu:
```bash
sudo apt install g++ liblzma-dev python3.11-dev nodejs
```

### Makefile targets

```bash
make build-harness     # Build all four evaluate_* binaries
make build-oh          # Build only evaluate_oh
make build-oc          # Build only evaluate_oc
make build-oq          # Build only evaluate_oq
make build-ot          # Build only evaluate_ot
make generate-boards   # Rebuild board files from scratch
make clean             # Remove compiled binaries and strategy .so files
```

### compare_strategies.py

Compares two strategy implementations move-by-move to verify they produce identical decisions (useful when porting a strategy from JS to C++):

```bash
python scripts/compare_strategies.py \
    --game ot \
    --strategy-a strategies/ot/kelinimo_expectimax.js \
    --strategy-b strategies/ot/kelinimo_expectimax.cpp \
    --n-colors 6 --seed 42 --n 200
```

Runs both strategies in trace mode with the same seed and diffs move sequences game-by-game. Exits 0 if all games match, 1 if any mismatch. Use `--verbose` to print every game's moves, `--show-board` to print the board on mismatches.

### evaluate.py flags

```
--game            oh | oc | oq | ot                      (required)
--strategy        path to strategy file                  (required)
--games N         (oh) number of Monte Carlo games        default: 1000000
--seed S          RNG seed (evaluation and trace mode)   default: 42
--n-colors X      (ot) 6|7|8|9|all                       default: all
--threads N       parallel threads                        default: all cores
--boards-dir      override boards directory
--yes             auto-accept the post-run commit prompt (non-interactive)
--trace           print per-game boards and move sequences
--n N             (trace) number of games to sample       default: 20
```

---

## Board Data

Board files are committed to `boards/` as lzma-compressed binary. See `scripts/generate_boards.cpp` for the generation logic.

| File | Boards | Format |
|------|--------|--------|
| `oc_boards.bin.lzma` | 16,800 | 25 ASCII bytes per board (`R O Y G T B`) |
| `oq_boards.bin.lzma` | 12,650 | 4-byte little-endian `uint32` bitmask (bit `i` = cell `i` is purple) |
| `ot_boards_2.bin.lzma` | ~1.2M | `(3+2)×4` bytes: `[teal, green, yellow, spo, var0]` int32 masks |
| `ot_boards_3.bin.lzma` | ~5.7M | `(3+3)×4` bytes |
| `ot_boards_4.bin.lzma` | ~12.3M | `(3+4)×4` bytes |
| `ot_boards_5.bin.lzma` | ~12.4M | `(3+5)×4` bytes |

To generate human-readable text versions locally (not committed):
```bash
scripts/generate_boards --text
# Writes boards/oc_boards.txt, oq_boards.txt, ot_boards_N.txt
```

oh does not have a board file — boards are generated stochastically during evaluation using the appearance distribution in `boards/oh_dark_stats.json`.

---

## External Data Files

Some strategies require large precomputed files (lookup tables, policy matrices, etc.) that cannot reasonably be committed to the repository. These live in `data/` and are either committed directly (if small enough) or downloaded automatically by the strategy on first run.

### Directory layout

The `data/` directory is gitignored by default. Two patterns apply:

| Situation | Approach |
|-----------|----------|
| File ≤ ~80 MB compressed | Commit to `data/` with `git add -f data/<filename>` |
| File > ~80 MB compressed | Host externally; auto-download via `interface/data` helper |

Files added with `git add -f` are tracked normally once committed — no further `.gitignore` exceptions needed.

### Auto-download helper

`interface/data` provides a `fetch()` function in Python and C++, and both `fetch()` (async) and `fetchSync()` (synchronous) in JavaScript. Call it in `init_evaluation_run` / `initEvaluationRun`. For JavaScript, always use `fetchSync` — the protocol loop does not `await` `initEvaluationRun`. The file is downloaded once to `data/`, its SHA-256 is verified, and it is reused on every subsequent run. If the file is already present with a matching hash, no download occurs.

See `strategies/oh/load_data.py` (and `.cpp`, `.js`) for a complete working example.

**Python:**

```python
from interface.data import fetch

# External data: oh_example.json
# Size: < 1 KB
# Source: https://raw.githubusercontent.com/colblitz/mudae-sphere-games-evaluation/main/data/oh_example.json
_DATA_URL    = "https://raw.githubusercontent.com/..."
_DATA_SHA256 = "<hex sha256>"

class MyOHStrategy(OHStrategy):
    def init_evaluation_run(self):
        path = fetch(url=_DATA_URL, sha256=_DATA_SHA256, filename="my_lut.bin.lzma")
        return {"lut": load_lut(path)}
```

**JavaScript:**

```js
const { fetchSync } = require("../../interface/data.js");

class MyOHStrategy extends OHStrategy {
  initEvaluationRun() {
    // Use fetchSync (not async fetch) — the protocol loop does not await initEvaluationRun.
    const filePath = fetchSync({
      url: "https://...",
      sha256: "<hex sha256>",
      filename: "my_lut.bin.lzma",
    });
    return { lut: loadLut(filePath) };
  }
}
```

**C++:**

```cpp
#include "../../interface/data.h"

std::string init_evaluation_run() override {
    std::string path = sphere::data::fetch(
        "https://...", "<hex sha256>", "my_lut.bin.lzma"
    );
    load_lut(path);  // store result in a member variable
    return "{}";
}
```

### Hosting large files

| Host | Size limit | Cost | URL stability |
|------|-----------|------|--------------|
| [Hugging Face Datasets](https://huggingface.co/docs/datasets/) | None | Free | Permanent — recommended for large files |
| [Google Drive](https://drive.google.com) | 15 GB free | Free tier | Use `https://drive.google.com/uc?export=download&id=<FILE_ID>`. Files > ~100 MB trigger a virus-scan interstitial that breaks `urllib`/`curl` — prefer Hugging Face for large files. |
| [Dropbox](https://www.dropbox.com) | 2 GB free | Free tier | Change `?dl=0` → `?dl=1` in the share link for a direct download URL. |
| GitHub (raw) | 100 MB per file | Free | `https://raw.githubusercontent.com/<org>/<repo>/main/data/<file>` — permanent once committed. |
| GitHub Releases | 2 GB per file | Free | URL tied to a release tag. |
| [Zenodo](https://zenodo.org) | 50 GB | Free | DOI-backed, permanent. |

---

## Game Rules

### /sphere harvest (oh)

- **Grid:** 5×5, 25 cells. **L cells start with their real color visible** (tower level L ∈ 1–10; `clicked=false`); the other 25−L start covered (`color="spU"`, `clicked=false`). All 25 cells are present in the board on the first `next_click` call.
- **Click budget:** 5 clicks.
- **Blue (`spB`):** reveals 3 random covered cells when clicked. Worth ~10 SP.
- **Teal (`spT`):** reveals 1 random covered cell. Worth ~20 SP.
- **Purple (`spP`):** click is **free** (does not consume a click). Worth ~5–12 SP.
- **Dark (`spD`):** transforms into another color when clicked (~104 SP average). If it transforms into purple, the click is also **refunded**.
- **Light (`spL`):** flat value ~76 SP average.
- **Covered (`spU`):** clicking a covered cell resolves it stochastically to a random color.
- **Chest boards (~50% of games):** one covered cell is a "chest" worth ~345 SP on average.
- **Goal:** maximize total SP across your 5 clicks.

**Evaluation:** 1,000,000 Monte Carlo games per tower level (levels 1–10; headline stats are for level 10). Stats: `ev`, `stdev`, `ev_no_chest`, `stdev_no_chest`, `oc_rate` (fraction of games where the chest cell was clicked), `avg_clicks`, `stdev_clicks`, plus a per-level `levels` breakdown.

### /sphere chest (oc)

- **Grid:** 5×5, all 25 cells start covered.
- **Click budget:** 5 clicks.
- **One red sphere (`spR`, 150 SP)** is hidden at a non-center position. Its location determines every other cell's color via fixed spatial zones:

  | Zone | Relation to red | Color | SP | Count |
  |------|----------------|-------|----|-------|
  | orth | orthogonally adjacent (`|dr|+|dc|==1`) | orange `spO` | 90 | 2 |
  | diag | diagonally adjacent (`|dr|==|dc|, dr≠0`) | yellow `spY` | 55 | 3 |
  | rowcol | same row/col, not orth/diag | green `spG` | 35 | 4 |
  | none | no geometric relation | blue `spB` | 10 | varies |
  | residual | orth/rowcol remainder | teal `spT` | 20 | varies |

- **Goal:** maximize SP across 5 clicks.

> **Note on board distribution:** All 16,800 valid boards are weighted equally in evaluation. In practice, Mudae may not use a uniform distribution. Equal weighting is used here for standardized, reproducible comparison.

**Evaluation:** exhaustive over all 16,800 boards. Stats: `ev`, `stdev`, `red_rate` (fraction of boards where red was clicked).

### /sphere quest (oq)

- **Grid:** 5×5, all 25 cells start covered (`color="spU"`, `clicked=false`).
- **Non-purple click budget:** 7 clicks.
- **4 purple spheres (`spP`)** are hidden. Clicking a purple is **free**.
- **Non-purple cells** reveal the count of purple neighbors (0–4) as a color:
  `spB`=0, `spT`=1, `spG`=2, `spY`=3, `spO`=4 purple neighbors.
- **Auto-reveal:** after clicking the 3rd purple, the harness automatically reveals the 4th purple as `spR` (`color="spR"`, `clicked=false`) in the board passed to the next `next_click` call. Clicking it costs 1 click and is worth 150 SP.
- **Goal:** click 3 purples → click the auto-revealed red (`spR`, 150 SP). Spend remaining budget greedily on highest-value derivable tiles.

**Evaluation:** exhaustive over all C(25,4) = 12,650 boards. Stats: `ev`, `stdev`, `red_rate` (fraction of boards where red was clicked), `avg_clicks` (mean clicks issued per game, including free purple clicks), `stdev_clicks` (stdev of per-game clicks).

### /sphere trace (ot)

- **Grid:** 5×5, all 25 cells start covered.
- **Blue click budget:** 4. Clicking a **ship cell is free**.
- Ships are contiguous horizontal or vertical segments, no overlap:

  | Variant | Ships | Blue cells | Ship cells |
  |---------|-------|------------|------------|
  | 6-color | teal(4) green(3) yellow(3) orange(2) light(2) | 11 | 14 |
  | 7-color | + dark(2) | 9 | 16 |
  | 8-color | + red(2) | 7 | 18 |
  | 9-color | + white(2) | 5 | 20 |

- **Extra Chance:** if you click blue #4 before hitting 5 ship cells, the game continues. Each additional blue while `ships_hit < 5` extends the game. After the 5th ship hit, Extra Chance shuts off — the next blue ends the game.
- **Perfect game:** click all 25 cells on the board.
- **Ship values:** `spT`=20, `spG`=35, `spY`=55, `spO`=90, `spL`=76, `spD`=104, `spR`=150, `spW`=500.

**Evaluation:** exhaustive over all boards per n_colors variant. Stats per variant and aggregated: `ev`, `stdev`, `avg_clicks`, `perfect_rate`, `all_ships_rate`, `loss_5050_rate` (fraction of games lost on a ~50/50 blue decision).
