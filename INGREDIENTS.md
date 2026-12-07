# Build ingredients

| Ingredient | Source | Refresh |
| --- | --- | --- |
| Initial MCP server | Wowfunhappy’s Mavericks Forever source, verified against the Claude Code import in PROVENANCE.md | Mavergreen maintains the server here after the import |
| Packaging and Sparkle updater | Mavergreen/shipyard | Shipyard’s install action supplies the shared tools |
| Python 2.7 and PyObjC | Mac OS X 10.9.5 system runtime | Supplied by the target OS |

The product has no file-based build ingredient pins.

No upstream release notes: this repository is the maintained upstream and records changes in its own release notes.

## Versioning

- self-upstream-date

## Trust

- trust: none: local automation; no TLS

## Conformance deviations

- on-target:desktop-clients: the automated Mavericks job exercises installed stdio; authenticated model interaction with Claude Code and Codex runs in a logged-in desktop before publication.
