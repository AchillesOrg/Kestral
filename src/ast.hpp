#pragma once

#include <memory>
#include <string>
#include <vector>

namespace kestral {

struct Expr {
    int line = 0;
    int col = 0;
    virtual ~Expr() = default;
};

struct Stmt {
    int line = 0;
    int col = 0;
    virtual ~Stmt() = default;
};

using ExprPtr = std::shared_ptr<Expr>;
using StmtPtr = std::shared_ptr<Stmt>;

struct LiteralExpr : Expr {
    enum class Kind { Nothing, Bool, Number, Text };
    Kind kind = Kind::Nothing;
    bool bval = false;
    double dval = 0.0;
    std::string sval;
};

struct InterpTextExpr : Expr {
    struct Segment {
        bool is_expr = false;
        std::string text;
        ExprPtr expr;
    };
    std::vector<Segment> segments;
};

struct IdentExpr : Expr {
    std::string name;
};

struct ListItem {
    ExprPtr expr;
    bool is_spread = false;
};

struct ListExpr : Expr {
    std::vector<ListItem> items;
};

struct MapExpr : Expr {
    struct Entry {
        std::string literal_key;
        bool has_expr_key = false;
        bool is_spread = false;
        ExprPtr expr_key;
        ExprPtr value;
    };
    std::vector<Entry> entries;
};

struct ListCompExpr : Expr {
    ExprPtr elem;
    std::string var1;
    std::string var2;
    ExprPtr iterable;
    ExprPtr cond;
};

struct MapCompExpr : Expr {
    MapExpr::Entry entry;
    std::string var1;
    std::string var2;
    ExprPtr iterable;
    ExprPtr cond;
};

struct UnaryExpr : Expr {
    std::string op; // "-" | "not"
    ExprPtr operand;
};

struct BinaryExpr : Expr {
    std::string op;
    ExprPtr left;
    ExprPtr right;
};

struct CallArg {
    ExprPtr expr;
    bool is_spread = false;
};

struct CallExpr : Expr {
    ExprPtr callee;
    std::vector<CallArg> args;
};

struct MemberExpr : Expr {
    ExprPtr object;
    std::string member;
    bool optional = false; // `a?.b`
    int member_line = 0;
    int member_col = 0;
};

struct IndexExpr : Expr {
    ExprPtr object;
    ExprPtr index;
};

struct SliceExpr : Expr {
    ExprPtr object;
    ExprPtr start; // optional
    ExprPtr stop;  // optional
    ExprPtr step;  // optional
};

struct TryPropagateExpr : Expr {
    ExprPtr inner;
};

struct PipeExpr : Expr {
    ExprPtr value;
    ExprPtr target_expr;
    std::vector<CallArg> extra_args;
    int target_line = 0;
    int target_col = 0;
};

struct LambdaExpr : Expr {
    std::string name;
    std::vector<std::string> param_names;
    std::vector<ExprPtr> param_defaults;
    std::string rest_param;
    std::vector<StmtPtr> body;
};

struct IfBranch {
    ExprPtr cond;
    std::vector<StmtPtr> body;
};

struct IfExpr : Expr {
    std::vector<IfBranch> branches;
    std::vector<StmtPtr> else_body;
};

struct MatchPattern {
    enum class Kind { Expr, Wildcard, Binding, Enum, List, Map };
    Kind kind = Kind::Expr;
    ExprPtr expr;
    std::string bind_name;
    std::string enum_prefix;
    std::string variant;
    std::vector<MatchPattern> sub_pats;
    std::string rest_name;
    struct MapFieldPat {
        std::string key;
        std::shared_ptr<MatchPattern> pat;
    };
    std::vector<MapFieldPat> map_fields;
};

struct MatchArm {
    bool is_else = false;
    std::vector<MatchPattern> patterns;
    ExprPtr guard;
    std::vector<StmtPtr> body;
    bool expr_only = false;
    ExprPtr expr_value;
};

struct MatchExpr : Expr {
    ExprPtr subject;
    std::vector<MatchArm> arms;
};

struct DestructTarget {
    enum class Kind { Name, List, Map };
    Kind kind = Kind::Name;
    std::string name;
    std::vector<DestructTarget> list_items;
    std::string rest_name;
    struct MapItem {
        std::string key;
        std::string alias;
        ExprPtr default_val;
    };
    std::vector<MapItem> map_items;
};

struct LetStmt : Stmt {
    bool is_const = false;
    DestructTarget target;
    ExprPtr value;
};

struct AssignStmt : Stmt {
    ExprPtr target; // IdentExpr | MemberExpr | IndexExpr
    std::string op; // "=" | "+=" | "-=" | "*=" | "/=" | "%="
    ExprPtr value;
};

struct FnStmt : Stmt {
    std::string name;
    std::vector<std::string> param_names;
    std::vector<ExprPtr> param_defaults;
    std::string rest_param;
    std::vector<StmtPtr> body;
};

struct StructStmt : Stmt {
    struct Field {
        std::string name;
        ExprPtr default_val;
    };
    std::string name;
    std::vector<Field> fields;
    std::vector<std::shared_ptr<FnStmt>> methods;
};

struct ImplStmt : Stmt {
    std::string target_name;
    std::vector<std::shared_ptr<FnStmt>> methods;
};

struct EnumStmt : Stmt {
    struct Variant {
        std::string name;
        std::vector<std::string> fields;
    };
    std::string name;
    std::vector<Variant> variants;
};

struct DeferStmt : Stmt {
    std::vector<StmtPtr> body;
};

struct SayStmt : Stmt {
    std::vector<ExprPtr> args;
};

struct GiveStmt : Stmt {
    ExprPtr value; // optional
};

struct StopStmt : Stmt {};
struct SkipStmt : Stmt {};

struct WhileStmt : Stmt {
    ExprPtr cond;
    std::vector<StmtPtr> body;
};

struct LoopStmt : Stmt {
    ExprPtr count;
    std::vector<StmtPtr> body;
};

struct ForStmt : Stmt {
    std::string var1;
    std::string var2; // empty unless `for i, x in ...`
    bool has_destruct = false;
    DestructTarget destruct_target;
    ExprPtr iterable;
    std::vector<StmtPtr> body;
};

struct TryStmt : Stmt {
    std::vector<StmtPtr> try_body;
    std::string err_var;
    std::vector<StmtPtr> catch_body;
};

struct FailStmt : Stmt {
    ExprPtr value;
};

struct UseStmt : Stmt {
    ExprPtr path;
};

struct ExprStmt : Stmt {
    ExprPtr expr;
};

struct Program {
    std::vector<StmtPtr> body;
};

} // namespace kestral
