# Desktop acceptance

Run this checklist with authenticated Claude Code and Codex sessions in a disposable, logged-in Mac OS X 10.9.5 guest. The release workflow’s on-target job checks the installed package, the MCP handshake and the scripted desktop scenario in `tests/desktop-parity.sh`. This checklist covers both clients’ model-driven desktop behavior.

1. Download the published package or the `computer-use-macosx-dist` artifact for the commit you want to test. Record the release tag or workflow run and commit, the package SHA-256 from `shasum -a 256`, the guest’s OS version, and both client versions. Install that package in the guest.
2. For each client, explicitly configure the installed `computer-use-macosx` executable. Record successful initialization and tool listing. If Claude Code also loads the older managed server, verify the tool names in the interaction log use the new server namespace.
3. In each session, have the model read a distinctive, non-sensitive value from a screenshot of a disposable app. Have it perform a harmless action that changes what is visible, then take another screenshot and report the change. Record the images, tool namespace, and observed before and after values.
4. In each session, test keyboard input when the hosting terminal is frontmost and pointer input over its window when visible. Record the refusal and confirm the terminal received neither action. Capture a screenshot that triggers hiding of the terminal, exit normally, and confirm it reappears.
5. Retain the results with the tested package version and digest. Use only disposable content in the evidence. Record each client’s result separately and fix any integration issues in follow-up changes.
