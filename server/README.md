# Project Kazan server

`server.py` is the shared online server for the Project Kazan build of Tekken Mobile: accounts
and cloud saves, Dojo matchmaking against real players, ranked online VS (WebSocket on
`/v2/vs/ws`), leaderboards, seasons, the Dojo Cup, news and update notices, live events, data
patches and an admin panel. Python 3.10+ and nothing else; data lives in one SQLite file.

For a Linux host with systemd, use [`deploy/linux/README.md`](deploy/linux/README.md). It covers
install, updates, backups, restore and a Cloudflare Tunnel in detail.

## Windows quick start

1. Install Python 3.10+ from python.org (tick "Add python.exe to PATH").
2. In this folder:

   ```powershell
   powershell -ExecutionPolicy Bypass -File run-server.ps1           # start on port 17500
   powershell -ExecutionPolicy Bypass -File run-server.ps1 -Status   # pid, port, health
   powershell -ExecutionPolicy Bypass -File run-server.ps1 -Stop
   ```

   Data goes to `data\` (created on first start): `tekken.db`, `secret.key`, `logs\`,
   `backups\` (daily database copies). Back up `tekken.db` **and** `secret.key` together;
   sessions and saves are tied to the key.
3. Check `http://localhost:17500/v1/health`.

Or run it in the foreground on any OS:

```
python server.py --port 17500 --db data/tekken.db --secret data/secret.key --patch-base data/patch_base
```

## Admin panel

Create an admin, then open `http://127.0.0.1:17500/admin` on the server machine:

```
python server.py --db data/tekken.db --secret data/secret.key --add-admin <name>
```

Admin routes only answer local requests. For remote access use an SSH tunnel (see the Linux
guide); `--admin-remote` exists but should only be used behind HTTPS plus an access layer.

Bans from the command line: `--ban <PlayerId>` / `--unban <PlayerId>`.

## Data patches (optional)

The admin "Data patches" tab edits game tables (prices, events, ...) and ships them to players
without a new APK. It needs the game data of the exact APK your players use:

```
python extract_patch_base.py ProjectKazan-1.0.apk data/patch_base
```

Without `patch_base` everything else works; only that tab reports `patch_base_missing`.

## Making it reachable

The game speaks plain HTTP (the game's old Mono TLS stack can't do modern HTTPS). Options:

- **Cloudflare Tunnel (recommended):** no open port, your home IP stays hidden, and Cloudflare
  tells the server when a player came in over HTTPS. Start the server with `--trust-proxy`
  (`run-server.ps1` does) so the real player IPs are used for rate limits. Setup steps are in
  the Linux guide, section 4; on Windows install `cloudflared` and point the tunnel at
  `http://127.0.0.1:17500`.
- **Port forward:** forward TCP 17500 to the server and allow it in the firewall. Players then
  see your IP.

Account passwords are only accepted over HTTPS (through the tunnel). For a LAN test without
HTTPS start the server with `--allow-insecure-login` — never on a public server.

Players switch to your server in the game with the **Server** button or `server.txt` (see the
main README).

## Tests

```
python -m unittest discover -p "test_*.py"
```
