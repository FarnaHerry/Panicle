#!/usr/bin/env bash
# setup-repo.sh — Configure the signed Paniterm Linux APT/RPM repository and install paniterm.
set -euo pipefail

PKG_NAME="paniterm"
REPO_ID="paniterm"
DISPLAY_NAME="Paniterm"
DEFAULT_BASE_URL="@BASE_URL@"
EXPECTED_FINGERPRINT="@FINGERPRINT@"
REPOSITORY="@REPOSITORY@"

BASE_URL="${PANITERM_REPO_URL:-$DEFAULT_BASE_URL}"
REPO_ONLY="0"
UNINSTALL="0"

log() { printf '[%s] %s\n' "$PKG_NAME" "$*"; }
warn() { printf '[%s] warning: %s\n' "$PKG_NAME" "$*" >&2; }
die() { printf '[%s] error: %s\n' "$PKG_NAME" "$*" >&2; exit 1; }

usage() {
  cat <<EOF
Usage: setup-repo.sh [options]

Configure the official signed APT/RPM repository for ${DISPLAY_NAME} and install ${PKG_NAME}.

Options:
  --repo-only        Only configure repository & GPG key; skip package install
  --uninstall        Remove ${PKG_NAME} repository configuration and GPG key
  --base-url <url>   Override repository base URL (default: ${DEFAULT_BASE_URL})
  -h, --help         Show this help message
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --repo-only) REPO_ONLY="1"; shift ;;
    --uninstall) UNINSTALL="1"; shift ;;
    --base-url)
      [[ $# -ge 2 ]] || die "--base-url requires an argument"
      BASE_URL="${2%/}"
      shift 2
      ;;
    -h|--help) usage; exit 0 ;;
    *) die "Unknown option: $1 (run with --help)" ;;
  esac
done

if [[ "${EUID:-$(id -u)}" -ne 0 ]]; then
  die "Root privileges are required to modify system repositories. Re-run with sudo:
  curl -fsSL ${BASE_URL%/}/setup-repo.sh | sudo bash"
fi

uninstall_repo() {
  local removed="0"
  for f in \
    "/etc/yum.repos.d/${REPO_ID}.repo" \
    "/etc/zypp/repos.d/${REPO_ID}.repo" \
    "/etc/apt/sources.list.d/${REPO_ID}.list" \
    "/etc/apt/sources.list.d/${REPO_ID}.sources" \
    "/etc/apt/keyrings/${REPO_ID}.asc" \
    "/etc/apt/keyrings/${REPO_ID}.gpg" \
    "/etc/pki/rpm-gpg/RPM-GPG-KEY-${REPO_ID}"
  do
    if [[ -e "$f" || -L "$f" ]]; then
      rm -f "$f"
      log "Removed $f"
      removed="1"
    fi
  done
  if [[ "$removed" == "0" ]]; then
    log "No ${DISPLAY_NAME} repository configuration found."
  fi
  log "Repository configuration removed. To uninstall the package itself, run:"
  log "  sudo apt remove ${PKG_NAME}   (Debian/Ubuntu)  or  sudo dnf remove ${PKG_NAME}   (Fedora/RHEL)"
}

if [[ "$UNINSTALL" == "1" ]]; then
  uninstall_repo
  exit 0
fi

