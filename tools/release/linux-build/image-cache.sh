# SPDX-License-Identifier: MIT
# Shared container image fetch/store and release trust enforcement for image.sh and start-image.sh.
#
# Environment variables (all optional; when none are set, image.sh and start-image.sh behave as local-only):
#   KILN_IMAGE_CACHE_HELPER   Executable supporting:
#                               helper fetch images/<name>.tar.zst <dest>
#                               helper store images/<name>.tar.zst <src>
#   KILN_IMAGE_CACHE_DIR      Local directory backend (alternative to helper, used in tests and rehearsals).
#   PIPE_TRUST                When "release" (or KILN_IMAGE_REQUIRE_TRUST=1), only images whose archive SHA-256
#                             (and Docker Image ID) are listed in KILN_IMAGE_TRUST_FILE, or built in this
#                             release session (KILN_IMAGE_SESSION_TRUST), are accepted.
#   KILN_IMAGE_TRUST_FILE     Path to server-written JSON trust file:
#                               {"schema": 1, "images": {"<archive>.tar.zst": {"sha256": "...", "image_id": "..."}}}
#   KILN_IMAGE_SESSION_TRUST  Path to per-run file recording "<tag> <image_id>" built/verified in this session.
#   KILN_IMAGE_BUILT_LOG      Optional path to append JSONL records of newly built & stored images.

kiln_image_require_trust() {
  [[ ${PIPE_TRUST:-} == release || ${KILN_IMAGE_REQUIRE_TRUST:-0} == 1 ]]
}

kiln_image_archive_name() {
  printf '%s.tar.zst\n' "${1//:/-}"
}

kiln_image_has_backend() {
  command -v zstd >/dev/null 2>&1 || return 1
  [[ (-n ${KILN_IMAGE_CACHE_HELPER:-} && -x ${KILN_IMAGE_CACHE_HELPER:-}) || (-n ${KILN_IMAGE_CACHE_DIR:-} && -d ${KILN_IMAGE_CACHE_DIR:-}) ]]
}

kiln_image_transfer() {
  # A connected but slow store must not hold a job indefinitely.
  timeout -k 5 "${KILN_IMAGE_TRANSFER_TIMEOUT:-90}" "$KILN_IMAGE_CACHE_HELPER" "$@"
}

kiln_image_trust_lookup() {
  local archive=$1
  [[ -n ${KILN_IMAGE_TRUST_FILE:-} && -r ${KILN_IMAGE_TRUST_FILE:-} ]] || return 1
  python3 -I - "$KILN_IMAGE_TRUST_FILE" "$archive" <<'PY'
import json, re, sys
path, archive = sys.argv[1], sys.argv[2]
try:
    doc = json.load(open(path, encoding="utf-8"))
except (OSError, ValueError):
    sys.exit(1)
if not isinstance(doc, dict) or doc.get("schema") != 1 or not isinstance(doc.get("images"), dict):
    sys.exit(1)
entry = doc["images"].get(archive)
if not isinstance(entry, dict):
    sys.exit(1)
sha = entry.get("sha256", "")
iid = entry.get("image_id", "")
if not isinstance(sha, str) or not re.fullmatch(r"[0-9a-f]{64}", sha):
    sys.exit(1)
if not isinstance(iid, str) or not re.fullmatch(r"sha256:[0-9a-f]{64}", iid):
    sys.exit(1)
print(f"{sha}\t{iid}")
PY
}

kiln_image_session_has() {
  local tag=$1 img_id=$2
  [[ -n $img_id && -n ${KILN_IMAGE_SESSION_TRUST:-} && -r ${KILN_IMAGE_SESSION_TRUST:-} ]] || return 1
  grep -Fqx -- "$tag $img_id" "$KILN_IMAGE_SESSION_TRUST" 2>/dev/null
}

