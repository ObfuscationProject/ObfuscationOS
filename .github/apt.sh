#!/bin/bash
# Most host tools already ship on the runner. Retry only APT's downloads.
set -euo pipefail
missing=()
for package in "$@"; do
  if [[ $(dpkg-query -W -f='${db:Status-Status}' "$package" 2>/dev/null) != installed ]]; then
    missing+=("$package")
  fi
done
if (( ${#missing[@]} )); then
  export DEBIAN_FRONTEND=noninteractive
  options=(-o Acquire::Retries=3 -o Acquire::http::Timeout=30 -o Acquire::https::Timeout=30 -o DPkg::Lock::Timeout=60)
  sudo timeout -k 10 180 apt-get "${options[@]}" update
  sudo -E timeout -k 10 300 apt-get "${options[@]}" install -y "${missing[@]}"
fi
