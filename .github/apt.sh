#!/bin/bash
# Install packages on a CI runner. A mirror that stalls costs minutes, not the job.
set -u
export DEBIAN_FRONTEND=noninteractive
options=(-o Acquire::Retries=3 -o Acquire::http::Timeout=30 -o Acquire::https::Timeout=30 -o DPkg::Lock::Timeout=60)
for attempt in 1 2 3; do
  if sudo timeout -k 10 120 apt-get "${options[@]}" update &&
     sudo -E timeout -k 10 300 apt-get "${options[@]}" install -y "$@"; then
    exit 0
  fi
  echo "apt attempt $attempt failed" >&2
  sudo dpkg --configure -a
done
exit 1
