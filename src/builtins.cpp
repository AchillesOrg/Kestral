#include "builtins.hpp"
#include "error.hpp"
#include "value.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <regex>
#include <sstream>
#include <thread>
#ifndef _WIN32
#include <sys/wait.h>
#endif

namespace kestral {

namespace {

std::mt19937_64& rng_engine() {
    static std::mt19937_64 gen(std::random_device{}());
    return gen;
}

void need_args(const std::string& name, const std::vector<Value>& args,
               std::size_t min_n, std::size_t max_n, int line, int col) {
    if (args.size() < min_n || args.size() > max_n) {
        throw KestralError(name + "() needs " + std::to_string(min_n) +
                               (min_n == 1 ? " value" : " values") +
                               ", got " + std::to_string(args.size()) + ".",
                           line, col);
    }
}

double need_num(const std::string& name, const Value& v, int line, int col) {
    if (!v.is_number()) {
        throw KestralError(name + "() needs a number, got " + type_name(v) + ".", line, col);
    }
    return v.as_number();
}

const std::string& need_text(const std::string& name, const Value& v, int line, int col) {
    if (!v.is_text()) {
        throw KestralError(name + "() needs text, got " + type_name(v) + ".", line, col);
    }
    return v.as_text();
}

std::vector<Value> to_iterable_items(const std::string& name, const Value& v, int line, int col) {
    if (v.is_list()) return v.as_list()->items;
    if (v.is_range()) {
        const auto& r = v.as_range();
        std::vector<Value> xs;
        long long n = r.size();
        xs.reserve(static_cast<std::size_t>(n));
        long long step = r.start <= r.end ? 1 : -1;
        for (long long i = 0; i < n; ++i) xs.emplace_back(static_cast<double>(r.start + i * step));
        return xs;
    }
    throw KestralError(name + "() needs a list or range, got " + type_name(v) + ".", line, col);
}

Value deep_copy(const Value& v) {
    if (v.is_list()) {
        auto out = std::make_shared<ListObj>();
        for (const auto& item : v.as_list()->items) out->items.push_back(deep_copy(item));
        return Value(out);
    }
    if (v.is_map()) {
        auto out = std::make_shared<MapObj>();
        for (const auto& kv : v.as_map()->entries) out->set(kv.first, deep_copy(kv.second));
        return Value(out);
    }
    return v;
}

std::string trim_ascii(const std::string& s) {
    std::size_t i = 0, j = s.size();
    while (i < j && std::isspace(static_cast<unsigned char>(s[i]))) i++;
    while (j > i && std::isspace(static_cast<unsigned char>(s[j - 1]))) j--;
    return s.substr(i, j - i);
}

/* ---- Pure C++20 JSON parser & serializer ---- */
class JsonParser {
public:
    explicit JsonParser(const std::string& src, int line, int col)
        : s_(src), ln_(line), cl_(col) {}

    Value parse_root() {
        skip_ws();
        Value v = parse_val(0);
        skip_ws();
        if (p_ != s_.size()) throw KestralError("Unexpected trailing characters in JSON.", ln_, cl_);
        return v;
    }

private:
    const std::string& s_;
    std::size_t p_ = 0;
    int ln_, cl_;

    void skip_ws() {
        while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\t' || s_[p_] == '\n' || s_[p_] == '\r')) p_++;
    }

    static void append_utf8(std::string& out, unsigned cp) {
        if (cp <= 0x7F) out.push_back(static_cast<char>(cp));
        else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }

    std::string parse_str() {
        if (p_ >= s_.size() || s_[p_] != '"') throw KestralError("Expected JSON string.", ln_, cl_);
        p_++;
        std::string out;
        while (p_ < s_.size()) {
            char c = s_[p_++];
            if (c == '"') return out;
            if (c == '\\') {
                if (p_ >= s_.size()) throw KestralError("Unterminated escape in JSON string.", ln_, cl_);
                char e = s_[p_++];
                if (e == '"') out += '"';
                else if (e == '\\') out += '\\';
                else if (e == '/') out += '/';
                else if (e == 'b') out += '\b';
                else if (e == 'f') out += '\f';
                else if (e == 'n') out += '\n';
                else if (e == 'r') out += '\r';
                else if (e == 't') out += '\t';
                else if (e == 'u') {
                    if (p_ + 4 > s_.size()) throw KestralError("Invalid \\u escape in JSON.", ln_, cl_);
                    unsigned cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        char hc = s_[p_++];
                        cp <<= 4;
                        if (hc >= '0' && hc <= '9') cp |= static_cast<unsigned>(hc - '0');
                        else if (hc >= 'a' && hc <= 'f') cp |= static_cast<unsigned>(hc - 'a' + 10);
                        else if (hc >= 'A' && hc <= 'F') cp |= static_cast<unsigned>(hc - 'A' + 10);
                        else throw KestralError("Invalid hex digit in \\u escape.", ln_, cl_);
                    }
                    append_utf8(out, cp);
                } else {
                    throw KestralError("Invalid escape in JSON string.", ln_, cl_);
                }
            } else {
                out.push_back(c);
            }
        }
        throw KestralError("Unterminated JSON string.", ln_, cl_);
    }

