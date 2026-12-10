# `computer-use` for Mavericks

`computer-use` MCP server for Mac OS X 10.9 Mavericks.

## How to use

### Codex

```toml
[mcp_servers.computer-use-macosx]
command = "/usr/local/mavergreen/computer-use-macosx/bin/computer-use-macosx"
```

### Claude Code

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

## Limitations

- All apps are permitted
- Screenshots aren't filtered
- Terminals aren't reliably hidden
