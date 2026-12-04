# Computer Use for Mavericks

**This README has not been read or edited by a human yet.** Review is required before the first release.

Computer Use for Mavericks packages [Wowfunhappy’s computer-use MCP server](https://mavericksforever.com/claude/computer-use/) for Mac OS X 10.9.5. It uses the system Python 2.7 and PyObjC. The client starts the server over stdio in your logged-in desktop session.

Install the package from [Mavergreen releases](https://github.com/Mavergreen/computer-use-macosx/releases). The MCP command uses an absolute path so clients can start it without a login shell. The release also provides a standalone archive. To use it, unpack it and point your MCP configuration at the absolute path to `bin/computer-use-macosx` inside the extracted directory.

Mavericks CI verifies package installation and the MCP handshake. Desktop compatibility with each client is tracked separately.

## Codex

Add this opt-in entry to your Codex configuration:

```toml
[mcp_servers.computer-use-macosx]
command = "/usr/local/mavergreen/computer-use-macosx/bin/computer-use-macosx"
```

## Claude Code

Add this stdio entry to your MCP configuration:

```json
{
  "mcpServers": {
    "computer-use-macosx": {
      "type": "stdio",
      "command": "/usr/local/mavergreen/computer-use-macosx/bin/computer-use-macosx",
      "args": [],
      "env": {}
    }
  }
}
```

If you previously added `computer-use-mavericks` to your own configuration, remove that entry when you add `computer-use-macosx`. If your configuration grants access by server name, update the old tool prefix to `mcp__computer-use-macosx`. The Mavericks Claude Code launcher may still supply its own `computer-use-mavericks` entry. Select tools from `computer-use-macosx` when using this package.

## Desktop access

Screenshots capture the selected display and can include windows from other apps. The app grant methods auto-grant and the server has no per-app enforcement. Keyboard and pointer actions use the live desktop. When the server identifies the hosting terminal, it refuses input targeting that terminal, hides it during capture and actions, and restores it after inactivity or a normal shutdown.

See [provenance](PROVENANCE.md) for the original source and import verification.
