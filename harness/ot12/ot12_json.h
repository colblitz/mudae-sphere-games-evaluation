/*
 * ot12_json.h -- minimal JSON reader/writer helpers for the ot12 library (no third-party dependency).
 * Parses the generated ot12_model.json and the small spec/counts inputs. Numbers are doubles.
 */
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ot12 {

struct Json {
    enum Type { NUL, BOOL, NUM, STR, ARR, OBJ } t = NUL;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Json> a;
    std::vector<std::pair<std::string, Json>> o;

    bool has(const std::string& k) const {
        for (const auto& kv : o) if (kv.first == k) return true;
        return false;
    }
    const Json& at(const std::string& k) const {
        for (const auto& kv : o) if (kv.first == k) return kv.second;
        throw std::runtime_error("json: missing key '" + k + "'");
    }
    const Json& operator[](size_t i) const { return a.at(i); }
    size_t size() const { return t == ARR ? a.size() : o.size(); }
    double num() const {
        if (t != NUM) throw std::runtime_error("json: expected number");
        return n;
    }
    int64_t i64() const { return (int64_t)num(); }
    const std::string& str() const {
        if (t != STR) throw std::runtime_error("json: expected string");
        return s;
    }
};

namespace json_detail {
struct Parser {
    const std::string& src;
    size_t i = 0;
    explicit Parser(const std::string& s) : src(s) {}
    [[noreturn]] void fail(const char* msg) const {
        throw std::runtime_error(std::string("json parse error at byte ") + std::to_string(i) + ": " + msg);
    }
    void ws() { while (i < src.size() && (src[i] == ' ' || src[i] == '\n' || src[i] == '\t' || src[i] == '\r')) ++i; }
    bool lit(const char* w) {
        size_t n = std::char_traits<char>::length(w);
        if (src.compare(i, n, w) == 0) { i += n; return true; }
        return false;
    }
    std::string string_body() {
        std::string out;
        ++i;  // opening quote
        while (i < src.size() && src[i] != '"') {
            char c = src[i++];
            if (c != '\\') { out += c; continue; }
            if (i >= src.size()) fail("bad escape");
            char e = src[i++];
            switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    if (i + 4 > src.size()) fail("bad \\u escape");
                    unsigned cp = (unsigned)std::strtoul(src.substr(i, 4).c_str(), nullptr, 16);
                    i += 4;
                    if (cp < 0x80) out += (char)cp;
                    else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
                    else { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
                    break;
                }
                default: out += e;
            }
        }
        if (i >= src.size()) fail("unterminated string");
        ++i;
        return out;
    }
    Json value() {
        ws();
        if (i >= src.size()) fail("unexpected end");
        Json j;
        char c = src[i];
        if (c == '{') {
            j.t = Json::OBJ;
            ++i; ws();
            if (src[i] == '}') { ++i; return j; }
            for (;;) {
                ws();
                if (src[i] != '"') fail("expected key");
                std::string k = string_body();
                ws();
                if (src[i] != ':') fail("expected ':'");
                ++i;
                j.o.emplace_back(std::move(k), value());
                ws();
                if (src[i] == ',') { ++i; continue; }
                if (src[i] == '}') { ++i; break; }
                fail("expected ',' or '}'");
            }
        } else if (c == '[') {
            j.t = Json::ARR;
            ++i; ws();
            if (src[i] == ']') { ++i; return j; }
            for (;;) {
                j.a.push_back(value());
                ws();
                if (src[i] == ',') { ++i; continue; }
                if (src[i] == ']') { ++i; break; }
                fail("expected ',' or ']'");
            }
        } else if (c == '"') {
            j.t = Json::STR;
            j.s = string_body();
        } else if (lit("true")) { j.t = Json::BOOL; j.b = true; }
        else if (lit("false")) { j.t = Json::BOOL; j.b = false; }
        else if (lit("null")) { j.t = Json::NUL; }
        else {
            char* end = nullptr;
            j.n = std::strtod(src.c_str() + i, &end);
            if (end == src.c_str() + i) fail("unexpected token");
            i = (size_t)(end - src.c_str());
            j.t = Json::NUM;
        }
        return j;
    }
};
}  // namespace json_detail

inline Json json_parse(const std::string& text) {
    json_detail::Parser p(text);
    Json j = p.value();
    p.ws();
    if (p.i != text.size()) p.fail("trailing characters");
    return j;
}

inline Json json_load(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + path);
    std::stringstream ss;
    ss << f.rdbuf();
    return json_parse(ss.str());
}

inline std::string json_quote(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out + "\"";
}

inline std::string json_num(double v) {
    char buf[40];
    std::snprintf(buf, sizeof buf, "%.17g", v);
    return buf;
}

}  // namespace ot12
