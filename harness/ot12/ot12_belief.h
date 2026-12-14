/*
 * ot12_belief.h -- information state, colour-group belief filter and colour-set model (plan section 6.2).
 *
 * The belief is a list of surviving layout indices into a Population (weights come from the file); it is derived from
 * the info state, never from a pair's position in the board file. A cell's outcome class for a layout is one of
 *   BLUE, TEAL..ORANGE (fixed ship covers the cell), a known variable colour (the cell's pair already shows that
 *   colour), or NEW_PAIR (the cell's pair has no revealed cell yet). NEW_PAIR splits over colours with P(c | A).
 */
#pragma once

#include <cstdint>
#include <vector>

#include "ot12_model.h"

namespace ot12 {

using Population = BoardFile;  // rows: teal, green, yellow, orange, pairs ascending; w >= 0

inline constexpr int NEW_PAIR = 10;  // outcome class: pair with no revealed cell
inline constexpr int N_CLASSES = 11;  // classes 1..9 are colour codes, 10 = NEW_PAIR
inline constexpr int SHIPS_FOR_PHASE2 = 5;

// P(c | A): colour of a cell in an unrevealed pair, given the set A of variable colours already revealed.
struct SetModel {
    int k = 0;
    double p[16][4] = {{0}};  // [A bitmask over (code - 6)][c - 6]

    double p_new(unsigned A, int code) const { return p[A][code - COL_L]; }

    static SetModel from_mode(const ModeModel& mm) {
        SetModel sm;
        sm.k = mm.n_colors - 5;
        for (unsigned A = 0; A < 16; ++A) {
            int na = __builtin_popcount(A);
            if (na >= sm.k) continue;
            double den = 0, num[4] = {0, 0, 0, 0};
            for (const auto& s : mm.sets) {
                unsigned S = 0;
                for (int c : s.colours) S |= 1u << (c - COL_L);
                if ((S & A) != A) continue;
                den += s.p;
                for (int c = 0; c < 4; ++c) if (S >> c & 1) num[c] += s.p;
            }
            if (den <= 0) continue;
            for (int c = 0; c < 4; ++c)
                if (!(A >> c & 1)) sm.p[A][c] = num[c] / ((sm.k - na) * den);
        }
        return sm;
    }
};

struct Info {
    uint8_t cell[CELLS] = {0};  // colour code per cell, 0 = unrevealed
    int32_t revealed = 0;
    int32_t var_rev = 0;           // revealed cells of variable colours
    int32_t group[N_CODES] = {0};  // colour code -> revealed cells of that colour (variable colours only)
    unsigned A = 0;                // bit (code - 6) per variable colour revealed
    int s = 0;                     // ship cells revealed
    int blues = 0;                 // blue cells revealed (uncapped)
    int clicks = 0;

    int b() const { return blues > 3 ? 3 : blues; }
    bool blue_ends() const { return b() == 3 && s >= SHIPS_FOR_PHASE2; }  // a blue click now ends the game
    void reveal(int x, int code) {
        int32_t bit = 1 << x;
        cell[x] = (uint8_t)code;
        revealed |= bit;
        ++clicks;
        if (code == BLUE) {
            ++blues;
        } else {
            ++s;
            if (code >= COL_L) {
                group[code] |= bit;
                var_rev |= bit;
                A |= 1u << (code - COL_L);
            }
        }
    }
};

// Outcome class of clicking cell x for one layout row, given what is revealed.
inline int classify(const int32_t* r, int k, int x, const Info& in) {
    int32_t bit = 1 << x;
    for (int f = 0; f < FIXED_SHIPS; ++f)
        if (r[f] & bit) return TEAL + f;
    for (int j = 0; j < k; ++j) {
        int32_t pm = r[FIXED_SHIPS + j];
        if (!(pm & bit)) continue;
        if (!(pm & in.var_rev)) return NEW_PAIR;
        for (int c = COL_L; c <= COL_W; ++c)
            if (pm & in.group[c]) return c;
        return NEW_PAIR;  // unreachable for a consistent belief
    }
    return BLUE;
}

// Class of the outcome that actually happened when `code` was revealed at a cell, before the reveal updates `in`.
inline int outcome_class(const Info& in, int code) {
    if (code < COL_L) return code;
    return (in.A >> (code - COL_L) & 1) ? code : NEW_PAIR;
}

inline std::vector<uint32_t> all_indices(const Population& pop) {
    std::vector<uint32_t> v(pop.n);
    for (uint32_t i = 0; i < pop.n; ++i) v[i] = i;
    return v;
}

// Keep the layouts whose class at `cell` equals `cls`.
inline void filter_in_place(const Population& pop, std::vector<uint32_t>& sv, int cell, int cls, const Info& before) {
    size_t o = 0;
    int k = (int)pop.fields - FIXED_SHIPS;
    for (uint32_t i : sv)
        if (classify(pop.row(i), k, cell, before) == cls) sv[o++] = i;
    sv.resize(o);
}

// Mass of each outcome class for clicking `cell` over the belief `sv` (weights from the population).
struct Outcomes {
    double mass[N_CLASSES] = {0};
    double total = 0;
};

inline Outcomes outcome_masses(const Population& pop, const std::vector<uint32_t>& sv, const Info& in, int cell) {
    Outcomes o;
    int k = (int)pop.fields - FIXED_SHIPS;
    for (uint32_t i : sv) {
        double w = pop.w[i];
        o.mass[classify(pop.row(i), k, cell, in)] += w;
        o.total += w;
    }
    return o;
}

}  // namespace ot12
