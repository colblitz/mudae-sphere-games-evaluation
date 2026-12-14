/*
 * ot12_eval.h -- trace (ot) v12 evaluator: exact tree walk, Monte Carlo, real-board replay (plan section 6.4).
 *
 * All three modes play a deterministic-or-not Policy against the true game model (ot12_belief.h):
 *   exact   recursive weighted walk over info states; probabilities come from the whole weighted belief and the
 *           colour-set table P(c | A); work is split by subtree at a fixed depth, results are combined in a fixed
 *           order, so they are bit-identical for any thread count. Requires a deterministic policy.
 *   mc      games sampled by an independently written sampler (ships placed one by one from the rule, a colour set
 *           drawn from the table, assigned by a uniform permutation); not read from the board file.
 *   replay  the policy played on given real final boards.
 *
 * Metrics (one definition each, population values over the full joint of layout and colours):
 *   ev, stdev_ev, avg_clicks, stdev_clicks, avg_ship_clicks, stdev_ship_clicks, all25_rate (all 25 cells clicked),
 *   all_ships_rate (every ship cell revealed), ended_by_blue_rate (a terminating blue click happened),
 *   loss_5050_rate (a terminating blue was clicked while P(blue) was in (0.25, 0.75) and ships were still hidden).
 * An invalid click (revealed cell or out of range) aborts the run with an error naming the state.
 */
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "ot12_belief.h"

namespace ot12 {

struct PolicyCtx {
    const Population& pop;
    const SetModel& sets;
    const Info& info;
    int n_colors;
    int last_cell;  // -1 at the root
    int last_code;  // colour code revealed there, 0 at the root
    const std::vector<uint32_t>* sv_ptr = nullptr;
    std::function<const std::vector<uint32_t>&()> sv_fn;
    // Layouts of the population consistent with the info state (colour-group filter), as population indices.
    const std::vector<uint32_t>& sv() const { return sv_ptr ? *sv_ptr : sv_fn(); }
};

class Policy {
public:
    virtual ~Policy() {}
    virtual int next_click(const PolicyCtx& ctx) = 0;  // cell index 0..24 of an unrevealed cell
    // Game-playing modes (mc, replay) only. `truth` (25 colour codes) is for tracing; strategies must not see it.
    virtual void start_game(int /*n_colors*/, const uint8_t* /*truth*/) {}
    virtual void observe(int /*cell*/, int /*code*/, double /*sp*/, bool /*ended*/) {}
};
using PolicyFactory = std::function<std::unique_ptr<Policy>()>;

struct EvalResult {
    double ev = 0, stdev_ev = 0, avg_clicks = 0, stdev_clicks = 0, avg_ship_clicks = 0, stdev_ship_clicks = 0;
    double all25_rate = 0, all_ships_rate = 0, ended_by_blue_rate = 0, loss_5050_rate = 0;
    double se = 0;  // standard error of ev (mc / replay)
    uint64_t games = 0, policy_calls = 0, tasks = 0;
    double seconds = 0;
};

namespace detail {

inline std::string describe_state(const Info& in) {
    std::string s;
    for (int i = 0; i < CELLS; ++i) s += (char)('0' + in.cell[i]);
    return s;
}

inline void check_click(int cell, const Info& in) {
    if (cell < 0 || cell >= CELLS || (in.revealed >> cell & 1))
        throw std::runtime_error("policy returned invalid click " + std::to_string(cell) + " in state " + describe_state(in) +
                                 " (digits = colour codes, 0 = unrevealed)");
}

// Moments of the remaining game, as means over the belief at the node.
struct Mom {
    double sp = 0, sp2 = 0, clk = 0, clk2 = 0, shp = 0, shp2 = 0;
    double all25 = 0, all_ships = 0, ended_blue = 0, loss5050 = 0;
};

// parent += p * (this click's deltas applied to child)
inline void accumulate(Mom& out, double p, const Mom& c, double d_sp, double d_shp) {
    out.sp += p * (d_sp + c.sp);
    out.sp2 += p * (d_sp * d_sp + 2 * d_sp * c.sp + c.sp2);
    out.clk += p * (1 + c.clk);
    out.clk2 += p * (1 + 2 * c.clk + c.clk2);
    out.shp += p * (d_shp + c.shp);
    out.shp2 += p * (d_shp * d_shp + 2 * d_shp * c.shp + c.shp2);
    out.all25 += p * c.all25;
    out.all_ships += p * c.all_ships;
    out.ended_blue += p * c.ended_blue;
    out.loss5050 += p * c.loss5050;
}

inline EvalResult to_result(const Mom& m) {
    EvalResult r;
    auto sd = [](double m1, double m2) { return std::sqrt(std::max(0.0, m2 - m1 * m1)); };
    r.ev = m.sp;
    r.stdev_ev = sd(m.sp, m.sp2);
    r.avg_clicks = m.clk;
    r.stdev_clicks = sd(m.clk, m.clk2);
    r.avg_ship_clicks = m.shp;
    r.stdev_ship_clicks = sd(m.shp, m.shp2);
    r.all25_rate = m.all25;
    r.all_ships_rate = m.all_ships;
    r.ended_by_blue_rate = m.ended_blue;
    r.loss_5050_rate = m.loss5050;
    return r;
}

struct Step {
    int cell, cls, code;
};

inline Mom terminal(const Info& in, int total_ship_cells, bool ended_by_blue) {
    Mom m;
    m.all25 = in.clicks == CELLS ? 1.0 : 0.0;
    m.all_ships = in.s == total_ship_cells ? 1.0 : 0.0;
    m.ended_blue = ended_by_blue ? 1.0 : 0.0;
    return m;
}

enum class Mode { NORMAL, COLLECT, LOOKUP };

struct Walk {
    const Population& pop;
    const SetModel& sets;
    const double* sp;  // by colour code
    int n_colors, k, total_ship_cells;
    Policy& pol;
    uint64_t calls = 0;
    std::atomic<uint64_t>* shared_calls = nullptr;

