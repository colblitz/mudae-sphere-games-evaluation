/**
 * ot12_bridge.h — adapts strategy plug-ins (StrategyBridge) to the ot12 evaluator library (harness/ot12/).
 *
 * Shared by evaluate_ot_treewalk (exact) and evaluate_ot (Monte Carlo / replay / trace):
 *   BridgePolicy        one strategy instance as an ot12::Policy (board/meta/sv in the strategy interface format)
 *   legacy_population   old boards/ot_boards_N.bin.lzma indexed as before, each board carrying its true probability
 */

#pragma once

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "board_io.h"
#include "ot12/ot12_eval.h"
#include "strategy_bridge.h"
#include "types.h"

namespace sphere {

inline const char* ot12_color_name(int code) {
    return code == ot12::BLUE ? "spB" : ot12::COLOUR_NAMES[code];
}

struct TraceMove {
    int move_num = 0, row = 0, col = 0, ships_before = 0, blues_before = 0;
    std::string color;
    double sp_delta = 0, running_score = 0;
    bool is_free = false;
};

struct TraceGame {
    int index = 0, n_colors = 0;
    double score = 0;
    std::vector<std::string> var_colors;  // variable colours present on the board
    std::vector<std::string> actual_board;
    std::vector<TraceMove> moves;
};

class BridgePolicy : public ot12::Policy {
public:
    static constexpr int OT_BASE_CLICKS = 4;

    BridgePolicy(const std::string& path, bool pass_sv) : pass_sv_(pass_sv) {
        bridge_ = StrategyBridge::load(path, "ot");
        bridge_->init_evaluation_run();
        want_sv_ = pass_sv_ && bridge_->exports_sv();
    }

    bool exports_sv() const { return bridge_->exports_sv(); }
    void set_trace(TraceGame* t) { trace_ = t; }

    void start_game(int n_colors, const uint8_t* truth) override {
        bridge_->init_game_payload("{\"n_colors\":" + std::to_string(n_colors) + ",\"ships_hit\":0,\"blues_used\":0,\"max_clicks\":" +
                                   std::to_string(OT_BASE_CLICKS) + "}");
        if (trace_) {
            trace_->n_colors = n_colors;
            trace_->score = 0;
            trace_->moves.clear();
            trace_->actual_board.assign(ot12::CELLS, "spB");
            trace_->var_colors.clear();
            for (int i = 0; i < ot12::CELLS; ++i) {
                trace_->actual_board[i] = ot12_color_name(truth[i]);
                if (truth[i] >= ot12::COL_L &&
                    std::find(trace_->var_colors.begin(), trace_->var_colors.end(), trace_->actual_board[i]) == trace_->var_colors.end())
                    trace_->var_colors.push_back(trace_->actual_board[i]);
            }
        }
    }

    void observe(int cell, int code, double sp, bool /*ended*/) override {
        if (!trace_) return;
        TraceMove m;
        m.move_num = (int)trace_->moves.size() + 1;
        m.row = cell / 5;
        m.col = cell % 5;
        m.color = ot12_color_name(code);
        m.sp_delta = sp;
        trace_->score += sp;
        m.running_score = trace_->score;
        m.ships_before = ships_before_;
        m.blues_before = blues_before_;
        m.is_free = code != ot12::BLUE;
        trace_->moves.push_back(m);
    }

    int next_click(const ot12::PolicyCtx& ctx) override {
        const ot12::Info& in = ctx.info;
        ships_before_ = in.s;
        blues_before_ = in.b();
        board_.resize(ot12::CELLS);
        for (int i = 0; i < ot12::CELLS; ++i) {
            board_[i].row = static_cast<int8_t>(i / 5);
            board_[i].col = static_cast<int8_t>(i % 5);
            board_[i].clicked = (in.revealed >> i) & 1;
            board_[i].color = in.cell[i] ? ot12_color_name(in.cell[i]) : "spU";
        }
        std::string meta = "{\"n_colors\":" + std::to_string(ctx.n_colors) + ",\"ships_hit\":" + std::to_string(in.s) +
                           ",\"blues_used\":" + std::to_string(in.b()) + ",\"max_clicks\":" + std::to_string(OT_BASE_CLICKS) +
                           ",\"last_click_idx\":" + std::to_string(ctx.last_cell) + ",\"last_click_color\":\"" +
                           (ctx.last_cell < 0 ? "" : ot12_color_name(ctx.last_code)) + "\"}";
        if (want_sv_) {
            const auto& sv = ctx.sv();
            sv_.assign(sv.begin(), sv.end());
        } else {
            sv_.clear();
        }
        Click c = bridge_->next_click(board_, meta, sv_);
        if (c.row < 0 || c.row >= GRID_SIZE || c.col < 0 || c.col >= GRID_SIZE) return -1;
        return rc_to_idx(c.row, c.col);
    }

private:
    std::unique_ptr<StrategyBridge> bridge_;
    bool pass_sv_, want_sv_ = false;
    std::vector<Cell> board_;
    std::vector<int> sv_;
    TraceGame* trace_ = nullptr;
    int ships_before_ = 0, blues_before_ = 0;
};

// Old board file -> population whose weights are the true probabilities (0 where the game cannot produce the board).
inline bool ot12_legacy_population(const std::string& path, int n_rare, const ot12::Population& truth, ot12::Population& out, std::string& err) {
    auto boards = load_ot_boards(path, n_rare);
    if (boards.empty()) { err = "could not load " + path; return false; }
    int fields = (int)truth.fields;
    int k = fields - 4;
    out.n_colors = truth.n_colors;
    out.fields = truth.fields;
    out.n = (uint32_t)boards.size();
    out.masks.resize((size_t)out.n * fields);
    out.w.assign(out.n, 0.0);
    size_t matched = 0;
    for (size_t b = 0; b < boards.size(); ++b) {
        int32_t* r = &out.masks[b * fields];
        r[0] = boards[b].teal; r[1] = boards[b].green; r[2] = boards[b].yellow; r[3] = boards[b].spo;
        for (int j = 0; j < k; ++j) r[4 + j] = boards[b].var_rare[j];
        std::sort(r + 4, r + 4 + k);
        uint32_t lo = 0, hi = truth.n;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            if (std::lexicographical_compare(truth.row(mid), truth.row(mid) + fields, r, r + fields)) lo = mid + 1; else hi = mid;
        }
        if (lo < truth.n && std::equal(r, r + fields, truth.row(lo))) {
            out.w[b] = truth.w[lo];
            ++matched;
        }
    }
    if (matched != truth.n) {
        err = "legacy board file does not contain every possible layout (" + std::to_string(matched) + " of " + std::to_string(truth.n) + ")";
        return false;
    }
    return true;
}

}  // namespace sphere
