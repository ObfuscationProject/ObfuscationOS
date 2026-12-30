#!/usr/bin/env bash
set -euo pipefail
if [[ ! $2 =~ ^[0-9a-f]{64}$ || $(sha256sum "$1" | cut -d' ' -f1) != "$2" ]]; then
    echo "Build digest mismatch for $1" >&2
    exit 1
fi
tar -xf "$1" --no-same-owner
