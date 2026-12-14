/*
 * ot12_generate.cpp -- trace (ot) v12 model generator (plan docs/ot_v12_plan.md sections 3 and 6.1).
 *
 * Enumerates every layout the real generator can produce (ships placed teal, green, yellow, orange, then the k
 * variable pairs, each uniform over its allowed free placements), computes the exact layout probability and writes
 *   <out-dir>/ot12_boards_{6..9}.bin   layouts + float64 probabilities (format: ot12_model.h)
 *   <out-dir>/ot12_model.json          model constants, placements, colour sets, support, weight sums, hashes
 * The run is rejected (non-zero exit, nothing published) unless the placement counts, supports, weight sums
 * and the golden P(blue) grid of the spec match. Output is deterministic (independent of --threads).
 *
 * Usage:
 *   ot12_generate --spec scripts/ot12/ot12_spec.json --counts data/ot12_colour_counts.json --out-dir data/ot12
 *                 [--modes 6,7,8,9] [--threads N]
 */

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <thread>
#include <vector>

#include "ot12/ot12_json.h"
#include "ot12/ot12_model.h"
#include "ot12/ot12_sha256.h"
#if defined(__has_include) && __has_include("script_log.h")
#include "script_log.h"
#else  // vendored into a repo without script_log.h (eval repo): plain stdout
#define tprintf(...) std::printf(__VA_ARGS__)
static void log_init(const char*) {}
static void log_last_modified(const char*) {}
#endif

using namespace ot12;

namespace {

struct Chunk {
    std::vector<int32_t> masks;
    std::vector<double> w;
    long double sum = 0, sum2 = 0, ent = 0;
    double wmin = 1e300, wmax = 0;
    long double pblue[CELLS] = {0};
};

struct Ctx {
    std::vector<int32_t> P[5];     // allowed placements by length (index = length)
    std::vector<uint8_t> free2;    // free2[union] = number of allowed pairs disjoint from union
};

int count_free(const std::vector<int32_t>& ps, int32_t used) {
    int n = 0;
    for (int32_t p : ps) n += (p & used) == 0;
    return n;
}

struct Walker {
    const Ctx& cx;
    int k;
    Chunk& out;
    double base;  // 1 / (nT nG nY nO)
    int32_t u;    // union of fixed ships
    int32_t fixed[4];
    std::vector<int32_t> freep;
    int32_t pick[4];

    void leaf() {
        // g[S] = sum over orders of the pairs in S placed first of prod 1/n_pair
        double g[16];
        int32_t U[16];
        U[0] = 0;
        g[0] = 1.0;
        int full = (1 << k) - 1;
        for (int S = 1; S <= full; ++S) {
            int low = __builtin_ctz(S);
            U[S] = U[S & (S - 1)] | pick[low];
            double acc = 0;
            for (int i = 0; i < k; ++i) {
                if (!(S >> i & 1)) continue;
                int R = S & ~(1 << i);
                acc += g[R] / cx.free2[(uint32_t)(u | U[R])];
            }
            g[S] = acc;
        }
        double w = base * g[full];
        for (int i = 0; i < 4; ++i) out.masks.push_back(fixed[i]);
        for (int i = 0; i < k; ++i) out.masks.push_back(pick[i]);
        out.w.push_back(w);
        out.sum += w;
        out.sum2 += (long double)w * w;
        out.ent -= (long double)w * std::log2((long double)w);
        if (w < out.wmin) out.wmin = w;
        if (w > out.wmax) out.wmax = w;
        int32_t all = u | U[full];
        for (int c = 0; c < CELLS; ++c) if (!(all >> c & 1)) out.pblue[c] += w;
    }

