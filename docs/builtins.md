# Kestral Built-in Functions Reference (v3.0)

Every built-in works both standalone (`upper("hi")`, `[3, 1].sort()`) and in `|>` pipelines (`"hi" |> upper`).

## Input & Conversion
- `ask(prompt?)` — read a line from stdin (`nothing` on EOF)
- `type(value)` — type name (`"number"`, `"text"`, `"bool"`, `"list"`, `"map"`, `"range"`, `"function"`, `"struct name"`, `"enum name"`, `"nothing"`)
- `str(value)` — format value as text
- `num(text)` — parse text into a number (fails on invalid text)
- `int(value)` — truncate decimals from number or numeric text
- `list(value)` — convert range, text, or map keys into a list
- `copy(value)` — deep independent copy of a list or map

## Result & Safe Calling
- `Ok(value)`, `Err(error)` — construct `Result` variants (compatible with postfix `?` and `match`)
- `isOk(res)`, `isErr(res)` — test `Result` variant
- `unwrap(res)`, `unwrapOr(res, fallback)` — extract `Ok` value or fall back safely
- `tryCall(fn)` — invoke zero-arg function and capture non-fatal errors as `Ok(v)` or `Err(msg)`

## JSON
- `jsonParse(text)` — parse JSON into Kestral maps, lists, numbers, text, bools, and `nothing`
- `jsonStringify(val, pretty?)` — serialize Kestral values (maps, structs, lists, primitives) into JSON

## Math
- `abs(n)`, `floor(n)`, `ceil(n)`, `sqrt(n)`
- `round(n, digits?)` — half-away-from-zero rounding (supports negative `digits`)
- `min(a, ...)` / `min(list)` and `max(a, ...)` / `max(list)`
- `sum(list)` — sum numeric list or range
- `random()` — float in `[0, 1)`
- `randomInt(low, high)` — inclusive integer in `[low, high]`

## Lists, Maps, Structs & Ranges
- `len(val)` — item/char/key/field/element count
- `push(list, vals...)`, `pop(list)`, `remove(list_or_map, key_or_index)`
- `slice(seq, from, to?)`, `reverse(seq)`
- `sort(seq, key_fn?)`, `unique(seq)`
- `keys(map_or_struct)`, `values(map_or_struct)`, `entries(map_or_struct)`
- `contains(container, item)`, `find(seq, item)`
- `zip(a, b)`, `enumerate(seq, start?)`, `flatten(list)`, `chunk(seq, size)`, `range(end | start, end, step?)`, `merge(map1, map2, ...)`

## Higher-Order Functions
- `map(seq, fn)` — passes `(item)` or `(item, index)` when `fn` takes 2+ params
- `filter(seq, fn)`, `reduce(seq, fn, start?)`, `any(seq, fn)`, `all(seq, fn)`
- `flatMap(seq, fn)`, `groupBy(seq, key_fn)`

## Text & Regex
- `upper(s)`, `lower(s)`, `trim(s)`
- `split(s, sep?)`, `join(seq, sep?)`, `replace(s, old, new)`
- `startsWith(s, prefix)`, `endsWith(s, suffix)`, `repeat(s, count)`
- `padLeft(s, width, ch?)`, `padRight(s, width, ch?)`, `lines(s)`, `chars(s)`
- `regexMatch(s, pattern)`, `regexFindAll(s, pattern)`, `regexReplace(s, pattern, repl)`

## System, Files & Terminal Helpers
- `args()` — CLI arguments passed after the `.kes` script
- `env(name)` — environment variable (`nothing` if unset)
- `now()` — current Unix timestamp in seconds (fractional milliseconds)
- `sleep(ms)` — pause execution for `ms` milliseconds
- `cwd()`, `listDir(path?)`, `mkdir(path)`, `removeFile(path)`
- `fileExists(path)`, `readFile(path)`, `writeFile(path, content)`
- `shell(cmd)` — execute shell command and return `{ok, code, out}`
- `exit(code?)` — exit process with optional status code
- `box(text, title?)` — wrap output in rounded Unicode box
- `color(text, style)` — apply ANSI color (`red`, `green`, `yellow`, `blue`, `magenta`, `cyan`, `white`, `gray`, `bold`, `dim`)
- `clear()` — clear terminal screen
- `assert(cond, msg?)` — fail with `msg` if falsy