    Value parse_val(int depth) {
        if (depth > 128) throw KestralError("JSON nested too deep.", ln_, cl_);
        skip_ws();
        if (p_ >= s_.size()) throw KestralError("Unexpected end of JSON.", ln_, cl_);
        char c = s_[p_];
        if (c == '"') return Value(parse_str());
        if (c == 't' && s_.compare(p_, 4, "true") == 0) { p_ += 4; return Value(true); }
        if (c == 'f' && s_.compare(p_, 5, "false") == 0) { p_ += 5; return Value(false); }
        if (c == 'n' && s_.compare(p_, 4, "null") == 0) { p_ += 4; return Value(); }
        if (c == '[') {
            p_++;
            skip_ws();
            auto list = std::make_shared<ListObj>();
            if (p_ < s_.size() && s_[p_] == ']') { p_++; return Value(list); }
            for (;;) {
                list->items.push_back(parse_val(depth + 1));
                skip_ws();
                if (p_ < s_.size() && s_[p_] == ',') { p_++; continue; }
                if (p_ < s_.size() && s_[p_] == ']') { p_++; break; }
                throw KestralError("Expected ',' or ']' in JSON array.", ln_, cl_);
            }
            return Value(list);
        }
        if (c == '{') {
            p_++;
            skip_ws();
            auto mp = std::make_shared<MapObj>();
            if (p_ < s_.size() && s_[p_] == '}') { p_++; return Value(mp); }
            for (;;) {
                skip_ws();
                std::string k = parse_str();
                skip_ws();
                if (p_ >= s_.size() || s_[p_] != ':') throw KestralError("Expected ':' in JSON object.", ln_, cl_);
                p_++;
                mp->set(k, parse_val(depth + 1));
                skip_ws();
                if (p_ < s_.size() && s_[p_] == ',') { p_++; continue; }
                if (p_ < s_.size() && s_[p_] == '}') { p_++; break; }
                throw KestralError("Expected ',' or '}' in JSON object.", ln_, cl_);
            }
            return Value(mp);
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            std::size_t start = p_;
            if (s_[p_] == '-') p_++;
            while (p_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[p_]))) p_++;
            if (p_ < s_.size() && s_[p_] == '.') {
                p_++;
                while (p_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[p_]))) p_++;
            }
            if (p_ < s_.size() && (s_[p_] == 'e' || s_[p_] == 'E')) {
                p_++;
                if (p_ < s_.size() && (s_[p_] == '+' || s_[p_] == '-')) p_++;
                while (p_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[p_]))) p_++;
            }
            std::string num_s = s_.substr(start, p_ - start);
            char* endp = nullptr;
            double v = std::strtod(num_s.c_str(), &endp);
            if (endp == num_s.c_str() || *endp != '\0' || !std::isfinite(v)) {
                throw KestralError("Invalid JSON number.", ln_, cl_);
            }
            return Value(v);
        }
        throw KestralError("Invalid token in JSON.", ln_, cl_);
    }
};

std::string json_escape_str(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\b') out += "\\b";
        else if (c == '\f') out += "\\f";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    out += '"';
    return out;
}

std::string serialize_json(const Value& v, bool pretty, int indent, int line, int col) {
    if (v.is_nothing()) return "null";
    if (v.is_bool()) return v.as_bool() ? "true" : "false";
    if (v.is_number()) {
        if (!std::isfinite(v.as_number())) return "null";
        return tidy_number(v.as_number());
    }
    if (v.is_text()) return json_escape_str(v.as_text());
    std::string pad(static_cast<std::size_t>(indent * 2), ' ');
    std::string child_pad(static_cast<std::size_t>((indent + 1) * 2), ' ');
    if (v.is_list() || v.is_range()) {
        std::vector<Value> items = v.is_list() ? v.as_list()->items : to_iterable_items("jsonStringify", v, line, col);
        if (items.empty()) return "[]";
        std::string out = pretty ? "[\n" : "[";
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (i > 0) out += pretty ? ",\n" : ",";
            if (pretty) out += child_pad;
            out += serialize_json(items[i], pretty, indent + 1, line, col);
        }
        if (pretty) out += "\n" + pad;
        out += "]";
        return out;
    }
    if (v.is_map() || v.is_struct()) {
        const auto& entries = v.is_map() ? v.as_map()->entries : v.as_struct()->fields->entries;
        if (entries.empty()) return "{}";
        std::string out = pretty ? "{\n" : "{";
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (i > 0) out += pretty ? ",\n" : ",";
            if (pretty) out += child_pad;
            out += json_escape_str(entries[i].first);
            out += pretty ? ": " : ":";
            out += serialize_json(entries[i].second, pretty, indent + 1, line, col);
        }
        if (pretty) out += "\n" + pad;
        out += "}";
        return out;
    }
    throw KestralError("Cannot turn " + type_name(v) + " into JSON.", line, col);
}

} // namespace

