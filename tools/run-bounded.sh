#!/usr/bin/env bash
# Run a test and its descendants in one process group under a hard timeout.
set -u

usage() {
cat <<'EOF'
Usage: run-bounded.sh [--timeout SECONDS] [--pattern ERE] [--] COMMAND [ARG...]

  -t, --timeout SECONDS  Hard time limit (default: RUN_BOUNDED_TIMEOUT or 120).
  -p, --pattern ERE      Fail and list PIDs if a process command line matches ERE
                         before or after the run. Matches before the run prevent it.
Exit status: command status; 124 timeout; 125 matching processes;
             130 INT; 143 TERM or caller exited; 129 HUP.
EOF
}
die() { echo "run-bounded: $*" >&2; exit 2; }

limit=${RUN_BOUNDED_TIMEOUT:-120}
pattern=
while (( $# )); do
  case $1 in
    -t|--timeout) (( $# >= 2 )) || die "$1 needs a value"; limit=$2; shift 2 ;;
    -p|--pattern) (( $# >= 2 )) || die "$1 needs a value"; pattern=$2; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    --) shift; break ;;
    -*) die "unknown option: $1" ;;
    *) break ;;
  esac
done
(( $# )) || { usage >&2; exit 2; }
[[ $limit =~ ^[0-9]+([.][0-9]+)?$ ]] || die "invalid timeout: $limit"
limit_ms=$(awk -v t="$limit" 'BEGIN { printf "%d", t * 1000 }')
(( limit_ms > 0 )) || die "timeout must be greater than zero"
if [[ -n $pattern ]]; then
  grep -E -q -- "$pattern" </dev/null
  (( $? <= 1 )) || die "invalid pattern: $pattern"
fi

now_ms() {
  local up _
  read -r up _ </proc/uptime
  now=$(( 10#${up%.*} * 1000 + 10#${up#*.} * 10 ))
}

read_proc() {
  local line rest
  p_state= p_ppid= p_pgid=
  { IFS= read -r line < "/proc/$1/stat"; } 2>/dev/null || return 1
  rest=${line##*) }
  read -r p_state p_ppid p_pgid _ <<< "$rest"
}

# The caller and this launcher may themselves mention the test pattern.
matches() {
  [[ -n $pattern ]] || return 1
  local p=$$ ex=$$ found
  while read_proc "$p"; do
    p=$p_ppid
    [[ -n $p && $p != 0 ]] || break
    ex="$ex $p"
  done
  found=$(EXCLUDE="$ex" PAT="$pattern" python3 - <<'PY'
import os, re

def procs():
    out = {}
    for name in os.listdir("/proc"):
        if not name.isdigit():
            continue
        try:
            with open("/proc/" + name + "/stat") as f:
                stat = f.read().rsplit(")", 1)[1].split()
            with open("/proc/" + name + "/cmdline", "rb") as f:
                raw = f.read()
            args = raw.rstrip(b"\0").replace(b"\0", b" ").decode(errors="replace")
            if args and stat[0] not in ("Z", "X"):
                out[int(name)] = (int(stat[1]), args)
        except OSError:
            pass
    return out

allp = procs()
skip = {int(x) for x in os.environ["EXCLUDE"].split()}
p = os.getpid()
while p and p not in skip:
    skip.add(p)
    p = allp.get(p, (0, ""))[0]
pat = re.compile(os.environ["PAT"])
for pid, (_, args) in sorted(allp.items()):
    if pid not in skip and pat.search(args):
        print(f"  PID {pid}: {args}")
PY
)
  [[ -n $found ]] || return 1
  echo "run-bounded: $1: processes matching '$pattern':" >&2
  echo "$found" >&2
  return 0
}

matches "before run" && exit 125

export APPIMAGE_EXTRACT_AND_RUN=1
parent=$PPID
child=
tmp=$(mktemp -d /tmp/run-bounded.XXXXXX) || exit 2
mkfifo "$tmp/ready" || { rm -rf -- "$tmp"; exit 2; }
exec 3<> "$tmp/ready"

group_alive() {
  [[ -n $child ]] || return 1
  # Ignore zombies: they cannot be killed and may await reaping by init.
  ps -e -o pgid=,stat= | awk -v g="$child" '$1 == g && $2 !~ /^Z/ { f=1 } END { exit !f }'
}

cleanup() {
  local rc=$? i
  trap - EXIT
  trap '' INT TERM HUP
  if [[ -n $child ]]; then
    if group_alive; then
      kill -TERM -- "-$child" 2>/dev/null || true
      for ((i=0; i<30; i++)); do
        group_alive || break
        sleep 0.1
      done
      if group_alive; then
        kill -KILL -- "-$child" 2>/dev/null || true
      fi
    fi
    wait "$child" 2>/dev/null || true
    for ((i=0; i<10; i++)); do
      group_alive || break
      sleep 0.1
    done
  fi
  exec 3>&-
  rm -rf -- "$tmp"
  if matches "after run"; then rc=125; fi
  exit "$rc"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

# Preserve stdin, which asynchronous commands otherwise lose.
exec 4<&0
# Wait until setsid has established the process group before monitoring it.
setsid bash -c 'printf "%s\n" "$$" >&3; exec 3>&-; exec "$@"' run-bounded "$@" <&4 &
child=$!
exec 4<&-
IFS= read -r -t 5 ready <&3 || true
if [[ -n $ready && $ready != "$child" ]]; then
  # setsid forks only if its caller already leads a process group.
  echo "run-bounded: unexpected session leader $ready" >&2
  ready=
  exit 2
fi

now_ms
start=$now
while :; do
  if ! read_proc "$child" || [[ $p_state == Z || $p_state == X ]]; then
    status=0
    wait "$child" || status=$?
    exit "$status"
  fi
  now_ms
  if (( now - start >= limit_ms )); then
    echo "run-bounded: timed out after $limit s" >&2
    exit 124
  fi
  if ! read_proc "$$" || [[ $p_ppid != "$parent" ]]; then
    echo "run-bounded: calling parent exited" >&2
    exit 143
  fi
  sleep 0.1
done
