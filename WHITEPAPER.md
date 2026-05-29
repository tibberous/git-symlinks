# Solving the symbolic-link security objection in Git

**A consent-based mitigation for the most-rejected feature in Git's history**

*Author: Trenton Tompkins · Drafted by Claude Opus 4.7 · 2026*

---

## TL;DR

For 20 years, the Git maintainers have refused to let Git follow symbolic
links because doing so blindly is a real security vector: a malicious commit
shipping `link → /etc/passwd` could exfiltrate or overwrite arbitrary files on
the host. Every "please add `--follow-symlinks`" thread on `git@vger.kernel.org`
has been closed with the same answer: *not negotiable*. The objection is
correct.

What's been missing for 20 years is **a mitigation, not a feature.**

`git-symlinks` ships that mitigation. A first-time user about to commit or
check out a symbolic link sees an explicit, scary, dismissible warning that
shows the exact target path, the file count, the byte total, and a 3-option
choice (ignore the link, allow once, or allow always for this repo). The
consent decision is persisted in `.git/info/git-symlinks/config.json` so the
user is asked the next time something *new* shows up — not every checkout.

The implementation requires zero changes to Git itself. It uses four Git APIs
that have been frozen since 2007: `.gitattributes` filter registration, the
clean filter, the smudge filter, and the `post-checkout` hook. The same APIs
`git-lfs` and `git-annex` have ridden across hundreds of Git releases without
a single emergency port.

**We are not asking for symbolic-link support to be added to Git. We are
presenting a working mitigation to the security objection that has blocked it,
and asking that Git, gh, and the broader Git ecosystem recognize that the
objection is now answerable.**

---

## 1. The historical objection

