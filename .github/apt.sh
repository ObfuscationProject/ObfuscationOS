#!/bin/bash
# Install packages on a CI runner, which has most host tools already. A mirror
# that stalls or crawls costs minutes, not the job: later attempts leave out the
# runner's nearest mirror and get longer. apt keeps what an earlier attempt has
# downloaded.
set -u
missing=()
for package in "$@"; do
  if [ "$(dpkg-query -W -f='${db:Status-Status}' "$package" 2>/dev/null)" != installed ]; then
    missing+=("$package")
  fi
done
[ ${#missing[@]} -gt 0 ] || exit 0
export DEBIAN_FRONTEND=noninteractive
options=(-o Acquire::Retries=3 -o Acquire::http::Timeout=30 -o Acquire::https::Timeout=30 -o DPkg::Lock::Timeout=60)
mirrors=/etc/apt/apt-mirrors.txt
for limit in 300 600 900; do
  if sudo timeout -k 10 120 apt-get "${options[@]}" update &&
     sudo -E timeout -k 10 "$limit" apt-get "${options[@]}" install -y "${missing[@]}"; then
    exit 0
  fi
  echo "apt attempt with $limit s failed" >&2
  sudo dpkg --configure -a
  # The list has one mirror per line, by priority. Keep at least one.
  if [ -f "$mirrors" ] && [ "$(grep -c '://' "$mirrors")" -gt 1 ]; then
    sudo sed -i '0,/:\/\//{/:\/\//d}' "$mirrors"
  fi
done
exit 1
