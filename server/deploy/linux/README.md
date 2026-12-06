# Tekken shared server on Linux

This is the operations guide for running `server.py` (the shared Tekken Mobile
server: Dojo PvP, leaderboards, accounts, fight history, seasons, Dojo Cup,
online VS, admin panel, data patches) on a Linux host with systemd.

It targets Debian 12 / Ubuntu 22.04 or newer, x86_64 or arm64, 1 vCPU and 1 GB
RAM are enough. Python 3.10+ is the only runtime dependency; there is no
`pip install` step, no database server and no Node.js requirement.

Everything below runs on the server. The admin panel stays bound to
`127.0.0.1`, so you reach it through an SSH tunnel (see below).

---

## 1. Quick start

Unpack the release and run the installer as root:

```bash
tar -xzf tekken-server-linux-YYYYMMDD.tar.gz
cd tekken-server-linux-YYYYMMDD
sudo ./deploy/linux/install.sh                 # asks for an admin name/password
```

Non-interactive variant for automation:

```bash
sudo ./deploy/linux/install.sh \
  --admin-user jin --admin-password-file /root/tekken-admin.pass
```

The installer:

1. creates the system user `tekken` (no login shell),
2. installs the code to `/opt/tekken-server` and the data to `/var/lib/tekken-server`,
3. installs and enables `tekken-server.service`,
4. creates the first admin account and starts the service,
5. waits until `http://127.0.0.1:17500/v1/health` answers `ok`.

Check it:

```bash
systemctl status tekken-server
journalctl -u tekken-server -n 50
curl -s http://127.0.0.1:17500/v1/health
```

Options: `install.sh --help`. The useful ones are `--port`, `--host`,
`--data-dir`, `--prefix`, `--service-name`, `--no-admin`, `--no-start`,
`--force` and `--uninstall [--purge]` (`--purge` also needs `--yes` when there
is no terminal). The installed copy at
`/opt/tekken-server/deploy/install.sh --uninstall` works without repeating the
paths, because `install.sh` saves them in `/etc/tekken-server/install.conf`.

---

## 2. Directory layout

| Path | Contents |
| --- | --- |
| `/opt/tekken-server` | code: `server.py`, `vs_ws.py`, `patches.py`, `bracket.py`, `cup_time.py`, helpers in `deploy/` |
| `/var/lib/tekken-server` | data: `tekken.db` (+WAL), `secret.key`, `patch_base/`, `patches/`, `vs_logs/`, `backups/` |
| `/etc/systemd/system/tekken-server.service` | systemd unit (generated from `deploy/linux/tekken-server.service.in`) |
| `/etc/default/tekken-server` | optional `TEKKEN_HOST` / `TEKKEN_PORT` overrides |
| `/etc/tekken-server/install.conf` | paths used by `update.sh`, `backup.sh`, `admin.sh` |

The service account owns only the data directory. The code is root-owned and
read-only to the service, and systemd runs it with `ProtectSystem=strict`,
`ProtectHome`, `NoNewPrivileges`, a syscall filter and `UMask=0077`.

---

## 3. Admin panel

The admin panel is intentionally reachable **only from the server itself**:

- from the server: <http://127.0.0.1:17500/admin>
- from your PC, open an SSH tunnel and keep it running:

```bash
ssh -N -L 8080:127.0.0.1:17500 you@your-server
# then browse http://127.0.0.1:8080/admin
```

Requests that arrive through Cloudflare carry proxy headers and are rejected
with 404 on purpose. If you really need remote admin, run with `--admin-remote`
(add it to `ExecStart` in a `systemctl edit tekken-server` drop-in) and put
Cloudflare Access or a VPN in front of it. Only do that with HTTPS and a real
admin password; the panel can ban players and delete accounts.

Admin accounts, bans and seasons from the shell:

```bash
sudo /opt/tekken-server/deploy/admin.sh add jin        # create or reset a password
sudo /opt/tekken-server/deploy/admin.sh remove jin
sudo /opt/tekken-server/deploy/admin.sh ban 000123
sudo /opt/tekken-server/deploy/admin.sh unban 000123
sudo /opt/tekken-server/deploy/admin.sh season-status
```

The panel itself has the full player management: search, profile, notes, ban
(length + reason), unban, shadow ban, name reset, rating reset, void fights,
revoke sessions and GDPR delete.

---

## 4. Public address and Cloudflare Tunnel

