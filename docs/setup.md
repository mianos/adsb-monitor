# Setup — the `coast` host

*For the operator. The buyer never sees this file; their card is
[quickstart.md](quickstart.md).*

The runbook for the machine that will answer `GET /v1/coast`: one Incus container on
`mega`. Written from what is actually running, not from what was intended — every
command below was executed, and the versions and addresses are the ones on the box.

The design it serves is [coastline-service.md](coastline-service.md).

---

## 1. What exists

| | |
|---|---|
| name | `coast`, type `container`, project `default` |
| host | `mega`, kernel `6.12.95+deb12-amd64` (shared with the container) |
| image | `images:debian/13` — Debian trixie, amd64 |
| address | `131.84.1.41/24` on `br0`, plus `2401:d002:120f:8701:1266:6aff:fe35:19bd` |
| storage | pool `local`, 257 GB thin; 707 MB used |
| profile | `default` — `br0` bridged NIC, root on `local`, `/storage` → `/zdata/shared` |
| footprint | 40 MB RSS for uvicorn, 153 MB for the whole container |
| app | `/srv/coast`, runs as user `coast`, `coast.service`, port 8000 |

A VM was built first and deleted: 1 vCPU, 828 MiB, doing nothing but sitting there.
The container does the same job at 40 MB because it shares the kernel. There is no
reason for a Python HTTP service to carry its own kernel.

The container is privileged with `security.nesting=true`, inherited from the
`default` profile, like every other container on this host. That is the house style,
not a decision about this service.

## 2. Build it from nothing

On `mega`:

```sh
incus launch images:debian/13 coast
incus list coast                     # wait for RUNNING, then for an IPv4 on eth0
incus exec coast -- ip -4 addr show eth0
```

Two seconds later it has a DHCP address on `br0`. No profile edits, no static
allocation, no firewall rule — it lands in the same `131.84.1.0/24` as everything
else and is immediately reachable from the LAN.

Then provision it:

```sh
incus exec coast -- bash -c '
  export DEBIAN_FRONTEND=noninteractive
  apt-get update -qq
  apt-get install -y -qq python3-venv python3-pip curl ca-certificates sqlite3
  useradd --system --home /srv/coast --shell /usr/sbin/nologin coast
  mkdir -p /srv/coast
  python3 -m venv /srv/coast/venv
  /srv/coast/venv/bin/pip install -q --upgrade pip
  /srv/coast/venv/bin/pip install -q fastapi uvicorn
'
```

Debian trixie ships Python 3.13.5. The venv is 22 MB; fastapi and uvicorn install
from wheels in about ten seconds on this host.

## 3. The unit

`/etc/systemd/system/coast.service`:

```ini
[Unit]
Description=coast map service
After=network-online.target
Wants=network-online.target

[Service]
User=coast
WorkingDirectory=/srv/coast
ExecStart=/srv/coast/venv/bin/uvicorn app:app --host 0.0.0.0 --port 8000
Restart=always
RestartSec=3

[Install]
WantedBy=multi-user.target
```

```sh
incus exec coast -- systemctl daemon-reload
incus exec coast -- systemctl enable --now coast
```

`Restart=always` is the whole supervision story. uvicorn is single-process on
purpose: the expensive part is one Overpass fetch, and the concurrency limit belongs
in the app (two in flight), not in the worker count.

`--host 0.0.0.0` is deliberate. On loopback it would look healthy from inside the
container and be invisible from the LAN, which is the failure that costs an hour.

## 4. Is it alive

From the Mac, not from inside the container — that is the test that matters:

```sh
curl -s http://131.84.1.41:8000/healthz
# {"ok":true,"service":"coast"}
```

Inside, if it is not:

```sh
incus exec coast -- systemctl status coast --no-pager
incus exec coast -- journalctl -u coast -n 50 --no-pager
incus exec coast -- ss -ltnp | grep 8000
```

The service is `service/app.py` from this repo plus a copy of
`tools/coastgen.py`; it answers `/healthz`, `/v1/coast` and the console at `/`.

## 5. Deploying

