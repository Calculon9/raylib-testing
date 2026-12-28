# AGENTS.md

A C11 game and editor built on raylib, with CMake (see `README.md`). Complete tasks while preserving existing
behaviour unless the user asks otherwise.

## Rules
- Add small comments describing the logic and type of operation, not excessively; explain any new concept or trick
  more fully. Every function has a description.
- UK English.
- Don't commit or push unless the user says so.
- No bandaid fixes: extend existing functionality and APIs, or create new ones.
- Unify new work with existing systems and code rather than building separate ones.
- Existing patterns first, special cases last. Before writing new code, find how the codebase already does the same
  kind of thing (input route chains, the command system, tool settings and option cards, the component registry,
  shared 2D/3D modules) and use it. Don't add a one-off branch, flag or gate when a pattern exists; if you extend a
  pattern, extend it for every user of it. If no pattern fits, say so and propose a new one, and do not quietly
  special-case.
- Design for the next user of the code: put shared logic in one module with a small API so a second caller (2D and 3D,
  editor and play mode) reuses it instead of copying it.
- Read code before changing it. Search before reading whole files, and don't repeat the same search, command or failed
  edit.
- Verify as `.kiro/steering/verification.md` says for the kind of change.

## Style
- C11 and the standard library, unless the project already uses another library (raylib, cJSON, Mini-XML).
- Match the existing style. Descriptive names, no unnecessary allocations, small targeted edits.
- Choose the simplest correct solution that keeps the architecture clean and performance good.

## Where things are
- `include/` headers, `src/` sources, `tests/` tests, `tools/` test and lab scripts.
- `docs/REPOSITORY_GUIDE.md` is an index into `docs/guide/*.md`; search the one you need.
- Build: `cmake --preset debug` then `cmake --build --preset debug` (details in `.kiro/steering/build.md`).

## When to ask
- Ask before changing behaviour the user relies on, a file format, or anything that destroys data.
- Ask when a design choice has real trade-offs; give a recommendation.
- Otherwise use the repository to answer questions and proceed. Don't narrate steps or explain the plan unless asked.
