#!/bin/bash
# Makes the public source copy (Git Bash): tools/make_public.sh "commit message" [folder, default pub/ (git-ignored)]
# One repository: the files listed below from this repository's HEAD, and the Dolphin tree (branch phr-aot) as dolphin/, its
# submodules as submodules of the public repository. Without either history: notes, device scripts and commit authors stay here.
# Each run adds one commit to the public repository's main branch, under the public identity. Nothing is uploaded.
set -e
cd "$(dirname "$0")/.."; SRC=$(pwd -W); PUB=${2:-$SRC/pub}; MSG=${1:?commit message}
NAME=linkfromhyrule; MAIL=364451073+linkfromhyrule@users.noreply.github.com
FILES="LICENSE README.md .recomp.json .gitattributes licenses runner design/fonts design/enemy/scene.html design/enemy/cdp.mjs design/screenshots design/icon/icon.svg design/icon/android.py design/speedtest/Etc.java
 tools/android_build.sh tools/make_assets.mjs tools/make_public.sh tools/public tools/apktag.py tools/jnicheck.py tools/codehash.py tools/wiiextract.py
 tools/texture_packs tools/save_import tools/prompt_text tools/dolinfo.py tools/ppcscan.py tools/rsolink.py tools/cmpfuncs.py tools/recomp tools/harness tools/shaders"
[ -z "$(git status --porcelain -uno)$(git -C dolphin status --porcelain -uno --ignore-submodules=all)" ] || { echo "commit first"; exit 1; }
[ -d "$PUB/.git" ] || git init -q -b main "$PUB"
p() { git -C "$PUB" "$@"; }
p config user.name $NAME; p config user.email $MAIL; p config core.autocrlf false; p config core.longpaths true
# the objects (the two source commits come along and are thrown away below)
p fetch -q --depth 1 "file:///$SRC" HEAD; p fetch -q --depth 1 "file:///$SRC/dolphin" phr-aot
p read-tree --empty
git ls-tree -r --full-tree HEAD -- $FILES | p update-index --index-info
p read-tree --prefix=dolphin/ "$(git -C dolphin rev-parse 'phr-aot^{tree}')"
blob() { p update-index --add --cacheinfo "100644,$(p hash-object -w --stdin),$1"; }
blob .gitignore < tools/public/gitignore
git -C dolphin show phr-aot:.gitmodules | sed -E 's#^(\s*path = )#\1dolphin/#; s#^\[submodule "#&dolphin/#' | tr -d '\r' | blob .gitmodules
TREE=$(p write-tree); export TZ=UTC GIT_AUTHOR_NAME=$NAME GIT_AUTHOR_EMAIL=$MAIL GIT_COMMITTER_NAME=$NAME GIT_COMMITTER_EMAIL=$MAIL
if HEAD=$(p rev-parse -q --verify HEAD); then PARENT="-p $HEAD"; fi
p update-ref refs/heads/main "$(printf '%s\n\nCo-Authored-By: Claude Opus 5.6 <noreply@anthropic.com>\n' "$MSG" | p commit-tree "$TREE" $PARENT)"
p reset -q --hard
rm -f "$PUB/.git/FETCH_HEAD" "$PUB/.git/shallow"; p reflog expire --expire=now --all; p gc -q --prune=now
p log --oneline -1; echo "files: $(p ls-files | wc -l), submodules: $(p ls-files -s | grep -c ^160000)"
