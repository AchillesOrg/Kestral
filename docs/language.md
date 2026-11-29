# Kestral Language Reference (v3.0)

## Values & Types

| Type | Examples | Notes |
| --- | --- | --- |
| `number` | `42`, `3.14`, `-7` | Double-precision with tidy printing (`0.1 + 0.2 == 0.3`) |
| `text` | `"hello"`, `'hi'`, `"sum={1+2}"` | Supports `{expr}` interpolation, negative indexing, and Pythonic slicing `s[::-1]` |
| `bool` | `true`, `false` | Truthy except `false`, `nothing`, `0`, `""`, and `Err(...)` |
| `nothing` | `nothing` | Returned by missing map keys, `?.` optional chaining, or empty functions |
| `list` | `[1, ...other, 2]` | Reference semantics (`copy()` clones deeply), spread, slicing `xs[1:4:2]`, comprehensions |
| `map` | `{name, ...base, 1: "one"}` | Insertion-ordered key/value store with shorthand keys, spread `...`, comprehensions |
| `range` | `1..10`, `5..1` | Inclusive integer range; sliceable (`(1..10)[::2]`), indexable, and iterable |
| `struct` | `struct Point { x = 0, y = 0 }` | Construct via `Point(1, 2)` or `Point({y: 5})`, attach methods inside `struct` or `impl` |
| `enum` | `enum Shape { Point, Circle(r) }` | Tagged variants (`Shape.Point`, `Shape.Circle(3)`), matched structurally in `match` |
| `Result` | `Ok(value)`, `Err(reason)` | Built-in tagged result enum compatible with postfix `?` propagation and `unwrapOr()` |
| `function` | `fn(a, ...rest) => rest` | First-class lexical closures with default parameters and variadic `...rest` |

## Bindings & Destructuring

- `let x = 1` — mutable variable binding
- `const PI = 3.14` — immutable binding (reassignment raises an error)
- List unpacking: `let [head, ...tail] = [1, 2, 3]`
- Map / struct unpacking with aliases & defaults: `let { name, port: p = 8080 } = cfg`
- Loop unpacking: `for [a, b] in zip(xs, ys) { ... }`

## Operators (Precedence High to Low)

1. Call `()`, spread call `f(...xs)`, index `[]`, slice `xs[start:stop:step]`, member `.`, optional chaining `?.`, postfix try `?`
2. `**` (right-associative power)
3. Unary `-`
4. `*`, `/`, `%` (floored modulo)
5. `+` (numbers, text concatenation, list concatenation), `-`
6. `..` (inclusive range)
7. `==`, `!=`, `<`, `<=`, `>`, `>=`, `in`, `not in`
8. `not`
9. `and`, `or` (short-circuiting, returns deciding operand)
10. `??` (`nothing`-coalescing)
11. `|>` (pipeline: `x |> f(y)` calls `f(x, y)`)

## Comprehensions, Pattern Matching & `defer`

- **List & Map Comprehensions**: `[x * 2 for x in 1..10 if x % 2 == 0]` and `{k: v * 10 for k, v in m if v > 0}`
- **Pattern Matching & Guards**:
  ```kes
  match res {
    Ok(x) if x > 10 => "large: {x}"
    Ok(x) => "ok: {x}"
    Err(msg) => "error: {msg}"
    _ => "fallback"
  }
  ```
  Supports literals, ranges (`80..89`), enums (`Ok(x)`, `Shape.Circle(r)`), lists (`[a, ...rest]`), maps (`{kind: "ping", id}`), wildcards (`_`), and `if` guards.
- **`defer`**: `defer cleanup()` or `defer { ... }` runs in LIFO order whenever the enclosing block or function exits (normal exit, `give`, `?`, `stop`, `skip`, or caught error).
- **Modules**: `use "tools.kes"` loads another file relative to the running script (and is automatically bundled by `kestral build`).