The app lives in `/srv/coast` beside the venv, so a deploy never touches the venv:

```sh
incus file push service/app.py   mega:coast/srv/coast/app.py
incus file push tools/coastgen.py mega:coast/srv/coast/coastgen.py
incus exec mega:coast -- systemctl restart coast
curl -s http://131.84.1.41:8000/healthz
```

On this network the quickest route is to serve the repo at the Mac and pull it, which
is what was done here:

```sh
# mac
cd ~/walocal/adsb-monitor && python3 -m http.server 8001 --bind 131.84.1.27 &
# coast
curl -fsS http://131.84.1.27:8001/service/app.py    -o /srv/coast/app.py
curl -fsS http://131.84.1.27:8001/tools/coastgen.py -o /srv/coast/coastgen.py
chown -R coast:coast /srv/coast && systemctl restart coast
```

The cache key includes the generator's own hash, so replacing `coastgen.py` safely
invalidates every map it produced — no stale blobs from two geometries.

Dependencies go in `requirements.txt` and are installed by hand, because there are
three of them and a lockfile would be more machinery than the service deserves:

```sh
incus exec coast -- /srv/coast/venv/bin/pip install -r /srv/coast/requirements.txt
```

## 6. Data on disk

Everything the service owns is under `/srv/coast/var`:

| path | contents | policy |
|---|---|---|
| `maps/<key>/` | `coast.bin` plus the four preview PNGs | **keep forever** — a sold unit may ask for its map years later |
| `overpass/` | raw Overpass JSON per location, plain (not gzipped) | safe to delete; it only costs a re-fetch |
| `maps/<key>/meta.txt` | generation timestamp and duration | diagnostics |

Measured on this box for Sydney at 50 nm: **1.8 MB of coastline JSON + 1.7 MB of
harbour JSON in, 8,060 bytes out** in 100 s. So the raw cache is the disk consumer
and the blobs are free. At 1,000 locations that is ~3.5 GB of raw JSON against 8 MB
of maps, which is why the cache is the part you are allowed to delete.

There is no SQLite database: the cache is the filesystem. The design doc proposed one
for a job log; with a synchronous endpoint and a directory per key, it earns nothing.

## 7. Backups

```sh
incus snapshot create coast weekly-$(date +%F)
# or, if you only want the maps:
incus exec coast -- tar czf /srv/coast/maps.tgz -C /srv/coast/var maps
incus file pull coast/srv/coast/maps.tgz ./maps-$(date +%F).tgz
```

`maps/` is the part that cannot be regenerated: 8 KB each, and a sold unit may ask for
its map years later. `overpass/` is reproducible — unless a mirror is having the kind
of day described in §8, in which case it is the only copy of that location's data and
worth keeping too.

## 8. Things that will bite

**Overpass is not a dependable dependency.** Measured from this box on a Monday
afternoon: `overpass-api.de` accepted TCP and completed TLS in 0.3 s, then sent
nothing for 12 s while serving "all query workers are busy". `overpass.kumi.systems`
timed out entirely. `overpass.private.coffee` answered, then later queued a real
query past four minutes. Every mirror sends a distinct `User-Agent` a 406 if you omit
it — `curl` bare is rejected outright, so always set one.

Consequence for the app: the first fetch for a location must be allowed to outlive
the request. Return `503` with `Retry-After: 20` and keep fetching in the background;
the retry lands on a warm cache. Do not hold a socket for four minutes.

**The default profile has no memory limit.** One 5 MB JSON parse costs a few hundred
MB for a second or two. That is fine on a host with 62 GB, but if two concurrent
fetches ever become ten, that is what to watch, not the idle footprint.

**DNS is `systemd-resolved`** inside the container and the host is Debian 12 while the
container is Debian 13. It works; it just looks wrong if you read `uname -r` and
expect trixie.

**IPv6 is present but not proven.** The container has a global address on `br0`;
Overpass over `-6` was as silent as `-4`, so it proves nothing either way. If the
service ever hangs on connect with no error, try `-4` first.

## 9. Public front

