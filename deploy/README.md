# Self-Hosting `ass_sync_server`

`ass_sync_server` stores only client-encrypted ChaCha20-Poly1305 vault envelopes (`vault.json`) and enforces optimistic concurrency (`expected_revision`). Plaintext tabs, pins, spaces, and theme colors never leave your devices.

## 1. Docker Compose (Recommended)

Run from the `deploy/` directory:

```sh
cd deploy
printf 'ASS_SYNC_TOKEN=%s\n' "$(openssl rand -hex 24)" > .env
chmod 600 .env
docker compose up -d
```

This binds `127.0.0.1:8787` on the host, stores encrypted state in the `ass-vault` Docker volume, and drops all container capabilities.

### Enable Automatic HTTPS via Caddy

Point a DNS `A`/`AAAA` record at your server, set `ASS_SYNC_DOMAIN` in `deploy/.env`, and start the `caddy` profile:

```sh
printf 'ASS_SYNC_DOMAIN=sync.example.com\n' >> .env
docker compose --profile caddy up -d
```

Caddy provisions and renews TLS certificates automatically on ports `80` and `443` and proxies traffic to `ass-sync:8787`.

## 2. Standalone Docker

```sh
docker build -f deploy/Dockerfile -t ass-sync-server .
docker run -d \
  --name ass-sync \
  --restart unless-stopped \
  --read-only \
  --cap-drop ALL \
  --security-opt no-new-privileges:true \
  -e ASS_SYNC_TOKEN="$(openssl rand -hex 24)" \
  -p 127.0.0.1:8787:8787 \
  -v ass-vault:/data \
  ass-sync-server
```

## 3. Linux Systemd Unit

1. Build and install the binary:
   ```sh
   cargo build --release --locked --manifest-path crates/ass-sync/Cargo.toml --bin ass_sync_server
   sudo install -m 0755 crates/ass-sync/target/release/ass_sync_server /usr/local/bin/ass_sync_server
   ```
2. Create a dedicated system user and token file:
   ```sh
   sudo useradd --system --home-dir /nonexistent --shell /usr/sbin/nologin ass-sync
   sudo install -d -m 0700 -o ass-sync -g ass-sync /var/lib/ass-sync
   printf 'ASS_SYNC_TOKEN=%s\n' "$(openssl rand -hex 24)" | sudo tee /etc/ass-sync.env >/dev/null
   sudo chmod 0600 /etc/ass-sync.env
   ```
3. Install and enable the hardened unit:
   ```sh
   sudo cp deploy/ass-sync.service /etc/systemd/system/ass-sync.service
   sudo systemctl daemon-reload
   sudo systemctl enable --now ass-sync.service
   ```
4. For HTTPS on the same host, run Caddy with `ASS_SYNC_DOMAIN=sync.example.com` and `ASS_SYNC_UPSTREAM=127.0.0.1:8787` using `deploy/Caddyfile`.

## 4. Browser Sync (Vault v2) & Standalone `ass_sync` CLI

- **Ass Browser Sync (Settings → Sync):** Seals state with **Vault v2** (`Argon2id` KEK wrapping a random 256-bit ChaCha20-Poly1305 vault key + device QR/`ass-pair://v1` SAS pairing) and connects directly over HTTPS using Chromium's BoringSSL/PQ TLS stack (`https://sync.example.com`).
- **Standalone `ass_sync` CLI:** Currently targets **Vault v1** (`600,000` PBKDF2-HMAC-SHA256 iterations) over loopback-only cleartext HTTP (`127.0.0.1`, `[::1]`, `localhost`) without native TLS. For remote sync servers from the standalone CLI, protect the Bearer token in transit with an SSH local port forward, WireGuard/Tailscale tunnel, or local loopback TLS reverse proxy before passing the loopback endpoint to `ass_sync sync`:

```sh
curl -fsS http://127.0.0.1:8787/healthz
# {"ok":true}

# Example 1: Local or SSH-tunneled server (`ssh -N -L 127.0.0.1:8787:127.0.0.1:8787 user@sync.example.com`)
ASS_SYNC_TOKEN="..." ASS_SYNC_PASSPHRASE="..." \
  ass_sync sync --server 127.0.0.1:8787 --state ~/.config/ass/state.json --device workstation

# Example 2: Remote server over an already-encrypted private WireGuard/Tailscale interface
# (requires explicit opt-in because cleartext TCP is sent to a non-loopback address)
ASS_SYNC_TOKEN="..." ASS_SYNC_PASSPHRASE="..." \
  ass_sync sync --server 100.64.0.10:8787 --state ~/.config/ass/state.json --device workstation --insecure-allow-plaintext-http
```

On first CLI sync, `ass_sync` automatically generates a unique 16-byte CSPRNG salt (`salt_b64`) and derives the Vault v1 key using 600,000 PBKDF2-HMAC-SHA256 iterations, authenticated in the ChaCha20-Poly1305 AEAD AAD alongside all envelope metadata. Additional devices read `salt_b64` and `kdf_iterations` from the vault envelope automatically when syncing with the same `ASS_SYNC_PASSPHRASE`.
