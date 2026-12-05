# Self-Hosting and Agent Setup

You can run Ass's encrypted sync backend on any Linux host or container without exposing plaintext browsing data, and drive Ass locally from coding agents over MCP or the bundled `ass` CLI.

## Self-hosted encrypted sync (`ass_sync_server` and `ass_sync`)

`crates/ass-sync` builds two dependency-free Rust binaries, `ass_sync_server` and `ass_sync`. Your browser or CLI encrypts tabs, pinned items, Spaces, and two-color themes locally with RFC 8439 ChaCha20-Poly1305 before uploading anything, so the server only holds opaque ciphertext.

Run `ass_sync_server` natively on loopback or inside the hardened containers under `deploy/`:

```sh
cargo build --release --locked --manifest-path crates/ass-sync/Cargo.toml --bins
ASS_SYNC_TOKEN="$(openssl rand -hex 24)" \
  crates/ass-sync/target/release/ass_sync_server \
  --bind 127.0.0.1:8787 \
  --data ./ass-vault
```

Put it behind Caddy, Nginx, or Tailscale for TLS across your Macs (`deploy/docker-compose.yml` includes a `--profile caddy` target, and `deploy/ass-sync.service` configures a locked-down systemd unit).

Inside the browser (`ass://settings` under Profiles and Sync), Ass uses Vault v2: a random 256-bit vault key wrapped under a 64 MiB Argon2id key, plus QR and `ass-pair://v1` 6-digit SAS device pairing over BoringSSL post-quantum TLS. The standalone `ass_sync` CLI handles Vault v1 (a 16-byte CSPRNG salt and 600,000 PBKDF2-HMAC-SHA256 rounds, bound in AEAD AAD) over loopback HTTP (`127.0.0.1`, `[::1]`, or `localhost`), so for remote servers you pair it with an SSH tunnel or WireGuard/Tailscale interface.

Pass `ASS_SYNC_TOKEN` and `ASS_SYNC_PASSPHRASE` via environment variables rather than command flags:

```sh
ass_sync import-chrome --bookmarks ~/Library/Application\ Support/Google/Chrome/Default/Bookmarks --state ./ass-state.json --workspace work
ass_sync import-html --file ./bookmarks.html --state ./ass-state.json --workspace reading

ASS_SYNC_TOKEN="..." ASS_SYNC_PASSPHRASE="..." \
  ass_sync sync --server 127.0.0.1:8787 --state ./ass-state.json --device macbook-pro

ass_sync status --state ./ass-state.json
ass_sync export --state ./ass-state.json --out ./ass-bundle.json
```

The server exposes three routes: `GET /healthz` returning `{"ok":true}`, `GET /v1/vault` returning the encrypted `VaultEnvelope` JSON (with `Authorization: Bearer <token>`), and `PUT /v1/vault` checking `expected_revision` and returning `409 Conflict` with `current_revision` on stale writes so clients pull, LWW-merge, and retry without dropping edits.

## Connecting AI agents via `ass` and MCP

Enable `Agents > Allow Agents` in the menu bar (or open `ass://agents` for one-click MCP client config and `~/.local/bin/ass` installation). Build the Rust CLI and stdio bridge:

```sh
cargo build --release --locked --bins
```

Point your MCP client at `target/release/ass_mcp` (or `ass mcp`):

```json
{
  "mcpServers": {
    "ass": {
      "command": "/path/to/ass/target/release/ass_mcp",
      "args": []
    }
  }
}
```

Every connection asks for approval once in the sidebar and logs sanitized metadata to `ass-agent-log.jsonl` (`0600`). Across MCP (`2025-11-25`) and the shell CLI, Ass exposes 30 tools:
- Tabs and DOM: `tab_open`, `tab_navigate`, `tab_wait`, `tab_read` (up to 200k characters), `tab_snapshot` (`-i` `@eN` refs and `--diff`), `tab_screenshot`, `tab_click`, `tab_type`, `tab_scroll`, `tab_key`, `tab_list`, `tab_close`, `tab_console`, `tab_network`.
- Spaces and layout: `space_list`, `space_create`, `space_update`, `space_switch`, `tab_move_to_space`, `tab_pin`, `tab_split`.
- Knowledge, handoff, WebMCP, and replay: `history_query`, `bookmarks_query`, `downloads_list`, `browser_metrics`, `session_handoff_request`, `webmcp_list_tools`, `webmcp_call_tool`, `tab_recorded_actions`, `tab_cdp`.

You can also run dockless `--ass-headless` workers (`ass worker start --name w1 --fast`), expose an authenticated loopback Streamable HTTP + Space-scoped CDP bridge (`ass serve`), or record and replay deterministic workflows with zero LLM tokens (`ass record <tab_id> recipe.json` then `ass replay recipe.json`).

## Building the Chromium 158 fork

Building `ass.app` requires Apple Silicon (`arm64`) macOS and an external APFS volume with at least 160 GB free:

```sh
chromium/bootstrap.sh /Volumes/<SSD>/ass-chromium
```

See [chromium/PATCH_PLAN.md](../chromium/PATCH_PLAN.md), [chromium/args.gn](../chromium/args.gn), and [chromium/args.official.gn](../chromium/args.official.gn) for the pinned codec, extension, Rust, PGO/ThinLTO, and telemetry-removal flags.