    void rec(int depth, size_t start, int32_t used) {
        if (depth == k) { leaf(); return; }
        for (size_t i = start; i < freep.size(); ++i) {
            if (freep[i] & used) continue;
            pick[depth] = freep[i];
            rec(depth + 1, i + 1, used | freep[i]);
        }
    }
};

void do_chunk(const Ctx& cx, int k, size_t ti, size_t gi, Chunk& out) {
    int32_t T = cx.P[4][ti], G = cx.P[3][gi];
    if (T & G) return;
    int nT = (int)cx.P[4].size();
    int nG = count_free(cx.P[3], T);
    int32_t TG = T | G;
    int nY = count_free(cx.P[3], TG);
    Walker wk{cx, k, out, 0, 0, {0, 0, 0, 0}, {}, {0, 0, 0, 0}};
    for (int32_t Y : cx.P[3]) {
        if (Y & TG) continue;
        int32_t TGY = TG | Y;
        int nO = count_free(cx.P[2], TGY);
        for (int32_t O : cx.P[2]) {
            if (O & TGY) continue;
            wk.u = TGY | O;
            wk.fixed[0] = T; wk.fixed[1] = G; wk.fixed[2] = Y; wk.fixed[3] = O;
            wk.base = 1.0 / ((double)nT * nG * nY * nO);
            wk.freep.clear();
            for (int32_t p : cx.P[2]) if (!(p & wk.u)) wk.freep.push_back(p);
            wk.rec(0, 0, 0);
        }
    }
}

std::string now_iso() {
    std::time_t t = std::time(nullptr);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&t));
    return buf;
}

std::string arr_i(const std::vector<int32_t>& v) {
    std::string s = "[";
    for (size_t i = 0; i < v.size(); ++i) s += (i ? ", " : "") + std::to_string(v[i]);
    return s + "]";
}

[[noreturn]] void die(const std::string& msg) {
    tprintf("ERROR: %s\n", msg.c_str());
    std::exit(1);
}

}  // namespace

