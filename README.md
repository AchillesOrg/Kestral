<p align="center">
  <img src="assets/icon.png" alt="Kestral" width="120">
</p>

<h1 align="center">Kestral</h1>

<p align="center">
  A fast, minimal, general-purpose CLI programming language implemented in zero-dependency C++20 (<code>.kes</code>).<br/>
  <strong>Pythonic</strong> ergonomics · <strong>Rust-grade</strong> structs/enums/<code>Result?</code> · <strong>Lua-simple</strong> keywords & syntax · compiles standalone binaries with <code>kestral build</code>.
</p>

```kes
const GREETING = "Hello"

struct User {
  name, role = "builder"
  fn card(self) => "{GREETING}, {self.name} ({self.role})!"
}

fn checkUser(u) {
  defer say "done"
  let name = u?.name ?? "friend"
  give Ok(User(name).card())
}

let nums = [n * n for n in 1..5 if n % 2 == 1]
say nums[::-1], unwrap(checkUser({name: "Ada"}))
```

> **Note:** Looking for the legacy pure-JS runtime? It lives archived in `kestral-js`. For the browser studio, see **[AchillesOrg/Kestral-Studio](https://github.com/AchillesOrg/Kestral-Studio)**. This repository hosts the native C++20 `kestral` v3.0 runtime, standalone binary compiler, `nana` TUI editor, and interactive CLI curriculum.

## Install

**macOS & Linux:**
```sh
curl -fsSL https://raw.githubusercontent.com/AchillesOrg/Kestral/main/install.sh | sh
```

**Windows (PowerShell):**
```powershell
irm https://raw.githubusercontent.com/AchillesOrg/Kestral/main/install.ps1 | iex
```

**Build from Source (C++20):**
```sh
git clone https://github.com/AchillesOrg/Kestral.git
cd Kestral
make
make test
make install
```

Or with CMake:
```sh
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure
```

## CLI Usage

```sh
kestral                         # interactive multiline REPL
kestral examples/primes.kes     # run a .kes file
kestral build app.kes -o app    # compile a .kes program into a standalone binary
kestral compile app.kes -o app  # alias for build (add --run to run right away)
kestral -e 'say "hi".upper()'   # evaluate an inline snippet
kestral check script.kes        # check syntax without running
kestral nana [file.kes]         # open the minimalist nana TUI editor
kestral learn                   # start the 10-lesson interactive TUI course
kestral learn --list            # view curriculum and completion progress
kestral banner                  # print the Kestral startup card
```

Pass `--bg mica` (default transparent terminal surface) or `--bg black` (minimal `#000000` black surface) to `kestral nana` or `kestral learn`, or press `t` inside any menu to switch live.

## Built-in `nana` TUI Editor

- Live `.kes` syntax highlighting (`//` comments, `{expr}` string interpolation, keywords, `|>`, `=>`, `??`, built-ins)
- Starter templates with live preview, `.kes` file browser, smart auto-indent after `{`, and live syntax validation
- **Adaptive & Minimalist**: hairline chrome (zero full-width solid bars), explicit cursor row positioning with `SIGWINCH` live resize, and selectable **Mica (transparent)** or **Pure Black (`#000000`)** surface
- Shortcuts: `Ctrl+S` Save · `Ctrl+R` Run · `Ctrl+B` Build binary · `Ctrl+P` Menu · `Ctrl+K` Cut · `Ctrl+U` Paste · `Ctrl+G` Help · `Ctrl+X` Exit

## Interactive Course (`kestral learn`)

10 progressive CLI-first lessons inside an adaptive split-pane terminal IDE (Brief & Tests left, `nana` editor right) culminating in **Lesson 10 — Capstone: Number Cruncher**:

1. Hello & Text Cards · 2. Functions & Defaults · 3. If Expressions & Match · 4. Loops, Ranges & Methods · 5. Lists, Maps & Word Counts · 6. Closures & State · 7. CLI Arguments & Boxed Output · 8. Files & Error Recovery · 9. Interactive Input Loops · 10. **Capstone: Number Cruncher**

## Documentation

- [Tutorial (`TUTORIAL.md`)](TUTORIAL.md) — Complete 10-lesson CLI walkthrough
- [Language Guide (`docs/language.md`)](docs/language.md) — Syntax, expressions, closures, `match`, `use`
- [Built-ins Reference (`docs/builtins.md`)](docs/builtins.md) — All 45+ built-in functions
- [CLI & `nana` TUI (`docs/cli-and-nana.md`)](docs/cli-and-nana.md) — Commands, REPL, `nana`, and `kestral learn`

## License

MIT