The game client uses **plain HTTP** (`http://…`), because the old Mono TLS stack
in the APK cannot negotiate modern HTTPS. The recommended way to expose the
server is still a Cloudflare Tunnel: `cloudflared` connects out to Cloudflare,
Cloudflare terminates TLS, and the game talks to the plain-HTTP hostname it
already uses.

1. Install cloudflared on the Linux box (Cloudflare package repository or the
   `.deb` from GitHub).
2. Reuse the existing named tunnel, or create a new one:

```bash
cloudflared tunnel login
cloudflared tunnel create tekken
cloudflared tunnel route dns tekken tekken.example.com
```

3. `/etc/cloudflared/config.yml`:

```yaml
tunnel: tekken
credentials-file: /etc/cloudflared/<tunnel-id>.json
ingress:
  - hostname: tekken.example.com
    service: http://127.0.0.1:17500
  - service: http_status:404
```

A copy of this example is in `deploy/linux/cloudflared-config.yml.example`.
4. `sudo cloudflared service install && sudo systemctl enable --now cloudflared`.
5. Check `curl -s http://127.0.0.1:17500/v1/health` and then the public
   `https://tekken.example.com/v1/health` (Cloudflare → plain HTTP origin).

Because the service binds `127.0.0.1`, nothing is exposed directly on the
internet, and the Cloudflare zone does not need an open port on the host.

**Direct HTTP without Cloudflare** (only if you accept that the game traffic is
unencrypted and your home IP is visible): set `TEKKEN_HOST=0.0.0.0` in
`/etc/default/tekken-server`, `sudo systemctl restart tekken-server`, and open
port 80/17500 in the firewall. `--trust-proxy` stays enabled; it only trusts
loopback proxies, so direct clients cannot spoof their IP.

---

## 5. Backups

Two independent layers:

- the server's own daemon writes `backups/tekken-YYYYMMDD.db` every day at 04:00
  and keeps the newest 14;
- `backup.sh` for an off-box copy (recommended):

```bash
sudo /opt/tekken-server/deploy/backup.sh --out /srv/backups --keep 30
```

It uses the SQLite online backup API, verifies `PRAGMA integrity_check`, copies
`secret.key` next to the database and prunes old copies. A cron entry:

```cron
15 4 * * * root /opt/tekken-server/deploy/backup.sh --out /srv/backups
```

**Restore** with `restore.sh`. It validates the copy, stops the service, saves the
current database/key, installs the backup and rolls back automatically if the
server does not come up healthy:

```bash
sudo /opt/tekken-server/deploy/restore.sh \
  --db /srv/backups/tekken-YYYYMMDD-HHMMSS.db \
  --secret /srv/backups/secret-YYYYMMDD-HHMMSS.key
```

Use the database and `secret.key` from the **same** stamp. `--secret` is
optional: without it the current key stays, which is only correct if the backup
was made with that key. The previous data is always kept in
`<data>/backups/pre-restore-<stamp>/`; `--no-start` installs the files without
starting the service.

Never edit `tekken.db` while the service runs; use the admin panel or
`admin.sh` instead.

---

## 6. Updates

```bash
tar -xzf tekken-server-linux-YYYYMMDD.tar.gz -C /tmp
sudo /opt/tekken-server/deploy/update.sh --package /tmp/tekken-server-linux-YYYYMMDD
```

`update.sh` backs up the database and the current code to
`/var/lib/tekken-server/backups/pre-update-<stamp>/`, stops the service, copies
the new files, restarts it and polls `/v1/health`. If the new code does not start
or is unhealthy, it restores the previous code and restarts it, so a bad release
does not leave you offline. Add `--with-patch-base` to also replace
`patch_base/` (game data used by the Data patches tab).

`update.sh` does not touch the systemd unit. If a future release changes the
unit, re-run `install.sh --force` with the same paths; it keeps the database and,
unless you pass `--admin-user NAME`, keeps the existing admin accounts.

Database schema upgrades run automatically at startup; that is why the backup
step is not optional.

---

## 7. Moving from the Windows server

The data is portable: copy the whole data directory. Do this during a quiet
moment, because the old server must be stopped first so the WAL is complete.