kiln_image_session_add() {
  local tag=$1 img_id=$2
  [[ -n $img_id && -n ${KILN_IMAGE_SESSION_TRUST:-} ]] || return 0
  mkdir -p "$(dirname "$KILN_IMAGE_SESSION_TRUST")" 2>/dev/null || true
  if ! kiln_image_session_has "$tag" "$img_id"; then
    printf '%s %s\n' "$tag" "$img_id" >> "$KILN_IMAGE_SESSION_TRUST"
  fi
}

kiln_image_local_ok() {
  local tag=$1 archive local_id row trusted_sha trusted_id
  docker image inspect "$tag" >/dev/null 2>&1 || return 1
  if ! kiln_image_require_trust; then
    return 0
  fi
  local_id=$(docker image inspect --format '{{.Id}}' "$tag" 2>/dev/null || true)
  if [[ -z $local_id ]]; then
    echo "image-cache: local $tag has no image ID; rebuilding for release" >&2
    return 1
  fi
  if kiln_image_session_has "$tag" "$local_id"; then
    return 0
  fi
  archive=$(kiln_image_archive_name "$tag")
  if row=$(kiln_image_trust_lookup "$archive"); then
    IFS=$'\t' read -r trusted_sha trusted_id <<<"$row"
    if [[ -n $trusted_id && $local_id == "$trusted_id" ]]; then
      kiln_image_session_add "$tag" "$local_id"
      return 0
    fi
  fi
  echo "image-cache: local $tag ($local_id) is not in the trusted list for release; ignoring local copy" >&2
  return 1
}

kiln_image_fetch() {
  local tag=$1 archive subpath tmpf got_sha row trusted_sha="" trusted_id="" loaded_id want_sha
  kiln_image_has_backend || return 1
  archive=$(kiln_image_archive_name "$tag")
  subpath="images/$archive"
  if kiln_image_require_trust; then
    if ! row=$(kiln_image_trust_lookup "$archive"); then
      echo "image-cache: $archive is not in the trusted list (${KILN_IMAGE_TRUST_FILE:-unset}); building locally for release" >&2
      return 1
    fi
    IFS=$'\t' read -r trusted_sha trusted_id <<<"$row"
  fi
  tmpf=$(mktemp "${TMPDIR:-/tmp}/kiln-img-fetch.XXXXXX.tar.zst") || return 1
  if [[ -n ${KILN_IMAGE_CACHE_HELPER:-} && -x ${KILN_IMAGE_CACHE_HELPER:-} ]]; then
    if ! kiln_image_transfer fetch "$subpath" "$tmpf" >&2; then
      rm -f "$tmpf" "$tmpf".part.*
      return 1
    fi
  else
    if [[ ! -f "$KILN_IMAGE_CACHE_DIR/$subpath" ]] || ! cp -- "$KILN_IMAGE_CACHE_DIR/$subpath" "$tmpf"; then
      rm -f "$tmpf"
      return 1
    fi
  fi
  if [[ ! -s $tmpf ]]; then
    rm -f "$tmpf"
    return 1
  fi
  got_sha=$(sha256sum "$tmpf" | cut -d' ' -f1)
  if kiln_image_require_trust; then
    if [[ $got_sha != "$trusted_sha" ]]; then
      echo "image-cache: REFUSED $archive: sha256 $got_sha != trusted $trusted_sha; building locally" >&2
      rm -f "$tmpf"
      return 1
    fi
  elif [[ -n ${KILN_IMAGE_CACHE_DIR:-} && -f "$KILN_IMAGE_CACHE_DIR/$subpath.sha256" ]]; then
    want_sha=$(awk '{print $1; exit}' "$KILN_IMAGE_CACHE_DIR/$subpath.sha256")
    if [[ -n $want_sha && $got_sha != "$want_sha" ]]; then
      echo "image-cache: discarding damaged cached $archive (sha256 $got_sha != $want_sha)" >&2
      rm -f "$tmpf"
      return 1
    fi
  fi
  if ! zstd -dc "$tmpf" | docker load >&2; then
    echo "image-cache: failed to load $archive into docker; falling back to build" >&2
    rm -f "$tmpf"
    return 1
  fi
  rm -f "$tmpf"
  if ! docker image inspect "$tag" >/dev/null 2>&1; then
    echo "image-cache: archive $archive did not provide tag $tag; falling back to build" >&2
    return 1
  fi
  loaded_id=$(docker image inspect --format '{{.Id}}' "$tag" 2>/dev/null || true)
  if kiln_image_require_trust; then
    if [[ -n $trusted_id && $loaded_id != "$trusted_id" ]]; then
      echo "image-cache: REFUSED $tag: loaded image ID ${loaded_id:-none} != trusted $trusted_id; rebuilding locally" >&2
      return 1
    fi
    [[ -z $loaded_id ]] || kiln_image_session_add "$tag" "$loaded_id"
  fi
  echo "image-cache: loaded $tag from shared storage (sha256:${got_sha:0:12})" >&2
  return 0
}

