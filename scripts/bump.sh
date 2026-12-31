#!/usr/bin/env bash
#
# Tag the current commit with the engine version and push the tag.
#
# A version tag starts the Build workflow (.github/workflows/cibuild.yml): the
# full matrix is built and the "Publish GitHub Release" job creates a GitHub
# Release with the engine artifacts the launcher takes its engine from
# (engine-<os>[-<distro>]-<arch>-<edition>.zip, symbols-*.zip).
#
# Nothing is edited in the repository: the engine version is the tag itself.
# The tag has to point at the exact commit the binaries are built from - the
# launcher detects the engine build by the commit SHA embedded into xrCore and
# looks up the xray-16 tag of that SHA.
#
# The tag must be a plain X.Y.Z version, the release job rejects any other name.

set -euo pipefail

usage() {
  cat <<'EOF'
Usage: scripts/bump.sh <X.Y.Z>

Tags the current commit with the engine version and pushes the tag to origin.
A leading "v" is stripped, the version itself must be X.Y.Z (e.g. 0.1.3).
EOF
}

VERSION="${1:-}"

if [ "$VERSION" = "-h" ] || [ "$VERSION" = "--help" ]; then
  usage
  exit 0
fi

if [ -z "$VERSION" ]; then
  usage >&2
  exit 1
fi

VERSION="${VERSION#v}"

if [[ ! "$VERSION" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
  echo "Error: '$VERSION' is not a plain X.Y.Z version: the release job only accepts such tags." >&2
  exit 1
fi

cd "$(git rev-parse --show-toplevel)"

# Only tracked changes matter: untracked files never reach the tagged commit.
if [ -n "$(git status --porcelain --untracked-files=no)" ]; then
  echo "Error: working tree has uncommitted changes, commit or stash them first." >&2
  git status --short --untracked-files=no >&2
  exit 1
fi

if git rev-parse -q --verify "refs/tags/$VERSION" >/dev/null; then
  echo "Error: tag $VERSION already exists." >&2
  exit 1
fi

BRANCH="$(git rev-parse --abbrev-ref HEAD)"
if [ "$BRANCH" != "globalwar" ]; then
  echo "Warning: current branch is '$BRANCH', engine releases are tagged on 'globalwar'." >&2
fi

# The tagged commit must already be on the remote: the CI builds the tag, and a
# tag on an unpushed commit would publish a build missing from the branch.
echo "Fetching origin/$BRANCH..."
if ! git fetch --quiet origin "$BRANCH"; then
  echo "Error: cannot fetch origin/$BRANCH." >&2
  exit 1
fi
if ! git merge-base --is-ancestor HEAD "origin/$BRANCH"; then
  echo "Error: HEAD is not on origin/$BRANCH, push the branch first." >&2
  exit 1
fi

COMMIT="$(git rev-parse --short HEAD)"
git tag -a "$VERSION" -m "xray-16 $VERSION"
echo "Tag $VERSION created on $COMMIT ($BRANCH)."

git push origin "refs/tags/$VERSION"

ORIGIN_URL="$(git remote get-url origin)"
REPO_URL="$(echo "$ORIGIN_URL" | sed -e 's|^git@github.com:|https://github.com/|' -e 's|\.git$||')"

echo
if [[ "$REPO_URL" == https://github.com/* ]]; then
  echo "Next:"
  echo "  build:   $REPO_URL/actions/workflows/cibuild.yml"
  echo "  release: $REPO_URL/releases/tag/$VERSION"
  echo "Wait for the 'Publish GitHub Release' job, then publish the engine into the launcher"
  echo "(\"Залить движок\" for the game release) and pin the engine version in the release/patch manifest."
else
  echo "Tag pushed to origin."
fi