    Mode mode = Mode::NORMAL;
    int split_depth = 0;
    std::vector<std::vector<Step>>* tasks = nullptr;
    const std::vector<Mom>* results = nullptr;
    size_t lookup_pos = 0;
    std::vector<Step> path;

    Walk(const Population& p, const SetModel& s, const double* sp_, int nc, Policy& pl)
        : pop(p), sets(s), sp(sp_), n_colors(nc), k(nc - 5), total_ship_cells(12 + 2 * (nc - 5)), pol(pl) {}

    Mom node(const std::vector<uint32_t>& sv, double /*W*/, const Info& info, int last_cell, int last_code, int depth) {
        if (mode == Mode::COLLECT && depth == split_depth) {
            tasks->push_back(path);
            return Mom{};
        }
        if (mode == Mode::LOOKUP && depth == split_depth) return (*results)[lookup_pos++];

        PolicyCtx ctx{pop, sets, info, n_colors, last_cell, last_code, &sv, nullptr};
        int cell = pol.next_click(ctx);
        ++calls;
        if (shared_calls && (calls & 1023) == 0) shared_calls->fetch_add(1024, std::memory_order_relaxed);
        check_click(cell, info);

        std::vector<uint32_t> bucket[N_CLASSES];
        double mass[N_CLASSES] = {0};
        for (uint32_t i : sv) {
            int c = classify(pop.row(i), k, cell, info);
            bucket[c].push_back(i);
            mass[c] += pop.w[i];
        }
        double total = 0;
        for (int c = 1; c < N_CLASSES; ++c) total += mass[c];

        Mom out;
        for (int cls = 1; cls < N_CLASSES; ++cls) {
            if (mass[cls] <= 0) continue;
            double p = mass[cls] / total;
            if (cls == NEW_PAIR) {
                for (int code = COL_L; code <= COL_W; ++code) {
                    if (info.A >> (code - COL_L) & 1) continue;
                    double pc = sets.p_new(info.A, code);
                    if (pc <= 0) continue;
                    branch(out, p * pc, bucket[cls], mass[cls], info, cell, cls, code, depth, total);
                }
            } else {
                branch(out, p, bucket[cls], mass[cls], info, cell, cls, cls, depth, total);
            }
        }
        return out;
    }

