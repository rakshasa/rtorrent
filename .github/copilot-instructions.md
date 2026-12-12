# Copilot Behavior Guidelines
- The environment is strictly Ubuntu 22.04.
- All compilation tools (automake, aclocal, libtoolize, autoconf) are fully pre-installed.
- Never suggest commands that probe the system architecture, OS release version, or package manager availability.
- Always output direct compilation commands without environment-checking wrappers.

# Environment Initialization & Session Scope
- **This session may start account-scoped without a repository checkout.**
- Before working in a repository or on its branch, read that repository's `.github/copilot-instructions.md`, even if the session started in another repository.
- If the repository files are not present in the current working directory, you must immediately perform a repository checkout to establish the workspace.
- **Explicitly initialize standard tool paths.** Ensure `/usr/bin`, `/usr/local/bin`, and `/usr/share/aclocal` are actively appended to the PATH and fully exported before running any tools, preventing "aclocal not found" errors.

# Tool Usage & Approvals
- Prefer dedicated read-only file and search tools for inspection, and the patch tool for edits, rather than shell commands where practical. Keep searches scoped to the task.
- Keep shell commands simple and purpose-specific; avoid combining read-only inspection with edits, builds, or Git writes. Request required approvals normally and do not try to bypass them by copying files, changing tools, or altering permissions.
- Do not push to `master`; use the task's agent-created branch. Do not assume an unchanged GitHub Actions workflow makes a push risk-free: workflows may execute changed code or process its artifacts.

# Project Architecture & Bootstrapping Strategy
- **This is a barebones Autotools repository** centered around `configure.ac` and `Makefile.am`.
- **There is no `autogen.sh`, `bootstrap`, or pre-generated `configure` script.** Do not look for or check for their existence.
- Skip all environment verification loops. Once the workspace is established, proceed directly to these sequential execution steps:
  1. `autoreconf -ivf`
  2. `./configure`
  3. `make`

# Test Constraints & Push-First Philosophy
- **Cap iterative debugging:** You may attempt up to 2 or 3 quick build-and-test iterations to fix obvious compilation errors or test failures. 
- **Avoid deep rabbit holes:** Do not spend excessive tokens trying to resolve complex, stubborn, or edge-case failures on your own. If a fix isn't clear after a couple of runs, stop modifying the code.
- **Push for review:** Once your brief testing passes—or once you hit the 2–3 attempt limit—immediately execute the Session Completion Protocol below so the user can review the code.

# Push New Branches & Session Completion Protocol
- **Branch Selection:**
  - If the user explicitly asks to commit to a particular branch, use that branch.
  - Otherwise, commit directly to a branch only if it is clearly agent-created for the current work.
  - For any other base branch, or if in doubt, create and switch to a new branch before committing. A branch is not agent-created merely because the agent has previously worked on it.
- **Mandatory Finalization (Do Not Skip):** You are **strictly forbidden** from concluding your session or outputting your final summary until you have executed these exact git commands in your terminal:
  1. `git add -A`
  2. `git commit -m "<descriptive summary of changes>"`
  3. `git push -u origin HEAD`
  4. `git status` (Verify that the working tree is clean and the branch is up to date with the remote).
- **Zero-Artifact Rule:** Never leave uncommitted changes, local-only branches, or unpushed commits sitting in the agent session. Your final message to the user must include the exact name of the pushed branch and the commit hash.

# C++ Code Style & Header Structure
- **Match existing repository conventions strictly:** Before writing or refactoring any header or source file, inspect existing files in the repository for macro guards, typedef ordering, naming conventions, and comment blocks, and mirror them verbatim.
- **Separate declarations from definitions:** Inside a `class` or `struct` declaration, include ONLY member function declarations. NEVER write inline function bodies inside the class declaration.
- **Out-of-line inline definitions:** Place ALL `inline` member function definitions at the bottom of the header file, outside the class body, explicitly prefixed with `inline`.
- **Preserve whitespace and alignment:** In classes, align member names and function names to column 22 by default, using a later column if needed for longer types. Align names and `=` in adjacent declarations and assignments, and align `{` in adjacent braced initializers and single-line function definitions, as in existing code.
- **Review formatting after code generation:** Make a separate pass to align changed and surrounding declarations, assignments, and indentation. Ensure header includes follow the established order.
- **Separate conditionals:** Put a blank line before an `if` statement when it follows another statement; omit it at the start of a block.
- **Make control flow convey intent:** Handle exceptional, uncommon, or less likely cases in a separate block with an early return, then leave the usual path unindented outside an `else`. Prefer an unbraced `if` for a single return, including for `if constexpr` when valid. Keep state transitions and their normal sequence explicit; avoid duplicated wraparound checks and unnecessary temporary variables. Do not complicate control flow merely to emphasize this distinction.
- **Keep conditional assignments readable:** Prefer an immediately invoked lambda with an early return over a long or complex ternary expression, especially when its branches contain function calls with long arguments. Preserve short, clear ternary expressions.
- **Use value initialization:** Prefer `type value{};` over `type value = 0;` and use empty `{}` for zero, false, or null member initializers rather than spelling out their values.
- **Avoid unnecessary manager locals:** For a couple of manager calls, especially on slow paths, call `runtime::foo_manager()->...` directly. Only cache the pointer when there are more than a couple of calls; name it `foo_manager`, not a plural of the managed objects.
- **Make local types clear:** Prefer `auto&` and `auto*` when declaring references and pointers to make their use visible. Spell out simple scalar types such as `bool` and `int` instead of using `auto`.
- **Brace nested control statements:** When an `if`, `for`, or similar control statement contains another control statement as its only body, brace the outer body.