On Windows, with the old server stopped, copy these into one folder
(`tekken-export\`): `tekken.db`, `tekken.db-wal` (if present), `secret.key`,
`patch_base\`, `patches\`, `vs_logs\`. Then copy that folder to the Linux host
(scp, rsync or zip).

On Linux:

```bash
sudo ./deploy/linux/install.sh --no-start --no-admin
sudo /opt/tekken-server/deploy/restore.sh --from /tmp/tekken-export --yes
```

`restore.sh` validates the imported database, replays/checkpoints its WAL,
installs the database, `secret.key`, `patch_base/`, `patches/` and `vs_logs/`,
fixes ownership/permissions and starts the service. It refuses a database that
fails `PRAGMA integrity_check` or is not a Tekken database, and rolls back to the
previous data if the server does not become healthy. A plain
`install.sh` first (without `--no-start --no-admin`) is fine too: the import
replaces its empty database and admin accounts.

Keep the same `secret.key`: device logins and session tokens are derived from it.
Admins are stored in the database, so the existing admin accounts keep working.
`tekken.db-wal` must be copied together with `tekken.db`; dropping it can lose
the last writes. The server checkpoints and truncates the WAL on a clean stop,
so an orderly shutdown on Windows leaves a small or empty `-wal` file.

Then point the tunnel/DNS at the new host, or install `cloudflared` there with
the same tunnel. Clients keep using the same `http://…` address, so no APK change
is needed.

---

## 8. Monitoring and health

```bash
/opt/tekken-server/deploy/healthcheck.sh          # exit 0 when healthy
```

`GET /v1/health` returns `{"ok":true,"version":1}` and needs no auth. Use it from
Uptime Kuma, monit, a systemd timer or your provider's health check.

`journalctl -u tekken-server -f` shows startup, every request line
(`GET /v2/me 200`), warnings and errors. Tokens and secrets are scrubbed from
that log. `systemctl restart tekken-server` is safe: SIGTERM stops the daemons,
checkpoints the WAL and closes SQLite cleanly.

---

## 9. Verification

Run the bundled end-to-end smoke test after an install, an update or a restore.
It starts a throwaway instance on a free port with a temporary database and
checks health, news, player registration, the fight-history page, admin login
and every read-only admin tab, player search/profile/notes/name/rating/ban/
unban/session revoke, maintenance mode, backups, file permissions and a clean
SIGTERM shutdown, and (with `--patch-base`) the data-patch tab and manifest:

```bash
sudo -u tekken /opt/tekken-server/deploy/smoke_test.py \
  --patch-base /var/lib/tekken-server/patch_base
```

Expected output ends with `PASS: 74 checks` (72 without `--patch-base`; without
it the patch tab must report a clean `patch_base_missing`, not a 500).

The unit tests from the repository also pass on Linux:

```bash
cd /path/to/tekken-server-checkout
python3 -m unittest discover -p "test_*.py"
```

`node` is only needed for the optional JavaScript syntax check; the test skips
itself when Node.js is not installed.

---

## 10. Troubleshooting

| Symptom | Cause / fix |
| --- | --- |
| `systemctl status` says `status=203/EXEC` | Python path in the unit is wrong. Re-run `install.sh --force`, or check `grep ExecStart /etc/systemd/system/tekken-server.service`. |
| Health check refused, service active | Another process owns the port: `ss -ltnp \| grep 17500`. Change `TEKKEN_PORT`. |
| `patch_base_missing` in the Data patches tab | `patch_base/` was not shipped or not copied to `/var/lib/tekken-server/patch_base`. Copy it and restart. |
| Admin page returns 404 | You are reaching it through the tunnel or a proxy. Use the SSH tunnel (section 3). |
| `database is locked` in the log | A second server instance is running, or a tool is writing the DB directly. `systemctl status`, `pgrep -af server.py`. |
| All players logged out / recovery codes requested | `secret.key` changed or a backup with a different key was restored. Restore the original key. |
| Service restarts in a loop | Read `journalctl -u tekken-server -n 100`. The most common cause is a data directory the service user cannot write (check ownership and `ls -l`). |
| Times in the cup schedule are off | Install `tzdata` (`apt install tzdata`); the schedule uses Europe/Berlin and falls back to a fixed rule without it. |

The unit is hardened. If a future Python or a plugin needs a syscall outside
`@system-service`, add a drop-in rather than editing the generated unit:

```bash
sudo systemctl edit tekken-server
# [Service]
# SystemCallFilter=
```

Do not run two instances against the same `tekken.db`. `install.sh` and
`update.sh` handle the stop/start ordering for you; use `admin.sh` for CLI
writes instead of calling `server.py` by hand while the service runs.