int main(int argc, char** argv) {
    log_init("ot12_generate");
    log_last_modified(__FILE__);
    std::string spec_path = "scripts/ot12/ot12_spec.json", counts_path = "data/ot12_colour_counts.json", out_dir = "data/ot12";
    std::vector<int> modes = {6, 7, 8, 9};
    int threads = (int)std::thread::hardware_concurrency();
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { if (i + 1 >= argc) die("missing value for " + a); return argv[++i]; };
        if (a == "--spec") spec_path = next();
        else if (a == "--counts") counts_path = next();
        else if (a == "--out-dir") out_dir = next();
        else if (a == "--threads") threads = std::atoi(next().c_str());
        else if (a == "--modes") {
            modes.clear();
            std::string s = next();
            for (size_t p = 0; p < s.size(); p += 2) modes.push_back(s[p] - '0');
        } else die("unknown argument " + a);
    }
    if (threads < 1) threads = 1;

    Json spec, counts;
    try { spec = json_load(spec_path); counts = json_load(counts_path); }
    catch (const std::exception& e) { die(e.what()); }

    Ctx cx;
    for (int L = 2; L <= 4; ++L) {
        cx.P[L] = allowed_placements(L);
        int want = (int)spec.at("placement").at("expected_counts").at(std::to_string(L)).i64();
        tprintf("allowed placements of length %d: %zu (expected %d)\n", L, cx.P[L].size(), want);
        if ((int)cx.P[L].size() != want) die("placement count mismatch");
    }

    auto t0 = std::chrono::steady_clock::now();
    auto elapsed = [&]() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };

    cx.free2.assign((size_t)1 << CELLS, 0);
    {
        std::atomic<uint32_t> next(0);
        const uint32_t BLOCK = 1 << 16;
        std::vector<std::thread> ts;
        for (int t = 0; t < threads; ++t) ts.emplace_back([&]() {
            for (;;) {
                uint32_t b = next.fetch_add(BLOCK);
                if (b >= (1u << CELLS)) break;
                for (uint32_t u = b; u < b + BLOCK; ++u) cx.free2[u] = (uint8_t)count_free(cx.P[2], (int32_t)u);
            }
        });
        for (auto& t : ts) t.join();
    }
    tprintf("[%.0fs] free-pair table built\n", elapsed());

    if (std::system(("mkdir -p '" + out_dir + "'").c_str()) != 0) die("cannot create " + out_dir);

    struct ModeOut { int nc; uint32_t support; long double wsum; double raw, sum2, ent, wmin, wmax; std::vector<double> pblue; std::string file, sha; uint64_t bytes; };
    std::vector<ModeOut> outs;
    const double tol = spec.at("weight_sum_tolerance").num();

    for (int nc : modes) {
        int k = n_pairs(nc);
        int fields = n_fields(nc);
        size_t nT = cx.P[4].size(), nG = cx.P[3].size();
        std::vector<Chunk> chunks(nT * nG);
        std::atomic<size_t> next(0), done(0);
        std::atomic<uint64_t> produced(0);
        std::vector<std::thread> ts;
        for (int t = 0; t < threads; ++t) ts.emplace_back([&]() {
            for (;;) {
                size_t c = next.fetch_add(1);
                if (c >= chunks.size()) break;
                do_chunk(cx, k, c / nG, c % nG, chunks[c]);
                produced += chunks[c].w.size();
                done++;
            }
        });
        double last = elapsed();
        while (done.load() < chunks.size()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            if (elapsed() - last >= 10.0) {
                last = elapsed();
                tprintf("[%.0fs] %dc: %zu/%zu chunks, %llu layouts\n", last, nc, done.load(), chunks.size(), (unsigned long long)produced.load());
            }
        }
        for (auto& t : ts) t.join();

        ModeOut mo{nc, 0, 0, 1, 0, 0, 1e300, 0, std::vector<double>(CELLS, 0), "", "", 0};
        long double sum2 = 0, ent = 0;
        std::vector<long double> pb(CELLS, 0);
        for (auto& ch : chunks) {
            mo.support += (uint32_t)ch.w.size();
            mo.wsum += ch.sum; sum2 += ch.sum2; ent += ch.ent;
            if (!ch.w.empty()) { mo.wmin = std::min(mo.wmin, ch.wmin); mo.wmax = std::max(mo.wmax, ch.wmax); }
            for (int c = 0; c < CELLS; ++c) pb[c] += ch.pblue[c];
        }
        // Dead ends (a pair with no free placement left) make the raw sum of a mode fall short of 1; the real generator
        // must then start over, so the layout distribution is the raw one divided by its total. Only modes listed in
        // the spec's expected_raw_weight_sum may deviate, and only by the stated amount.
        mo.raw = (double)mo.wsum;
        const double r = mo.raw;
        double want_raw = 1.0;
        if (spec.has("expected_raw_weight_sum") && spec.at("expected_raw_weight_sum").has(std::to_string(nc)))
            want_raw = spec.at("expected_raw_weight_sum").at(std::to_string(nc)).num();
        if (std::fabs(r - want_raw) > tol) die("raw weight sum " + json_num(r) + " for " + std::to_string(nc) + "c, expected " + json_num(want_raw));
        for (auto& ch : chunks) for (double& w : ch.w) w /= r;
        mo.wsum /= r;
        mo.sum2 = (double)(sum2 * mo.support / ((long double)r * r));  // N * sum w^2
        mo.ent = (double)(ent / r + std::log2((long double)r));
        mo.wmin /= r; mo.wmax /= r;
        for (int c = 0; c < CELLS; ++c) mo.pblue[c] = (double)(pb[c] / (mo.wsum * r));
        tprintf("[%.0fs] %dc: support %u, raw weight sum %.12f, N*sum(w^2) %.4f, entropy %.3f bits, max/min w %.2f\n", elapsed(), nc, mo.support,
                r, mo.sum2, mo.ent, mo.wmax / mo.wmin);
        long long want = spec.at("expected").at(std::to_string(nc)).at("support").i64();
        if ((long long)mo.support != want) die("support mismatch for " + std::to_string(nc) + "c: " + std::to_string(mo.support) + " vs " + std::to_string(want));
        if (std::fabs((double)mo.wsum - 1.0) > tol) die("weight sum not 1 for " + std::to_string(nc) + "c");

        const Json& gold = spec.at("golden");
        if (nc == (int)gold.at("mode").i64()) {
            double maxdev = 0;
            for (int c = 0; c < CELLS; ++c) maxdev = std::max(maxdev, std::fabs(mo.pblue[c] - gold.at("p_blue")[c].num()));
            tprintf("golden P(blue) grid: max deviation %.5f (tolerance %.3f)\n", maxdev, gold.at("tolerance").num());
            if (maxdev > gold.at("tolerance").num()) die("golden P(blue) grid mismatch");
            const Json& st = gold.at("stats");
            double tl = st.at("tolerance").num();
            if (std::fabs(mo.sum2 - st.at("n_sum_w2").num()) > tl || std::fabs(mo.ent - st.at("entropy_bits").num()) > tl ||
                std::fabs(mo.wmax / mo.wmin - st.at("max_min_ratio").num()) > tl)
                die("golden prior statistics mismatch");
        }

        mo.file = "ot12_boards_" + std::to_string(nc) + ".bin";
        std::string path = out_dir + "/" + mo.file, tmp = path + ".tmp";
        FILE* f = std::fopen(tmp.c_str(), "wb");
        if (!f) die("cannot write " + tmp);
        uint8_t h[BOARD_HEADER_BYTES];
        board_header(h, nc, mo.support, fields);
        std::fwrite(h, 1, sizeof h, f);
        for (auto& ch : chunks) std::fwrite(ch.masks.data(), 4, ch.masks.size(), f);
        for (auto& ch : chunks) std::fwrite(ch.w.data(), 8, ch.w.size(), f);
        if (std::fclose(f) != 0) die("write failed for " + tmp);
        chunks.clear();
        chunks.shrink_to_fit();

        // Post-write validation: re-open, check header and count, recompute the weight sum, hash.
        BoardFile bf;
        std::string err;
        if (!read_board_file(tmp, bf, err)) die(err);
        long double chk = 0;
        for (double w : bf.w) chk += w;
        if (bf.n != mo.support || bf.n_colors != (uint32_t)nc || std::fabs((double)(chk - mo.wsum)) > 1e-12) die("post-write check failed for " + tmp);
        for (uint32_t i = 1; i < bf.n; ++i)
            if (!std::lexicographical_compare(bf.row(i - 1), bf.row(i - 1) + bf.fields, bf.row(i), bf.row(i) + bf.fields)) die("layouts not strictly sorted in " + tmp);
        mo.sha = sha256_file(tmp);
        mo.bytes = BOARD_HEADER_BYTES + (uint64_t)bf.n * bf.fields * 4 + (uint64_t)bf.n * 8;
        if (std::rename(tmp.c_str(), path.c_str()) != 0) die("rename failed for " + tmp);
        tprintf("[%.0fs] %dc: wrote %s (%llu bytes, sha256 %s)\n", elapsed(), nc, path.c_str(), (unsigned long long)mo.bytes, mo.sha.c_str());
        outs.push_back(mo);
    }

    // Colour sets (counts -> probabilities), validated against the mode.
    std::string js = "{\n \"version\": 1,\n \"generated_at\": " + json_quote(now_iso()) + ",\n";
    js += " \"partial\": " + std::string(modes.size() == 4 ? "false" : "true") + ",\n";
    js += " \"source\": {";
    {
        const Json& src = counts.at("source");
        bool first = true;
        for (const auto& kv : src.o) {
            js += std::string(first ? "" : ", ") + json_quote(kv.first) + ": ";
            const Json& v = kv.second;
            if (v.t == Json::STR) js += json_quote(v.s);
            else if (v.t == Json::NUM) js += json_num(v.n);
            else if (v.t == Json::NUL) js += "null";
            else {
                js += "{";
                bool f2 = true;
                for (const auto& kv2 : v.o) { js += std::string(f2 ? "" : ", ") + json_quote(kv2.first) + ": " + json_num(kv2.second.num()); f2 = false; }
                js += "}";
            }
            first = false;
        }
    }
    js += "},\n \"placement\": {\"rule\": " + json_quote(spec.at("placement").at("rule").str()) + ", \"counts\": {";
    for (int L = 2; L <= 4; ++L) js += (L > 2 ? ", \"" : "\"") + std::to_string(L) + "\": " + std::to_string(cx.P[L].size());
    js += "}, \"allowed\": {";
    for (int L = 2; L <= 4; ++L) js += (L > 2 ? ", \"" : "\"") + std::to_string(L) + "\": " + arr_i(cx.P[L]);
    js += "}},\n \"order\": " + json_quote(spec.at("order").str()) + ",\n";
    js += " \"ships\": [{\"name\": \"spT\", \"len\": 4}, {\"name\": \"spG\", \"len\": 3}, {\"name\": \"spY\", \"len\": 3}, {\"name\": \"spO\", \"len\": 2}, {\"name\": \"pair\", \"len\": 2}],\n";
    js += " \"colours\": [";
    for (int c = 0; c < N_CODES; ++c) js += (c ? ", " : "") + json_quote(COLOUR_NAMES[c]);
    js += "],\n \"sp\": {";
    {
        bool first = true;
        for (const auto& kv : spec.at("sp").o) { js += std::string(first ? "" : ", ") + json_quote(kv.first) + ": " + json_num(kv.second.num()); first = false; }
    }
    js += "},\n \"mode_counts\": {";
    {
        bool first = true;
        for (const auto& kv : counts.at("mode_counts").o) { js += std::string(first ? "" : ", ") + json_quote(kv.first) + ": " + json_num(kv.second.num()); first = false; }
    }
    js += "},\n \"modes\": {\n";
    for (size_t mi = 0; mi < outs.size(); ++mi) {
        const ModeOut& mo = outs[mi];
        int k = n_pairs(mo.nc);
        const Json& cs = counts.at("colour_sets").at(std::to_string(mo.nc));
        double total = 0;
        for (const auto& kv : cs.o) total += kv.second.num();
        if (total <= 0) die("no colour-set counts for " + std::to_string(mo.nc) + "c");
        std::string sets = "[";
        bool first = true;
        for (const auto& kv : cs.o) {
            std::vector<std::string> names;
            size_t p = 0;
            while (p <= kv.first.size()) {
                size_t q = kv.first.find('+', p);
                if (q == std::string::npos) q = kv.first.size();
                names.push_back(kv.first.substr(p, q - p));
                p = q + 1;
            }
            if ((int)names.size() != k) die("colour set '" + kv.first + "' has wrong size for " + std::to_string(mo.nc) + "c");
            for (const auto& nm : names) if (colour_code(nm) < COL_L) die("bad colour '" + nm + "' in colour set");
            sets += std::string(first ? "" : ", ") + "{\"colours\": [";
            for (size_t i = 0; i < names.size(); ++i) sets += (i ? ", " : "") + json_quote(names[i]);
            sets += "], \"count\": " + json_num(kv.second.num()) + ", \"p\": " + json_num(kv.second.num() / total) + "}";
            first = false;
        }
        sets += "]";
        js += "  \"" + std::to_string(mo.nc) + "\": {\"support\": " + std::to_string(mo.support) + ", \"weight_sum\": " + json_num((double)mo.wsum) + ", \"raw_weight_sum\": " + json_num(mo.raw) +
              ", \"file\": " + json_quote(mo.file) + ", \"bytes\": " + std::to_string(mo.bytes) + ", \"sha256\": " + json_quote(mo.sha) +
              ", \"stats\": {\"n_sum_w2\": " + json_num(mo.sum2) + ", \"entropy_bits\": " + json_num(mo.ent) + ", \"max_min_ratio\": " + json_num(mo.wmax / mo.wmin) +
              "},\n   \"p_blue\": [";
        for (int c = 0; c < CELLS; ++c) js += (c ? ", " : "") + json_num(mo.pblue[c]);
        js += "],\n   \"colour_sets\": " + sets + "}" + (mi + 1 < outs.size() ? "," : "") + "\n";
    }
    js += " },\n \"golden\": {\"mode\": " + std::to_string((int)spec.at("golden").at("mode").i64()) + ", \"tolerance\": " + json_num(spec.at("golden").at("tolerance").num()) + ", \"p_blue\": [";
    for (int c = 0; c < CELLS; ++c) js += (c ? ", " : "") + json_num(spec.at("golden").at("p_blue")[c].num());
    js += "]}\n}\n";
    std::string mpath = out_dir + "/ot12_model.json";
    FILE* f = std::fopen((mpath + ".tmp").c_str(), "w");
    if (!f) die("cannot write model json");
    std::fputs(js.c_str(), f);
    std::fclose(f);
    Model m;
    std::string err;
    if (!load_model(mpath + ".tmp", m, err)) die("model json does not reload: " + err);
    std::rename((mpath + ".tmp").c_str(), mpath.c_str());
    tprintf("[%.0fs] wrote %s\n", elapsed(), mpath.c_str());
    return 0;
}