void register_builtins(Interp& interp) {
    auto add = [&](const std::string& name,
                   std::function<Value(Interp&, const std::vector<Value>&, int, int)> fn) {
        auto b = std::make_shared<BuiltinObj>();
        b->name = name;
        b->fn = std::move(fn);
        interp.global_env->define(name, Value(b));
        interp.builtin_names.push_back(name);
    };

    /* ---- Input & conversion ---- */
    add("ask", [](Interp& ip, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("ask", a, 0, 1, line, col);
        std::string prompt = a.empty() ? "" : format_value(a[0], false);
        if (ip.cfg.ask_fn) return ip.cfg.ask_fn(prompt);
        if (!prompt.empty()) {
            std::cout << prompt << std::flush;
        }
        std::string ln;
        if (!std::getline(std::cin, ln)) return Value();
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        return Value(ln);
    });

    add("type", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("type", a, 1, 1, line, col);
        return Value(type_name(a[0]));
    });

    add("str", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("str", a, 1, 1, line, col);
        return Value(format_value(a[0], false));
    });

    add("num", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("num", a, 1, 1, line, col);
        if (a[0].is_number()) return a[0];
        if (a[0].is_text()) {
            std::string s = trim_ascii(a[0].as_text());
            if (s.empty()) throw KestralError("I can't turn \"\" into a number.", line, col);
            char* endp = nullptr;
            double v = std::strtod(s.c_str(), &endp);
            if (endp == s.c_str() || *endp != '\0' || !std::isfinite(v)) {
                throw KestralError("I can't turn \"" + a[0].as_text() + "\" into a number.", line, col);
            }
            return Value(v);
        }
        throw KestralError("I can't turn " + type_name(a[0]) + " into a number.", line, col);
    });

    add("int", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("int", a, 1, 1, line, col);
        double d = 0.0;
        if (a[0].is_number()) d = a[0].as_number();
        else if (a[0].is_text()) {
            std::string s = trim_ascii(a[0].as_text());
            char* endp = nullptr;
            d = std::strtod(s.c_str(), &endp);
            if (s.empty() || endp == s.c_str() || *endp != '\0' || !std::isfinite(d)) {
                throw KestralError("I can't turn \"" + a[0].as_text() + "\" into an integer.", line, col);
            }
        } else {
            throw KestralError("int() needs a number or text.", line, col);
        }
        return Value(std::trunc(d));
    });

    add("list", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("list", a, 1, 1, line, col);
        auto out = std::make_shared<ListObj>();
        if (a[0].is_range()) {
            out->items = to_iterable_items("list", a[0], line, col);
            return Value(out);
        }
        if (a[0].is_text()) {
            for (char c : a[0].as_text()) out->items.emplace_back(std::string(1, c));
            return Value(out);
        }
        if (a[0].is_map()) {
            for (const auto& kv : a[0].as_map()->entries) out->items.emplace_back(kv.first);
            return Value(out);
        }
        if (a[0].is_list()) {
            out->items = a[0].as_list()->items;
            return Value(out);
        }
        throw KestralError("list() needs a range, text, list, or map.", line, col);
    });

    add("copy", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("copy", a, 1, 1, line, col);
        return deep_copy(a[0]);
    });

    /* ---- Math ---- */
    add("abs", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("abs", a, 1, 1, line, col);
        return Value(std::abs(need_num("abs", a[0], line, col)));
    });
    add("floor", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("floor", a, 1, 1, line, col);
        return Value(std::floor(need_num("floor", a[0], line, col)));
    });
    add("ceil", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("ceil", a, 1, 1, line, col);
        return Value(std::ceil(need_num("ceil", a[0], line, col)));
    });
    add("sqrt", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("sqrt", a, 1, 1, line, col);
        double d = need_num("sqrt", a[0], line, col);
        if (d < 0.0) throw KestralError("Cannot take the square root of a negative number.", line, col);
        return Value(std::sqrt(d));
    });
    add("round", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("round", a, 1, 2, line, col);
        double x = need_num("round", a[0], line, col);
        double digits = (a.size() == 2) ? need_num("round", a[1], line, col) : 0.0;
        if (!is_whole_number(digits)) throw KestralError("round() digits must be a whole number.", line, col);
        double factor = std::pow(10.0, digits);
        double scaled = x * factor;
        double rounded = (scaled >= 0.0) ? std::floor(scaled + 0.5 + 1e-12)
                                         : std::ceil(scaled - 0.5 - 1e-12);
        double out = rounded / factor;
        if (out == 0.0) out = 0.0;
        return Value(out);
    });
    add("min", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("min", a, 1, 9999, line, col);
        std::vector<Value> pool = (a.size() == 1 && (a[0].is_list() || a[0].is_range()))
                                      ? to_iterable_items("min", a[0], line, col)
                                      : a;
        if (pool.empty()) throw KestralError("min() of an empty list.", line, col);
        double best = need_num("min", pool[0], line, col);
        for (std::size_t i = 1; i < pool.size(); ++i) best = std::min(best, need_num("min", pool[i], line, col));
        return Value(best);
    });
    add("max", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("max", a, 1, 9999, line, col);
        std::vector<Value> pool = (a.size() == 1 && (a[0].is_list() || a[0].is_range()))
                                      ? to_iterable_items("max", a[0], line, col)
                                      : a;
        if (pool.empty()) throw KestralError("max() of an empty list.", line, col);
        double best = need_num("max", pool[0], line, col);
        for (std::size_t i = 1; i < pool.size(); ++i) best = std::max(best, need_num("max", pool[i], line, col));
        return Value(best);
    });
    add("sum", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("sum", a, 1, 1, line, col);
        auto pool = to_iterable_items("sum", a[0], line, col);
        double tot = 0.0;
        for (const auto& v : pool) tot += need_num("sum", v, line, col);
        return Value(tot);
    });
    add("random", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("random", a, 0, 0, line, col);
        std::uniform_real_distribution<double> dist(0.0, 1.0);
        return Value(dist(rng_engine()));
    });
    add("randomInt", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("randomInt", a, 2, 2, line, col);
        double lo = need_num("randomInt", a[0], line, col);
        double hi = need_num("randomInt", a[1], line, col);
        if (!is_whole_number(lo) || !is_whole_number(hi)) {
            throw KestralError("randomInt() bounds must be whole numbers.", line, col);
        }
        long long l = static_cast<long long>(lo), h = static_cast<long long>(hi);
        if (l > h) throw KestralError("randomInt() low cannot be greater than high.", line, col);
        std::uniform_int_distribution<long long> dist(l, h);
        return Value(dist(rng_engine()));
    });

    /* ---- Lists, maps, ranges ---- */
    add("len", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("len", a, 1, 1, line, col);
        if (a[0].is_list()) return Value(static_cast<long long>(a[0].as_list()->items.size()));
        if (a[0].is_text()) return Value(static_cast<long long>(a[0].as_text().size()));
        if (a[0].is_map()) return Value(static_cast<long long>(a[0].as_map()->entries.size()));
        if (a[0].is_struct()) return Value(static_cast<long long>(a[0].as_struct()->fields->entries.size()));
        if (a[0].is_range()) return Value(a[0].as_range().size());
        throw KestralError("len() does not work on " + type_name(a[0]) + ".", line, col);
    });

    add("push", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("push", a, 1, 9999, line, col);
        if (!a[0].is_list()) throw KestralError("push() expects a list first.", line, col);
        auto& xs = a[0].as_list()->items;
        for (std::size_t i = 1; i < a.size(); ++i) xs.push_back(a[i]);
        return a[0];
    });

    add("pop", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("pop", a, 1, 1, line, col);
        if (!a[0].is_list()) throw KestralError("pop() expects a list.", line, col);
        auto& xs = a[0].as_list()->items;
        if (xs.empty()) throw KestralError("Cannot pop() from an empty list.", line, col);
        Value back = xs.back();
        xs.pop_back();
        return back;
    });

    add("remove", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("remove", a, 2, 2, line, col);
        if (a[0].is_list()) {
            double idx_d = need_num("remove", a[1], line, col);
            if (!is_whole_number(idx_d)) throw KestralError("remove() position must be a whole number.", line, col);
            auto& xs = a[0].as_list()->items;
            long long idx = static_cast<long long>(idx_d);
            long long n = static_cast<long long>(xs.size());
            if (idx < 0) idx += n;
            if (idx < 0 || idx >= n) throw KestralError("Position is outside this list.", line, col);
            Value val = xs[static_cast<std::size_t>(idx)];
            xs.erase(xs.begin() + static_cast<std::ptrdiff_t>(idx));
            return val;
        }
        if (a[0].is_map()) {
            std::string k = map_key_from_value(a[1], line, col);
            return a[0].as_map()->remove_key(k);
        }
        throw KestralError("remove() expects a list or map.", line, col);
    });

    add("slice", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("slice", a, 2, 3, line, col);
        double from_d = need_num("slice", a[1], line, col);
        if (!is_whole_number(from_d)) throw KestralError("slice() positions must be whole numbers.", line, col);
        long long n = a[0].is_list() ? static_cast<long long>(a[0].as_list()->items.size())
                                     : (a[0].is_text() ? static_cast<long long>(a[0].as_text().size()) : -1);
        if (n < 0) throw KestralError("slice() expects a list or text.", line, col);
        long long start = static_cast<long long>(from_d);
        if (start < 0) start += n;
        start = std::max(0LL, std::min(start, n));
        long long end = n;
        if (a.size() == 3 && !a[2].is_nothing()) {
            double to_d = need_num("slice", a[2], line, col);
            if (!is_whole_number(to_d)) throw KestralError("slice() positions must be whole numbers.", line, col);
            end = static_cast<long long>(to_d);
            if (end < 0) end += n;
            end = std::max(0LL, std::min(end, n));
        }
        if (a[0].is_list()) {
            auto out = std::make_shared<ListObj>();
            for (long long i = start; i < end; ++i) {
                out->items.push_back(a[0].as_list()->items[static_cast<std::size_t>(i)]);
            }
            return Value(out);
        }
        if (end <= start) return Value(std::string(""));
        return Value(a[0].as_text().substr(static_cast<std::size_t>(start),
                                           static_cast<std::size_t>(end - start)));
    });

    add("reverse", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("reverse", a, 1, 1, line, col);
        if (a[0].is_list()) {
            auto out = std::make_shared<ListObj>();
            out->items = a[0].as_list()->items;
            std::reverse(out->items.begin(), out->items.end());
            return Value(out);
        }
        if (a[0].is_text()) {
            std::string s = a[0].as_text();
            std::reverse(s.begin(), s.end());
            return Value(s);
        }
        throw KestralError("reverse() expects a list or text.", line, col);
    });

    add("sort", [](Interp& ip, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("sort", a, 1, 2, line, col);
        std::vector<Value> xs = to_iterable_items("sort", a[0], line, col);
        bool has_key = (a.size() == 2 && !a[1].is_nothing());
        std::vector<std::pair<Value, Value>> pairs;
        pairs.reserve(xs.size());
        for (const auto& x : xs) {
            Value k = has_key ? ip.call_value(a[1], {x}, line, col) : x;
            pairs.emplace_back(std::move(k), x);
        }
        std::stable_sort(pairs.begin(), pairs.end(), [&](const auto& pa, const auto& pb) {
            const Value& ka = pa.first;
            const Value& kb = pb.first;
            if (ka.is_number() && kb.is_number()) return ka.as_number() < kb.as_number();
            if (ka.is_text() && kb.is_text()) return ka.as_text() < kb.as_text();
            if (ka.data.index() != kb.data.index()) {
                throw KestralError("Cannot sort mixed types together.", line, col);
            }
            return format_value(ka, false) < format_value(kb, false);
        });
        auto out = std::make_shared<ListObj>();
        for (auto& p : pairs) out->items.push_back(std::move(p.second));
        return Value(out);
    });

    add("unique", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("unique", a, 1, 1, line, col);
        auto xs = to_iterable_items("unique", a[0], line, col);
        auto out = std::make_shared<ListObj>();
        for (const auto& item : xs) {
            bool dup = false;
            for (const auto& prev : out->items) {
                if (deep_equals(prev, item)) { dup = true; break; }
            }
            if (!dup) out->items.push_back(item);
        }
        return Value(out);
    });

    add("keys", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("keys", a, 1, 1, line, col);
        if (!a[0].is_map() && !a[0].is_struct()) throw KestralError("keys() expects a map or struct.", line, col);
        const auto& entries = a[0].is_map() ? a[0].as_map()->entries : a[0].as_struct()->fields->entries;
        auto out = std::make_shared<ListObj>();
        for (const auto& kv : entries) out->items.emplace_back(kv.first);
        return Value(out);
    });

    add("values", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("values", a, 1, 1, line, col);
        if (!a[0].is_map() && !a[0].is_struct()) throw KestralError("values() expects a map or struct.", line, col);
        const auto& entries = a[0].is_map() ? a[0].as_map()->entries : a[0].as_struct()->fields->entries;
        auto out = std::make_shared<ListObj>();
        for (const auto& kv : entries) out->items.push_back(kv.second);
        return Value(out);
    });

    add("entries", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("entries", a, 1, 1, line, col);
        if (!a[0].is_map() && !a[0].is_struct()) throw KestralError("entries() expects a map or struct.", line, col);
        const auto& entries = a[0].is_map() ? a[0].as_map()->entries : a[0].as_struct()->fields->entries;
        auto out = std::make_shared<ListObj>();
        for (const auto& kv : entries) {
            auto pair = std::make_shared<ListObj>();
            pair->items.emplace_back(kv.first);
            pair->items.push_back(kv.second);
            out->items.emplace_back(pair);
        }
        return Value(out);
    });

    add("contains", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("contains", a, 2, 2, line, col);
        if (a[0].is_text()) {
            const std::string& sub = need_text("contains", a[1], line, col);
            return Value(a[0].as_text().find(sub) != std::string::npos);
        }
        if (a[0].is_list()) {
            for (const auto& x : a[0].as_list()->items) {
                if (deep_equals(x, a[1])) return Value(true);
            }
            return Value(false);
        }
        if (a[0].is_map()) {
            std::string k = map_key_from_value(a[1], line, col);
            return Value(a[0].as_map()->has(k));
        }
        if (a[0].is_range()) {
            if (!a[1].is_number() || !is_whole_number(a[1].as_number())) return Value(false);
            return Value(a[0].as_range().contains(static_cast<long long>(a[1].as_number())));
        }
        throw KestralError("contains() does not work on " + type_name(a[0]) + ".", line, col);
    });

    add("find", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("find", a, 2, 2, line, col);
        if (a[0].is_text()) {
            const std::string& sub = need_text("find", a[1], line, col);
            auto pos = a[0].as_text().find(sub);
            return Value(pos == std::string::npos ? -1LL : static_cast<long long>(pos));
        }
        if (a[0].is_list()) {
            const auto& xs = a[0].as_list()->items;
            for (std::size_t i = 0; i < xs.size(); ++i) {
                if (deep_equals(xs[i], a[1])) return Value(static_cast<long long>(i));
            }
            return Value(-1LL);
        }
        throw KestralError("find() expects text or a list.", line, col);
    });

    /* ---- Functional ---- */
    add("map", [](Interp& ip, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("map", a, 2, 2, line, col);
        auto xs = to_iterable_items("map", a[0], line, col);
        std::size_t param_cnt = a[1].is_function()
                                    ? std::get<std::shared_ptr<FunctionObj>>(a[1].data)->param_names.size()
                                    : 1;
        auto out = std::make_shared<ListObj>();
        out->items.reserve(xs.size());
        for (std::size_t i = 0; i < xs.size(); ++i) {
            if (param_cnt >= 2) {
                out->items.push_back(ip.call_value(a[1], {xs[i], Value(static_cast<long long>(i))}, line, col));
            } else {
                out->items.push_back(ip.call_value(a[1], {xs[i]}, line, col));
            }
        }
        return Value(out);
    });

    add("filter", [](Interp& ip, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("filter", a, 2, 2, line, col);
        auto xs = to_iterable_items("filter", a[0], line, col);
        auto out = std::make_shared<ListObj>();
        for (const auto& x : xs) {
            if (is_truthy(ip.call_value(a[1], {x}, line, col))) out->items.push_back(x);
        }
        return Value(out);
    });

    add("reduce", [](Interp& ip, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("reduce", a, 2, 3, line, col);
        auto xs = to_iterable_items("reduce", a[0], line, col);
        std::size_t start_i = 0;
        Value acc;
        if (a.size() == 3) {
            acc = a[2];
        } else {
            if (xs.empty()) throw KestralError("reduce() needs a start value for an empty list.", line, col);
            acc = xs[0];
            start_i = 1;
        }
        for (std::size_t i = start_i; i < xs.size(); ++i) {
            acc = ip.call_value(a[1], {acc, xs[i]}, line, col);
        }
        return acc;
    });

    add("any", [](Interp& ip, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("any", a, 2, 2, line, col);
        auto xs = to_iterable_items("any", a[0], line, col);
        for (const auto& x : xs) {
            if (is_truthy(ip.call_value(a[1], {x}, line, col))) return Value(true);
        }
        return Value(false);
    });

    add("all", [](Interp& ip, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("all", a, 2, 2, line, col);
        auto xs = to_iterable_items("all", a[0], line, col);
        for (const auto& x : xs) {
            if (!is_truthy(ip.call_value(a[1], {x}, line, col))) return Value(false);
        }
        return Value(true);
    });

    /* ---- Text ---- */
    add("upper", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("upper", a, 1, 1, line, col);
        std::string s = need_text("upper", a[0], line, col);
        for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return Value(s);
    });

    add("lower", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("lower", a, 1, 1, line, col);
        return Value(to_lower_ascii(need_text("lower", a[0], line, col)));
    });

    add("trim", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("trim", a, 1, 1, line, col);
        return Value(trim_ascii(need_text("trim", a[0], line, col)));
    });

    add("split", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("split", a, 1, 2, line, col);
        const std::string& s = need_text("split", a[0], line, col);
        auto out = std::make_shared<ListObj>();
        if (a.size() == 1 || a[1].is_nothing()) {
            std::istringstream iss(s);
            std::string w;
            while (iss >> w) out->items.emplace_back(w);
            return Value(out);
        }
        const std::string& sep = need_text("split", a[1], line, col);
        if (sep.empty()) {
            for (char c : s) out->items.emplace_back(std::string(1, c));
            return Value(out);
        }
        std::size_t pos = 0;
        for (;;) {
            auto found = s.find(sep, pos);
            if (found == std::string::npos) {
                out->items.emplace_back(s.substr(pos));
                break;
            }
            out->items.emplace_back(s.substr(pos, found - pos));
            pos = found + sep.size();
        }
        return Value(out);
    });

    add("join", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("join", a, 1, 2, line, col);
        auto xs = to_iterable_items("join", a[0], line, col);
        std::string sep = (a.size() == 2) ? need_text("join", a[1], line, col) : "";
        std::string out;
        for (std::size_t i = 0; i < xs.size(); ++i) {
            if (i > 0) out += sep;
            out += format_value(xs[i], false);
        }
        return Value(out);
    });

    add("replace", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("replace", a, 3, 3, line, col);
        std::string s = need_text("replace", a[0], line, col);
        const std::string& old_s = need_text("replace", a[1], line, col);
        const std::string& new_s = need_text("replace", a[2], line, col);
        if (old_s.empty()) return Value(s);
        std::size_t pos = 0;
        while ((pos = s.find(old_s, pos)) != std::string::npos) {
            s.replace(pos, old_s.size(), new_s);
            pos += new_s.size();
        }
        return Value(s);
    });

    add("startsWith", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("startsWith", a, 2, 2, line, col);
        const std::string& s = need_text("startsWith", a[0], line, col);
        const std::string& p = need_text("startsWith", a[1], line, col);
        return Value(s.size() >= p.size() && s.compare(0, p.size(), p) == 0);
    });

    add("endsWith", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("endsWith", a, 2, 2, line, col);
        const std::string& s = need_text("endsWith", a[0], line, col);
        const std::string& suf = need_text("endsWith", a[1], line, col);
        return Value(s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0);
    });

    add("repeat", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("repeat", a, 2, 2, line, col);
        const std::string& s = need_text("repeat", a[0], line, col);
        double n = need_num("repeat", a[1], line, col);
        if (!is_whole_number(n) || n < 0) throw KestralError("repeat() count must be a non-negative whole number.", line, col);
        std::string out;
        for (long long i = 0; i < static_cast<long long>(n); ++i) out += s;
        return Value(out);
    });

    /* ---- Checking ---- */
    add("assert", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("assert", a, 1, 2, line, col);
        if (!is_truthy(a[0])) {
            std::string msg = (a.size() == 2) ? format_value(a[1], false) : "Assertion failed.";
            throw KestralError(msg, line, col);
        }
        return Value();
    });

    /* ---- CLI & TUI extras ---- */
    add("args", [](Interp& ip, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("args", a, 0, 0, line, col);
        auto out = std::make_shared<ListObj>();
        for (const auto& s : ip.cfg.cli_args) out->items.emplace_back(s);
        return Value(out);
    });

    add("env", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("env", a, 1, 1, line, col);
        const std::string& k = need_text("env", a[0], line, col);
        const char* val = std::getenv(k.c_str());
        return val ? Value(std::string(val)) : Value();
    });

    add("fileExists", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("fileExists", a, 1, 1, line, col);
        return Value(std::filesystem::exists(need_text("fileExists", a[0], line, col)));
    });

    add("readFile", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("readFile", a, 1, 1, line, col);
        const std::string& p = need_text("readFile", a[0], line, col);
        std::ifstream f(p, std::ios::binary);
        if (!f) throw KestralError("Could not read file \"" + p + "\".", line, col);
        std::ostringstream ss;
        ss << f.rdbuf();
        return Value(ss.str());
    });

    add("writeFile", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("writeFile", a, 2, 2, line, col);
        const std::string& p = need_text("writeFile", a[0], line, col);
        std::string data = format_value(a[1], false);
        std::ofstream f(p, std::ios::binary);
        if (!f) throw KestralError("Could not write file \"" + p + "\".", line, col);
        f << data;
        return Value(true);
    });

    add("box", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("box", a, 1, 2, line, col);
        std::string txt = format_value(a[0], false);
        std::string title = (a.size() == 2) ? format_value(a[1], false) : "";
        std::vector<std::string> rows;
        std::istringstream iss(txt);
        std::string ln;
        while (std::getline(iss, ln)) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            rows.push_back(ln);
        }
        if (rows.empty()) rows.push_back("");
        std::size_t w = 0;
        for (const auto& r : rows) w = std::max(w, r.size());
        std::string top = "╭";
        if (!title.empty()) {
            std::string t = " " + title + " ";
            w = std::max(w, t.size());
            top += t;
            for (std::size_t i = t.size(); i < w + 2; ++i) top += "─";
        } else {
            for (std::size_t i = 0; i < w + 2; ++i) top += "─";
        }
        top += "╮\n";
        std::string body;
        for (const auto& r : rows) {
            body += "│ " + r + std::string(w - r.size(), ' ') + " │\n";
        }
        std::string bot = "╰";
        for (std::size_t i = 0; i < w + 2; ++i) bot += "─";
        bot += "╯";
        return Value(top + body + bot);
    });

    add("color", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("color", a, 2, 2, line, col);
        std::string txt = format_value(a[0], false);
        std::string cname = to_lower_ascii(need_text("color", a[1], line, col));
        std::string code;
        if (cname == "red") code = "91";
        else if (cname == "green") code = "92";
        else if (cname == "yellow") code = "93";
        else if (cname == "blue") code = "94";
        else if (cname == "magenta") code = "95";
        else if (cname == "cyan") code = "96";
        else if (cname == "white") code = "97";
        else if (cname == "gray" || cname == "grey") code = "90";
        else if (cname == "bold") code = "1";
        else if (cname == "dim") code = "2";
        else throw KestralError("Unknown color \"" + cname + "\".", line, col);
        return Value("\x1b[" + code + "m" + txt + "\x1b[0m");
    });

    add("clear", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("clear", a, 0, 0, line, col);
        std::cout << "\x1b[2J\x1b[H" << std::flush;
        return Value();
    });

    /* ---- Result / Safe Calling ---- */
    add("Ok", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("Ok", a, 1, 1, line, col);
        return Value(std::make_shared<EnumValueObj>(EnumValueObj{"Result", "Ok", {a[0]}}));
    });
    add("Err", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("Err", a, 1, 1, line, col);
        return Value(std::make_shared<EnumValueObj>(EnumValueObj{"Result", "Err", {a[0]}}));
    });
    add("isOk", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("isOk", a, 1, 1, line, col);
        return Value(a[0].is_enum() && a[0].as_enum()->enum_name == "Result" && a[0].as_enum()->variant == "Ok");
    });
    add("isErr", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("isErr", a, 1, 1, line, col);
        return Value(a[0].is_enum() && a[0].as_enum()->enum_name == "Result" && a[0].as_enum()->variant == "Err");
    });
    add("unwrap", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("unwrap", a, 1, 1, line, col);
        if (a[0].is_enum() && a[0].as_enum()->enum_name == "Result") {
            const auto& ev = a[0].as_enum();
            if (ev->variant == "Ok") return ev->fields.empty() ? Value() : ev->fields[0];
            Value err_v = ev->fields.empty() ? Value(std::string("Err")) : ev->fields[0];
            throw KestralError("unwrap() called on Err(" + format_value(err_v, true) + ").", line, col);
        }
        if (a[0].is_nothing()) throw KestralError("unwrap() called on nothing.", line, col);
        return a[0];
    });
    add("unwrapOr", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("unwrapOr", a, 2, 2, line, col);
        if (a[0].is_enum() && a[0].as_enum()->enum_name == "Result") {
            const auto& ev = a[0].as_enum();
            if (ev->variant == "Ok") return ev->fields.empty() ? Value() : ev->fields[0];
            return a[1];
        }
        if (a[0].is_nothing()) return a[1];
        return a[0];
    });
    add("tryCall", [](Interp& ip, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("tryCall", a, 1, 1, line, col);
        try {
            Value res = ip.call_value(a[0], {}, line, col);
            return Value(std::make_shared<EnumValueObj>(EnumValueObj{"Result", "Ok", {res}}));
        } catch (const KestralError& err) {
            if (err.fatal) throw;
            return Value(std::make_shared<EnumValueObj>(EnumValueObj{"Result", "Err", {Value(std::string(err.what()))}}));
        }
    });

    /* ---- JSON ---- */
    add("jsonParse", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("jsonParse", a, 1, 1, line, col);
        return JsonParser(need_text("jsonParse", a[0], line, col), line, col).parse_root();
    });
    add("jsonStringify", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("jsonStringify", a, 1, 2, line, col);
        bool pretty = (a.size() == 2) && is_truthy(a[1]);
        return Value(serialize_json(a[0], pretty, 0, line, col));
    });

    /* ---- Pythonic Collections ---- */
    add("zip", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("zip", a, 2, 2, line, col);
        auto xs = to_iterable_items("zip", a[0], line, col);
        auto ys = to_iterable_items("zip", a[1], line, col);
        std::size_t n = std::min(xs.size(), ys.size());
        auto out = std::make_shared<ListObj>();
        out->items.reserve(n);
        for (std::size_t i = 0; i < n; ++i) {
            auto pair = std::make_shared<ListObj>();
            pair->items.push_back(xs[i]);
            pair->items.push_back(ys[i]);
            out->items.emplace_back(std::move(pair));
        }
        return Value(out);
    });
    add("enumerate", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("enumerate", a, 1, 2, line, col);
        auto xs = to_iterable_items("enumerate", a[0], line, col);
        long long start_i = 0;
        if (a.size() == 2) {
            double d = need_num("enumerate", a[1], line, col);
            if (!is_whole_number(d)) throw KestralError("enumerate() start must be a whole number.", line, col);
            start_i = static_cast<long long>(d);
        }
        auto out = std::make_shared<ListObj>();
        out->items.reserve(xs.size());
        for (std::size_t i = 0; i < xs.size(); ++i) {
            auto pair = std::make_shared<ListObj>();
            pair->items.emplace_back(start_i + static_cast<long long>(i));
            pair->items.push_back(xs[i]);
            out->items.emplace_back(std::move(pair));
        }
        return Value(out);
    });
    add("flatten", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("flatten", a, 1, 1, line, col);
        auto xs = to_iterable_items("flatten", a[0], line, col);
        auto out = std::make_shared<ListObj>();
        for (const auto& item : xs) {
            if (item.is_list()) {
                out->items.insert(out->items.end(), item.as_list()->items.begin(), item.as_list()->items.end());
            } else if (item.is_range()) {
                auto ri = to_iterable_items("flatten", item, line, col);
                out->items.insert(out->items.end(), ri.begin(), ri.end());
            } else {
                out->items.push_back(item);
            }
        }
        return Value(out);
    });
    add("chunk", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("chunk", a, 2, 2, line, col);
        auto xs = to_iterable_items("chunk", a[0], line, col);
        double sd = need_num("chunk", a[1], line, col);
        if (!is_whole_number(sd) || sd < 1) throw KestralError("chunk() size must be a positive whole number.", line, col);
        std::size_t sz = static_cast<std::size_t>(sd);
        auto out = std::make_shared<ListObj>();
        for (std::size_t i = 0; i < xs.size(); i += sz) {
            auto grp = std::make_shared<ListObj>();
            std::size_t stop = std::min(xs.size(), i + sz);
            grp->items.insert(grp->items.end(), xs.begin() + static_cast<std::ptrdiff_t>(i),
                              xs.begin() + static_cast<std::ptrdiff_t>(stop));
            out->items.emplace_back(std::move(grp));
        }
        return Value(out);
    });
    add("range", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("range", a, 1, 3, line, col);
        long long start = 0, end = 0, step = 1;
        auto as_int = [&](const Value& v) -> long long {
            double d = need_num("range", v, line, col);
            if (!is_whole_number(d)) throw KestralError("range() numbers must be whole numbers.", line, col);
            return static_cast<long long>(d);
        };
        if (a.size() == 1) {
            end = as_int(a[0]);
        } else {
            start = as_int(a[0]);
            end = as_int(a[1]);
            if (a.size() == 3) step = as_int(a[2]);
        }
        if (step == 0) throw KestralError("range() step cannot be zero.", line, col);
        auto out = std::make_shared<ListObj>();
        if (step > 0) {
            for (long long v = start; v < end && out->items.size() < 1000000; v += step) out->items.emplace_back(v);
        } else {
            for (long long v = start; v > end && out->items.size() < 1000000; v += step) out->items.emplace_back(v);
        }
        return Value(out);
    });
    add("flatMap", [](Interp& ip, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("flatMap", a, 2, 2, line, col);
        auto xs = to_iterable_items("flatMap", a[0], line, col);
        auto out = std::make_shared<ListObj>();
        for (const auto& x : xs) {
            Value res = ip.call_value(a[1], {x}, line, col);
            if (res.is_list()) {
                out->items.insert(out->items.end(), res.as_list()->items.begin(), res.as_list()->items.end());
            } else if (!res.is_nothing()) {
                out->items.push_back(std::move(res));
            }
        }
        return Value(out);
    });
    add("groupBy", [](Interp& ip, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("groupBy", a, 2, 2, line, col);
        auto xs = to_iterable_items("groupBy", a[0], line, col);
        auto out = std::make_shared<MapObj>();
        for (const auto& x : xs) {
            Value kv = ip.call_value(a[1], {x}, line, col);
            std::string key = map_key_from_value(kv, line, col);
            if (!out->has(key)) out->set(key, Value(std::make_shared<ListObj>()));
            out->get(key).as_list()->items.push_back(x);
        }
        return Value(out);
    });
    add("merge", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("merge", a, 2, 9999, line, col);
        auto out = std::make_shared<MapObj>();
        for (const auto& m : a) {
            if (!m.is_map() && !m.is_struct()) {
                throw KestralError("merge() expects maps or structs.", line, col);
            }
            const auto& entries = m.is_map() ? m.as_map()->entries : m.as_struct()->fields->entries;
            for (const auto& kv : entries) out->set(kv.first, kv.second);
        }
        return Value(out);
    });

    /* ---- Regex & Text Extras ---- */
    add("regexMatch", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("regexMatch", a, 2, 2, line, col);
        const std::string& text = need_text("regexMatch", a[0], line, col);
        const std::string& pat = need_text("regexMatch", a[1], line, col);
        try {
            return Value(std::regex_search(text, std::regex(pat)));
        } catch (const std::regex_error& e) {
            throw KestralError(std::string("Invalid regex pattern: ") + e.what(), line, col);
        }
    });
    add("regexFindAll", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("regexFindAll", a, 2, 2, line, col);
        const std::string& text = need_text("regexFindAll", a[0], line, col);
        const std::string& pat = need_text("regexFindAll", a[1], line, col);
        try {
            std::regex rx(pat);
            auto out = std::make_shared<ListObj>();
            std::sregex_iterator it(text.begin(), text.end(), rx), end;
            for (; it != end; ++it) out->items.emplace_back(it->str());
            return Value(out);
        } catch (const std::regex_error& e) {
            throw KestralError(std::string("Invalid regex pattern: ") + e.what(), line, col);
        }
    });
    add("regexReplace", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("regexReplace", a, 3, 3, line, col);
        const std::string& text = need_text("regexReplace", a[0], line, col);
        const std::string& pat = need_text("regexReplace", a[1], line, col);
        const std::string& repl = need_text("regexReplace", a[2], line, col);
        try {
            return Value(std::regex_replace(text, std::regex(pat), repl));
        } catch (const std::regex_error& e) {
            throw KestralError(std::string("Invalid regex pattern: ") + e.what(), line, col);
        }
    });
    add("padLeft", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("padLeft", a, 2, 3, line, col);
        std::string s = need_text("padLeft", a[0], line, col);
        double w_d = need_num("padLeft", a[1], line, col);
        std::string ch = (a.size() == 3) ? need_text("padLeft", a[2], line, col) : " ";
        if (ch.empty()) ch = " ";
        std::size_t w = (w_d > 0) ? static_cast<std::size_t>(w_d) : 0;
        while (s.size() < w) s = ch[0] + s;
        return Value(s);
    });
    add("padRight", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("padRight", a, 2, 3, line, col);
        std::string s = need_text("padRight", a[0], line, col);
        double w_d = need_num("padRight", a[1], line, col);
        std::string ch = (a.size() == 3) ? need_text("padRight", a[2], line, col) : " ";
        if (ch.empty()) ch = " ";
        std::size_t w = (w_d > 0) ? static_cast<std::size_t>(w_d) : 0;
        while (s.size() < w) s.push_back(ch[0]);
        return Value(s);
    });
    add("lines", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("lines", a, 1, 1, line, col);
        const std::string& s = need_text("lines", a[0], line, col);
        auto out = std::make_shared<ListObj>();
        std::istringstream iss(s);
        std::string ln;
        while (std::getline(iss, ln)) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            out->items.emplace_back(ln);
        }
        return Value(out);
    });
    add("chars", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("chars", a, 1, 1, line, col);
        const std::string& s = need_text("chars", a[0], line, col);
        auto out = std::make_shared<ListObj>();
        out->items.reserve(s.size());
        for (char c : s) out->items.emplace_back(std::string(1, c));
        return Value(out);
    });

    /* ---- System, Time & Filesystem ---- */
    add("now", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("now", a, 0, 0, line, col);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::system_clock::now().time_since_epoch())
                      .count();
        return Value(static_cast<double>(ms) / 1000.0);
    });
    add("sleep", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("sleep", a, 1, 1, line, col);
        double ms = need_num("sleep", a[0], line, col);
        if (ms < 0) ms = 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<long long>(ms)));
        return Value();
    });
    add("cwd", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("cwd", a, 0, 0, line, col);
        return Value(std::filesystem::current_path().string());
    });
    add("listDir", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("listDir", a, 0, 1, line, col);
        std::string dir = a.empty() ? "." : need_text("listDir", a[0], line, col);
        std::error_code ec;
        if (!std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec)) {
            throw KestralError("Directory not found: \"" + dir + "\".", line, col);
        }
        std::vector<std::string> names;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            names.push_back(entry.path().filename().string());
        }
        std::sort(names.begin(), names.end());
        auto out = std::make_shared<ListObj>();
        for (auto& nm : names) out->items.emplace_back(std::move(nm));
        return Value(out);
    });
    add("mkdir", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("mkdir", a, 1, 1, line, col);
        std::string dir = need_text("mkdir", a[0], line, col);
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (ec) throw KestralError("Could not create folder \"" + dir + "\".", line, col);
        return Value(true);
    });
    add("removeFile", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("removeFile", a, 1, 1, line, col);
        std::string p = need_text("removeFile", a[0], line, col);
        std::error_code ec;
        bool ok = std::filesystem::remove_all(p, ec) > 0 && !ec;
        return Value(ok);
    });
    add("shell", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("shell", a, 1, 1, line, col);
        const std::string& cmd = need_text("shell", a[0], line, col);
#ifdef _WIN32
        FILE* pipe = _popen(cmd.c_str(), "r");
#else
        FILE* pipe = popen(cmd.c_str(), "r");
#endif
        if (!pipe) throw KestralError("Could not run shell command.", line, col);
        std::string out;
        char buf[512];
        while (std::fgets(buf, sizeof(buf), pipe) != nullptr) out += buf;
#ifdef _WIN32
        int code = _pclose(pipe);
#else
        int raw_st = pclose(pipe);
        int code = WIFEXITED(raw_st) ? WEXITSTATUS(raw_st) : raw_st;
#endif
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        auto mp = std::make_shared<MapObj>();
        mp->set("ok", Value(code == 0));
        mp->set("code", Value(static_cast<long long>(code)));
        mp->set("out", Value(out));
        return Value(mp);
    });
    add("exit", [](Interp&, const std::vector<Value>& a, int line, int col) -> Value {
        need_args("exit", a, 0, 1, line, col);
        int code = 0;
        if (!a.empty()) code = static_cast<int>(need_num("exit", a[0], line, col));
        std::exit(code);
    });
}

} // namespace kestral
