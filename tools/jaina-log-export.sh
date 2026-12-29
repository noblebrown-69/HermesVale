#!/bin/sh
# jaina-log-export.sh - print recent Jaina chat exchanges for lore review.
#
#   jaina-log-export.sh [SINCE] [--all] [--session ID] [--db PATH]
#
# SINCE   start time: "YYYY-MM-DD", "YYYY-MM-DD HH:MM[:SS]", "YYYY-MM-DDTHH:MM",
#         epoch seconds, or relative "-90m", "-6h", "-2d". Default: 24 hours ago.
#         Times without a zone are local time (America/Phoenix on Aegis).
# --all   include every session in the profile (tests, GUI chats). Default: only
#         sessions whose id starts with "hermesvale", i.e. the HermesVale HUD.
# --session ID   only this session id.
# --db PATH      session database (default: $JAINA_STATE_DB or the jaina profile's state.db).
#
# Read-only: opens the SQLite database with mode=ro and writes nothing.
# Output goes to stdout only. It contains personal chat, so do not commit it.
set -eu

DB=${JAINA_STATE_DB:-/home/franklin/.hermes/profiles/jaina/state.db}
SINCE=""
ALL=0
SESSION=""

usage() { sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'; }

while [ $# -gt 0 ]; do
  case "$1" in
    -h|--help) usage; exit 0 ;;
    --all) ALL=1 ;;
    --session) [ $# -ge 2 ] || { echo "--session needs an id" >&2; exit 2; }; SESSION=$2; shift ;;
    --db) [ $# -ge 2 ] || { echo "--db needs a path" >&2; exit 2; }; DB=$2; shift ;;
    -*) case "$1" in
          -[0-9]*) SINCE=$1 ;;
          *) echo "unknown option: $1" >&2; exit 2 ;;
        esac ;;
    *) if [ -z "$SINCE" ]; then SINCE=$1; else SINCE="$SINCE $1"; fi ;;
  esac
  shift
done

[ -r "$DB" ] || { echo "jaina-log-export: cannot read $DB" >&2; exit 1; }
command -v python3 >/dev/null 2>&1 || { echo "jaina-log-export: python3 is required" >&2; exit 1; }

SINCE=$SINCE ALL=$ALL SESSION=$SESSION DB=$DB exec python3 - <<'PY'
import os, re, sqlite3, sys, time
from datetime import datetime, timedelta

def parse_since(s):
    s = (s or "").strip()
    now = datetime.now()
    if not s:
        return (now - timedelta(hours=24)).timestamp()
    m = re.fullmatch(r"-(\d+)\s*([mhd])", s)
    if m:
        n, u = int(m.group(1)), m.group(2)
        return (now - timedelta(**{{"m": "minutes", "h": "hours", "d": "days"}[u]: n})).timestamp()
    if re.fullmatch(r"\d{9,}(\.\d+)?", s):
        return float(s)
    for fmt in ("%Y-%m-%d %H:%M:%S", "%Y-%m-%d %H:%M", "%Y-%m-%dT%H:%M:%S", "%Y-%m-%dT%H:%M", "%Y-%m-%d"):
        try:
            return datetime.strptime(s, fmt).timestamp()
        except ValueError:
            pass
    sys.exit("jaina-log-export: cannot parse SINCE %r (try '2026-12-28 23:00' or '-6h')" % s)

since = parse_since(os.environ.get("SINCE", ""))
db = os.environ["DB"]
con = sqlite3.connect("file:%s?mode=ro" % db, uri=True)

where = ["m.role IN ('user','assistant','tool')", "m.timestamp >= ?"]
args = [since]
if os.environ.get("SESSION"):
    where.append("m.session_id = ?"); args.append(os.environ["SESSION"])
elif os.environ.get("ALL") != "1":
    where.append("m.session_id LIKE 'hermesvale%'")

rows = con.execute(
    "SELECT m.id, m.session_id, m.role, m.timestamp, COALESCE(m.content,''), m.active, m.compacted, COALESCE(m.tool_calls,''), COALESCE(m.tool_name,'') "
    "FROM messages m WHERE " + " AND ".join(where) + " ORDER BY m.session_id, m.timestamp, m.id", args).fetchall()

def is_summary(text):
    return "HERMES-CONTEXT-COMPRESSION" in text or "CONTEXT SUMMARY" in text