BASE_URL="${BASE_URL%/}"
if [[ ! "$BASE_URL" =~ ^https://[^[:space:]]+$ ]]; then
  die "Invalid --base-url (HTTPS required): $BASE_URL"
fi

download_to() {
  local url="$1" dest="$2"
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL --retry 3 --retry-delay 1 --proto '=https' "$url" -o "$dest"
  elif command -v wget >/dev/null 2>&1; then
    wget --https-only -qO "$dest" "$url"
  else
    die "Neither curl nor wget is installed."
  fi
}

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

KEY_FILE="${TMP_DIR}/paniterm.asc"
log "Downloading GPG public key from ${BASE_URL}/paniterm.asc..."
download_to "${BASE_URL}/paniterm.asc" "$KEY_FILE" || die "Failed to download ${BASE_URL}/paniterm.asc"

[[ -s "$KEY_FILE" ]] || die "Downloaded GPG public key is empty."

EXPECTED_FPR_UPPER="$(printf '%s' "$EXPECTED_FINGERPRINT" | tr '[:lower:]' '[:upper:]')"
if [[ ! "$EXPECTED_FPR_UPPER" =~ ^[0-9A-F]{40}$ ]]; then
  die "Invalid or unconfigured signing key fingerprint in setup script."
fi
if ! command -v gpg >/dev/null 2>&1; then
  die "gpg is required to verify signing key fingerprint ${EXPECTED_FPR_UPPER}; install gnupg and re-run."
fi
GPG_COLON_OUT="$(gpg --batch --show-keys --with-colons "$KEY_FILE" 2>/dev/null)" || die "Failed to parse downloaded GPG public key."
KEY_SUMMARY="$(printf '%s\n' "$GPG_COLON_OUT" | awk -F: '
  $1 == "pub" { pub_count++; want_fpr = (pub_count == 1) }
  $1 == "fpr" && want_fpr { primary_fpr = toupper($10); want_fpr = 0 }
  END { printf "%d:%s\n", pub_count + 0, primary_fpr }
')"
PUB_COUNT="${KEY_SUMMARY%%:*}"
ACTUAL_FPR="${KEY_SUMMARY#*:}"
if [[ "$PUB_COUNT" != "1" ]]; then
  die "GPG key file must contain exactly 1 primary public key (found ${PUB_COUNT})."
fi
if [[ -z "$ACTUAL_FPR" || "$ACTUAL_FPR" != "$EXPECTED_FPR_UPPER" ]]; then
  die "GPG key fingerprint mismatch: expected ${EXPECTED_FPR_UPPER}, got ${ACTUAL_FPR:-<empty>}"
fi
log "Verified signing key fingerprint: ${ACTUAL_FPR}"

check_user_local_shadow() {
  local user_home=""
  if [[ -n "${SUDO_USER:-}" ]]; then
    user_home="$(getent passwd "$SUDO_USER" 2>/dev/null | cut -d: -f6 || true)"
    if [[ -n "$user_home" && -e "${user_home}/.local/bin/${PKG_NAME}" ]]; then
      warn "Detected user-level binary at ${user_home}/.local/bin/${PKG_NAME}."
      warn "If ${user_home}/.local/bin precedes /usr/bin in PATH, your shell may invoke that copy instead of /usr/bin/${PKG_NAME}."
    fi
  fi
}

if command -v apt-get >/dev/null 2>&1 && command -v dpkg >/dev/null 2>&1; then
  ARCH="$(dpkg --print-architecture)"
  if [[ "$ARCH" != "amd64" ]]; then
    die "APT repository currently provides amd64 packages (detected: ${ARCH}). Download portable builds at https://github.com/${REPOSITORY}/releases/latest."
  fi

  install -d -m 0755 /etc/apt/keyrings /etc/apt/sources.list.d
  KEYRING_PATH="/etc/apt/keyrings/${REPO_ID}.asc"
  install -m 0644 "$KEY_FILE" "$KEYRING_PATH"

  cat > "/etc/apt/sources.list.d/${REPO_ID}.list" <<EOF
deb [arch=amd64 signed-by=${KEYRING_PATH}] ${BASE_URL}/apt stable main
EOF
  chmod 0644 "/etc/apt/sources.list.d/${REPO_ID}.list"
  log "Configured APT repository: /etc/apt/sources.list.d/${REPO_ID}.list (${ARCH})"

  apt-get update -o Dir::Etc::sourcelist="sources.list.d/${REPO_ID}.list" -o Dir::Etc::sourceparts="-" -o APT::Get::List-Cleanup="0" || apt-get update
  if [[ "$REPO_ONLY" != "1" ]]; then
    log "Installing ${PKG_NAME}..."
    apt-get install -y "$PKG_NAME"
    log "Installed: $(dpkg-query -W -f='${Version}\n' "$PKG_NAME" 2>/dev/null || echo ok)"
    check_user_local_shadow
  else
    log "Repository configured. Install with: sudo apt-get install -y ${PKG_NAME}"
  fi
elif command -v dnf >/dev/null 2>&1 || command -v yum >/dev/null 2>&1 || command -v microdnf >/dev/null 2>&1; then
  HOST_ARCH="$(uname -m)"
  if [[ "$HOST_ARCH" != "x86_64" ]]; then
    die "RPM repository currently provides x86_64 packages (detected: ${HOST_ARCH}). Download releases at https://github.com/${REPOSITORY}/releases/latest."
  fi

  install -d -m 0755 /etc/pki/rpm-gpg /etc/yum.repos.d
  RPM_KEY_PATH="/etc/pki/rpm-gpg/RPM-GPG-KEY-${REPO_ID}"
  install -m 0644 "$KEY_FILE" "$RPM_KEY_PATH"
  rpm --import "$RPM_KEY_PATH"
  REPO_FILE="/etc/yum.repos.d/${REPO_ID}.repo"
  cat > "$REPO_FILE" <<EOF
[${REPO_ID}]
name=${DISPLAY_NAME} stable
baseurl=${BASE_URL}/rpm/\$basearch/
enabled=1
gpgcheck=1
repo_gpgcheck=1
gpgkey=file://${RPM_KEY_PATH}
metadata_expire=300
EOF
  chmod 0644 "$REPO_FILE"
  log "Configured RPM repository: ${REPO_FILE}"

  PKG_MGR="dnf"
  if ! command -v dnf >/dev/null 2>&1; then
    if command -v microdnf >/dev/null 2>&1; then PKG_MGR="microdnf"; else PKG_MGR="yum"; fi
  fi

  if [[ "$REPO_ONLY" != "1" ]]; then
    log "Installing ${PKG_NAME} via ${PKG_MGR}..."
    "$PKG_MGR" makecache -y --disablerepo='*' --enablerepo="${REPO_ID}" >/dev/null 2>&1 || true
    "$PKG_MGR" install -y "$PKG_NAME"
    log "Installed: $(rpm -q --qf '%{VERSION}-%{RELEASE}\n' "$PKG_NAME" 2>/dev/null || echo ok)"
    check_user_local_shadow
  else
    log "Repository configured. Install with: sudo ${PKG_MGR} install -y ${PKG_NAME}"
  fi
elif command -v zypper >/dev/null 2>&1; then
  HOST_ARCH="$(uname -m)"
  if [[ "$HOST_ARCH" != "x86_64" ]]; then
    die "RPM repository currently provides x86_64 packages (detected: ${HOST_ARCH}). Download releases at https://github.com/${REPOSITORY}/releases/latest."
  fi

  install -d -m 0755 /etc/pki/rpm-gpg /etc/zypp/repos.d
  RPM_KEY_PATH="/etc/pki/rpm-gpg/RPM-GPG-KEY-${REPO_ID}"
  install -m 0644 "$KEY_FILE" "$RPM_KEY_PATH"
  rpm --import "$RPM_KEY_PATH"
  REPO_FILE="/etc/zypp/repos.d/${REPO_ID}.repo"
  cat > "$REPO_FILE" <<EOF
[${REPO_ID}]
name=${DISPLAY_NAME} stable
baseurl=${BASE_URL}/rpm/\$basearch/
enabled=1
autorefresh=1
gpgcheck=1
repo_gpgcheck=1
gpgkey=file://${RPM_KEY_PATH}
EOF
  chmod 0644 "$REPO_FILE"
  zypper --non-interactive refresh "$REPO_ID"
  log "Configured Zypper repository: ${REPO_FILE}"
  if [[ "$REPO_ONLY" != "1" ]]; then
    zypper --non-interactive install -y "$PKG_NAME"
    log "Installed: $(rpm -q --qf '%{VERSION}-%{RELEASE}\n' "$PKG_NAME" 2>/dev/null || echo ok)"
    check_user_local_shadow
  else
    log "Repository configured. Install with: sudo zypper install ${PKG_NAME}"
  fi
else
  die "Unsupported Linux distribution (no apt-get, dnf/yum, or zypper found). Download portable .tar.gz builds from https://github.com/${REPOSITORY}/releases/latest."
fi
