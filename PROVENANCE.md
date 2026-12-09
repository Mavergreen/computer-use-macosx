# Provenance

Wowfunhappy wrote the Mavericks computer-use MCP server for Mavericks Forever and released it under CC0. The initial import preserves the files from Mavergreen/claude-code, where the original import is commit `ece683300dbc0c001471e1e7622613bf3b902534`, authored by Wowfunhappy on October 5, 2026.

On December 2, 2026, the files served at https://mavericksforever.com/claude/computer-use/ were compared with the corresponding files at Mavergreen/claude-code revision `efad7610552b864e659d0a25e13cc3264c1382a8`. The Claude Code copy adds one platform declaration after the encoding declaration in each file. With that documented line removed, each file matches Wowfunhappy’s live copy byte-for-byte.

| File | Mavericks Forever SHA-256 | Imported SHA-256 |
| --- | --- | --- |
| `mcp_server.py` | `99e8ceba1893b7e97de736495f10a015ae60a5902c48451c5ba2d4c78341c568` | `5ed243ed2c3d560c392e1249e2ce6822907048bd0fcffbeda9ea66f155c66b6d` |
| `cu_actions.py` | `6e313099e7a463f1aa859e642259f2c870065e85780c6cb92ea899bf7ee82c54` | `45f26a59690d3c7b13c6b256330af8cb0b7e112669bb4a88da4599f4f72084eb` |

## Changes after import

The package identifies itself as `computer-use-macosx` in the MCP initialize reply. The server’s hosting-terminal messages refer to the client session so the same messages apply to Claude Code and Codex.

## Native engine

The package no longer ships the Python files. The native engine is its own C and Objective-C design, derived from them but not a translation. It was checked against their behaviour as they stood at commit `3e2b22a1ee261fbf57bb52c52f81cffbdab0f22e`, the reference recorded in `tests/protocol/REFERENCE`. A client sees the same framing, tools, successful results, failure kinds and desktop effects, and `tests/PARITY.md` lists where the engine departs on purpose. The Python files remain in this repository's history at that commit, where the protocol and backend recorders read them to check that the native engine still matches.

## Third-party code

The engine links yyjson, Yao Yuan’s MIT-licensed JSON library, pinned in `components/yyjson/version` and fetched at build time as GitHub’s tarball of the pinned commit. Nothing of it is vendored or patched. Its licence ships in the package as `share/doc/computer-use-macosx/LICENSE-yyjson`.
