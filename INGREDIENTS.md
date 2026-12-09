# Build ingredients

| Ingredient | Source | Refresh |
| --- | --- | --- |
| Initial MCP server | Wowfunhappy’s Mavericks Forever source, verified against the Claude Code import in PROVENANCE.md | Mavergreen maintains the server here after the import |
| Packaging and Sparkle updater | Mavergreen/shipyard | Shipyard’s install action supplies the shared tools |
| AppKit, Quartz and Foundation | Mac OS X 10.9.5 system frameworks | Supplied by the target OS |
| yyjson 0.13.0, the JSON library compiled into `computer-use-macosx` (fetched at configure time as GitHub’s tarball of the pinned commit, never vendored; its MIT licence ships as `share/doc/computer-use-macosx/LICENSE-yyjson`) | `components/yyjson/version`: `REPO`, `REF`, `DIGEST` and the tarball’s `SHA256` | ✅ a `git-refs` custom manager in `.github/renovate.json` moves `REF` and `DIGEST` together; `.github/workflows/pins-bot.yml` writes `SHA256` on the bump’s branch | a bump rebuilds `computer-use-macosx`; it ships with the next release |

No upstream release notes: this repository is the maintained upstream and records changes in its own release notes.

## Declared state

- upstream: UPSTREAM_VERSION
- yyjson: components/yyjson/version

## Versioning

- self-upstream-date

## Trust

- trust: none: local automation; no TLS

## Conformance deviations

- on-target:desktop-clients: the automated Mavericks job exercises installed stdio; authenticated client sessions are covered by the separate desktop compatibility checklist.