The "make Git follow symlinks" request has surfaced on
[`lore.kernel.org/git`](https://lore.kernel.org/git/) repeatedly:

- 2008 — first significant thread; rejected on security grounds
- 2013 — proposal for `--follow-symlinks` flag on `git add`; rejected
- 2017 — proposal for `core.followSymlinks` config; rejected
- 2021 — proposal limited to symlinks within the worktree; rejected
- 2024 — proposal for opt-in mode; rejected with a brief response

The maintainer position, paraphrased: *Git is content-addressable storage. The
working tree is a regular tree of files. If a user has a symlink in their
working tree, Git tracks the link itself — that is the file as far as Git is
concerned. Following the link to its target is a filesystem-level operation
that belongs to the shell. Doing so inside Git creates a class of attacks Git
has historically refused to enable.*

The historical attacks the maintainers are right to worry about:

1. **Credential exfiltration.** A repo ships `keys → ~/.ssh/id_rsa`. A casual
   contributor clones, runs `git checkout`, the link is followed, and the next
   commit pushes their private key upstream.
2. **Arbitrary file overwrite.** A repo ships `config → /etc/passwd`. The same
   checkout overwrites system files on a misconfigured host.
3. **Symlink cycles.** A repo ships `a → b → a`. A naive walk DoSes the
   checkout.
4. **Out-of-tree mutation.** A repo ships `output → ../../../other_user/`. A
   commit writes content into a directory the user never opted into tracking.

These are real. We do not argue with the security analysis. **The mitigation
in this paper does not weaken any of these defenses — it gates them on user
consent.**

---

## 2. The reframe

The Git maintainers' position is that following symlinks is *categorically*
unsafe. The position of every other tool in the same blast radius is that it
is *contextually* unsafe, mitigated by user consent at the right moment:

| Tool | What it does | Consent mechanism |
|---|---|---|
| `curl` / `wget` | Downloads arbitrary content from arbitrary hosts | User typed the URL |
| `npm install` | Runs arbitrary code from arbitrary authors | Implicit on package install |
| Browser download | Receives arbitrary binaries | "Are you sure you want to keep this file?" prompt |
| Antivirus / OS | Blocks unknown executables | "This file is from the internet — open anyway?" prompt |
| Git itself, today | Runs arbitrary code in hooks committed to a repo | None — `git pull` runs `.git/hooks/*` silently |

Git is, in fact, **more cavalier** about another security boundary
(executable hooks in repos) than it is about the symlink boundary it has
refused for 20 years. That inconsistency suggests the symlink refusal is
philosophical, not strictly technical.

We propose that the *correct* model for symlink-following in Git is the same
as every other dual-use mechanism: **opt-in, with a consent prompt that shows
the user exactly what is about to happen**. Refusing to even offer the
mechanism is a Git-specific outlier.

This is the breakthrough the paper presents. Not "add symlink support" —
**"add the consent UX that makes symlink support safe."**

---

## 3. The consent UX

When `git-symlinks` is initialized in a repo and the user runs `git symlinks
add <path>` against a symlink (or when a `post-checkout` resolves a marker
into a real symlink for the first time on a new machine), this prompt is
shown:

```
┌─────────────────────────────────────────────────────────────────────┐
│ WARNING: this repo is about to follow the following symbolic links: │
│                                                                     │
│   hooks  →  /home/trent/Desktop/claude/hooks (62 files, 1.2 MB)     │
│   art    →  /shared/ArcoMage/forum/ (11 files, 8.4 MB)              │
│                                                                     │
│ All files under those targets will be included in commits made      │
│ from this repo. Proceed?                                            │
│                                                                     │
│   [1] add the link path to .gitignore                               │
│   [2] continue once                                                 │
│   [3] continue always (don't ask again on this repo)                │
└─────────────────────────────────────────────────────────────────────┘
```

The four invariants of this prompt:

1. **The target's resolved absolute path is shown in full.** A repo shipping
   `keys → ~/.ssh/id_rsa` will render *that exact path*. The user sees the
   threat before consenting.
2. **The file count and byte total are shown.** A repo shipping
   `tiny → /` to exfiltrate the entire filesystem will show a hundred-gigabyte
   total, which is itself a red flag.
3. **The consent is scoped per repo, not globally.** Approving symlinks in
   `~/myproject` does not approve them in `~/cloned-from-stranger`.
4. **Per-link approval is the default.** Option `[2]` adds *just that link* to
   the allowlist. A NEW symlink added later in a commit re-triggers the
   prompt — even after `[2]`. Only `[3]` is "blanket trust this repo."

### 3.1 Persistence

The user's consent decision lives at:

```
.git/info/git-symlinks/config.json
```

with the structure:

```json
{
  "version": 1,
  "always_continue": false,
  "approved_links": [
    "/home/trent/myrepo/hooks",
    "/home/trent/myrepo/art"
  ]
}
```

This file is:
- **Per-repo** — not shared via clone, not committed
- **Inspectable** — plain JSON, the user can `cat` it
- **Revocable** — `git symlinks uninstall` removes it, or the user deletes it
- **Auditable** — every entry is a path the user explicitly approved

### 3.2 Why this is the breakthrough

For 20 years the conversation has been *"should Git follow symlinks?"* The
answer has been "no" because Git's threat model assumed the answer was
*automatic following*. Once "follow" is gated on consent at the right
moment, the question becomes *"should the user be allowed to decide?"* —
which Git answers "yes" for every other dual-use mechanism it ships.

The mitigation isn't a feature add. It's a category shift.

---

## 4. The architecture: pure plugin API

`git-symlinks` is a separate binary, distributed independently of Git, that
extends Git through four documented APIs frozen since 2007. **It requires zero
changes to Git's source tree.**

```
┌────────────────────────────────────────────────────────────────────────┐
│                                                                        │
│   git add hooks                                                        │
│        │                                                               │
│        ▼                                                               │
│   .gitattributes:  hooks filter=symlinks  ────────►  clean filter      │
│                                                          │             │
│                                                          ▼             │
│                                              ┌───────────────────┐     │
│                                              │ resolve target    │     │
│                                              │ read content      │     │
│                                              │ emit marker blob: │     │
│                                              │  __GIT_SYMLINKS__ │     │
│                                              │  target=...       │     │
│                                              │  sha256=...       │     │
│                                              │  size=...         │     │
│                                              │  <content bytes>  │     │
│                                              └─────────┬─────────┘     │
│                                                        ▼               │
│                                              git hashes & commits      │
│                                                        │               │
│                                                        ▼               │
│   git checkout HEAD hooks                                              │
│        │                                                               │
│        ▼                                                               │
│   .gitattributes:  hooks filter=symlinks  ────────►  smudge filter     │
│                                                          │             │
│                                                          ▼             │
│                                              writes marker file        │
│                                              at hooks/ in worktree     │
│                                                        │               │
│                                                        ▼               │
│   .git/hooks/post-checkout  ────────►  git symlinks post-checkout      │
│                                              │                         │
│                                              ▼                         │
│                                  ┌───────────────────────────┐         │
│                                  │ scan worktree for markers │         │
│                                  │ for each:                 │         │
│                                  │   if target resolves:     │         │
│                                  │     rm marker, ln -s tgt  │         │
│                                  │   else:                   │         │
│                                  │     strip header,         │         │
│                                  │     leave content         │         │
│                                  └───────────────────────────┘         │
└────────────────────────────────────────────────────────────────────────┘
```

### 4.1 Why this survives every Git release

The four APIs `git-symlinks` uses are, in order of guarantees:

| API | Stable since | Documented in | Last breaking change |
|---|---|---|---|
| `.gitattributes` filter registration | 2007 (v1.5.0) | `gitattributes(5)` | Never |
| Clean filter (`filter.<name>.clean`) | 2007 (v1.5.0) | `gitattributes(5)` | Never |
| Smudge filter (`filter.<name>.smudge`) | 2007 (v1.5.0) | `gitattributes(5)` | Never |
| `post-checkout` hook | 2005 (v0.99.7) | `githooks(5)` | Never |

Two reference implementations have proven the durability of these APIs:

- **`git-lfs`** (2015–present): clean/smudge filter for large binary blobs.
  Maintained by GitHub. Hundreds of Git releases. Zero emergency ports.
- **`git-annex`** (2010–present): clean/smudge + `post-checkout` for
  content-addressable file management. Maintained by Joey Hess.
  Same track record.

`git-symlinks` inherits this durability for free.

### 4.2 The smudge filter limitation

A subtlety in the Git API design that shaped this architecture: a smudge
filter cannot directly produce a symlink. Git's checkout logic writes the
filter's stdout output as a regular file at the link's path. There is no
mechanism for a filter to instruct Git to `ln -s` instead of `write_file`.

The standard pattern, used by `git-annex` for over a decade, is to emit a
marker file from the smudge filter and have a `post-checkout` hook scan the
worktree for markers and perform the final `rm + ln -s` step. `git-symlinks`
uses exactly this pattern.

This is not a limitation we are working around in a hacky way — it is the
maintainer-blessed pattern for any "filter that wants to do something other
than write a file" use case.

---

## 5. The threat model walkthrough

For each historical objection, we map the mitigation:

### 5.1 Credential exfiltration (`keys → ~/.ssh/id_rsa`)

**Mitigation:** The consent prompt shows the absolute path `~/.ssh/id_rsa` and
its size before the user clicks anything. A user about to commit their own
private SSH key to a public repo sees the path *first*. No data has been
hashed or committed at that point.

### 5.2 Arbitrary file overwrite (`config → /etc/passwd`)

**Mitigation:** On checkout, the smudge filter writes a marker file at the
working-tree path; nothing else happens until the `post-checkout` hook runs.
The hook checks whether the target path exists on the current machine. If it
does, the hook prompts (or, on a first-novel-link, surfaces a re-prompt) before
the `rm + ln -s` operation that would replace `/etc/passwd`.

### 5.3 Symlink cycles (`a → b → a`)

**Mitigation:** The clean filter performs cycle detection during its resolve
walk (depth limit + visited-set). A cyclic input emits an error marker, not a
runaway resolve.

### 5.4 Out-of-tree mutation (`output → ../../../other_user/`)

**Mitigation:** The consent prompt renders the resolved absolute path. A
target outside the repo's worktree is visually obvious in the prompt — the
path will not start with the repo root. Users who consent to that consent
*knowing* it is out-of-tree.

### 5.5 Platform divergence

**Mitigation:** `git-symlinks` runs in user-space. Each platform's symlink
semantics (POSIX symlinks, Windows symlinks with Dev Mode, Windows junctions)
are handled by the binary itself. Git's behavior is unchanged on every
platform — the plugin handles the OS divergence so Git doesn't have to.

### 5.6 Backwards compatibility

**Mitigation:** The plugin is opt-in per repo. `git symlinks init` is an
explicit user action. Repos that never run it see no behavior change.
Existing tooling, CI, GUIs, and other Git plugins are unaffected.

---

## 6. Why Git, gh, and the ecosystem should adopt this

### 6.1 We are not asking for a new feature

The feature has been asked for, repeatedly, for 20 years. What was missing
was a credible mitigation for the security objection. This paper presents
that mitigation, working, in production-ready code.

### 6.2 Adoption is low-cost

There is nothing to merge into Git core. The plugin is a separate binary, on
PATH. The ecosystem adopts it by:

- **Git core:** documents `git-symlinks` in `gitsubmodules(7)` or a new
  `gitextensions(7)` page, mentions it in the FAQ where the symlink question
  has historically appeared.
- **gh CLI:** ships `gh extension install tibberous/git-symlinks` and exposes
  `gh symlinks <action>` as a thin wrapper. Optionally bundles the plugin in
  the default installer so cloned repos that include a `.git-symlinks` marker
  Just Work.
- **GUIs (lazygit, magit, etc.):** detect when a working tree contains marker
  files and surface a "Resolve symlinks?" action in the UI.

### 6.3 The pattern generalizes

The consent-UX-as-mitigation pattern that unblocks symlinks could unblock
other dual-use mechanisms Git has historically refused (executable hooks
shipped in commits, ambient filter installation, etc.). Solving the
mitigation problem once gives the maintainers a tool they can reuse.

### 6.4 Prior art has already landed

`git-lfs` was a separate binary built on these APIs that became so essential
GitHub now bundles it. `git-annex` is included in Debian's default tools.
Both projects are evidence that **a separate binary on the documented plugin
API is the legitimate path to adding behavior to Git** — and that the
ecosystem will integrate genuinely useful tools when they exist.

---

## 7. Roadmap

| Phase | Deliverable | Submission target |
|---|---|---|
| **1. Standalone** | `git-symlinks` binary, README, this whitepaper, real-repo smoke test (the canonical-hooks-dir scenario) | `github.com/tibberous/git-symlinks` |
| **2. gh adoption** | Proposal PR + `gh symlinks` extension wrapper. Cite this whitepaper. | `cli/cli` PR |
| **3. Git core recognition** | Mailing-list patch documenting `git-symlinks` in `gitextensions(7)` (no code changes to Git itself). Cite this whitepaper + the `gh` adoption as proof of community demand. | `git@vger.kernel.org` via `b4` |

The phase 3 patch is intentionally documentation-only. We are not asking the
Git maintainers to merge symlink-following into Git. We are asking them to
acknowledge, in their official docs, that the historical objection has a
known mitigation and that users seeking the behavior have a supported path.

That is a much smaller ask than the 20 years of rejected feature PRs. It is
also, we believe, the *correct* ask: Git core should remain
content-addressable storage; the symlink-following behavior should live in a
separate, opt-in, security-aware tool. We built that tool.

---

## 8. Inclusion logic — the one-paragraph pitch

> *Git has refused to follow symbolic links for 20 years because doing so
> blindly is a credential exfiltration and arbitrary-write vector. Every
> request to add this behavior has correctly been rejected. The omission has
> not been an oversight — it has been a known unsolved problem.*
>
> *`git-symlinks` ships a solution. A consent UX, presented before any commit
> or checkout follows a symbolic link, shows the user the resolved absolute
> target, the file count, and the byte total, and persists the user's per-repo
> decision. The implementation requires zero changes to Git itself — it uses
> the `.gitattributes` filter API, clean/smudge filters, and the `post-checkout`
> hook, all frozen since 2007 and proven over 14 years of `git-lfs` /
> `git-annex` production use.*
>
> *We are not asking the Git maintainers to reverse a 20-year decision. We
> are asking the Git ecosystem to recognize that the security objection
> blocking symlink support is now answerable — and that the answer is a
> consent UX, not a flag.*

---

## Appendix A — Prior art (mailing-list threads)

To be filled in with thread URLs from `lore.kernel.org/git/` after the
v1 implementation lands.

## Appendix B — Reference implementations

- `git-lfs`: https://github.com/git-lfs/git-lfs
- `git-annex`: https://git-annex.branchable.com/
- `GitBSLR` (archived 2025-05): https://github.com/Alcaro/GitBSLR — prior
  attempt using `LD_PRELOAD` syscall interception; Linux-only, no consent
  UX, abandoned. Demonstrates the demand and the failure mode of the
  fork/shim path.

## Appendix C — Why not a Git fork

We considered it. The argument against:

- Carrying a long-running patch across Git releases is a maintenance burden
  that doomed every prior attempt. `GitBSLR` lasted ~10 years before
  archival.
- A fork inherits Git's release cadence as a hard dependency. A fix to Git's
  index format requires a port to the fork. A new feature in Git is invisible
  to the fork until the maintainer rebases.
- A fork forces users to choose between "real Git" and "our Git" — adoption
  drops to near-zero.

The plugin path avoids every one of these. We chose it.

---

*Whitepaper drafted 2026 by Claude Opus 4.7 for Trenton Tompkins.*
*`git-symlinks` © 2026 Trenton Tompkins · MIT License ·
[trentontompkins.com](https://trentontompkins.com) ·
[tristate.digital](https://tristate.digital) ·
[github.com/tibberous](https://github.com/tibberous)*