# Drop compression summaries. Compacted copies are dropped when an active copy of the
# same turn exists (compaction rewrites rows and keeps the originals).
def is_toolcall(r):
    return r[2] == "assistant" and r[7].strip() not in ("", "[]", "null")

clean = [r for r in rows if (r[4].strip() and not is_summary(r[4])) or is_toolcall(r) or r[2] == "tool"]
def key_of(r):
    return (r[1], r[2], round(r[3]), r[4][:200], r[7][:200])
active_keys = {key_of(r) for r in clean if r[5] == 1}
seen = set()
kept = []
for r in clean:
    k = key_of(r)
    if r[5] == 0 and k in active_keys:
        continue
    if k in seen:
        continue
    seen.add(k)
    kept.append(r)

def question_of(text):
    m = re.search(r"^Question:\s*(.*?)(?:\n\s*\n|\Z)", text, re.S | re.M)
    q = m.group(1).strip() if m else text.strip()
    q = re.sub(r"\s*\(Reply concisely.*?\)\s*$", "", q, flags=re.S)
    return " ".join(q.split())

def who_of(text):
    m = re.search(r"playing the character ([^(\n]+?)\s*\(([^)]*)\)", text)
    if m:
        return "%s (%s)" % (m.group(1).strip(), m.group(2).strip())
    m = re.search(r"^Character:\s*(.+)$", text, re.M)
    return m.group(1).strip() if m else ""

def ts(t):
    return datetime.fromtimestamp(t).strftime("%Y-%m-%d %H:%M:%S")

import json
def calls_of(tc):
    out = []
    try:
        for c in json.loads(tc):
            fn = c.get("function", {})
            name = fn.get("name", "?")
            args = fn.get("arguments", "")
            try:
                a = json.loads(args) if isinstance(args, str) else args
                args = a.get("command") or a.get("pattern") or a.get("path") or json.dumps(a)
            except Exception:
                pass
            out.append("%s: %s" % (name, " ".join(str(args).split())[:160]))
    except Exception:
        out.append("tool call")
    return out

# Group each question with everything Jaina did until her next question in that session.
exchanges = []
open_by_session = {}
for r in kept:
    mid, sid, role, t, content, active, compacted, tc, tname = r
    if role == "user":
        e = {"sid": sid, "qt": t, "q": content, "answers": [], "tools": []}
        exchanges.append(e)
        open_by_session[sid] = e
        continue
    e = open_by_session.get(sid)
    if e is None:
        e = {"sid": sid, "qt": None, "q": None, "answers": [], "tools": []}
        exchanges.append(e)
        open_by_session[sid] = e
    if role == "tool":
        e["tools"].append(tname or "tool")
    elif is_toolcall(r):
        e["tools"].extend(calls_of(tc))
        if content.strip():
            e["answers"].append((t, content, True))
    else:
        e["answers"].append((t, content, False))
exchanges.sort(key=lambda e: e["qt"] if e["qt"] is not None else (e["answers"][0][0] if e["answers"] else 0))

scope = os.environ.get("SESSION") or ("all sessions" if os.environ.get("ALL") == "1" else "HermesVale sessions")
print("# Jaina chat export: %d exchange(s) since %s, %s" % (len(exchanges), ts(since), scope))
print("# Source: %s (read-only). Times are local." % db)
for e in exchanges:
    sid = e["sid"]
    first_t = e["qt"] if e["qt"] is not None else (e["answers"][0][0] if e["answers"] else 0)
    print()
    print("=== %s  session %s" % (ts(first_t), sid))
    if e["q"] is not None:
        who = who_of(e["q"])
        print("Character: %s" % (who if who else "(unknown)"))
        print("Q: %s" % question_of(e["q"]))
    else:
        print("Q: (no question recorded)")
    if e["tools"]:
        print("Tools: %s" % "; ".join(e["tools"]))
    final = [a for a in e["answers"] if not a[2]]
    notes = [a for a in e["answers"] if a[2]]
    for t, a, _ in notes:
        print("  (before tools) %s" % " ".join(a.split()))
    if final:
        t, a, _ = final[-1]
        print("A [%s]: %s" % (ts(t), " ".join(a.split())))
        for t, a, _ in final[:-1]:
            print("  (earlier reply) %s" % " ".join(a.split()))
    else:
        print("A: (no answer recorded)")
