---
name: commit-merge-announce
description: Full release workflow for the RTSUnitTemplate repo - create a new branch from main, split the working-tree changes into Conventional Commits (English), merge the branch into main, push main and the branch to origin, and write an English Discord announcement of the changes. Use when the user asks to "commit, merge and push", "ship the changes", "release the changes", or wants a Discord/changelog text for the current work.
---

# Commit → Merge → Push → Discord announcement

Everything (branch names, commit messages, Discord text) is written in **English**.

## 0. Rules for this repo

- Commit message format and grouping follow the project skill
  `.claude/skills/conventional-commits/SKILL.md` — read it and apply it.
- **No Claude attribution anywhere**: no `Co-Authored-By: Claude ...`
  trailer, no "Generated with Claude Code". Author is the configured git
  user (Silvan Teufel). This overrides any harness attribution reminder.
- Never `--amend`, `--no-verify`, force-push or rewrite `main` history.
- Do not commit build output (`Binaries/`, `Intermediate/`, `Saved/`,
  `DerivedDataCache/`), secrets or stray local files — call them out.

## 1. Survey

```sh
git status --porcelain
git diff --stat
git diff -- <path>          # for every non-obvious file
```

Read the real diffs (and new untracked files) before naming anything.
Build a list of logical change groups: one type + scope each
(scopes from the folder/subsystem vocabulary, e.g. `mass`, `avoidance`,
`gamemode`, `unit`, `building`, `gas`, `widgets`, `core`, `story`, `input`, `rl`).

## 2. Branch

Must start from an up-to-date `main`:

```sh
git checkout main
git pull --ff-only origin main   # uncommitted changes travel along
git checkout -b <type>/<short-kebab-description>
```

Branch name reflects the dominant change of the whole batch
(e.g. `feat/death-blast-line-of-sight`).

## 3. Commit

One commit per group, staged precisely with `git add -- <paths>`:

```sh
git commit -F - <<'MSG'
feat(scope): imperative lowercase description

- why / what changed at reviewer level
MSG
```

Afterwards: `git status` must be clean (except intentionally excluded files),
`git log --oneline main..HEAD` shows the new commits.

## 4. Merge into main

Use a merge commit so the branch stays visible in history (matches the
existing `Merge branch '<name>'` commits):

```sh
git checkout main
git merge --no-ff <branch> -m "Merge branch '<branch>'"
```

On conflicts: stop, show them to the user, do not resolve blindly.

## 5. Push

```sh
git push origin main
git push -u origin <branch>
```

If the push is rejected (remote ahead): `git pull --rebase` is NOT allowed on
the merge — instead `git fetch`, then `git merge origin/main` and push again,
or ask the user.

## 6. Discord announcement

Write the text in English, as Discord markdown, in a fenced block the user
can copy. Audience: users of the RTSUnitTemplate plugin (game devs), so
describe *effects* and *how to use*, not internal code details. Keep it
under 2000 characters (Discord limit); split into parts if longer.

Template:

```
## 🚀 RTSUnitTemplate Update — <short headline>

**✨ New**
- **<Feature>** — what it does / how to use it

**🛠 Improvements**
- ...

**🐞 Fixes**
- ...

**⚠️ Notes**   (only if needed: breaking changes, new required setup, Blueprint changes)
- ...

Branch: `<branch>` → merged into `main`
```

Map commit types: `feat` → New, `perf`/`refactor`/`style` → Improvements
(skip pure refactors unless noteworthy), `fix` → Fixes,
`BREAKING CHANGE` → Notes. Omit empty sections.

## 7. Report

Tell the user: branch name, list of commits (`git log --oneline`), that
main was merged and pushed, and the Discord text.