Live as of 30 Nov, in the `caddy` container at `131.84.1.23`:

```
adsb.mianos.com {
	reverse_proxy coast.mianos.com:8000
}
```

Public DNS has `adsb.mianos.com` as a CNAME to `firewall.mianos.com`; caddy obtained a
Let's Encrypt certificate by TLS-ALPN at 18:12 and renews it automatically.
`https://adsb.mianos.com/healthz` returns 200 with the placeholder.

Two things about the names:

- **`coast.mianos.com` is internal only** — an A record to `131.84.1.41` in the
  Technitium zone, with the container's DHCP lease reserved so the address cannot
  move. It exists so caddy has something to proxy to, and so the box can be reached
  at `http://coast.mianos.com:8000` from the LAN.
- **`adsb.mianos.com` is a CNAME to `caddy.mianos.com`** in the internal zone too, so
  the name means the same thing inside and outside. It was previously held by the
  panel, whose DHCP hostname was `adsb` — Technitium registers leases into this zone,
  so the panel owned the name. Fixed on 30 Nov by renaming the panel: its hostname is
  a setting, not firmware (the `hostname` field on its config page, which restarts
  the board once because the name is only sent when the lease is taken). It now
  registers as `minhradar.mianos.com`.

The panel fetches over HTTPS using `esp_crt_bundle_attach`, the same path
`main/Feed.cpp` already uses for the aircraft feed — so if the feed works, the map
fetch works.

**Adding a site: validate, reload, and be ready to restart.** After the block above,
`caddy validate` passed and `systemctl reload caddy` returned a valid config and
obtained the certificate — but the reloaded process then answered that SNI with
`tlsv1 alert internal error` for several minutes, even though the certificate was on
disk and correct. `systemctl restart caddy` fixed it immediately. So: reload normally,
but if a *new* name fails the handshake with that alert, restart rather than debug the
certificate.

## 10. Flashing the panel

The build is ordinary (`BOARD=ws7b ./build.sh` on esp-builder), but writing it over
USB is not: large writes drop on this board, so the app goes in **32 KB chunks at
115200**, each one a separate `esptool write_flash` at its offset. That is ~52
invocations and four minutes.

Two things that cost an hour each:

- **Every chunk ends with a reset**, and the bootloader then tries to boot a
  half-written image, fails, and rolls back to the other OTA slot. After the last
  chunk, write `ota_data_initial.bin` to `0xf000` to point the selector back at the
  slot you just filled — otherwise the board comes up on the *old* firmware and looks
  like the flash failed.
- **The partition table has to be written once** (`0x8000`) for the `assets`
  partition, since that is a table change rather than an app change. Appending it
  moves nothing, so NVS survives and Wi-Fi credentials are kept.
- **The screen can come up black after a flashing run, and only a pulled plug
  fixes it.** The expander keeps the panel powered throughout, so each of the ~52
  resets drops the RGB signal mid-frame with the glass still on; the panel can
  latch its backlight off. The firmware now holds VDD low for 250 ms at every boot,
  which is a real power cycle for the panel, so a soft reboot clears it — but if a
  unit ever comes up dark with the UI demonstrably rendering (`/screenshot` returns
  a normal frame), unplug it for ten seconds before suspecting hardware.
- **Use fewer, larger chunks when the link allows it.** 256 KB at 460800 is eight
  resets instead of fifty-six, and each reset is one chance to trip the above. Fall
  back to 32 KB only for a link that will not hold.

## 11. Rebuild checklist

1. `incus launch images:debian/13 coast`
2. wait for the `131.84.1.x` address
3. apt: `python3-venv python3-pip curl ca-certificates`
4. `useradd coast`, `python3 -m venv /srv/coast/venv`
5. `pip install fastapi uvicorn`
6. drop `app.py` and `requirements.txt` into `/srv/coast`, `chown -R coast:coast`
7. install `coast.service`, `daemon-reload`, `enable --now`
8. `curl http://<addr>:8000/healthz` **from another machine**
9. restore `coast.db` and `blobs/` if this is a rebuild rather than a new box
