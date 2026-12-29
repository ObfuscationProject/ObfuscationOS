#!/bin/sh
set -eu
cd "$(dirname "$0")"
: "${OK_APP_SDK:?Set OK_APP_SDK to the authenticated application SDK directory}"
: "${OK_APP_TARGET_RELEASE:?Set OK_APP_TARGET_RELEASE to the system version you target}"
exec "$OK_APP_SDK/bin/oksdk" package --arch "${1:-x86_64}" --archives "${ARCHIVES:-archives}"
