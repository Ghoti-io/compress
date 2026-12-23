#!/bin/sh
#
# SPDX-License-Identifier: LGPL-3.0-only
#
# The table of methods in documentation/auto-registration.md, held to the
# sources: every method that registers itself (GCOMP_AUTOREG_METHOD) has a row,
# every row is such a method, the function named beside it is the one the macro
# is given, and the header named beside it declares that function.
#
# The control is the same table without its last row, which has to be refused.
#
# Usage, from the top of the tree:
#   tools/check-autoreg-table.sh [page]

set -eu
PAGE="${1:-documentation/auto-registration.md}"
WORK=$(mktemp -d)
trap 'rm -r "$WORK"' EXIT

# "method function" for each use of the macro; the uses begin a line, and the
# macro's definition and its mentions in comments do not.
find src -name '*.c' -exec \
  sed -n 's/^GCOMP_AUTOREG_METHOD(\([a-z0-9_]*\), *\([a-z0-9_]*\)).*/\1 \2/p' {} + \
  | sort > "$WORK/sources"

# "method function header" for each row of a page's table.
rows() {
  sed -n 's/^| `\([a-z0-9_]*\)` | `<\(ghoti.io\/compress\/[a-z0-9_]*\.h\)>` | `\([a-z0-9_]*\)()` |$/\1 \3 \2/p' "$1"
}

if [ ! -s "$WORK/sources" ]; then
  echo "check-autoreg-table: no method was found under src/, so this certifies nothing" >&2
  exit 1
fi

rows "$PAGE" > "$WORK/rows"
cut -d' ' -f1,2 "$WORK/rows" | sort > "$WORK/table"
sed '$d' "$WORK/rows" | cut -d' ' -f1,2 | sort > "$WORK/short"
if diff "$WORK/sources" "$WORK/short" > /dev/null; then
  echo "check-autoreg-table: a table without its last row was accepted, so this certifies nothing" >&2
  exit 1
fi
if ! diff "$WORK/sources" "$WORK/table" > "$WORK/diff"; then
  echo "check-autoreg-table: the table in $PAGE is not the set of methods that register themselves ('<' is missing there, '>' is not in the sources):" >&2
  grep '^[<>]' "$WORK/diff" >&2
  exit 1
fi
while read -r method function header; do
  if ! grep -q "$function(" "include/$header"; then
    echo "check-autoreg-table: $PAGE says that <$header> declares $function() for $method, and it does not" >&2
    exit 1
  fi
done < "$WORK/rows"
echo "check-autoreg-table: $(wc -l < "$WORK/table" | tr -d ' ') methods register themselves, and each has its row"