kiln_image_store() {
  local tag=$1 archive subpath tmpf tar_sha built_id dst
  built_id=$(docker image inspect --format '{{.Id}}' "$tag" 2>/dev/null || true)
  [[ -z $built_id ]] || kiln_image_session_add "$tag" "$built_id"
  kiln_image_has_backend || return 0
  archive=$(kiln_image_archive_name "$tag")
  subpath="images/$archive"
  tmpf=$(mktemp "${TMPDIR:-/tmp}/kiln-img-save.XXXXXX.tar.zst") || return 0
  if ! docker save "$tag" | zstd -f -T0 -3 -q -o "$tmpf" \
     || [[ $( (set +o pipefail; zstd -dc "$tmpf" 2>/dev/null | head -c 1 | wc -c) ) -eq 0 ]]; then
    echo "image-cache: warning: could not save $tag to shared storage" >&2
    rm -f "$tmpf"
    return 0
  fi
  tar_sha=$(sha256sum "$tmpf" | cut -d' ' -f1)
  if [[ -n ${KILN_IMAGE_CACHE_HELPER:-} && -x ${KILN_IMAGE_CACHE_HELPER:-} ]]; then
    if kiln_image_transfer store "$subpath" "$tmpf" >&2; then
      echo "image-cache: stored $archive sha256=$tar_sha image_id=${built_id:-unknown}" >&2
    else
      echo "image-cache: warning: helper failed to store $archive" >&2
    fi
  else
    dst="$KILN_IMAGE_CACHE_DIR/$subpath"
    mkdir -p "$(dirname "$dst")" || { rm -f "$tmpf"; return 0; }
    cp -- "$tmpf" "$dst.tmp.$$" && mv -f "$dst.tmp.$$" "$dst" \
      && printf '%s  %s\n' "$tar_sha" "$archive" > "$dst.sha256.tmp.$$" \
      && mv -f "$dst.sha256.tmp.$$" "$dst.sha256" \
      && echo "image-cache: stored $archive sha256=$tar_sha image_id=${built_id:-unknown}" >&2 \
      || { rm -f "$dst.tmp.$$" "$dst.sha256.tmp.$$"; echo "image-cache: warning: could not write $dst" >&2; }
  fi
  if [[ -n ${KILN_IMAGE_BUILT_LOG:-} ]]; then
    mkdir -p "$(dirname "$KILN_IMAGE_BUILT_LOG")" 2>/dev/null || true
    python3 -I - "$KILN_IMAGE_BUILT_LOG" "$archive" "$tag" "$tar_sha" "${built_id:-}" <<'PY' 2>/dev/null || true
import json, sys
p, archive, tag, sha, iid = sys.argv[1:6]
with open(p, "a", encoding="utf-8") as f:
    f.write(json.dumps({"name": archive, "tag": tag, "sha256": sha, "image_id": iid}) + "\n")
PY
  fi
  rm -f "$tmpf"
  return 0
}
