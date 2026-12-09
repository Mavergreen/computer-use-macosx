#!/bin/sh
# platform: host-agnostic
set -eu
cd "$(dirname "$0")/.."
grep -Fq 'efad7610552b864e659d0a25e13cc3264c1382a8' PROVENANCE.md
grep -Fq '99e8ceba1893b7e97de736495f10a015ae60a5902c48451c5ba2d4c78341c568' PROVENANCE.md
grep -Fq '6e313099e7a463f1aa859e642259f2c870065e85780c6cb92ea899bf7ee82c54' PROVENANCE.md
grep -Fq '## Native translation' PROVENANCE.md
reference="$(cat tests/protocol/REFERENCE)"
grep -Fq "$reference" PROVENANCE.md || {
  printf 'PROVENANCE.md does not name the reference commit %s\n' "$reference" >&2
  exit 1
}
