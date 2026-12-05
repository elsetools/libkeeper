#!/usr/bin/env bash
# Prints the GitHub release text for a tag (used by .github/workflows/release.yml):
#   docs/releases/<tag>.md if it exists, else the commit subjects since the previous tag,
#   then the downloads table, the Docker image and the full-changelog link.
# Usage: packaging/release-notes.sh v1.2.3 [owner/repo]
set -euo pipefail
tag=${1:?usage: release-notes.sh <tag> [owner/repo]}
repo=${2:-${GITHUB_REPOSITORY:-elsetools/libkeeper}}
version=${tag#v}
owner=$(tr '[:upper:]' '[:lower:]' <<< "${repo%%/*}")
cd "$(dirname "$0")/.."
previous=$(git describe --tags --abbrev=0 --match 'v*' "$tag^" 2>/dev/null || true)

if [[ -f "docs/releases/$tag.md" ]]; then
    cat "docs/releases/$tag.md"
else
    echo "## Changes"
    echo
    git log --no-merges --format='- %s' ${previous:+"$previous.."}"$tag" \
        | grep -v -E '^- (Version [0-9]|Merge )' || echo "- Maintenance release."
fi

cat <<NOTES

## Downloads

| System | File |
| --- | --- |
| Linux | \`libkeeper-$version-x86_64.AppImage\` |
| Windows | \`libkeeper-$version-setup-msvc-x64.exe\` (installer) or \`libkeeper-$version-windows-msvc-x64.zip\` (portable) |
| macOS (Intel and Apple Silicon) | \`libkeeper-$version-macos-universal.dmg\` |

Web server and OPDS catalog (linux/amd64, linux/arm64; see [docs/web.md](https://github.com/$repo/blob/$tag/docs/web.md)):

\`\`\`sh
docker pull ghcr.io/$owner/libkeeper-web:$version
\`\`\`
NOTES
if [[ -n "$previous" ]]; then
    echo
    echo "**Full changelog:** https://github.com/$repo/compare/$previous...$tag"
fi
