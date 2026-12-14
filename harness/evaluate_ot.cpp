/**
 * evaluate_ot.cpp — Monte Carlo / replay / trace evaluator for /sphere trace (ot), on the ot12 game model.
 *
 * Plays the strategy game by game (init_game_payload, then next_click per click), so stateful and non-deterministic
 * strategies work (the exact evaluator, evaluate_ot_treewalk, needs a stateless one). Games come from an
 * independently written sampler of the game rules (harness/ot12/ot12_eval.h: ships placed one by one, colour set drawn
 * from data/ot12/ot12_model.json, assigned by a uniform permutation); they are not read from the board files.
 *
 *   --games N       games per variant (default 20000); every statistic carries sampling error, ev also a standard error
 *   --seed S        sampler seed (default 1); results are identical for any --threads
 *   --replay-file F play the strategy on the boards of F instead (one line of 25 colour-code digits per game:
 *                   0 unrevealed, 1 blue, 2 spT, 3 spG, 4 spY, 5 spO, 6 spL, 7 spD, 8 spR, 9 spW); needs one --n-colors
 *   --trace N       print N sampled games with every move (TRACE_JSON), single-threaded; needs one --n-colors
 *
 * A strategy exporting strategy_next_click_sv also receives the layouts consistent with what is revealed, as indices
 * into the board population (--sv-index auto|legacy|ot12, as in evaluate_ot_treewalk). Invalid clicks abort the run.
 *
 * Usage:
 *   evaluate_ot --strategy <path> [--model-dir <dir>] [--boards-dir <dir>] [--sv-index auto|legacy|ot12]
 *               [--n-colors 6|7|8|9|all] [--threads N] [--games N] [--seed S] [--replay-file F] [--trace N]
 */

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#ifdef _OPENMP
#include <omp.h>
#endif

#include "common/board_io.h"
#include "common/ot12_bridge.h"
#include "common/progress.h"
#include "common/strategy_bridge.h"
#include "common/types.h"
#include "ot12/ot12_eval.h"

#ifndef REPO_ROOT
#define REPO_ROOT "."
#endif

using namespace sphere;

namespace {

void print_trace_json(const std::vector<TraceGame>& traces) {
    printf("TRACE_JSON: [");
    for (size_t gi = 0; gi < traces.size(); ++gi) {
        const TraceGame& t = traces[gi];
        if (gi > 0) printf(",");
        printf("{\"board_index\":%d,\"n_colors\":%d,\"score\":%.1f,\"color_assignment\":[", t.index, t.n_colors, t.score);
        for (int k = 0; k < 4; ++k) {
            if (k > 0) printf(",");
            if (k < (int)t.var_colors.size()) printf("\"%s\"", t.var_colors[k].c_str());
            else printf("null");
        }
        printf("],\"initial_board\":[");
        for (int i = 0; i < ot12::CELLS; ++i) printf("%s\"spU\"", i ? "," : "");
        printf("],\"actual_board\":[");
        for (int i = 0; i < ot12::CELLS; ++i) printf("%s\"%s\"", i ? "," : "", t.actual_board[i].c_str());
        printf("],\"moves\":[");
        for (size_t mi = 0; mi < t.moves.size(); ++mi) {
            const TraceMove& m = t.moves[mi];
            if (mi > 0) printf(",");
            printf("{\"move_num\":%d,\"row\":%d,\"col\":%d,\"color\":\"%s\",\"sp_delta\":%.1f,\"running_score\":%.1f,"
                   "\"meta\":{\"n_colors\":%d,\"ships_hit\":%d,\"blues_used\":%d,\"max_clicks\":%d},\"free\":%s}",
                   m.move_num, m.row, m.col, m.color.c_str(), m.sp_delta, m.running_score, t.n_colors, m.ships_before, m.blues_before,
                   BridgePolicy::OT_BASE_CLICKS, m.is_free ? "true" : "false");
        }
        printf("]}");
    }
    printf("]\n");
    fflush(stdout);
}

}  // namespace

