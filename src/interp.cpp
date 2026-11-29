#include "interp.hpp"
#include "builtins.hpp"
#include "lexer.hpp"
#include "parser.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <sstream>
#include <unordered_set>

namespace kestral {

namespace {

std::string make_missing_member_msg(const Value& obj, const std::string& mem) {
    if (obj.is_nothing()) return "Cannot read \"" + mem + "\" because the value is nothing.";
    return type_name(obj) + " has no \"" + mem + "\".";
}

Value apply_compound_op(const std::string& op, const Value& cur, const Value& rhs,
                        int line, int col) {
    if (op == "=") return rhs;
    if (op == "+=") {
        if (cur.is_text() || rhs.is_text()) return Value(format_value(cur) + format_value(rhs));
        if (cur.is_list() && rhs.is_list()) {
            auto out = std::make_shared<ListObj>();
            out->items = cur.as_list()->items;
            out->items.insert(out->items.end(), rhs.as_list()->items.begin(), rhs.as_list()->items.end());
            return Value(out);
        }
        if (cur.is_number() && rhs.is_number()) return Value(cur.as_number() + rhs.as_number());
        throw KestralError("I can't add " + type_name(cur) + " and " + type_name(rhs) + ".", line, col);
    }
    if (!cur.is_number() || !rhs.is_number()) {
        throw KestralError("\"" + op + "\" needs numbers.", line, col);
    }
    double a = cur.as_number(), b = rhs.as_number();
    if (op == "-=") return Value(a - b);
    if (op == "*=") return Value(a * b);
    if (op == "/=") {
        if (b == 0.0) throw KestralError("Cannot divide by zero.", line, col);
        return Value(a / b);
    }
    if (op == "%=") {
        if (b == 0.0) throw KestralError("Cannot divide by zero.", line, col);
        return Value(floored_mod(a, b));
    }
    return rhs;
}

std::vector<Value> extract_seq_items(const Value& seq, const char* context, int line, int col) {
    if (seq.is_list()) return seq.as_list()->items;
    if (seq.is_range()) {
        const auto& r = seq.as_range();
        std::vector<Value> out;
        long long n = r.size();
        out.reserve(static_cast<std::size_t>(n));
        long long step = (r.start <= r.end) ? 1 : -1;
        for (long long i = 0; i < n; ++i) out.emplace_back(static_cast<double>(r.start + i * step));
        return out;
    }
    if (seq.is_text()) {
        std::vector<Value> out;
        for (char c : seq.as_text()) out.emplace_back(std::string(1, c));
        return out;
    }
    throw KestralError(std::string("Cannot ") + context + " a " + type_name(seq) + ".", line, col);
}

Value eval_slice(const Value& obj, const SliceExpr* se,
                 std::function<Value(const ExprPtr&)> eval_fn) {
    long long n = 0;
    if (obj.is_list()) n = static_cast<long long>(obj.as_list()->items.size());
    else if (obj.is_text()) n = static_cast<long long>(obj.as_text().size());
    else if (obj.is_range()) n = obj.as_range().size();
    else throw KestralError("Cannot slice a " + type_name(obj) + ".", se->line, se->col);

    auto read_opt_int = [&](const ExprPtr& ex) -> std::pair<bool, long long> {
        if (!ex) return {false, 0};
        Value v = eval_fn(ex);
        if (v.is_nothing()) return {false, 0};
        if (!v.is_number() || !is_whole_number(v.as_number())) {
            throw KestralError("Slice indices must be whole numbers.", ex->line, ex->col);
        }
        return {true, static_cast<long long>(v.as_number())};
    };

    auto [has_step, step_raw] = read_opt_int(se->step);
    long long step = has_step ? step_raw : 1;
    if (step == 0) throw KestralError("Slice step cannot be zero.", se->line, se->col);

    auto [has_start, start_raw] = read_opt_int(se->start);
    auto [has_stop, stop_raw] = read_opt_int(se->stop);

    long long start = 0;
    long long stop = 0;
    if (step > 0) {
        start = has_start ? start_raw : 0;
        if (start < 0) start += n;
        start = std::max(0LL, std::min(start, n));
        stop = has_stop ? stop_raw : n;
        if (stop < 0) stop += n;
        stop = std::max(0LL, std::min(stop, n));
    } else {
        start = has_start ? start_raw : (n - 1);
        if (start < 0) start += n;
        if (start < -1) start = -1;
        if (start >= n) start = n - 1;
        stop = has_stop ? stop_raw : -1;
        if (has_stop) {
            if (stop < 0) stop += n;
            if (stop < -1) stop = -1;
            if (stop > n - 1) stop = n - 1;
        }
    }

    auto collect_indices = [&]() {
        std::vector<long long> idxs;
        if (step > 0) {
            for (long long i = start; i < stop; i += step) idxs.push_back(i);
        } else {
            for (long long i = start; i > stop; i += step) idxs.push_back(i);
        }
        return idxs;
    };

    auto idxs = collect_indices();
    if (obj.is_text()) {
        const std::string& s = obj.as_text();
        std::string out;
        out.reserve(idxs.size());
        for (long long idx : idxs) out.push_back(s[static_cast<std::size_t>(idx)]);
        return Value(out);
    }
    auto out = std::make_shared<ListObj>();
    out->items.reserve(idxs.size());
    if (obj.is_list()) {
        const auto& xs = obj.as_list()->items;
        for (long long idx : idxs) out->items.push_back(xs[static_cast<std::size_t>(idx)]);
    } else {
        const auto& r = obj.as_range();
        for (long long idx : idxs) out->items.emplace_back(r.at(idx));
    }
    return Value(out);
}

} // namespace

Interp::Interp(InterpConfig config) : cfg(std::move(config)) {
    global_env = std::make_shared<Env>(nullptr);
    register_builtins(*this);
}

void Interp::step_tick(int line, int col) {
    if (++steps > cfg.max_steps) {
        throw KestralError("This program ran for too long (maybe an infinite loop).",
                           line, col, "runtime", false, true);
    }
}

void Interp::emit_print(const std::string& line_str, int line, int col) {
    printed_bytes += line_str.size() + 1;
    if (printed_bytes > cfg.max_output) {
        throw KestralError("This program printed too much output.",
                           line, col, "runtime", false, true);
    }
    if (cfg.print_fn) {
        cfg.print_fn(line_str);
    } else {
        std::cout << line_str << '\n';
    }
}

std::vector<std::string> Interp::defined_var_names() const {
    std::vector<std::string> out;
    std::unordered_set<std::string> bset(builtin_names.begin(), builtin_names.end());
    for (const auto& name : global_env->insertion_order) {
        if (bset.find(name) == bset.end()) out.push_back(name);
    }
    return out;
}

Value Interp::run(const std::string& src) {
    Program prog = parse(src);
    std::vector<StmtPtr> deferred;
    for (const auto& stmt : prog.body) {
        if (auto* fn = dynamic_cast<FnStmt*>(stmt.get())) {
            auto fo = std::make_shared<FunctionObj>();
            fo->name = fn->name;
            fo->param_names = fn->param_names;
            fo->param_defaults = fn->param_defaults;
            fo->rest_param = fn->rest_param;
            fo->body = fn->body;
            fo->closure = global_env;
            global_env->define(fn->name, Value(fo));
        }
    }
    auto run_defers = [&]() {
        for (auto it = deferred.rbegin(); it != deferred.rend(); ++it) {
            if (auto* df = dynamic_cast<DeferStmt*>(it->get())) {
                for (const auto& ds : df->body) exec_stmt(ds, global_env);
            }
        }
    };
    Value last;
    last_was_expr = false;
    try {
        for (const auto& stmt : prog.body) {
            if (dynamic_cast<DeferStmt*>(stmt.get())) {
                deferred.push_back(stmt);
                continue;
            }
            bool was_e = false;
            last = exec_stmt(stmt, global_env, &was_e);
            last_was_expr = was_e;
        }
        run_defers();
    } catch (const ReturnSig&) {
        run_defers();
        throw KestralError("\"give\" only works inside a function (and \"?\" needs a function).");
    } catch (const StopSig&) {
        run_defers();
        throw KestralError("\"stop\" only works inside a loop.");
    } catch (const SkipSig&) {
        run_defers();
        throw KestralError("\"skip\" only works inside a loop.");
    } catch (const KestralError& err) {
        if (!err.fatal) run_defers();
        throw;
    }
    return last;
}

void Interp::exec_block(const std::vector<StmtPtr>& body, std::shared_ptr<Env> env, bool hoist) {
    if (hoist) {
        for (const auto& stmt : body) {
            if (auto* fn = dynamic_cast<FnStmt*>(stmt.get())) {
                auto fo = std::make_shared<FunctionObj>();
                fo->name = fn->name;
                fo->param_names = fn->param_names;
                fo->param_defaults = fn->param_defaults;
                fo->rest_param = fn->rest_param;
                fo->body = fn->body;
                fo->closure = env;
                env->define(fn->name, Value(fo));
            }
        }
    }
    std::vector<StmtPtr> deferred;
    auto run_defers = [&]() {
        for (auto it = deferred.rbegin(); it != deferred.rend(); ++it) {
            if (auto* df = dynamic_cast<DeferStmt*>(it->get())) {
                for (const auto& ds : df->body) exec_stmt(ds, env);
            }
        }
    };
    try {
        for (const auto& stmt : body) {
            if (dynamic_cast<DeferStmt*>(stmt.get())) {
                deferred.push_back(stmt);
                continue;
            }
            exec_stmt(stmt, env);
        }
        run_defers();
    } catch (const KestralError& err) {
        if (!err.fatal) run_defers();
        throw;
    } catch (...) {
        run_defers();
        throw;
    }
}

Value Interp::eval_block_expr(const std::vector<StmtPtr>& body, std::shared_ptr<Env> env) {
    auto local = std::make_shared<Env>(env);
    for (const auto& stmt : body) {
        if (auto* fn = dynamic_cast<FnStmt*>(stmt.get())) {
            auto fo = std::make_shared<FunctionObj>();
            fo->name = fn->name;
            fo->param_names = fn->param_names;
            fo->param_defaults = fn->param_defaults;
            fo->rest_param = fn->rest_param;
            fo->body = fn->body;
            fo->closure = local;
            local->define(fn->name, Value(fo));
        }
    }
    std::vector<StmtPtr> deferred;
    auto run_defers = [&]() {
        for (auto it = deferred.rbegin(); it != deferred.rend(); ++it) {
            if (auto* df = dynamic_cast<DeferStmt*>(it->get())) {
                for (const auto& ds : df->body) exec_stmt(ds, local);
            }
        }
    };
    Value last;
    try {
        for (const auto& stmt : body) {
            if (dynamic_cast<DeferStmt*>(stmt.get())) {
                deferred.push_back(stmt);
                continue;
            }
            last = exec_stmt(stmt, local);
        }
        run_defers();
    } catch (const KestralError& err) {
        if (!err.fatal) run_defers();
        throw;
    } catch (...) {
        run_defers();
        throw;
    }
    return last;
}

static void bind_destruct_impl(Interp& ip, const DestructTarget& tgt, const Value& val,
                               std::shared_ptr<Env> env, bool is_const, int line, int col) {
    if (tgt.kind == DestructTarget::Kind::Name) {
        if (tgt.name != "_") env->define(tgt.name, val, is_const);
        return;
    }
    if (tgt.kind == DestructTarget::Kind::List) {
        auto items = extract_seq_items(val, "unpack", line, col);
        std::size_t need = tgt.list_items.size();
        if (tgt.rest_name.empty() ? (items.size() != need) : (items.size() < need)) {
            throw KestralError("Expected " + std::to_string(need) +
                                   (tgt.rest_name.empty() ? " items" : "+ items") +
                                   " while unpacking, got " + std::to_string(items.size()) + ".",
                               line, col);
        }
        for (std::size_t i = 0; i < need; ++i) {
            bind_destruct_impl(ip, tgt.list_items[i], items[i], env, is_const, line, col);
        }
        if (!tgt.rest_name.empty() && tgt.rest_name != "_") {
            auto rest = std::make_shared<ListObj>();
            rest->items.insert(rest->items.end(),
                               items.begin() + static_cast<std::ptrdiff_t>(need), items.end());
            env->define(tgt.rest_name, Value(rest), is_const);
        }
        return;
    }
    if (tgt.kind == DestructTarget::Kind::Map) {
        std::shared_ptr<MapObj> mp;
        if (val.is_map()) mp = val.as_map();
        else if (val.is_struct()) mp = val.as_struct()->fields;
        else throw KestralError("Cannot unpack fields from " + type_name(val) + ".", line, col);

        for (const auto& item : tgt.map_items) {
            Value fv;
            if (mp->has(item.key)) {
                fv = mp->get(item.key);
            } else if (item.default_val) {
                fv = ip.eval_expr(item.default_val, env);
            }
            if (item.alias != "_") env->define(item.alias, std::move(fv), is_const);
        }
    }
}

static bool match_pattern_bind(Interp& ip, const MatchPattern& pat, const Value& subj,
                               std::shared_ptr<Env> outer_env,
                               std::vector<std::pair<std::string, Value>>& bindings) {
    if (pat.kind == MatchPattern::Kind::Wildcard) return true;
    if (pat.kind == MatchPattern::Kind::Binding) {
        bindings.emplace_back(pat.bind_name, subj);
        return true;
    }
    if (pat.kind == MatchPattern::Kind::Expr) {
        Value pv = ip.eval_expr(pat.expr, outer_env);
        if (pv.is_range() && subj.is_number() && is_whole_number(subj.as_number())) {
            return pv.as_range().contains(static_cast<long long>(subj.as_number()));
        }
        return deep_equals(subj, pv);
    }
    if (pat.kind == MatchPattern::Kind::List) {
        if (!subj.is_list()) return false;
        const auto& xs = subj.as_list()->items;
        std::size_t need = pat.sub_pats.size();
        if (pat.rest_name.empty() ? (xs.size() != need) : (xs.size() < need)) return false;
        for (std::size_t i = 0; i < need; ++i) {
            if (!match_pattern_bind(ip, pat.sub_pats[i], xs[i], outer_env, bindings)) return false;
        }
        if (!pat.rest_name.empty() && pat.rest_name != "_") {
            auto rest = std::make_shared<ListObj>();
            rest->items.insert(rest->items.end(),
                               xs.begin() + static_cast<std::ptrdiff_t>(need), xs.end());
            bindings.emplace_back(pat.rest_name, Value(rest));
        }
        return true;
    }
    if (pat.kind == MatchPattern::Kind::Map) {
        std::shared_ptr<MapObj> mp;
        if (subj.is_map()) mp = subj.as_map();
        else if (subj.is_struct()) mp = subj.as_struct()->fields;
        else return false;
        for (const auto& fp : pat.map_fields) {
            if (!mp->has(fp.key)) return false;
            if (!match_pattern_bind(ip, *fp.pat, mp->get(fp.key), outer_env, bindings)) return false;
        }
        return true;
    }
    if (pat.kind == MatchPattern::Kind::Enum) {
        if (!pat.enum_prefix.empty() && pat.sub_pats.empty() && !subj.is_enum()) {
            // Backward-compatible map/struct dotted field value match, e.g. `cfg.expected => ...`
            Value obj = outer_env->get(pat.enum_prefix, 0, 0);
            if (obj.is_map()) return deep_equals(subj, obj.as_map()->get(pat.variant));
            if (obj.is_struct()) return deep_equals(subj, obj.as_struct()->fields->get(pat.variant));
        }
        if (!subj.is_enum()) return false;
        const auto& ev = subj.as_enum();
        if (!pat.enum_prefix.empty() && ev->enum_name != pat.enum_prefix) return false;
        if (ev->variant != pat.variant || ev->fields.size() != pat.sub_pats.size()) return false;
        for (std::size_t i = 0; i < pat.sub_pats.size(); ++i) {
            if (!match_pattern_bind(ip, pat.sub_pats[i], ev->fields[i], outer_env, bindings)) return false;
        }
        return true;
    }
    return false;
}

Value Interp::exec_stmt(const StmtPtr& stmt, std::shared_ptr<Env> env, bool* was_expr) {
    if (was_expr) *was_expr = false;
    step_tick(stmt->line, stmt->col);

    if (auto* s = dynamic_cast<LetStmt*>(stmt.get())) {
        Value v = eval_expr(s->value, env);
        bind_destruct_impl(*this, s->target, v, env, s->is_const, s->line, s->col);
        return Value();
    }

    if (auto* s = dynamic_cast<FnStmt*>(stmt.get())) {
        auto fo = std::make_shared<FunctionObj>();
        fo->name = s->name;
        fo->param_names = s->param_names;
        fo->param_defaults = s->param_defaults;
        fo->rest_param = s->rest_param;
        fo->body = s->body;
        fo->closure = env;
        env->define(s->name, Value(fo));
        return Value();
    }

    if (auto* s = dynamic_cast<StructStmt*>(stmt.get())) {
        auto st = std::make_shared<StructTypeObj>();
        st->name = s->name;
        for (const auto& f : s->fields) {
            st->field_names.push_back(f.name);
            st->field_defaults.push_back(f.default_val);
        }
        for (const auto& m : s->methods) {
            auto fo = std::make_shared<FunctionObj>();
            fo->name = s->name + "." + m->name;
            fo->param_names = m->param_names;
            fo->param_defaults = m->param_defaults;
            fo->rest_param = m->rest_param;
            fo->body = m->body;
            fo->closure = env;
            st->methods[m->name] = std::move(fo);
        }
        env->define(s->name, Value(st), true);
        return Value();
    }

    if (auto* s = dynamic_cast<ImplStmt*>(stmt.get())) {
        Value tv = env->get(s->target_name, s->line, s->col);
        if (!tv.is_struct_type()) {
            throw KestralError("impl expects a struct type, got " + type_name(tv) + ".", s->line, s->col);
        }
        auto st = tv.as_struct_type();
        for (const auto& m : s->methods) {
            auto fo = std::make_shared<FunctionObj>();
            fo->name = st->name + "." + m->name;
            fo->param_names = m->param_names;
            fo->param_defaults = m->param_defaults;
            fo->rest_param = m->rest_param;
            fo->body = m->body;
            fo->closure = env;
            st->methods[m->name] = std::move(fo);
        }
        return Value();
    }

    if (auto* s = dynamic_cast<EnumStmt*>(stmt.get())) {
        auto et = std::make_shared<EnumTypeObj>();
        et->name = s->name;
        for (const auto& v : s->variants) {
            et->variants.push_back(EnumVariantSpec{v.name, v.fields});
        }
        env->define(s->name, Value(et), true);
        return Value();
    }

    if (auto* s = dynamic_cast<AssignStmt*>(stmt.get())) {
        Value rhs = eval_expr(s->value, env);
        if (auto* id = dynamic_cast<IdentExpr*>(s->target.get())) {
            Value new_val = rhs;
            if (s->op != "=") {
                Value cur = env->get(id->name, id->line, id->col);
                new_val = apply_compound_op(s->op, cur, rhs, s->line, s->col);
            }
            env->assign(id->name, std::move(new_val), id->line, id->col);
            return Value();
        }
        if (auto* ix = dynamic_cast<IndexExpr*>(s->target.get())) {
            Value obj = eval_expr(ix->object, env);
            Value key = eval_expr(ix->index, env);
            if (obj.is_list()) {
                if (!key.is_number() || !is_whole_number(key.as_number())) {
                    throw KestralError("Positions must be whole numbers.", ix->line, ix->col);
                }
                long long idx = static_cast<long long>(key.as_number());
                auto& items = obj.as_list()->items;
                long long len = static_cast<long long>(items.size());
                if (idx < 0) idx += len;
                if (idx < 0 || idx >= len) {
                    throw KestralError("Position " + std::to_string(static_cast<long long>(key.as_number())) +
                                           " is outside this list (length " + std::to_string(len) + ").",
                                       ix->line, ix->col);
                }
                Value new_val = rhs;
                if (s->op != "=") {
                    new_val = apply_compound_op(s->op, items[static_cast<std::size_t>(idx)], rhs, s->line, s->col);
                }
                items[static_cast<std::size_t>(idx)] = std::move(new_val);
                return Value();
            }
            if (obj.is_map() || obj.is_struct()) {
                auto mp = obj.is_map() ? obj.as_map() : obj.as_struct()->fields;
                std::string mk = map_key_from_value(key, ix->line, ix->col);
                Value new_val = rhs;
                if (s->op != "=") {
                    new_val = apply_compound_op(s->op, mp->get(mk), rhs, s->line, s->col);
                }
                mp->set(mk, std::move(new_val));
                return Value();
            }
            if (obj.is_text()) {
                throw KestralError("Text can't be changed like a list — build a new string instead.",
                                   ix->line, ix->col);
            }
            throw KestralError("Cannot assign item on " + type_name(obj) + ".", ix->line, ix->col);
        }
        if (auto* mem = dynamic_cast<MemberExpr*>(s->target.get())) {
            Value obj = eval_expr(mem->object, env);
            if (!obj.is_map() && !obj.is_struct()) {
                throw KestralError("Only maps and structs can set fields like ." + mem->member + ".",
                                   mem->line, mem->col);
            }
            auto mp = obj.is_map() ? obj.as_map() : obj.as_struct()->fields;
            Value new_val = rhs;
            if (s->op != "=") {
                new_val = apply_compound_op(s->op, mp->get(mem->member), rhs, s->line, s->col);
            }
            mp->set(mem->member, std::move(new_val));
            return Value();
        }
        throw KestralError("Invalid assignment target.", s->line, s->col);
    }

    if (auto* s = dynamic_cast<SayStmt*>(stmt.get())) {
        std::string line_str;
        for (std::size_t i = 0; i < s->args.size(); ++i) {
            if (i > 0) line_str += ' ';
            line_str += format_value(eval_expr(s->args[i], env), false);
        }
        emit_print(line_str, s->line, s->col);
        return Value();
    }

    if (auto* s = dynamic_cast<GiveStmt*>(stmt.get())) {
        Value v = s->value ? eval_expr(s->value, env) : Value();
        throw ReturnSig{std::move(v)};
    }
    if (dynamic_cast<StopStmt*>(stmt.get())) throw StopSig{};
    if (dynamic_cast<SkipStmt*>(stmt.get())) throw SkipSig{};

    if (auto* s = dynamic_cast<WhileStmt*>(stmt.get())) {
        while (is_truthy(eval_expr(s->cond, env))) {
            step_tick(s->line, s->col);
            auto local = std::make_shared<Env>(env);
            try {
                exec_block(s->body, local);
            } catch (const SkipSig&) {
                continue;
            } catch (const StopSig&) {
                break;
            }
        }
        return Value();
    }

    if (auto* s = dynamic_cast<LoopStmt*>(stmt.get())) {
        Value cv = eval_expr(s->count, env);
        if (!cv.is_number() || !is_whole_number(cv.as_number()) || cv.as_number() < 0) {
            throw KestralError("loop count must be a non-negative whole number.", s->line, s->col);
        }
        long long n = static_cast<long long>(cv.as_number());
        for (long long i = 0; i < n; ++i) {
            step_tick(s->line, s->col);
            auto local = std::make_shared<Env>(env);
            try {
                exec_block(s->body, local);
            } catch (const SkipSig&) {
                continue;
            } catch (const StopSig&) {
                break;
            }
        }
        return Value();
    }

    if (auto* s = dynamic_cast<ForStmt*>(stmt.get())) {
        Value it = eval_expr(s->iterable, env);
        auto run_iter = [&](Value k, Value v, bool two) -> bool {
            step_tick(s->line, s->col);
            auto local = std::make_shared<Env>(env);
            if (s->has_destruct) {
                bind_destruct_impl(*this, s->destruct_target, v, local, false, s->line, s->col);
            } else if (two && !s->var2.empty()) {
                local->define(s->var1, std::move(k));
                local->define(s->var2, std::move(v));
            } else {
                local->define(s->var1, std::move(v));
            }
            try {
                exec_block(s->body, local);
            } catch (const SkipSig&) {
                return true;
            } catch (const StopSig&) {
                return false;
            }
            return true;
        };

        if (it.is_range()) {
            const auto& r = it.as_range();
            long long step = (r.start <= r.end) ? 1 : -1;
            long long len = r.size();
            for (long long idx = 0; idx < len; ++idx) {
                long long val = r.start + idx * step;
                if (!run_iter(Value(idx), Value(val), !s->var2.empty())) break;
            }
            return Value();
        }
        if (it.is_list()) {
            auto xs = it.as_list()->items;
            for (std::size_t idx = 0; idx < xs.size(); ++idx) {
                if (!run_iter(Value(static_cast<long long>(idx)), xs[idx], !s->var2.empty())) break;
            }
            return Value();
        }
        if (it.is_text()) {
            const std::string& txt = it.as_text();
            for (std::size_t idx = 0; idx < txt.size(); ++idx) {
                if (!run_iter(Value(static_cast<long long>(idx)),
                              Value(std::string(1, txt[idx])), !s->var2.empty())) {
                    break;
                }
            }
            return Value();
        }
        if (it.is_map() || it.is_struct()) {
            auto entries = it.is_map() ? it.as_map()->entries : it.as_struct()->fields->entries;
            for (const auto& kv : entries) {
                if (!run_iter(Value(kv.first), kv.second, !s->var2.empty())) break;
            }
            return Value();
        }
        if (it.is_number()) {
            throw KestralError("Can't loop over a number directly — try: loop " +
                                   tidy_number(it.as_number()) + " times { ... }",
                               s->line, s->col);
        }
        throw KestralError("Can't loop over " + type_name(it) + ".", s->line, s->col);
    }

    if (auto* s = dynamic_cast<TryStmt*>(stmt.get())) {
        auto try_env = std::make_shared<Env>(env);
        try {
            exec_block(s->try_body, try_env);
        } catch (const KestralError& err) {
            if (err.fatal) throw;
            auto catch_env = std::make_shared<Env>(env);
            if (!s->err_var.empty()) {
                catch_env->define(s->err_var, Value(std::string(err.what())));
            }
            exec_block(s->catch_body, catch_env);
        }
        return Value();
    }

    if (auto* s = dynamic_cast<FailStmt*>(stmt.get())) {
        Value v = eval_expr(s->value, env);
        throw KestralError(format_value(v, false), s->line, s->col);
    }

    if (auto* s = dynamic_cast<UseStmt*>(stmt.get())) {
        Value pv = eval_expr(s->path, env);
        if (!pv.is_text()) throw KestralError("use expects a file name as text.", s->line, s->col);
        if (!cfg.read_file_fn) {
            throw KestralError("Cannot load \"" + pv.as_text() + "\": file loading is disabled here.",
                               s->line, s->col);
        }
        std::string code;
        try {
            code = cfg.read_file_fn(pv.as_text());
        } catch (const std::exception& e) {
            throw KestralError("Could not load \"" + pv.as_text() + "\": " + e.what(),
                               s->line, s->col);
        }
        Program mod = parse(code);
        exec_block(mod.body, env, true);
        return Value();
    }

    if (auto* s = dynamic_cast<ExprStmt*>(stmt.get())) {
        if (was_expr) *was_expr = true;
        return eval_expr(s->expr, env);
    }

    return Value();
}

Value Interp::eval_expr(const ExprPtr& expr, std::shared_ptr<Env> env) {
    step_tick(expr->line, expr->col);

    if (auto* e = dynamic_cast<LiteralExpr*>(expr.get())) {
        switch (e->kind) {
            case LiteralExpr::Kind::Nothing: return Value();
            case LiteralExpr::Kind::Bool: return Value(e->bval);
            case LiteralExpr::Kind::Number: return Value(e->dval);
            case LiteralExpr::Kind::Text: return Value(e->sval);
        }
    }

    if (auto* e = dynamic_cast<InterpTextExpr*>(expr.get())) {
        std::string out;
        for (const auto& seg : e->segments) {
            if (!seg.is_expr) out += seg.text;
            else out += format_value(eval_expr(seg.expr, env), false);
        }
        return Value(out);
    }

    if (auto* e = dynamic_cast<IdentExpr*>(expr.get())) {
        return env->get(e->name, e->line, e->col, &builtin_names);
    }

    if (auto* e = dynamic_cast<ListExpr*>(expr.get())) {
        auto list = std::make_shared<ListObj>();
        for (const auto& item : e->items) {
            Value v = eval_expr(item.expr, env);
            if (item.is_spread) {
                auto spread_items = extract_seq_items(v, "spread", e->line, e->col);
                list->items.insert(list->items.end(), spread_items.begin(), spread_items.end());
            } else {
                list->items.push_back(std::move(v));
            }
        }
        return Value(list);
    }

    if (auto* e = dynamic_cast<MapExpr*>(expr.get())) {
        auto mp = std::make_shared<MapObj>();
        for (const auto& ent : e->entries) {
            if (ent.is_spread) {
                Value sv = eval_expr(ent.value, env);
                if (sv.is_map()) {
                    for (const auto& kv : sv.as_map()->entries) mp->set(kv.first, kv.second);
                } else if (sv.is_struct()) {
                    for (const auto& kv : sv.as_struct()->fields->entries) mp->set(kv.first, kv.second);
                } else {
                    throw KestralError("Cannot spread " + type_name(sv) + " inside a map { ... }.",
                                       e->line, e->col);
                }
                continue;
            }
            std::string k = ent.has_expr_key
                                ? map_key_from_value(eval_expr(ent.expr_key, env), e->line, e->col)
                                : ent.literal_key;
            mp->set(k, eval_expr(ent.value, env));
        }
        return Value(mp);
    }

    if (auto* e = dynamic_cast<ListCompExpr*>(expr.get())) {
        Value it = eval_expr(e->iterable, env);
        auto out = std::make_shared<ListObj>();
        auto step_fn = [&](Value k, Value v) {
            auto local = std::make_shared<Env>(env);
            if (!e->var2.empty()) {
                local->define(e->var1, std::move(k));
                local->define(e->var2, std::move(v));
            } else {
                local->define(e->var1, std::move(v));
            }
            if (!e->cond || is_truthy(eval_expr(e->cond, local))) {
                out->items.push_back(eval_expr(e->elem, local));
            }
        };
        if (it.is_map() || it.is_struct()) {
            const auto& entries = it.is_map() ? it.as_map()->entries : it.as_struct()->fields->entries;
            for (const auto& kv : entries) step_fn(Value(kv.first), kv.second);
        } else {
            auto items = extract_seq_items(it, "iterate", e->line, e->col);
            for (std::size_t i = 0; i < items.size(); ++i) {
                step_fn(Value(static_cast<long long>(i)), items[i]);
            }
        }
        return Value(out);
    }

    if (auto* e = dynamic_cast<MapCompExpr*>(expr.get())) {
        Value it = eval_expr(e->iterable, env);
        auto out = std::make_shared<MapObj>();
        auto step_fn = [&](Value k, Value v) {
            auto local = std::make_shared<Env>(env);
            if (!e->var2.empty()) {
                local->define(e->var1, std::move(k));
                local->define(e->var2, std::move(v));
            } else {
                local->define(e->var1, std::move(v));
            }
            if (!e->cond || is_truthy(eval_expr(e->cond, local))) {
                std::string mk;
                if (e->entry.has_expr_key) {
                    mk = map_key_from_value(eval_expr(e->entry.expr_key, local), e->line, e->col);
                } else if (e->entry.literal_key == e->var1 ||
                           (!e->var2.empty() && e->entry.literal_key == e->var2)) {
                    mk = map_key_from_value(local->get(e->entry.literal_key, e->line, e->col), e->line, e->col);
                } else {
                    mk = e->entry.literal_key;
                }
                out->set(mk, eval_expr(e->entry.value, local));
            }
        };
        if (it.is_map() || it.is_struct()) {
            const auto& entries = it.is_map() ? it.as_map()->entries : it.as_struct()->fields->entries;
            for (const auto& kv : entries) step_fn(Value(kv.first), kv.second);
        } else {
            auto items = extract_seq_items(it, "iterate", e->line, e->col);
            for (std::size_t i = 0; i < items.size(); ++i) {
                step_fn(Value(static_cast<long long>(i)), items[i]);
            }
        }
        return Value(out);
    }

    if (auto* e = dynamic_cast<LambdaExpr*>(expr.get())) {
        auto fo = std::make_shared<FunctionObj>();
        fo->name = e->name;
        fo->param_names = e->param_names;
        fo->param_defaults = e->param_defaults;
        fo->rest_param = e->rest_param;
        fo->body = e->body;
        fo->closure = env;
        return Value(fo);
    }

    if (auto* e = dynamic_cast<UnaryExpr*>(expr.get())) {
        Value v = eval_expr(e->operand, env);
        if (e->op == "not") return Value(!is_truthy(v));
        if (e->op == "-") {
            if (!v.is_number()) {
                throw KestralError("I can only negate a number, not " + type_name(v) + ".",
                                   e->line, e->col);
            }
            return Value(-v.as_number());
        }
    }

    if (auto* e = dynamic_cast<BinaryExpr*>(expr.get())) {
        if (e->op == "and") {
            Value l = eval_expr(e->left, env);
            return is_truthy(l) ? eval_expr(e->right, env) : l;
        }
        if (e->op == "or") {
            Value l = eval_expr(e->left, env);
            return is_truthy(l) ? l : eval_expr(e->right, env);
        }
        if (e->op == "??") {
            Value l = eval_expr(e->left, env);
            return l.is_nothing() ? eval_expr(e->right, env) : l;
        }

        Value l = eval_expr(e->left, env);
        Value r = eval_expr(e->right, env);

        if (e->op == "in" || e->op == "not in") {
            bool found = false;
            if (r.is_text()) {
                if (!l.is_text()) throw KestralError("\"in\" on text needs text on the left.", e->line, e->col);
                found = r.as_text().find(l.as_text()) != std::string::npos;
            } else if (r.is_list()) {
                for (const auto& item : r.as_list()->items) {
                    if (deep_equals(l, item)) { found = true; break; }
                }
            } else if (r.is_map() || r.is_struct()) {
                auto mp = r.is_map() ? r.as_map() : r.as_struct()->fields;
                found = mp->has(map_key_from_value(l, e->line, e->col));
            } else if (r.is_range()) {
                if (l.is_number() && is_whole_number(l.as_number())) {
                    found = r.as_range().contains(static_cast<long long>(l.as_number()));
                }
            } else {
                throw KestralError("\"" + e->op + "\" does not work on " + type_name(r) + ".", e->line, e->col);
            }
            return Value(e->op == "in" ? found : !found);
        }

        if (e->op == "..") {
            if (!l.is_number() || !r.is_number() || !is_whole_number(l.as_number()) || !is_whole_number(r.as_number())) {
                throw KestralError("Ranges (a..b) need whole numbers.", e->line, e->col);
            }
            return Value(RangeVal{static_cast<long long>(l.as_number()),
                                  static_cast<long long>(r.as_number())});
        }
        if (e->op == "==") return Value(deep_equals(l, r));
        if (e->op == "!=") return Value(!deep_equals(l, r));

        if (e->op == "+") {
            if (l.is_text() || r.is_text()) {
                return Value(format_value(l, false) + format_value(r, false));
            }
            if (l.is_list() && r.is_list()) {
                auto out = std::make_shared<ListObj>();
                out->items = l.as_list()->items;
                out->items.insert(out->items.end(), r.as_list()->items.begin(), r.as_list()->items.end());
                return Value(out);
            }
            if (l.is_number() && r.is_number()) return Value(l.as_number() + r.as_number());
            throw KestralError("I can't add " + type_name(l) + " and " + type_name(r) + ".",
                               e->line, e->col);
        }

        if (e->op == "*") {
            if (l.is_number() && r.is_number()) return Value(l.as_number() * r.as_number());
            auto repeat_s = [&](const std::string& s, double times) -> Value {
                if (!is_whole_number(times) || times < 0) {
                    throw KestralError("Text can only repeat a non-negative whole number of times.",
                                       e->line, e->col);
                }
                long long n = static_cast<long long>(times);
                std::string out;
                out.reserve(s.size() * static_cast<std::size_t>(n));
                for (long long i = 0; i < n; ++i) out += s;
                return Value(out);
            };
            if (l.is_text() && r.is_number()) return repeat_s(l.as_text(), r.as_number());
            if (l.is_number() && r.is_text()) return repeat_s(r.as_text(), l.as_number());
            throw KestralError("\"*\" needs numbers (or text * count).", e->line, e->col);
        }

        if (e->op == "<" || e->op == "<=" || e->op == ">" || e->op == ">=") {
            if (l.is_number() && r.is_number()) {
                double a = l.as_number(), b = r.as_number();
                if (e->op == "<") return Value(a < b);
                if (e->op == "<=") return Value(a <= b);
                if (e->op == ">") return Value(a > b);
                return Value(a >= b);
            }
            if (l.is_text() && r.is_text()) {
                if (e->op == "<") return Value(l.as_text() < r.as_text());
                if (e->op == "<=") return Value(l.as_text() <= r.as_text());
                if (e->op == ">") return Value(l.as_text() > r.as_text());
                return Value(l.as_text() >= r.as_text());
            }
            throw KestralError("I can't compare " + type_name(l) + " with " + type_name(r) + ".",
                               e->line, e->col);
        }

        if (!l.is_number() || !r.is_number()) {
            throw KestralError("\"" + e->op + "\" needs numbers.", e->line, e->col);
        }
        double a = l.as_number(), b = r.as_number();
        if (e->op == "-") return Value(a - b);
        if (e->op == "/") {
            if (b == 0.0) throw KestralError("Cannot divide by zero.", e->line, e->col);
            return Value(a / b);
        }
        if (e->op == "%") {
            if (b == 0.0) throw KestralError("Cannot divide by zero.", e->line, e->col);
            return Value(floored_mod(a, b));
        }
        if (e->op == "**") return Value(std::pow(a, b));
    }

    if (auto* e = dynamic_cast<MemberExpr*>(expr.get())) {
        Value obj = eval_expr(e->object, env);
        if (e->optional && obj.is_nothing()) return Value();
        if (obj.is_map()) return obj.as_map()->get(e->member);
        if (obj.is_struct()) {
            const auto& si = obj.as_struct();
            if (si->fields->has(e->member)) return si->fields->get(e->member);
            auto mit = si->type->methods.find(e->member);
            if (mit != si->type->methods.end()) {
                Value self_val = obj;
                std::shared_ptr<FunctionObj> mfn = mit->second;
                auto b = std::make_shared<BuiltinObj>();
                b->name = si->type->name + "." + e->member;
                b->fn = [self_val, mfn](Interp& ip, const std::vector<Value>& args, int ln, int cl) -> Value {
                    bool takes_self = (!mfn->param_names.empty() && mfn->param_names[0] == "self");
                    if (takes_self) {
                        std::vector<Value> full{self_val};
                        full.insert(full.end(), args.begin(), args.end());
                        return ip.call_value(Value(mfn), full, ln, cl);
                    }
                    return ip.call_value(Value(mfn), args, ln, cl);
                };
                return Value(b);
            }
            return Value();
        }
        if (obj.is_enum_type()) {
            const auto& et = obj.as_enum_type();
            for (const auto& spec : et->variants) {
                if (spec.name == e->member) {
                    if (spec.fields.empty()) {
                        return Value(std::make_shared<EnumValueObj>(
                            EnumValueObj{et->name, spec.name, {}}));
                    }
                    std::string ename = et->name;
                    std::string vname = spec.name;
                    std::size_t arity = spec.fields.size();
                    auto ctor = std::make_shared<BuiltinObj>();
                    ctor->name = ename + "." + vname;
                    ctor->fn = [ename, vname, arity](Interp&, const std::vector<Value>& args, int ln, int cl) -> Value {
                        if (args.size() != arity) {
                            throw KestralError(ename + "." + vname + "() needs " +
                                                   std::to_string(arity) + " value" +
                                                   (arity == 1 ? "" : "s") + ", got " +
                                                   std::to_string(args.size()) + ".",
                                               ln, cl);
                        }
                        return Value(std::make_shared<EnumValueObj>(
                            EnumValueObj{ename, vname, args}));
                    };
                    return Value(ctor);
                }
            }
            throw KestralError("Enum \"" + et->name + "\" has no variant \"" + e->member + "\".",
                               e->member_line, e->member_col);
        }
        throw KestralError(make_missing_member_msg(obj, e->member), e->member_line, e->member_col);
    }

    if (auto* e = dynamic_cast<IndexExpr*>(expr.get())) {
        Value obj = eval_expr(e->object, env);
        Value key = eval_expr(e->index, env);
        if (obj.is_map() || obj.is_struct()) {
            auto mp = obj.is_map() ? obj.as_map() : obj.as_struct()->fields;
            return mp->get(map_key_from_value(key, e->line, e->col));
        }
        if (!key.is_number() || !is_whole_number(key.as_number())) {
            throw KestralError("Positions must be whole numbers.", e->line, e->col);
        }
        long long idx = static_cast<long long>(key.as_number());
        if (obj.is_list()) {
            const auto& xs = obj.as_list()->items;
            long long len = static_cast<long long>(xs.size());
            long long real_i = (idx < 0) ? (idx + len) : idx;
            if (real_i < 0 || real_i >= len) {
                throw KestralError("Position " + std::to_string(idx) +
                                       " is outside this list (length " + std::to_string(len) + ").",
                                   e->line, e->col);
            }
            return xs[static_cast<std::size_t>(real_i)];
        }
        if (obj.is_text()) {
            const auto& s = obj.as_text();
            long long len = static_cast<long long>(s.size());
            long long real_i = (idx < 0) ? (idx + len) : idx;
            if (real_i < 0 || real_i >= len) {
                throw KestralError("Position " + std::to_string(idx) +
                                       " is outside this text (length " + std::to_string(len) + ").",
                                   e->line, e->col);
            }
            return Value(std::string(1, s[static_cast<std::size_t>(real_i)]));
        }
        if (obj.is_range()) return Value(obj.as_range().at(idx));
        throw KestralError("Cannot index into " + type_name(obj) + ".", e->line, e->col);
    }

    if (auto* e = dynamic_cast<SliceExpr*>(expr.get())) {
        Value obj = eval_expr(e->object, env);
        return eval_slice(obj, e, [&](const ExprPtr& sub) { return eval_expr(sub, env); });
    }

    if (auto* e = dynamic_cast<TryPropagateExpr*>(expr.get())) {
        Value v = eval_expr(e->inner, env);
        if (v.is_nothing()) throw ReturnSig{Value()};
        if (v.is_enum() && v.as_enum()->enum_name == "Result") {
            const auto& ev = v.as_enum();
            if (ev->variant == "Ok") return ev->fields.empty() ? Value() : ev->fields[0];
            if (ev->variant == "Err") throw ReturnSig{v};
        }
        return v;
    }

    if (auto* e = dynamic_cast<CallExpr*>(expr.get())) {
        auto eval_call_args = [&]() {
            std::vector<Value> args;
            for (const auto& ca : e->args) {
                Value v = eval_expr(ca.expr, env);
                if (ca.is_spread) {
                    auto items = extract_seq_items(v, "spread", e->line, e->col);
                    args.insert(args.end(), items.begin(), items.end());
                } else {
                    args.push_back(std::move(v));
                }
            }
            return args;
        };

        if (auto* mem = dynamic_cast<MemberExpr*>(e->callee.get())) {
            Value obj = eval_expr(mem->object, env);
            if (mem->optional && obj.is_nothing()) {
                eval_call_args();
                return Value();
            }
            std::vector<Value> args = eval_call_args();
            if (obj.is_struct()) {
                const auto& si = obj.as_struct();
                auto mit = si->type->methods.find(mem->member);
                if (mit != si->type->methods.end()) {
                    const auto& mfn = mit->second;
                    bool takes_self = (!mfn->param_names.empty() && mfn->param_names[0] == "self");
                    if (takes_self) {
                        std::vector<Value> full{obj};
                        full.insert(full.end(), args.begin(), args.end());
                        return call_value(Value(mfn), full, e->line, e->col);
                    }
                    return call_value(Value(mfn), args, e->line, e->col);
                }
                if (si->fields->has(mem->member)) {
                    return call_value(si->fields->get(mem->member), args, e->line, e->col);
                }
            }
            if (obj.is_map() && obj.as_map()->has(mem->member)) {
                return call_value(obj.as_map()->get(mem->member), args, e->line, e->col);
            }
            if (obj.is_enum_type()) {
                const auto& et = obj.as_enum_type();
                for (const auto& spec : et->variants) {
                    if (spec.name == mem->member) {
                        if (args.size() != spec.fields.size()) {
                            throw KestralError(et->name + "." + spec.name + "() needs " +
                                                   std::to_string(spec.fields.size()) + " values, got " +
                                                   std::to_string(args.size()) + ".",
                                               e->line, e->col);
                        }
                        return Value(std::make_shared<EnumValueObj>(
                            EnumValueObj{et->name, spec.name, std::move(args)}));
                    }
                }
                throw KestralError("Enum \"" + et->name + "\" has no variant \"" + mem->member + "\".",
                                   mem->member_line, mem->member_col);
            }
            Value fn_val = env->get(mem->member, mem->member_line, mem->member_col, &builtin_names);
            std::vector<Value> full_args;
            full_args.push_back(std::move(obj));
            full_args.insert(full_args.end(), args.begin(), args.end());
            return call_value(fn_val, full_args, e->line, e->col);
        }

        Value callee = eval_expr(e->callee, env);
        std::vector<Value> args = eval_call_args();
        return call_value(callee, args, e->line, e->col);
    }

    if (auto* e = dynamic_cast<PipeExpr*>(expr.get())) {
        Value lhs = eval_expr(e->value, env);
        Value target = eval_expr(e->target_expr, env);
        std::vector<Value> args;
        args.push_back(std::move(lhs));
        for (const auto& ca : e->extra_args) {
            Value v = eval_expr(ca.expr, env);
            if (ca.is_spread) {
                auto items = extract_seq_items(v, "spread", e->line, e->col);
                args.insert(args.end(), items.begin(), items.end());
            } else {
                args.push_back(std::move(v));
            }
        }
        return call_value(target, args, e->target_line, e->target_col);
    }

    if (auto* e = dynamic_cast<IfExpr*>(expr.get())) {
        for (const auto& br : e->branches) {
            if (is_truthy(eval_expr(br.cond, env))) {
                return eval_block_expr(br.body, env);
            }
        }
        if (!e->else_body.empty()) {
            return eval_block_expr(e->else_body, env);
        }
        return Value();
    }

    if (auto* e = dynamic_cast<MatchExpr*>(expr.get())) {
        Value subj = eval_expr(e->subject, env);
        for (const auto& arm : e->arms) {
            if (arm.is_else) {
                if (arm.expr_only) return eval_expr(arm.expr_value, env);
                return eval_block_expr(arm.body, env);
            }
            std::vector<std::pair<std::string, Value>> bindings;
            bool matched = false;
            for (const auto& pat : arm.patterns) {
                std::vector<std::pair<std::string, Value>> cand;
                if (match_pattern_bind(*this, pat, subj, env, cand)) {
                    bindings = std::move(cand);
                    matched = true;
                    break;
                }
            }
            if (!matched) continue;

            if (!arm.guard && bindings.empty()) {
                if (arm.expr_only) return eval_expr(arm.expr_value, env);
                return eval_block_expr(arm.body, env);
            }
            auto arm_env = std::make_shared<Env>(env);
            for (auto& kv : bindings) arm_env->define(kv.first, std::move(kv.second));
            if (arm.guard && !is_truthy(eval_expr(arm.guard, arm_env))) continue;
            if (arm.expr_only) return eval_expr(arm.expr_value, arm_env);
            return eval_block_expr(arm.body, arm_env);
        }
        return Value();
    }

    return Value();
}

Value Interp::call_value(const Value& callee, const std::vector<Value>& args, int line, int col) {
    if (callee.is_builtin()) {
        const auto& b = std::get<std::shared_ptr<BuiltinObj>>(callee.data);
        return b->fn(*this, args, line, col);
    }
    if (callee.is_struct_type()) {
        const auto& st = callee.as_struct_type();
        auto inst = std::make_shared<StructInstanceObj>();
        inst->type = st;
        inst->fields = std::make_shared<MapObj>();
        if (args.size() == 1 && args[0].is_map()) {
            const auto& init_map = args[0].as_map();
            for (std::size_t i = 0; i < st->field_names.size(); ++i) {
                const std::string& fn = st->field_names[i];
                if (init_map->has(fn)) {
                    inst->fields->set(fn, init_map->get(fn));
                } else if (st->field_defaults[i]) {
                    inst->fields->set(fn, eval_expr(st->field_defaults[i], global_env));
                } else {
                    inst->fields->set(fn, Value());
                }
            }
            return Value(inst);
        }
        if (args.size() > st->field_names.size()) {
            throw KestralError(st->name + "() takes at most " + std::to_string(st->field_names.size()) +
                                   " fields, got " + std::to_string(args.size()) + ".",
                               line, col);
        }
        for (std::size_t i = 0; i < st->field_names.size(); ++i) {
            const std::string& fn = st->field_names[i];
            if (i < args.size()) {
                inst->fields->set(fn, args[i]);
            } else if (st->field_defaults[i]) {
                inst->fields->set(fn, eval_expr(st->field_defaults[i], global_env));
            } else {
                throw KestralError(st->name + "() missing value for field \"" + fn + "\".", line, col);
            }
        }
        return Value(inst);
    }
    if (!callee.is_function()) {
        throw KestralError("You tried to call a " + type_name(callee) + " — it is not a function.",
                           line, col);
    }
    const auto& fn = std::get<std::shared_ptr<FunctionObj>>(callee.data);
    std::size_t fixed_max = fn->param_names.size();
    std::size_t min_params = 0;
    for (const auto& d : fn->param_defaults) {
        if (!d) min_params++;
    }
    if (args.size() < min_params || (fn->rest_param.empty() && args.size() > fixed_max)) {
        std::string fname = fn->name.empty() ? "this function" : (fn->name + "()");
        throw KestralError(fname + " needs " + std::to_string(min_params) +
                               (min_params == 1 ? " value" : " values") +
                               ", got " + std::to_string(args.size()) + ".",
                           line, col);
    }
    if (++depth > cfg.max_depth) {
        --depth;
        throw KestralError("Too many nested function calls — recursion went too deep.",
                           line, col, "runtime", false, true);
    }
    struct DepthGuard {
        int& d;
        ~DepthGuard() { d--; }
    } guard{depth};

    auto local = std::make_shared<Env>(fn->closure);
    for (std::size_t i = 0; i < fixed_max; ++i) {
        if (i < args.size()) {
            local->define(fn->param_names[i], args[i]);
        } else if (fn->param_defaults[i]) {
            local->define(fn->param_names[i], eval_expr(fn->param_defaults[i], local));
        } else {
            local->define(fn->param_names[i], Value());
        }
    }
    if (!fn->rest_param.empty()) {
        auto rest = std::make_shared<ListObj>();
        for (std::size_t i = fixed_max; i < args.size(); ++i) rest->items.push_back(args[i]);
        local->define(fn->rest_param, Value(rest));
    }

    try {
        exec_block(fn->body, local, true);
    } catch (const ReturnSig& ret) {
        return ret.value;
    } catch (const StopSig&) {
        throw KestralError("\"stop\" only works inside a loop.", line, col);
    } catch (const SkipSig&) {
        throw KestralError("\"skip\" only works inside a loop.", line, col);
    }
    return Value();
}

RunOutcome run_captured(const std::string& src, const std::vector<std::string>& inputs,
                        const InterpConfig& base_cfg) {
    RunOutcome res;
    std::size_t in_pos = 0;
    InterpConfig cfg = base_cfg;
    std::ostringstream captured;
    bool first = true;
    cfg.print_fn = [&](const std::string& s) {
        if (!first) captured << '\n';
        first = false;
        captured << s;
    };
    cfg.ask_fn = [&](const std::string&) -> Value {
        if (in_pos < inputs.size()) return Value(inputs[in_pos++]);
        return Value();
    };

    try {
        Interp interp(cfg);
        res.last_value = interp.run(src);
        res.text = captured.str();
        res.ok = true;
    } catch (const KestralError& err) {
        res.ok = false;
        res.text = captured.str();
        res.error_msg = err.what();
        res.error_line = err.line;
        res.error_fatal = err.fatal;
        res.error_text = format_error(err, src);
    }
    return res;
}

} // namespace kestral
