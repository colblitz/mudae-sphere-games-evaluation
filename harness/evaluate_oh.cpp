/**
 * evaluate_oh.cpp — Monte Carlo evaluator for /sphere harvest (oh).
 *
 * Runs the strategy against N randomly generated boards (default 100,000)
 * per tower level and reports:
 *   ev       — mean score across all games (headline stats: highest tower level)
 *   stdev    — standard deviation of per-game scores
 *   oc_rate  — fraction of games where the strategy actually clicked the chest cell
 *   avg_clicks   — average total clicks issued per game (5 budget clicks +
 *                  free spP/spD→spP clicks; invalid/duplicate clicks count,
 *                  matching ot/oq)
 *   stdev_clicks — standard deviation of per-game click counts
 *   levels[] — per-level breakdown for every tower level evaluated
 *
 * Tower levels: a level L (1..10) is the number of cells randomly revealed
 * at game start.  All other rules are identical at every level (5-click
 * budget, 50% chest boards).  The headline top-level stats are always those
 * of the highest evaluated level (10 by default); --level N restricts the
 * run to a single level.
 *
 * Board model (matches magibot harvest.py random board generator):
 *   All 25 cells are assigned a true color by sampling from the empirical
 *   appearance distribution (boards/oh_appearance_stats.json).
 *   50% of boards have one "chest" cell (OC) placed uniformly at random
 *   among all 25 positions.  L cells (tower level L ∈ 1..10) are then
 *   randomly revealed at game start, chosen from the other 24 (chest cell
 *   is never pre-revealed).  The remaining 25-L cells start covered (spU) —
 *   their true color is known to the harness but hidden from the strategy.
 *
 *   Blue  (spB) reveals 3 random covered cells when clicked.
 *   Teal  (spT) reveals 1 random covered cell when clicked.
 *   Purple (spP) clicks are FREE (do not cost a click from the budget).
 *   Dark  (spD) transforms into another color stochastically when clicked;
 *         transform distribution loaded from boards/oh_dark_stats.json.
 *   Dark → purple: the click is refunded (free click on the transform result).
 *   Light (spL) has a fixed mean value (76.2208 SP) — treated as flat.
 *   Clicking a covered cell reveals its true pre-assigned color (no sampling).
 *   Chest covered cell: resolves to a high-value outcome (~345 SP average).
 *
 * Output: JSON to stdout on completion.
 *
 * Usage:
 *   evaluate_oh --strategy <path> [--games N] [--seed S] [--threads N]
 *               [--level 1-10|all]  (default all → tower levels 1..10;
 *                                    --trace requires a single level)
 *               [--appearance-stats path/to/oh_appearance_stats.json]
 *               [--dark-stats path/to/oh_dark_stats.json]
 *               [--trace N]   (trace mode: sample N games, emit TRACE_JSON)
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <random>
#include <string>
#include <vector>

#ifdef _OPENMP
#include <omp.h>
#endif

#include "common/board_io.h"
#include "common/progress.h"
#include "common/stats.h"
#include "common/strategy_bridge.h"
#include "common/types.h"

#ifndef REPO_ROOT
#define REPO_ROOT "."
#endif

using namespace sphere;

// ---------------------------------------------------------------------------
// oh color constants
// ---------------------------------------------------------------------------

enum OHColor : int8_t {
    OH_SPB    = 0,
    OH_SPT    = 1,
    OH_SPG    = 2,
    OH_SPY    = 3,
    OH_SPL    = 4,
    OH_SPO    = 5,
    OH_SPR    = 6,
    OH_SPW    = 7,
    OH_SPP    = 8,
    OH_SPD    = 9,
    OH_CHEST  = 10,  // special: chest covered cell
    OH_SPU    = 11,  // plain covered cell
    OH_UNKNOWN = -1,
};

static constexpr int N_SLOTS          = 25;
static constexpr int MIN_TOWER_LEVEL = 1;   // tower level = cells initially revealed
static constexpr int MAX_TOWER_LEVEL = 10;  // headline level (highest)
static constexpr int MAX_CLICKS       = 5;
static constexpr double CHEST_BOARD_PROB = 0.5;
static constexpr double CHEST_EV         = 344.7;

static const char* oh_color_name(OHColor c) {
    switch (c) {
        case OH_SPB:   return "spB";
        case OH_SPT:   return "spT";
        case OH_SPG:   return "spG";
        case OH_SPY:   return "spY";
        case OH_SPL:   return "spL";
        case OH_SPO:   return "spO";
        case OH_SPR:   return "spR";
        case OH_SPW:   return "spW";
        case OH_SPP:   return "spP";
        case OH_SPD:   return "spD";
        case OH_SPU:   return "spU";
        default:       return "spU";
    }
}

static OHColor oh_color_from_name(const std::string& s) {
    if (s == "spB") return OH_SPB;
    if (s == "spT") return OH_SPT;
    if (s == "spG") return OH_SPG;
    if (s == "spY") return OH_SPY;
    if (s == "spL") return OH_SPL;
    if (s == "spO") return OH_SPO;
    if (s == "spR" || s == "sp") return OH_SPR;
    if (s == "spW") return OH_SPW;
    if (s == "spP") return OH_SPP;
    if (s == "spD") return OH_SPD;
    return OH_SPU;
}

// Base point values
static double oh_base_ev(OHColor c) {
    switch (c) {
        case OH_SPB:  return 10.0;
        case OH_SPT:  return 20.0;
        case OH_SPG:  return 35.0;
        case OH_SPY:  return 55.0;
        case OH_SPL:  return 76.2208;
        case OH_SPO:  return 90.0;
        case OH_SPR:  return 150.0;
        case OH_SPW:  return 300.0;
        case OH_SPP:  return 5.0;
        case OH_SPD:  return 104.0;
        case OH_CHEST: return CHEST_EV;
        default:      return 15.0;  // covered cell: avg of non-chest revealed EVs
    }
}

// ---------------------------------------------------------------------------
// Sampling distribution
// ---------------------------------------------------------------------------

struct Dist {
    std::vector<OHColor> colors;
    std::vector<double>  cum;

    void build(const std::map<std::string, double>& rates) {
        colors.clear(); cum.clear();
        std::vector<double> probs;
        double total = 0.0;
        for (auto& kv : rates) {
            OHColor c = oh_color_from_name(kv.first);
            if (c == OH_SPU || c == OH_CHEST) continue;  // not in appearance dist
            if (kv.second <= 0.0) continue;
            colors.push_back(c);
            probs.push_back(kv.second);
            total += kv.second;
        }
        double acc = 0.0;
        for (size_t i = 0; i < probs.size(); ++i) {
            acc += probs[i] / total;
            cum.push_back(acc);
        }
    }

    OHColor sample(std::mt19937_64& rng) const {
        if (colors.empty()) return OH_SPG;
        double r = std::uniform_real_distribution<double>(0.0, 1.0)(rng);
        size_t lo = 0, hi = cum.size() - 1;
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            if (cum[mid] < r) lo = mid + 1; else hi = mid;
        }
        return colors[lo];
    }
};

// ---------------------------------------------------------------------------
// Minimal JSON parsing for oh_dark_stats.json
// ---------------------------------------------------------------------------

static std::string read_file(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return "";
    fseek(f, 0, SEEK_END);
    long sz = ftell(f); rewind(f);
    std::string buf(static_cast<size_t>(sz), '\0');
    size_t n = fread(&buf[0], 1, static_cast<size_t>(sz), f);
    fclose(f);
    buf.resize(n);
    return buf;
}

// Parse {"distribution": {"spX": {"rate": N}, ...}} → map<color, rate>
static std::map<std::string, double> parse_distribution(const std::string& json) {
    std::map<std::string, double> result;
    const char* p = strstr(json.c_str(), "\"distribution\"");
    if (!p) return result;
    p = strchr(p, '{');
    if (!p) return result;
    ++p;
    while (*p && *p != '}') {
        while (*p && (*p == ' ' || *p == '\t' || *p == '\n' || *p == ',' || *p == '\r')) ++p;
        if (*p != '"') break;
        ++p;
        const char* ns = p;
        while (*p && *p != '"') ++p;
        std::string name(ns, p - ns);
        if (*p) ++p;
        while (*p && *p != '{') ++p;
        if (*p != '{') break;
        const char* inner = p + 1;
        const char* rp = strstr(inner, "\"rate\"");
        double rate = 0.0;
        if (rp) {
            rp = strchr(rp, ':');
            if (rp) rate = strtod(rp + 1, nullptr);
        }
        result[name] = rate;
        int depth = 1; ++p;
        while (*p && depth > 0) {
            if (*p == '{') ++depth;
            else if (*p == '}') --depth;
            ++p;
        }
    }
    return result;
}

// Parse {"colors": {"spX": {"appearance_rate": N}, ...}} → map<color, rate>
// Used for harvest_appearance_stats.json (different schema from dark stats).
static std::map<std::string, double> parse_appearance_stats(const std::string& json) {
    std::map<std::string, double> result;
    const char* p = strstr(json.c_str(), "\"colors\"");
    if (!p) return result;
    p = strchr(p, '{');
    if (!p) return result;
    ++p;
    while (*p && *p != '}') {
        while (*p && (*p == ' ' || *p == '\t' || *p == '\n' || *p == ',' || *p == '\r')) ++p;
        if (*p != '"') break;
        ++p;
        const char* ns = p;
        while (*p && *p != '"') ++p;
        std::string name(ns, p - ns);
        if (*p) ++p;
        while (*p && *p != '{') ++p;
        if (*p != '{') break;
        const char* inner = p + 1;
        const char* rp = strstr(inner, "\"appearance_rate\"");
        double rate = 0.0;
        if (rp) {
            rp = strchr(rp, ':');
            if (rp) rate = strtod(rp + 1, nullptr);
        }
        result[name] = rate;
        int depth = 1; ++p;
        while (*p && depth > 0) {
            if (*p == '{') ++depth;
            else if (*p == '}') --depth;
            ++p;
        }
    }
    return result;
}

// ---------------------------------------------------------------------------
// oh board generation
// ---------------------------------------------------------------------------

struct OHBoard {
    OHColor slot_colors[N_SLOTS];
    bool    revealed[N_SLOTS];
    bool    has_chest;
};

static OHBoard make_oh_board(const Dist& appearance_dist, std::mt19937_64& rng,
                             int n_revealed) {
    OHBoard b;
    b.has_chest = false;

    // Assign true colors to all 25 cells from the empirical appearance distribution.
    for (int i = 0; i < N_SLOTS; ++i)
        b.slot_colors[i] = appearance_dist.sample(rng);

    // Chest board: 50% chance.  Place chest at any of the 25 positions uniformly
    // (matches magibot harvest.py — chest is not restricted to covered slots).
    int chest_slot = -1;
    if (std::uniform_real_distribution<double>(0.0, 1.0)(rng) < CHEST_BOARD_PROB) {
        chest_slot = std::uniform_int_distribution<int>(0, N_SLOTS - 1)(rng);
        b.slot_colors[chest_slot] = OH_CHEST;
        b.has_chest = true;
    }

    // All cells start covered.
    for (int i = 0; i < N_SLOTS; ++i) b.revealed[i] = false;

    // Randomly reveal n_revealed cells (tower level), excluding the chest cell (chest cells
    // are never passively revealed — they always remain covered until directly clicked).
    std::vector<int> eligible;
    eligible.reserve(N_SLOTS);
    for (int i = 0; i < N_SLOTS; ++i)
        if (i != chest_slot) eligible.push_back(i);
    std::shuffle(eligible.begin(), eligible.end(), rng);
    for (int k = 0; k < n_revealed && k < (int)eligible.size(); ++k)
        b.revealed[eligible[k]] = true;

    return b;
}

// ---------------------------------------------------------------------------
// Trace record
// ---------------------------------------------------------------------------

struct MoveRecord {
    int    move_num;
    int    row, col;
    std::string color;
    double sp_delta;
    double running_score;
    int    clicks_left_before;
    bool   is_free;
};

struct GameTrace {
    int    game_index;
    uint64_t game_seed;
    int    n_revealed;                 // tower level: cells initially revealed
    double score;
    bool   has_chest;
    std::string initial_board[N_SLOTS];  // color name for revealed, "?" for covered
    std::string actual_board[N_SLOTS];   // true color of every cell
    std::vector<MoveRecord> moves;
};

// ---------------------------------------------------------------------------
// Simulate one oh game
// ---------------------------------------------------------------------------

struct OHGameResult {
    double score;
    bool   clicked_chest;
    int    clicks_issued;   // every click issued: budget + free spP/spD→spP + invalid
};

static OHGameResult run_oh_game(
    const OHBoard& board,
    const Dist&    dark_dist,
    StrategyBridge& strategy,
    std::mt19937_64& rng,
    uint64_t       game_seed,
    GameTrace*     trace = nullptr)
{
    OHColor slot_colors[N_SLOTS];
    memcpy(slot_colors, board.slot_colors, sizeof(slot_colors));

    // Full 25-cell board passed to strategy each turn.
    // Initially: all cells start as (color="spU", clicked=false).
    // The 10 pre-revealed cells get their real color but clicked=false
    // (they are visible but not disabled — the strategy can click them).
    std::array<Cell, N_CELLS> game_board;
    for (int i = 0; i < N_CELLS; ++i) {
        game_board[i].row     = static_cast<int8_t>(idx_to_row(i));
        game_board[i].col     = static_cast<int8_t>(idx_to_col(i));
        game_board[i].color   = "spU";
        game_board[i].clicked = false;
    }
    // Set real colors for the 10 initially-visible cells
    for (int i = 0; i < N_SLOTS; ++i) {
        if (board.revealed[i]) {
            game_board[i].color = oh_color_name(slot_colors[i]);
            // clicked stays false — visible but not spent
        }
    }

    double score         = 0.0;
    bool   clicked_chest = false;
    int    clicks_left   = MAX_CLICKS;
    int    clicks_issued = 0;
    int    move_num      = 0;

    // Tower level = number of initially-revealed cells (exposed to the
    // strategy via init_game_payload meta as "n_revealed").
    int n_revealed = 0;
    for (int i = 0; i < N_SLOTS; ++i)
        if (board.revealed[i]) ++n_revealed;

    std::string meta = "{\"clicks_left\":" + std::to_string(clicks_left)
                     + ",\"max_clicks\":" + std::to_string(MAX_CLICKS)
                     + ",\"game_seed\":"  + std::to_string(game_seed)
                     + ",\"n_revealed\":" + std::to_string(n_revealed) + "}";
    strategy.init_game_payload(meta);

    // do_reveal: passively reveals a cell (sets color, does NOT set clicked)
    auto do_reveal = [&](int idx) {
        if (idx < 0 || idx >= N_SLOTS || game_board[idx].color != "spU") return;
        game_board[idx].color = oh_color_name(slot_colors[idx]);
        // clicked stays false — passive reveal does not disable the cell
    };

    // Reveal N random covered cells
    auto reveal_n_covered = [&](int n) {
        std::vector<int> covered;
        for (int i = 0; i < N_SLOTS; ++i)
            if (game_board[i].color == "spU") covered.push_back(i);
        std::shuffle(covered.begin(), covered.end(), rng);
        int cnt = std::min(n, (int)covered.size());
        for (int k = 0; k < cnt; ++k) do_reveal(covered[k]);
    };

    while (clicks_left > 0) {
        meta = "{\"clicks_left\":" + std::to_string(clicks_left)
             + ",\"max_clicks\":" + std::to_string(MAX_CLICKS) + "}";
        int clicks_before = clicks_left;

        std::vector<Cell> board_vec(game_board.begin(), game_board.end());
        Click c = strategy.next_click(board_vec, meta);

        ++clicks_issued;   // every issued click counts (paid + free + invalid), matching ot/oq
        int idx = rc_to_idx(c.row, c.col);
        if (idx < 0 || idx >= N_SLOTS || game_board[idx].clicked) {
            --clicks_left;
            continue;
        }
        game_board[idx].clicked = true;

        OHColor color = slot_colors[idx];
        bool is_free  = false;
        double delta  = 0.0;
        std::string color_reported;

    handle_click:
        switch (color) {
            case OH_SPP:
                // Purple: free click
                delta        = oh_base_ev(OH_SPP);
                score       += delta;
                is_free      = true;
                color_reported = "spP";
                do_reveal(idx);
                break;

            case OH_SPD: {
                // Dark: transforms stochastically
                OHColor transform = dark_dist.sample(rng);
                do_reveal(idx);  // show it revealed as dark first
                if (transform == OH_SPP) {
                    // Dark → purple: refund the click
                    delta        = oh_base_ev(OH_SPP);
                    score       += delta;
                    is_free      = true;
                    color_reported = "spD→spP";
                } else {
                    delta        = oh_base_ev(transform);
                    score       += delta;
                    color_reported = std::string("spD→") + oh_color_name(transform);
                }
                break;
            }

            case OH_SPB:
                // Blue: reveals 3 covered cells, gives its base value
                delta        = oh_base_ev(OH_SPB);
                score       += delta;
                color_reported = "spB";
                do_reveal(idx);
                reveal_n_covered(3);
                break;

            case OH_SPT:
                // Teal: reveals 1 covered cell
                delta        = oh_base_ev(OH_SPT);
                score       += delta;
                color_reported = "spT";
                do_reveal(idx);
                reveal_n_covered(1);
                break;

            case OH_CHEST:
                // Chest covered cell: high EV
                delta        = CHEST_EV;
                score       += delta;
                clicked_chest = true;
                color_reported = "chest";
                do_reveal(idx);
                break;

            case OH_SPU:
                // Covered cell — true color was pre-assigned in make_oh_board.
                // slot_colors[idx] already holds the real color; just jump to handle it.
                color = slot_colors[idx];
                goto handle_click;

            default:
                // Flat: spG spY spL spO spR spW
                delta        = oh_base_ev(color);
                score       += delta;
                color_reported = oh_color_name(color);
                do_reveal(idx);
                break;
        }

        ++move_num;
        if (trace) {
            MoveRecord mr;
            mr.move_num           = move_num;
            mr.row                = c.row;
            mr.col                = c.col;
            mr.color              = color_reported;
            mr.sp_delta           = delta;
            mr.running_score      = score;
            mr.clicks_left_before = clicks_before;
            mr.is_free            = is_free;
            trace->moves.push_back(mr);
        }

        if (!is_free) --clicks_left;
    }

    return {score, clicked_chest, clicks_issued};
}

// ---------------------------------------------------------------------------
// JSON helpers for trace output
// ---------------------------------------------------------------------------

static void escape_json_string(const std::string& s, char* buf, size_t bufsz) {
    size_t out = 0;
    for (char ch : s) {
        if (out + 4 >= bufsz) break;
        if (ch == '"' || ch == '\\') buf[out++] = '\\';
        buf[out++] = ch;
    }
    buf[out] = '\0';
}

static void print_trace_json(const std::vector<GameTrace>& traces) {
    printf("TRACE_JSON: [");
    for (size_t gi = 0; gi < traces.size(); ++gi) {
        const auto& t = traces[gi];
        if (gi > 0) printf(",");
        printf("{\"game_index\":%d,\"game_seed\":%llu,\"n_revealed\":%d,\"score\":%.1f,"
               "\"has_chest\":%s,\"initial_board\":[",
               t.game_index,
               (unsigned long long)t.game_seed,
               t.n_revealed,
               t.score,
               t.has_chest ? "true" : "false");
        for (int i = 0; i < N_SLOTS; ++i) {
            if (i > 0) printf(",");
            printf("\"%s\"", t.initial_board[i].c_str());
        }
        printf("],\"actual_board\":[");
        for (int i = 0; i < N_SLOTS; ++i) {
            if (i > 0) printf(",");
            printf("\"%s\"", t.actual_board[i].c_str());
        }
        printf("],\"moves\":[");
        for (size_t mi = 0; mi < t.moves.size(); ++mi) {
            const auto& m = t.moves[mi];
            if (mi > 0) printf(",");
            char cbuf[64];
            escape_json_string(m.color, cbuf, sizeof(cbuf));
            printf("{\"move_num\":%d,\"row\":%d,\"col\":%d,"
                   "\"color\":\"%s\",\"sp_delta\":%.1f,\"running_score\":%.1f,"
                   "\"meta\":{\"clicks_left\":%d,\"max_clicks\":%d},"
                   "\"free\":%s}",
                   m.move_num, m.row, m.col,
                   cbuf, m.sp_delta, m.running_score,
                   m.clicks_left_before, MAX_CLICKS,
                   m.is_free ? "true" : "false");
        }
        printf("]}");
    }
    printf("]\n");
    fflush(stdout);
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------

int main(int argc, char* argv[]) {
    setvbuf(stdout, nullptr, _IOLBF, 0);  // line-buffer stdout so progress streams through pipes
    std::string strategy_path;
    std::string appearance_stats_path = std::string(REPO_ROOT) + "/boards/oh_appearance_stats.json";
    std::string dark_stats_path       = std::string(REPO_ROOT) + "/boards/oh_dark_stats.json";
    uint64_t    n_games               = 1000000;
    uint64_t    seed                  = 42;
    int         n_threads             = 1;
#ifdef _OPENMP
    n_threads = omp_get_max_threads();
#endif
    int trace_n = 0;
    std::string level_arg = "all";   // tower level: "all" → 1..10, or a single level 1..10

    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--strategy") && i + 1 < argc)  strategy_path  = argv[++i];
        else if (!strcmp(argv[i], "--games")         && i + 1 < argc)  n_games    = strtoull(argv[++i], nullptr, 10);
        else if (!strcmp(argv[i], "--seed")          && i + 1 < argc)  seed       = strtoull(argv[++i], nullptr, 10);
        else if (!strcmp(argv[i], "--level")         && i + 1 < argc)  level_arg  = argv[++i];
        else if (!strcmp(argv[i], "--threads")       && i + 1 < argc)  n_threads  = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--appearance-stats") && i + 1 < argc) appearance_stats_path = argv[++i];
        else if (!strcmp(argv[i], "--dark-stats")    && i + 1 < argc)  dark_stats_path = argv[++i];
        else if (!strcmp(argv[i], "--trace")         && i + 1 < argc)  trace_n    = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--boards-dir")    && i + 1 < argc) {
            std::string bdir = argv[++i];
            appearance_stats_path = bdir + "/oh_appearance_stats.json";
            dark_stats_path       = bdir + "/oh_dark_stats.json";
        }
    }
    if (strategy_path.empty()) {
        fprintf(stderr, "Usage: evaluate_oh --strategy <path> [--games N] [--seed S] [--threads N]\n"
                        "                   [--level 1-10|all] [--appearance-stats path] [--dark-stats path]\n"
                        "                   [--trace N]  (trace mode requires a single --level)\n");
        return 1;
    }

    // Resolve tower levels to evaluate
    std::vector<int> levels;
    if (level_arg == "all") {
        for (int L = MIN_TOWER_LEVEL; L <= MAX_TOWER_LEVEL; ++L) levels.push_back(L);
    } else {
        int L = atoi(level_arg.c_str());
        if (L < MIN_TOWER_LEVEL || L > MAX_TOWER_LEVEL) {
            fprintf(stderr, "ERROR: --level must be %d..%d or 'all' (got '%s')\n",
                    MIN_TOWER_LEVEL, MAX_TOWER_LEVEL, level_arg.c_str());
            return 1;
        }
        levels.push_back(L);
    }

    // Load appearance stats (board cell color distribution)
    print_ts(); printf("Loading appearance stats from %s ...\n", appearance_stats_path.c_str());
    fflush(stdout);
    std::string appearance_json = read_file(appearance_stats_path);
    if (appearance_json.empty()) {
        fprintf(stderr, "ERROR: cannot read %s\n", appearance_stats_path.c_str());
        return 1;
    }
    auto appearance_rates = parse_appearance_stats(appearance_json);
    // spU is excluded from board generation (it represents unknown/covered cells in source data,
    // not a real color that gets assigned to a cell).
    appearance_rates.erase("spU");

    // Load dark stats (dark cell transform distribution)
    print_ts(); printf("Loading dark stats from %s ...\n", dark_stats_path.c_str());
    fflush(stdout);
    std::string dark_json = read_file(dark_stats_path);
    if (dark_json.empty()) {
        fprintf(stderr, "ERROR: cannot read %s\n", dark_stats_path.c_str());
        return 1;
    }
    auto dark_rates = parse_distribution(dark_json);

    Dist appearance_dist, dark_dist;
    appearance_dist.build(appearance_rates);
    dark_dist.build(dark_rates);

    // Load strategy
    print_ts(); printf("Loading strategy %s ...\n", strategy_path.c_str());
    fflush(stdout);
    std::unique_ptr<StrategyBridge> bridge;
    try {
        bridge = StrategyBridge::load(strategy_path, "oh");
    } catch (const std::exception& e) {
        fprintf(stderr, "ERROR: %s\n", e.what());
        return 1;
    }

    // ------------------------------------------------------------------
    // TRACE MODE
    // ------------------------------------------------------------------
    if (trace_n > 0) {
        if (levels.size() != 1) {
            fprintf(stderr, "ERROR: --trace requires a specific --level value (%d..%d), not 'all'.\n",
                    MIN_TOWER_LEVEL, MAX_TOWER_LEVEL);
            return 1;
        }
        int level = levels[0];
        print_ts(); printf("Trace mode: sampling %d games (seed=%llu, level=%d) ...\n",
               trace_n, (unsigned long long)seed, level);
        fflush(stdout);

        bridge->init_evaluation_run();
        std::vector<GameTrace> traces;
        traces.reserve(trace_n);

        for (int gi = 0; gi < trace_n; ++gi) {
            uint64_t game_seed = seed ^ (static_cast<uint64_t>(gi) * 6364136223846793005ULL + 1442695040888963407ULL);
            std::mt19937_64 rng(game_seed);
            OHBoard board = make_oh_board(appearance_dist, rng, level);

            GameTrace gt;
            gt.game_index = gi;
            gt.game_seed  = game_seed;
            gt.n_revealed = level;
            gt.has_chest  = board.has_chest;
            // Build initial board: revealed cells show color, covered show "?"
            // actual_board reveals the true color of every cell
            for (int i = 0; i < N_SLOTS; ++i) {
                gt.actual_board[i]  = oh_color_name(board.slot_colors[i]);
                gt.initial_board[i] = board.revealed[i]
                    ? gt.actual_board[i] : "?";
            }

            auto result = run_oh_game(board, dark_dist, *bridge, rng, game_seed, &gt);
            gt.score = result.score;
            traces.push_back(std::move(gt));
        }

        print_trace_json(traces);
        return 0;
    }

    // ------------------------------------------------------------------
    // NORMAL EVALUATION MODE
    // ------------------------------------------------------------------
    uint64_t total_games = n_games * static_cast<uint64_t>(levels.size());
    print_ts(); printf("Strategy loaded. Running %llu games per level (seed=%llu, threads=%d, levels %d..%d) ...\n",
           (unsigned long long)n_games, (unsigned long long)seed, n_threads,
           levels.front(), levels.back());
    fflush(stdout);

    // Per-thread strategy bridges and state (each thread needs its own instance)
    std::vector<std::unique_ptr<StrategyBridge>> bridges(n_threads);
    bridges[0] = std::move(bridge);
    for (int t = 1; t < n_threads; ++t)
        bridges[t] = StrategyBridge::load(strategy_path, "oh");

    auto t_init0 = std::chrono::steady_clock::now();
    for (int t = 0; t < n_threads; ++t)
        bridges[t]->init_evaluation_run();
    double init_run_elapsed = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - t_init0).count();

    // Per-level merged stats
    struct OHLevelStats {
        int      n_revealed;
        uint64_t n_games;
        double   ev, stdev;
        double   ev_no_chest, stdev_no_chest;
        double   oc_rate;
        double   avg_clicks, stdev_clicks;
    };
    std::vector<OHLevelStats> level_stats;
    level_stats.reserve(levels.size());

    std::atomic<uint64_t> done_count(0);
    ProgressReporter prog(total_games, std::max<uint64_t>(10000, total_games / 100));

    // Release the GIL so OpenMP threads can each re-acquire it via PyGILState_Ensure
    PyThreadState* _tstate = Py_IsInitialized() ? PyEval_SaveThread() : nullptr;

#ifdef _OPENMP
    omp_set_num_threads(n_threads);
#endif

    for (int level : levels) {
        // Per-thread accumulators (reset for each level)
        std::vector<Welford>  ev_acc(n_threads);
        std::vector<Welford>  ev_no_chest_acc(n_threads);  // score excluding chest cell value
        std::vector<Welford>  clicks_acc(n_threads);       // clicks issued per game
        std::vector<uint64_t> chest_clicked_count(n_threads, 0);

#ifdef _OPENMP
        #pragma omp parallel for schedule(dynamic, 1024)
#endif
        for (int64_t g = 0; g < static_cast<int64_t>(n_games); ++g) {
#ifdef _OPENMP
            int tid = omp_get_thread_num();
#else
            int tid = 0;
#endif
            // Each game uses a unique seed derived from the master seed and its
            // per-level game index, ensuring deterministic results for the same
            // (seed, n_games) regardless of thread count or scheduling.  Level 10
            // therefore produces bit-identical results to the pre-tower binary.
            uint64_t game_seed = seed ^ (static_cast<uint64_t>(g) * 6364136223846793005ULL + 1442695040888963407ULL);
            std::mt19937_64 rng(game_seed);
            OHBoard board = make_oh_board(appearance_dist, rng, level);
            // game_seed is forwarded into run_oh_game → init_game_payload meta so strategies can
            // seed their own RNG deterministically, producing identical results across runs.
            OHGameResult result{};
            try {
                result = run_oh_game(board, dark_dist, *bridges[tid], rng, game_seed);
            } catch (const std::exception& e) {
                fprintf(stderr, "\nERROR on level %d game %lld (seed=%llu): %s\n",
                        level, (long long)g, (unsigned long long)game_seed, e.what());
                exit(1);
            }
            if (result.clicked_chest) ++chest_clicked_count[tid];
            ev_acc[tid].update(result.score);
            double score_no_chest = result.score - (result.clicked_chest ? CHEST_EV : 0.0);
            ev_no_chest_acc[tid].update(score_no_chest);
            clicks_acc[tid].update(static_cast<double>(result.clicks_issued));

            uint64_t d = done_count.fetch_add(1) + 1;
            if (d % prog.interval == 0)
                prog.report(d, ev_acc[tid].mean);
        }

        // Merge per-thread accumulators (Chan's parallel Welford)
        auto merge_acc = [&n_threads](const std::vector<Welford>& acc,
                                      double& mean_out, double& M2_out, uint64_t& count_out) {
            mean_out = 0.0; M2_out = 0.0; count_out = 0;
            for (int t = 0; t < n_threads; ++t) {
                uint64_t nb = acc[t].count;
                if (nb == 0) continue;
                if (count_out == 0) {
                    mean_out = acc[t].mean; M2_out = acc[t].M2; count_out = nb;
                    continue;
                }
                double delta = acc[t].mean - mean_out;
                uint64_t nc  = count_out + nb;
                mean_out += delta * static_cast<double>(nb) / static_cast<double>(nc);
                M2_out   += acc[t].M2 + delta * delta
                            * static_cast<double>(count_out)
                            * static_cast<double>(nb) / static_cast<double>(nc);
                count_out = nc;
            }
        };
        double mean_total = 0.0, M2_total = 0.0;
        double mean_no_chest = 0.0, M2_no_chest = 0.0;
        double clicks_mean = 0.0, clicks_M2 = 0.0;
        uint64_t count_total = 0, clicks_count = 0;
        uint64_t total_chest_clicks = 0;
        merge_acc(ev_acc, mean_total, M2_total, count_total);
        merge_acc(ev_no_chest_acc, mean_no_chest, M2_no_chest, count_total);
        merge_acc(clicks_acc, clicks_mean, clicks_M2, clicks_count);
        for (int t = 0; t < n_threads; ++t)
            total_chest_clicks += chest_clicked_count[t];

        auto stdev_of = [](double M2, uint64_t n) {
            return n > 1 ? std::sqrt(M2 / static_cast<double>(n - 1)) : 0.0;
        };

        OHLevelStats st{};
        st.n_revealed       = level;
        st.n_games          = count_total;
        st.ev               = mean_total;
        st.stdev            = stdev_of(M2_total, count_total);
        st.ev_no_chest      = mean_no_chest;
        st.stdev_no_chest   = stdev_of(M2_no_chest, count_total);
        st.oc_rate          = count_total > 0
                              ? static_cast<double>(total_chest_clicks) / static_cast<double>(count_total) : 0.0;
        st.avg_clicks       = clicks_mean;
        st.stdev_clicks     = stdev_of(clicks_M2, clicks_count);
        level_stats.push_back(st);
    }

    // Re-acquire the GIL on the main thread
    if (_tstate) PyEval_RestoreThread(_tstate);

    prog.done(level_stats.back().ev);

    // Headline stats = the highest evaluated tower level (10 by default).
    const OHLevelStats& head = level_stats.back();
    printf("\nRESULT_JSON: {\"game\":\"oh\","
           "\"strategy\":\"%s\","
           "\"n_games\":%llu,"
           "\"seed\":%llu,"
           "\"ev\":%.4f,"
           "\"stdev\":%.4f,"
           "\"ev_no_chest\":%.4f,"
           "\"stdev_no_chest\":%.4f,"
           "\"oc_rate\":%.4f,"
           "\"avg_clicks\":%.4f,"
           "\"stdev_clicks\":%.4f,"
           "\"init_run_elapsed_s\":%.4f,"
           "\"levels\":[",
           strategy_path.c_str(),
           (unsigned long long)head.n_games,
           (unsigned long long)seed,
           head.ev,
           head.stdev,
           head.ev_no_chest,
           head.stdev_no_chest,
           head.oc_rate,
           head.avg_clicks,
           head.stdev_clicks,
           init_run_elapsed);
    for (size_t i = 0; i < level_stats.size(); ++i) {
        const OHLevelStats& s = level_stats[i];
        printf("%s{\"n_revealed\":%d,\"n_games\":%llu,"
               "\"ev\":%.4f,\"stdev\":%.4f,"
               "\"ev_no_chest\":%.4f,\"stdev_no_chest\":%.4f,"
               "\"oc_rate\":%.4f,"
               "\"avg_clicks\":%.4f,\"stdev_clicks\":%.4f}",
               i > 0 ? "," : "",
               s.n_revealed,
               (unsigned long long)s.n_games,
               s.ev,
               s.stdev,
               s.ev_no_chest,
               s.stdev_no_chest,
               s.oc_rate,
               s.avg_clicks,
               s.stdev_clicks);
    }
    printf("]}\n");
    fflush(stdout);
    return 0;
}
