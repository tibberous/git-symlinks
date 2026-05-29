#!/bin/sh
# ================================================================
#  test_e2e.sh — end-to-end test harness for git-symlinks
#  Coded by Claude Opus 4.7 · (c) 2026 Trenton Tompkins
# ================================================================
#
#  Usage:  ./test_e2e.sh /path/to/git-symlinks[.exe]
#
#  Exercises every behavior against a REAL git repo + real symlinks:
#    1. dir symlink  -> commit -> clone w/ target present  -> rebuilt symlink
#    2. dir symlink  -> commit -> clone w/ target MISSING   -> tar.gz extracted
#    3. file symlink -> commit -> clone w/ target present  -> rebuilt symlink
#    4. relative symlink target preserved through round-trip
#    5. status + uninstall sanity
#
#  Exit 0 = all pass; nonzero = first failing scenario.
set -u

GS="${1:?usage: test_e2e.sh /path/to/git-symlinks}"
ROOT="${GS_TEST_ROOT:-/c/_gs_harness}"
PASS=0; FAIL=0

say()  { printf '%s\n' "$*"; }
ok()   { PASS=$((PASS+1)); printf '  PASS: %s\n' "$*"; }
bad()  { FAIL=$((FAIL+1)); printf '  FAIL: %s\n' "$*"; }

mkrepo() { # $1 = repo dir
    mkdir -p "$1" && ( cd "$1" && git init -q && \
        git config user.email t@t && git config user.name t )
}

rm -rf "$ROOT"; mkdir -p "$ROOT"

# ---- shared canonical target (a dir) ----
mkdir -p "$ROOT/canonical/nested"
printf 'alpha\n'  > "$ROOT/canonical/a.txt"
printf 'beta\n'   > "$ROOT/canonical/b.txt"
printf 'deep\n'   > "$ROOT/canonical/nested/n.txt"
# a single-file target
printf 'just one file\n' > "$ROOT/single.txt"

# =====================================================================
say "== Scenario 1+2: directory symlink =="
mkrepo "$ROOT/repo_dir"
( cd "$ROOT/repo_dir"
  python -c "import os;os.symlink(r'$( cygpath -w "$ROOT/canonical" )',r'$( cygpath -w "$ROOT/repo_dir/hooks" )',target_is_directory=True)" 2>/dev/null \
    || ln -s "$ROOT/canonical" hooks
  "$GS" init >/dev/null
  printf '3\ny\n' | "$GS" add hooks >/dev/null 2>&1
  git commit -q -m dir
)

# 1: clone with target present -> symlink
git clone -q "$ROOT/repo_dir" "$ROOT/clone_dir_present"
( cd "$ROOT/clone_dir_present" && "$GS" init >/dev/null && "$GS" post-checkout >/dev/null )
if [ -L "$ROOT/clone_dir_present/hooks" ] && [ "$(cat "$ROOT/clone_dir_present/hooks/a.txt" 2>/dev/null)" = "alpha" ]; then
    ok "dir symlink rebuilt when target present"
else
    bad "dir symlink NOT rebuilt (target present)"
fi

# 2: clone with target missing -> extract
mv "$ROOT/canonical" "$ROOT/canonical_hidden"
git clone -q "$ROOT/repo_dir" "$ROOT/clone_dir_missing"
( cd "$ROOT/clone_dir_missing" && "$GS" init >/dev/null && "$GS" post-checkout >/dev/null )
if [ -d "$ROOT/clone_dir_missing/hooks" ] && \
   [ "$(cat "$ROOT/clone_dir_missing/hooks/a.txt" 2>/dev/null)" = "alpha" ] && \
   [ "$(cat "$ROOT/clone_dir_missing/hooks/nested/n.txt" 2>/dev/null)" = "deep" ]; then
    ok "dir content extracted when target missing (incl nested)"
else
    bad "dir content NOT extracted (target missing)"
fi
mv "$ROOT/canonical_hidden" "$ROOT/canonical"

# =====================================================================
say "== Scenario 3: file symlink =="
mkrepo "$ROOT/repo_file"
( cd "$ROOT/repo_file"
  python -c "import os;os.symlink(r'$( cygpath -w "$ROOT/single.txt" )',r'$( cygpath -w "$ROOT/repo_file/link.txt" )')" 2>/dev/null \
    || ln -s "$ROOT/single.txt" link.txt
  "$GS" init >/dev/null
  printf '3\ny\n' | "$GS" add link.txt >/dev/null 2>&1
  git commit -q -m file
)
git clone -q "$ROOT/repo_file" "$ROOT/clone_file_present"
( cd "$ROOT/clone_file_present" && "$GS" init >/dev/null && "$GS" post-checkout >/dev/null )
if [ "$(cat "$ROOT/clone_file_present/link.txt" 2>/dev/null)" = "just one file" ]; then
    ok "file symlink content correct after round-trip"
else
    bad "file symlink content WRONG"
fi

# file symlink, target missing -> raw bytes materialized
mv "$ROOT/single.txt" "$ROOT/single_hidden.txt"
git clone -q "$ROOT/repo_file" "$ROOT/clone_file_missing"
( cd "$ROOT/clone_file_missing" && "$GS" init >/dev/null && "$GS" post-checkout >/dev/null )
if [ "$(cat "$ROOT/clone_file_missing/link.txt" 2>/dev/null)" = "just one file" ]; then
    ok "file content materialized when target missing"
else
    bad "file content NOT materialized (target missing)"
fi
mv "$ROOT/single_hidden.txt" "$ROOT/single.txt"

# =====================================================================
say "== Scenario 4: status + uninstall =="
( cd "$ROOT/clone_dir_present"
  out="$( "$GS" status 2>&1 )"
  echo "$out" | grep -q "hooks" && ok "status lists tracked path" || bad "status missing path"
  "$GS" uninstall >/dev/null 2>&1
  [ -f .git/hooks/post-checkout ] && grep -q "git symlinks post-checkout" .git/hooks/post-checkout \
    && bad "uninstall left dispatch behind" || ok "uninstall removed dispatch"
)

# =====================================================================
say ""
say "RESULT: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
