#!/bin/sh
[ "$P4_SKIP_AUTO" = 1 ] && exit 0
# Only firmware commits on the local main branch start an update.
[ "$(git symbolic-ref --quiet --short HEAD)" = main ] || exit 0
git diff-tree --root --no-commit-id --name-only -r HEAD -- firmware/brookesia/ |
    grep -Eiv '\.(md|rst)$' | grep -q . || exit 0
git diff --quiet -- firmware/brookesia/ || exit 0
git diff --cached --quiet -- firmware/brookesia/ || exit 0
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_PREFIX
powershell.exe -NoProfile -Command 'Start-Process -FilePath (Join-Path (Get-Location).Path "Auto-Pro.cmd") -WindowStyle Normal'
