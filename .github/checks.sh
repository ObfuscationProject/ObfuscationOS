# Source from a bash step. Each command runs once, in its own process.
# Keep both exit statuses even when the first check fails under bash -e.
check_pids=()
check_names=()
check_logs=()
check_failed=0

collect_checks() {
  local i name result
  for i in "${!check_pids[@]}"; do
    name=${check_names[i]}
    if wait "${check_pids[i]}"; then
      result=passed
    else
      result="failed (exit $?)"
      check_failed=1
      echo "::error title=$name::$result"
    fi
    echo "::group::$name — $result"
    cat "${check_logs[i]}"
    echo "::endgroup::"
    printf -- '- **%s** — %s\n' "$name" "$result" >> "$GITHUB_STEP_SUMMARY"
  done
  check_pids=()
  check_names=()
  check_logs=()
}

start_check() {
  local log
  if (( ${#check_pids[@]} == 2 )); then collect_checks; fi
  log=$(mktemp "$RUNNER_TEMP/check.XXXXXXXX")
  echo "Starting $1"
  check_names+=("$1")
  check_logs+=("$log")
  shift
  "$@" > "$log" 2>&1 &
  check_pids+=("$!")
}

finish_checks() {
  collect_checks
  return "$check_failed"
}
