# Build ingredients

| Ingredient | Source | Refresh |
| --- | --- | --- |
| Initial MCP server | Wowfunhappy’s Mavericks Forever source, verified against the Claude Code import in PROVENANCE.md | Mavergreen maintains the server here after the import |
| Packaging and Sparkle updater | Mavergreen/shipyard | Shipyard’s install action supplies the shared tools |
| AppKit, Quartz and Foundation | Mac OS X 10.9.5 system frameworks | Supplied by the target OS |

The product has no file-based build ingredient pins.

No upstream release notes: this repository is the maintained upstream and records changes in its own release notes.

## Versioning

- self-upstream-date

## Trust

- trust: none: local automation; no TLS

## Conformance deviations

- on-target:desktop-clients: the automated Mavericks job exercises installed stdio; authenticated client sessions are covered by the separate desktop compatibility checklist.