int main(int argc, char* argv[]) {
    setvbuf(stdout, nullptr, _IOLBF, 0);

    std::string strategy_path;
    std::string boards_dir = std::string(REPO_ROOT) + "/boards";
    std::string model_dir = std::string(REPO_ROOT) + "/data/ot12";
    std::string n_colors_arg = "all", sv_index = "auto", replay_file;
    int n_threads = 1, trace_n = 0;
    size_t n_games = 20000;
    uint64_t seed = 1;
#ifdef _OPENMP
    n_threads = omp_get_max_threads();
#endif

    for (int i = 1; i < argc; ++i) {
        if      (!strcmp(argv[i], "--strategy") && i + 1 < argc) strategy_path = argv[++i];
        else if (!strcmp(argv[i], "--boards-dir") && i + 1 < argc) boards_dir = argv[++i];
        else if (!strcmp(argv[i], "--model-dir") && i + 1 < argc) model_dir = argv[++i];
        else if (!strcmp(argv[i], "--n-colors") && i + 1 < argc) n_colors_arg = argv[++i];
        else if (!strcmp(argv[i], "--sv-index") && i + 1 < argc) sv_index = argv[++i];
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) n_threads = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--games") && i + 1 < argc) n_games = (size_t)atoll(argv[++i]);
        else if (!strcmp(argv[i], "--seed") && i + 1 < argc) seed = strtoull(argv[++i], nullptr, 10);
        else if (!strcmp(argv[i], "--replay-file") && i + 1 < argc) replay_file = argv[++i];
        else if (!strcmp(argv[i], "--trace") && i + 1 < argc) trace_n = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--with-stats")) {}  // accepted, ignored
    }
    if (strategy_path.empty() || (sv_index != "auto" && sv_index != "legacy" && sv_index != "ot12")) {
        fprintf(stderr,
                "Usage: evaluate_ot --strategy <path> [--model-dir <dir>] [--boards-dir <dir>] [--sv-index auto|legacy|ot12]\n"
                "                   [--n-colors 6|7|8|9|all] [--threads N] [--games N] [--seed S]\n"
                "                   [--replay-file F] [--trace N]\n");
        return 1;
    }
    if (n_threads < 1) n_threads = 1;
    std::vector<int> variants;
    if (n_colors_arg == "all") variants = {6, 7, 8, 9};
    else                       variants = {atoi(n_colors_arg.c_str())};
    if ((trace_n > 0 || !replay_file.empty()) && variants.size() != 1) {
        fprintf(stderr, "ERROR: --trace and --replay-file require a specific --n-colors value (6, 7, 8, or 9), not 'all'.\n");
        return 1;
    }

    ot12::Model model;
    std::string err;
    if (!ot12::load_model(model_dir + "/ot12_model.json", model, err)) {
        fprintf(stderr, "ERROR: cannot load %s/ot12_model.json: %s\n", model_dir.c_str(), err.c_str());
        return 1;
    }

    print_ts();
    printf("evaluate_ot (Monte Carlo)  strategy=%s  threads=%d  model=%s\n", strategy_path.c_str(), n_threads, model_dir.c_str());
    fflush(stdout);
    bool exports_sv = false;
    try {
        BridgePolicy probe(strategy_path, false);
        exports_sv = probe.exports_sv();
    } catch (const std::exception& e) {
        fprintf(stderr, "ERROR: %s\n", e.what());
        return 1;
    }
    bool legacy = sv_index == "legacy" || (sv_index == "auto" && exports_sv);

    struct Variant { int nc; ot12::EvalResult r; double mode_w; };
    std::vector<Variant> done;
    int rc = 0;

    for (int nc : variants) {
        if (nc < 6 || nc > 9 || !model.has_mode[nc]) {
            fprintf(stderr, "WARNING: mode %d not in model, skipping.\n", nc);
            continue;
        }
        const ot12::ModeModel& mm = model.modes[nc];
        ot12::Population truth, legacy_pop;
        const ot12::Population* pop = &truth;
        bool need_pop = exports_sv;  // the population is only consulted through sv
        if (need_pop) {
            if (!ot12::read_board_file(model_dir + "/" + mm.board_file, truth, err)) {
                fprintf(stderr, "ERROR: %s (run `make ot12-boards`)\n", err.c_str());
                return 1;
            }
            if (legacy) {
                std::string lp = boards_dir + "/ot_boards_" + std::to_string(nc - 4) + ".bin.lzma";
                if (!ot12_legacy_population(lp, nc - 4, truth, legacy_pop, err)) {
                    fprintf(stderr, "ERROR: %s\n", err.c_str());
                    return 1;
                }
                pop = &legacy_pop;
            }
        } else {
            truth.n_colors = nc;
            truth.fields = nc - 1;  // empty population: sv is never requested
        }
        ot12::SetModel sets = ot12::SetModel::from_mode(mm);
        ot12::Sampler sampler(mm);

        try {
            if (trace_n > 0) {
                BridgePolicy pol(strategy_path, true);
                std::vector<TraceGame> traces((size_t)trace_n);
                std::vector<ot12::GameOut> outs;
                print_ts();
                printf("Tracing %d games (seed %llu, n_colors=%d) ...\n", trace_n, (unsigned long long)seed, nc);
                for (int g = 0; g < trace_n; ++g) {
                    uint8_t truth_board[ot12::CELLS];
                    sampler.sample(seed, (uint64_t)g, truth_board);
                    traces[g].index = g;
                    pol.set_trace(&traces[g]);
                    ot12::play_game(*pop, sets, model.sp, pol, truth_board);
                }
                print_trace_json(traces);
                return 0;
            }
            ot12::PolicyFactory pf = [&]() { return std::unique_ptr<ot12::Policy>(new BridgePolicy(strategy_path, true)); };
            ot12::EvalResult r;
            auto t0 = std::chrono::steady_clock::now();
            if (!replay_file.empty()) {
                std::ifstream f(replay_file);
                if (!f) { fprintf(stderr, "ERROR: cannot open %s\n", replay_file.c_str()); return 1; }
                std::vector<uint8_t> boards;
                std::string line;
                while (std::getline(f, line)) {
                    if (line.size() != ot12::CELLS) continue;
                    for (char ch : line) boards.push_back((uint8_t)(ch - '0'));
                }
                print_ts();
                printf("  n_colors=%d: replaying %zu real boards from %s\n", nc, boards.size() / ot12::CELLS, replay_file.c_str());
                fflush(stdout);
                r = ot12::eval_replay(*pop, sets, model.sp, pf, boards, n_threads);
            } else {
                print_ts();
                printf("  n_colors=%d: %zu games (seed %llu, %d thread%s)\n", nc, n_games, (unsigned long long)seed, n_threads, n_threads == 1 ? "" : "s");
                fflush(stdout);
                r = ot12::eval_mc(*pop, sets, mm, model.sp, pf, n_games, seed, n_threads);
            }
            double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            print_ts();
            printf("  n_colors=%d: done in %.1fs  ev=%.4f +- %.4f  stdev=%.4f\n", nc, secs, r.ev, r.se, r.stdev_ev);
            double mw = 0;
            auto it = model.mode_counts.find(nc);
            if (it != model.mode_counts.end()) mw = it->second;
            done.push_back({nc, r, mw});
        } catch (const std::exception& e) {
            fprintf(stderr, "ERROR: %s\n", e.what());
            rc = 1;
            break;
        }
    }
    if (rc != 0) return rc;

    double wsum = 0, ev = 0;
    for (auto& v : done) { wsum += v.mode_w; ev += v.mode_w * v.r.ev; }
    printf("\nRESULT_JSON: {\"game\":\"ot\",\"strategy\":\"%s\",\"aggregate_ev\":%.4f,\"evaluator\":\"%s\",\"world\":\"ot12\","
           "\"population\":\"%s\",\"variants\":[",
           strategy_path.c_str(), wsum > 0 ? ev / wsum : 0.0, replay_file.empty() ? "mc" : "replay", exports_sv ? (legacy ? "legacy" : "ot12") : "none");
    bool first = true;
    for (auto& v : done) {
        if (!first) printf(",");
        first = false;
        const ot12::EvalResult& r = v.r;
        printf("{\"n_colors\":%d,\"n_boards\":%llu,\"ev\":%.4f,\"se_ev\":%.4f,\"stdev_ev\":%.4f,\"avg_clicks\":%.4f,\"stdev_clicks\":%.4f,"
               "\"avg_ship_clicks\":%.4f,\"stdev_ship_clicks\":%.4f,\"perfect_rate\":%.4f,\"all25_rate\":%.4f,\"all_ships_rate\":%.4f,"
               "\"ended_by_blue_rate\":%.4f,\"loss_5050_rate\":null}",
               v.nc, (unsigned long long)r.games, r.ev, r.se, r.stdev_ev, r.avg_clicks, r.stdev_clicks, r.avg_ship_clicks, r.stdev_ship_clicks,
               r.all25_rate, r.all25_rate, r.all_ships_rate, r.ended_by_blue_rate);
    }
    printf("]}\n");
    fflush(stdout);
    return 0;
}
