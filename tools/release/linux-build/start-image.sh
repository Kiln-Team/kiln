#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# The images of start-test.sh --kept (start-image.Dockerfile: a bare Ubuntu 22.04, and one with a minimal desktop). Prints their two tags,
# bare first, and builds what is missing (a few minutes, once; it needs the network).
#   tools/release/linux-build/start-image.sh [--update]
# Two that miss the same image at once: the second waits for the first.
# --update: only the image of the release gate's self-update, and its tag.
# The tags are kiln-start-test:<first 12 hex of the Dockerfile's sha256>-{bare,desktop,update}, so an edit there makes new images.
set -euo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
parts=(bare desktop)
while (($# > 0)); do
  case $1 in
    --update) parts=(update); shift ;;
    --part)
      shift
      (($# > 0)) || { echo "usage: $0 [--update | --part bare|desktop|update]" >&2; exit 2; }
      case $1 in
        bare|desktop|update) parts=("$1") ;;
        *) echo "usage: $0 [--update | --part bare|desktop|update]" >&2; exit 2 ;;
      esac
      shift ;;
    -h|--help) sed -n '3,/^set -euo/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
    *) echo "usage: $0 [--update | --part bare|desktop|update]" >&2; exit 2 ;;
  esac
done
command -v docker >/dev/null || { echo "start-image.sh: docker is not installed" >&2; exit 1; }
docker info >/dev/null 2>&1 || { echo "start-image.sh: cannot reach the Docker daemon (is it running, are you in the docker group?)" >&2; exit 1; }
# shellcheck source=tools/release/linux-build/image-cache.sh
. "$here/image-cache.sh"
missing() { local part; for part in "${parts[@]}"; do kiln_image_local_ok "$tag-$part" || return 0; done; return 1; }
tag=kiln-start-test:$(sha256sum "$here/start-image.Dockerfile" | cut -c1-12)
if missing; then
  # one lock file per user and machine; only the test names another one, so that it never waits for a real build
  exec 9>"${KILN_START_IMAGE_LOCK:-/tmp/kiln-start-image-$(id -u).lock}"
  flock 9
fi
for part in "${parts[@]}"; do
  full="$tag-$part"
  kiln_image_local_ok "$full" && continue
  if kiln_image_fetch "$full"; then
    continue
  fi
  echo "start-image.sh: building $full (first time: a few minutes)" >&2
  args=(--platform linux/amd64 --target "$part" --tag "$full")
  if kiln_image_require_trust; then args+=(--no-cache --pull); fi
  # no build context: the Dockerfile copies nothing in
  docker build "${args[@]}" - <"$here/start-image.Dockerfile" >&2 9>&-
  kiln_image_store "$full" 9>&-
done
printf '%s\n' "${parts[@]/#/$tag-}"