    void branch(Mom& out, double p, const std::vector<uint32_t>& child_sv, double child_w, const Info& info, int cell, int cls, int code,
                int depth, double node_total) {
        Info ci = info;
        bool ended = code == BLUE && info.blue_ends();
        ci.reveal(cell, code);
        double d_sp = sp[code], d_shp = code == BLUE ? 0.0 : 1.0;
        Mom child;
        if (ended || ci.clicks == CELLS) {
            child = terminal(ci, total_ship_cells, ended);
            if (ended && ci.s < total_ship_cells) {
                double pb = child_w / node_total;
                if (pb > 0.25 && pb < 0.75) child.loss5050 = 1.0;
            }
        } else {
            if (mode == Mode::COLLECT) path.push_back({cell, cls, code});
            child = node(child_sv, child_w, ci, cell, code, depth + 1);
            if (mode == Mode::COLLECT) path.pop_back();
        }
        accumulate(out, p, child, d_sp, d_shp);
    }
};

// Rebuild (info, sv) at the end of a path from the root population.
inline void replay_path(const Population& pop, const std::vector<Step>& path, Info& info, std::vector<uint32_t>& sv) {
    sv = all_indices(pop);
    int k = (int)pop.fields - FIXED_SHIPS;
    (void)k;
    for (const Step& st : path) {
        filter_in_place(pop, sv, st.cell, st.cls, info);
        info.reveal(st.cell, st.code);
    }
}

inline double mass_of(const Population& pop, const std::vector<uint32_t>& sv) {
    double t = 0;
    for (uint32_t i : sv) t += pop.w[i];
    return t;
}

}  // namespace detail

struct ExactOptions {
    int threads = 1;
    int split_depth = 3;  // fixed (not derived from threads): the combine order must not depend on the thread count
    std::function<void(const std::string&)> log;
};

inline EvalResult eval_exact(const Population& pop, const SetModel& sets, const double sp[N_CODES], const PolicyFactory& make_policy,
                             const ExactOptions& opt = ExactOptions()) {
    using namespace detail;
    auto t0 = std::chrono::steady_clock::now();
    int nc = (int)pop.n_colors;
    std::vector<uint32_t> root = all_indices(pop);
    double W = mass_of(pop, root);
    Info info0;
    int nthreads = std::max(1, opt.threads);
    // One policy per worker, created in parallel (a plug-in strategy may take long to initialise); policy 0 also
    // serves the single-threaded prefix passes.
    std::vector<std::unique_ptr<Policy>> pols(nthreads);
    {
        std::vector<std::thread> init;
        std::mutex init_mu;
        std::exception_ptr init_err;
        for (int t = 0; t < nthreads; ++t)
            init.emplace_back([&, t]() {
                try {
                    pols[t] = make_policy();
                } catch (...) {
                    std::lock_guard<std::mutex> g(init_mu);
                    if (!init_err) init_err = std::current_exception();
                }
            });
        for (auto& t : init) t.join();
        if (init_err) std::rethrow_exception(init_err);
    }
    Policy& main_policy = *pols[0];

    Walk collect(pop, sets, sp, nc, main_policy);
    std::vector<std::vector<Step>> tasks;
    collect.mode = Mode::COLLECT;
    collect.split_depth = opt.split_depth;
    collect.tasks = &tasks;
    collect.node(root, W, info0, -1, 0, 0);
    uint64_t calls = collect.calls;

    std::vector<Mom> results(tasks.size());
    std::vector<size_t> order(tasks.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::atomic<size_t> next(0), done(0);
    std::atomic<uint64_t> shared_calls(0), worker_calls(0);
    std::atomic<bool> abort(false);
    std::mutex err_mu;
    std::exception_ptr err;
    std::vector<std::thread> ts;
    for (int t = 0; t < nthreads; ++t)
        ts.emplace_back([&, t]() {
            try {
                Policy* pol = pols[t].get();
                for (;;) {
                    size_t j = next.fetch_add(1);
                    if (j >= order.size() || abort.load()) break;
                    size_t ti = order[j];
                    Info info;
                    std::vector<uint32_t> sv;
                    replay_path(pop, tasks[ti], info, sv);
                    const Step& last = tasks[ti].back();
                    Walk w(pop, sets, sp, nc, *pol);
                    w.shared_calls = &shared_calls;
                    results[ti] = w.node(sv, mass_of(pop, sv), info, last.cell, last.code, opt.split_depth);
                    worker_calls += w.calls;
                    ++done;
                }
            } catch (...) {
                std::lock_guard<std::mutex> g(err_mu);
                if (!err) err = std::current_exception();
                abort = true;
            }
        });
    double last_log = 0;
    auto elapsed = [&]() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
    while (done.load() < tasks.size() && !abort.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (opt.log && elapsed() - last_log >= 10.0) {
            last_log = elapsed();
            opt.log("[" + std::to_string((int)last_log) + "s] " + std::to_string(done.load()) + "/" + std::to_string(tasks.size()) + " subtrees, ~" +
                    std::to_string(shared_calls.load()) + " policy calls");
        }
    }
    for (auto& t : ts) t.join();
    if (err) std::rethrow_exception(err);
    calls += worker_calls.load();

    Walk lookup(pop, sets, sp, nc, main_policy);
    lookup.mode = Mode::LOOKUP;
    lookup.split_depth = opt.split_depth;
    lookup.results = &results;
    Mom m = lookup.node(root, W, info0, -1, 0, 0);
    EvalResult r = to_result(m);
    r.policy_calls = calls;
    r.tasks = tasks.size();
    r.games = 0;
    r.seconds = elapsed();
    return r;
}

// ---------------------------------------------------------------------------------------------------------------
// Playing single games (Monte Carlo and replay)
// ---------------------------------------------------------------------------------------------------------------
struct GameOut {
    double sp = 0;
    int clicks = 0, ships = 0;
    bool all25 = false, all_ships = false, ended_blue = false;
};

// Plays the policy on a fixed board of colour codes (1 = blue, 2..9 = ships; 25 entries). The belief is filtered
// lazily: only when the policy asks for sv().
inline GameOut play_game(const Population& pop, const SetModel& sets, const double sp[N_CODES], Policy& pol, const uint8_t truth[CELLS]) {
    int nc = (int)pop.n_colors;
    int total_ship_cells = 12 + 2 * (nc - 5);
    Info info, sinfo;
    std::vector<uint32_t> sv;
    bool sv_init = false;
    std::vector<detail::Step> pending;
    GameOut g;
    int last_cell = -1, last_code = 0;
    pol.start_game(nc, truth);
    auto sv_fn = [&]() -> const std::vector<uint32_t>& {
        if (!sv_init) {
            sv = all_indices(pop);
            sv_init = true;
        }
        for (const auto& st : pending) {
            filter_in_place(pop, sv, st.cell, st.cls, sinfo);
            sinfo.reveal(st.cell, st.code);
        }
        pending.clear();
        return sv;
    };
    for (;;) {
        PolicyCtx ctx{pop, sets, info, nc, last_cell, last_code, nullptr, sv_fn};
        int cell = pol.next_click(ctx);
        detail::check_click(cell, info);
        int code = truth[cell];
        bool ended = code == BLUE && info.blue_ends();
        pending.push_back({cell, outcome_class(info, code), code});
        info.reveal(cell, code);
        g.sp += sp[code];
        pol.observe(cell, code, sp[code], ended);
        last_cell = cell;
        last_code = code;
        if (ended) { g.ended_blue = true; break; }
        if (info.clicks == CELLS) break;
    }
    g.clicks = info.clicks;
    g.ships = info.s;
    g.all25 = info.clicks == CELLS;
    g.all_ships = info.s == total_ship_cells;
    return g;
}

// Aggregates per-game outcomes in index order (deterministic for any thread count).
inline EvalResult summarise(const std::vector<GameOut>& games) {
    detail::Mom m;
    double n = (double)games.size();
    double sp_sum = 0, sp_sq = 0;
    for (const GameOut& g : games) {
        sp_sum += g.sp;
        sp_sq += g.sp * g.sp;
        m.clk += g.clicks;
        m.clk2 += (double)g.clicks * g.clicks;
        m.shp += g.ships;
        m.shp2 += (double)g.ships * g.ships;
        m.all25 += g.all25;
        m.all_ships += g.all_ships;
        m.ended_blue += g.ended_blue;
    }
    m.sp = sp_sum / n; m.sp2 = sp_sq / n;
    m.clk /= n; m.clk2 /= n; m.shp /= n; m.shp2 /= n;
    m.all25 /= n; m.all_ships /= n; m.ended_blue /= n;
    EvalResult r = detail::to_result(m);
    r.games = games.size();
    r.se = std::sqrt(std::max(0.0, m.sp2 - m.sp * m.sp) / n);
    return r;
}

template <class MakeBoard>
inline EvalResult run_games(const Population& pop, const SetModel& sets, const double sp[N_CODES], const PolicyFactory& make_policy, size_t n_games,
                            int threads, MakeBoard make_board) {
    auto t0 = std::chrono::steady_clock::now();
    std::vector<GameOut> out(n_games);
    std::atomic<size_t> next(0);
    std::atomic<bool> abort(false);
    std::mutex err_mu;
    std::exception_ptr err;
    std::vector<std::thread> ts;
    for (int t = 0; t < std::max(1, threads); ++t)
        ts.emplace_back([&]() {
            try {
                auto pol = make_policy();
                uint8_t truth[CELLS];
                for (;;) {
                    size_t i = next.fetch_add(1);
                    if (i >= n_games || abort.load()) break;
                    make_board(i, truth);
                    out[i] = play_game(pop, sets, sp, *pol, truth);
                }
            } catch (...) {
                std::lock_guard<std::mutex> g(err_mu);
                if (!err) err = std::current_exception();
                abort = true;
            }
        });
    for (auto& t : ts) t.join();
    if (err) std::rethrow_exception(err);
    EvalResult r = summarise(out);
    r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    return r;
}

// ---------------------------------------------------------------------------------------------------------------
// Independent sampler (plan 6.4): places the ships from the rule, not from the board file.
// ---------------------------------------------------------------------------------------------------------------
class Sampler {
public:
    Sampler(const ModeModel& mm) : mm_(mm) {
        double acc = 0;
        for (const auto& s : mm.sets) { acc += s.count; cum_.push_back(acc); }
        total_ = acc;
    }

    // Fills `truth` with colour codes for game number `index`; deterministic in (seed, index).
    void sample(uint64_t seed, uint64_t index, uint8_t truth[CELLS]) const {
        std::mt19937_64 rng(splitmix(seed * 0x9E3779B97F4A7C15ULL + index));
        int k = mm_.n_colors - 5;
        const int lens[FIXED_SHIPS] = {4, 3, 3, 2};
        for (;;) {
            int32_t used = 0;
            int32_t placed[8];
            bool dead = false;
            for (int f = 0; f < FIXED_SHIPS + k && !dead; ++f) {
                int len = f < FIXED_SHIPS ? lens[f] : 2;
                int32_t cand[64];
                int nc = 0;
                for (int row = 0; row < 5; ++row)
                    for (int col = 0; col < 5; ++col) {
                        int start = row * 5 + col;
                        if (col + len <= 5) {  // horizontal
                            int32_t m = 0;
                            for (int i = 0; i < len; ++i) m |= 1 << (start + i);
                            if (!(m & used)) cand[nc++] = m;
                        }
                        if (start + 5 * len <= 25) {  // vertical
                            int32_t m = 0;
                            for (int i = 0; i < len; ++i) m |= 1 << (start + 5 * i);
                            if (!(m & used)) cand[nc++] = m;
                        }
                    }
                if (nc == 0) { dead = true; break; }
                placed[f] = cand[rng() % (uint64_t)nc];
                used |= placed[f];
            }
            if (dead) continue;  // no free placement left: the board is drawn again
            for (int c = 0; c < CELLS; ++c) truth[c] = BLUE;
            for (int f = 0; f < FIXED_SHIPS; ++f)
                for (int c = 0; c < CELLS; ++c) if (placed[f] >> c & 1) truth[c] = (uint8_t)(TEAL + f);
            double u = std::uniform_real_distribution<double>(0.0, total_)(rng);
            size_t si = 0;
            while (si + 1 < cum_.size() && u >= cum_[si]) ++si;
            int cols[4];
            for (int j = 0; j < k; ++j) cols[j] = mm_.sets[si].colours[j];
            for (int j = k - 1; j > 0; --j) std::swap(cols[j], cols[(int)(rng() % (uint64_t)(j + 1))]);
            for (int j = 0; j < k; ++j)
                for (int c = 0; c < CELLS; ++c) if (placed[FIXED_SHIPS + j] >> c & 1) truth[c] = (uint8_t)cols[j];
            return;
        }
    }

private:
    static uint64_t splitmix(uint64_t x) {
        x += 0x9E3779B97F4A7C15ULL;
        x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
        x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
        return x ^ (x >> 31);
    }
    const ModeModel& mm_;
    std::vector<double> cum_;
    double total_ = 0;
};

inline EvalResult eval_mc(const Population& pop, const SetModel& sets, const ModeModel& mm, const double sp[N_CODES], const PolicyFactory& make_policy,
                          size_t n_games, uint64_t seed, int threads) {
    Sampler sampler(mm);
    return run_games(pop, sets, sp, make_policy, n_games, threads, [&](size_t i, uint8_t truth[CELLS]) { sampler.sample(seed, i, truth); });
}

// boards: n x 25 colour codes
inline EvalResult eval_replay(const Population& pop, const SetModel& sets, const double sp[N_CODES], const PolicyFactory& make_policy,
                              const std::vector<uint8_t>& boards, int threads) {
    size_t n = boards.size() / CELLS;
    return run_games(pop, sets, sp, make_policy, n, threads, [&](size_t i, uint8_t truth[CELLS]) {
        for (int c = 0; c < CELLS; ++c) truth[c] = boards[i * CELLS + c];
    });
}

}  // namespace ot12
