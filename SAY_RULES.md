# Say (.say) Rules for AI Assistants

- Indentation: **4 spaces** per block. No semicolons `;`, no curly braces `{}` for blocks. Comments start with `#`.
- Variables & constants: `set name to value`, `keep max_val to value`.
- Literals: `yes`, `no`, `nothing`. String interpolation: `"Hello, {name}!"`.
- I/O: `show expr`, `ask "Prompt"`, `ask number "Prompt"`.
- Comparisons: `equals`, `is not`, `is greater than`, `is less than`, `is at least`, `is at most`, `is nothing`, `is empty`.
- Logic & math: `and`, `or`, `not`, `+`, `-`, `*`, `/`, `mod`.
- Lists: `add item to list`, `remove item from list`, `first of list`, `last of list`, `length of list`.
- Control flow: `if cond:`, `otherwise if cond:`, `otherwise:`, `repeat N times:`, `while cond:`, `for each x in list:`, `stop`, `skip`.
- Functions & types: `define task name(a: number, b: number) -> maybe number:`, `give back value`.
- Blueprints & errors: `define blueprint Name:`, `my.field`, `try:`, `if it fails as reason:`.
- Built-in tests: `check expr equals expected`, `check expr is nothing`.
- Full-stack layout: `setup.say`, `main.say`, `data/`, `server/`, `screens/`, `ai/`, `tests/`.
