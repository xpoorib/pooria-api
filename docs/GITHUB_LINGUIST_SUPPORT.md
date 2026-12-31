# GitHub Linguist Support — POORIA

**Status tracker for official Linguist recognition (mission Part 16).**
Date: 2026-12-14. Rule: local ≠ submitted ≠ accepted ≠ deployed — only
the last state may be claimed as "official recognition".

## Status matrix

| Item | Status | Evidence |
|---|---|---|
| Local syntax grammar | **DONE (local)** | `vscode/syntaxes/pooria.tmLanguage.json` — `source.pooria`, 14 top-level patterns + 14 repository rules; all 31 spec §2.4 keywords, spec §5.1 type names (`List`/`Map` added 2026-12-14), comments, strings, escapes, numbers; 29 grammar tests in `vscode` suite (89 total, CI) |
| Grammar ↔ spec consistency | **DONE (local)** | keyword list cross-checked against `spec/POORIA.md` §2.4; no invented syntax |
| Language definition (draft) | **PREPARED (local, below)** | entry follows upstream format; `language_id` omitted per upstream rule (they assign) |
| Samples | **PREPARED (local)** | `examples/` — 4 programs, all compile **and run** under the `tests/examples.sh` gate (fizzbuzz/stats/wordcount/showcase). At submission: copy ≥2 representative, non-tutorial files into upstream `samples/POORIA/` (they reject "hello world"; showcase + stats qualify) |
| Upstream requirements audit | **DONE** | see below — one hard requirement unmet |
| Upstream PR | **NOT OPENED — blocked by policy** | would be closed per upstream usage rule (see blocker) |
| Upstream review / acceptance | n/a | — |
| Deployed to github.com | n/a | — |

## Upstream requirements audit (from `github-linguist/linguist` CONTRIBUTING.md, fetched 2026-12-14)

| Requirement | POORIA status |
|---|---|
| Entry in `languages.yml`, `language_id` omitted initially | draft ready (insert between `Pony` and `Portugol`, case-insensitive name order) |
| TextMate grammar via `script/add-grammar` (Docker required) | grammar ready; **script needs Docker — unavailable in this sandbox** (local blocker) |
| ≥1 sample, non-tutorial, small enough for diff view | ready (`examples/showcase.pooria`, `examples/stats.pooria`) |
| **Shared extension** | Not applicable after the migration: POORIA uses `.pooria`; Portugol retains `.por` |
| **Usage: ≥2000 indexed files for the extension in the last year, excluding forks** | **Re-audit required before submission.** The 2026-12-14 search used the former `.por` extension: `extension:por` = **32,608 files** (overwhelmingly Portugol) and `extension:por pooria` = **0**. POORIA now has **26 `.pooria` files** in this repository (forks excluded); rerun the search for `.pooria` rather than reusing those counts |
| PR template + in-the-wild search link | template cannot be truthfully filled today (no third-party usage to link) |
| License for samples | repo examples are project-authored; can be stated MIT-covered with Linguist at submission |

## Blocker and legitimate paths to clear it

Upstream policy (verbatim requirement): *"at least 2000 files per
extension indexed in the last year, excluding forks … we do not accept
PRs for very new or hobby languages, and will close any such PRs."*

**We will not open the PR until this bar can be met honestly.**
Legitimate paths only (no artificial repositories, no stat manipulation):

1. Real adoption: POORIA programs appearing in independent public
   repositories over time (tutorials, courses, downstream projects).
2. Re-run the search audit quarterly; update this file with fresh
   counts.
3. When ≥2000 is plausible: fork `github-linguist/linguist`, run
   `script/add-grammar https://github.com/xpoorib/pooria-language`
   (needs Docker), add `samples/POORIA/` (≥2 files), add a disambiguation
   heuristic only if upstream identifies an actual extension collision,
   generate `language_id` via `script/update-ids`, open
   **"Add POORIA programming language support"** using their PR
   template with the real search link.

## Prepared language definition (draft — not submitted)

```yaml
POORIA:
  type: programming
  color: "#4f8fd4"
  extensions:
  - ".pooria"
  tm_scope: source.pooria
  ace_mode: text
```

Notes: **Portugol** remains registered for **`.por`** (language_id
832391833). POORIA's draft uses `.pooria`, so it does not share that
extension and the former collision no longer requires a heuristic. The
two languages are unrelated (Portugol = Portuguese pseudo-Pascal; POORIA
= statically typed, `.`-terminated statements, `function … end`). If
upstream identifies another overlapping extension, apply its two-sample
rule and use POORIA's distinctive `use … .` / `function name(...) as T` /
statement-terminating `.` patterns for disambiguation.

## Repository integration (Part 16 Step 8)

- `.pooria` sources: 4 gated examples, all compile and run in CI.
- Grammar consistent with spec (verified above).
- Documentation states extension/language identity without badges or
  recognition claims; README/ROADMAP claims audited 2026-12-14
  (`docs/FINAL_ENGINEERING_AUDIT.md` §3).
- No false claim of official recognition appears anywhere; this file is
  the single source of truth for that status.
