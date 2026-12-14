/*
 * ot12_model.h -- trace (ot) v12 game model: placement rule, board-file IO, generated-model loader.
 *
 * The placement rule lives here (and nowhere else); every other constant (SP table, colour-set counts, expected
 * supports) comes from the generated ot12_model.json. Cells are indexed row*5 + col; bit i of a mask is cell i.
 * See docs/ot_v12_plan.md section 3 (model) and 6.1 (artifacts).
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "ot12_json.h"

namespace ot12 {

inline constexpr int CELLS = 25;
inline constexpr int FIXED_SHIPS = 4;  // teal, green, yellow, orange
inline constexpr int FIXED_LEN[FIXED_SHIPS] = {4, 3, 3, 2};
inline constexpr int PAIR_LEN = 2;
inline constexpr int MIN_COLORS = 6, MAX_COLORS = 9;

// Info-state colour codes (one byte per cell). 0 = unrevealed.
enum Colour : uint8_t { UNREVEALED = 0, BLUE = 1, TEAL = 2, GREEN = 3, YELLOW = 4, ORANGE = 5, COL_L = 6, COL_D = 7, COL_R = 8, COL_W = 9 };
inline constexpr int N_CODES = 10;
inline const char* const COLOUR_NAMES[N_CODES] = {"unrevealed", "blue", "spT", "spG", "spY", "spO", "spL", "spD", "spR", "spW"};

inline int colour_code(const std::string& name) {
    for (int i = 0; i < N_CODES; ++i) if (name == COLOUR_NAMES[i]) return i;
    return -1;
}

inline int n_pairs(int n_colors) { return n_colors - 5; }
inline int n_fields(int n_colors) { return n_colors - 1; }

// Allowed placements of a ship of length `len`: horizontal if start % 5 + len <= 5, vertical if start + 5*len <= 25.
// Sorted ascending by mask value.
inline std::vector<int32_t> allowed_placements(int len) {
    std::vector<int32_t> out;
    for (int s = 0; s < CELLS; ++s) {
        if (s % 5 + len <= 5) {
            int32_t m = 0;
            for (int i = 0; i < len; ++i) m |= 1 << (s + i);
            out.push_back(m);
        }
        if (s + 5 * len <= CELLS) {
            int32_t m = 0;
            for (int i = 0; i < len; ++i) m |= 1 << (s + 5 * i);
            out.push_back(m);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// Board file: header 32 bytes (magic "OT12BRD\0", u32 version, u32 n_colors, u32 n_layouts, u32 fields, 8 reserved),
// then n_layouts * fields little-endian int32 masks (teal, green, yellow, orange, pairs ascending), then n_layouts
// float64 probabilities (sum 1).
// ---------------------------------------------------------------------------------------------------------------
inline constexpr char BOARD_MAGIC[8] = {'O', 'T', '1', '2', 'B', 'R', 'D', '\0'};
inline constexpr uint32_t BOARD_VERSION = 1;
inline constexpr size_t BOARD_HEADER_BYTES = 32;

struct BoardFile {
    uint32_t n_colors = 0, n = 0, fields = 0;
    std::vector<int32_t> masks;  // n * fields
    std::vector<double> w;       // n
    const int32_t* row(size_t i) const { return masks.data() + i * fields; }
};

inline void board_header(uint8_t out[BOARD_HEADER_BYTES], uint32_t n_colors, uint32_t n, uint32_t fields) {
    std::memset(out, 0, BOARD_HEADER_BYTES);
    std::memcpy(out, BOARD_MAGIC, 8);
    uint32_t v[4] = {BOARD_VERSION, n_colors, n, fields};
    std::memcpy(out + 8, v, 16);
}

inline bool read_board_file(const std::string& path, BoardFile& bf, std::string& err) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { err = "cannot open " + path; return false; }
    uint8_t h[BOARD_HEADER_BYTES];
    if (std::fread(h, 1, BOARD_HEADER_BYTES, f) != BOARD_HEADER_BYTES || std::memcmp(h, BOARD_MAGIC, 8) != 0) {
        std::fclose(f); err = "bad magic in " + path; return false;
    }
    uint32_t v[4];
    std::memcpy(v, h + 8, 16);
    if (v[0] != BOARD_VERSION || v[1] < (uint32_t)MIN_COLORS || v[1] > (uint32_t)MAX_COLORS || v[3] != (uint32_t)n_fields((int)v[1])) {
        std::fclose(f); err = "unsupported header in " + path; return false;
    }
    bf.n_colors = v[1]; bf.n = v[2]; bf.fields = v[3];
    bf.masks.resize((size_t)bf.n * bf.fields);
    bf.w.resize(bf.n);
    bool ok = std::fread(bf.masks.data(), 4, bf.masks.size(), f) == bf.masks.size() &&
              std::fread(bf.w.data(), 8, bf.w.size(), f) == bf.w.size();
    int extra = std::fgetc(f);
    std::fclose(f);
    if (!ok) { err = "truncated " + path; return false; }
    if (extra != EOF) { err = "trailing bytes in " + path; return false; }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Generated model (ot12_model.json).
// ---------------------------------------------------------------------------------------------------------------
struct ColourSet {
    std::vector<int> colours;  // colour codes (6..9), ascending
    double count = 0, p = 0;
};

struct ModeModel {
    int n_colors = 0;
    uint32_t support = 0;
    double weight_sum = 0;
    std::vector<ColourSet> sets;
    std::vector<double> p_blue;  // 25, weighted prior
    std::string board_file;      // file name relative to the model directory
    std::string board_sha256;
};

struct Model {
    double sp[N_CODES] = {0};  // by colour code; sp[BLUE] = blue
    ModeModel modes[MAX_COLORS + 1];
    bool has_mode[MAX_COLORS + 1] = {false};
    std::map<int, double> mode_counts;  // real games seen per n_colors (mode mix)
    std::string dir;
};

inline bool load_model(const std::string& path, Model& m, std::string& err) {
    try {
        Json j = json_load(path);
        size_t slash = path.find_last_of('/');
        m.dir = slash == std::string::npos ? "." : path.substr(0, slash);
        const Json& sp = j.at("sp");
        for (int c = 1; c < N_CODES; ++c) m.sp[c] = sp.at(c == BLUE ? "blue" : COLOUR_NAMES[c]).num();
        if (j.has("mode_counts"))
            for (const auto& kv : j.at("mode_counts").o) m.mode_counts[std::atoi(kv.first.c_str())] = kv.second.num();
        for (const auto& kv : j.at("modes").o) {
            int nc = std::atoi(kv.first.c_str());
            if (nc < MIN_COLORS || nc > MAX_COLORS) { err = "bad mode " + kv.first; return false; }
            const Json& e = kv.second;
            ModeModel& mm = m.modes[nc];
            mm.n_colors = nc;
            mm.support = (uint32_t)e.at("support").i64();
            mm.weight_sum = e.at("weight_sum").num();
            mm.board_file = e.at("file").str();
            mm.board_sha256 = e.at("sha256").str();
            for (const auto& v : e.at("p_blue").a) mm.p_blue.push_back(v.num());
            for (const auto& s : e.at("colour_sets").a) {
                ColourSet cs;
                for (const auto& c : s.at("colours").a) cs.colours.push_back(colour_code(c.str()));
                cs.count = s.at("count").num();
                cs.p = s.at("p").num();
                mm.sets.push_back(cs);
            }
            m.has_mode[nc] = true;
        }
    } catch (const std::exception& e) {
        err = e.what();
        return false;
    }
    return true;
}

}  // namespace ot12
