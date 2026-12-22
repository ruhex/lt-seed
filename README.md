# LT-Seed

[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)](https://en.cppreference.com/w/cpp/20)
[![libtorrent](https://img.shields.io/badge/libtorrent-2.1.3-2ea043)](https://www.libtorrent.org/)
[![Docker](https://img.shields.io/badge/Docker-ready-2496ED?logo=docker&logoColor=white)](Dockerfile)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

A fast, lightweight BitTorrent seeding and downloading daemon written in **C++20** on top of **libtorrent 2.1.3** and **Boost.Beast**, with a virtualized Web UI embedded directly into the binary and an external REST + WebSocket API secured by API keys.

![LT-Seed Demo UI](docs/lt-seed-demo.png)

> Opening `index.html` locally via `file://` launches an interactive offline demo with 2,500 virtualized torrents.

## Key Features

- **Single self-contained binary** — modular `ui/` assets (Vanilla JS + CSS + RU/EN locales) are bundled and embedded into the executable at build time. No Node.js, database, or runtime web stack required.
- **Virtualized Web UI & WebSocket delta stream** — sends one full `snapshot` on connect, then compact 1 Hz `delta` updates (`updated` / `removed` + telemetry buckets). Only visible rows are rendered in the DOM, keeping scrolling smooth across thousands of torrents.
- **Smart Download Queue** — automatically detects channel saturation using a 25-second `+1` slot probe (rolling back if aggregate speed grows by less than 7%), prioritizes favorites (`★`), and skips stalled torrents below threshold.
- **Idle Page Cache Evictor** — closes idle `mmap` handles and advises the kernel via `POSIX_FADV_DONTNEED` for inactive torrents with zero peers so stale data doesn't linger in open descriptors or evict hot files.
- **HTTP 206 Range streaming & PAX TAR** — preview media directly from active/completed torrents with `Range` + `ETag`, or download an entire folder as an uncompressed streaming `PAX TAR` without temporary disk files.
- **External REST & WebSocket API with API keys** — generate `lts_<64 hex>` keys in **Settings → API** with `full` or `read` scopes. Keys are persisted as SHA-256 hashes only (`0600`), fail closed on invalid headers, and cannot manage `/api/keys`. See [`docs/API.md`](docs/API.md) or the interactive [`api-docs.html`](api-docs.html).
- **SSD-friendly persistence** — no database. Self-contained `.fastresume` files (`save_info_dict`) are flushed in batches (default every 10 minutes), plus atomic `settings.json`, `auth.json`, `sessions.json`, and `api_keys.json`.
- **Client profile mimicry & upload multiplier** — configurable `peer_fingerprint`, HTTP `User-Agent`, BEP 10 handshake string, and optional `upload_multiplier` patch applied to tracker announces (16 KiB block-aligned).
- **Hardened session auth** — PBKDF2-HMAC-SHA256 password hashing, `HttpOnly; SameSite=Lax` cookies with sliding rotation (60s grace window for parallel requests), IP rate limiting, and CSRF `Origin` checks.

## Quick Start

### Docker Compose (Recommended)

```bash
git clone https://github.com/ruhex/lt-seed.git
cd lt-seed
docker compose up -d --build
```

Open `http://localhost:8080`. On first boot without `LT_SEED_PASSWORD` / `LT_SEED_PASSWORD_HASH`, a random 16-character password for `admin` is generated and printed to container logs, and its PBKDF2 hash is stored in `data/state/auth.json` (`0600`).

To generate a password hash for your `.env` or `docker-compose.yml`:

```bash
docker compose run --rm lt-seed --hash-password 'your-strong-password'
```

### Build on Linux (Debian / Ubuntu)

```bash
sudo apt update
sudo apt install -y build-essential cmake ninja-build git libboost-dev libssl-dev nlohmann-json3-dev

cmake --preset linux-vm-release
cmake --build --preset linux-vm-release --parallel
```

Run the daemon:

```bash
./build/linux-vm-release/lt-seed \
  --listen 0.0.0.0 \
  --port 8080 \
  --bt-port 51413 \
  --save-path /mnt/torrents \
  --state-dir /var/lib/lt-seed \
  --client-profile qbittorrent-5.0.4 \
  --resume-interval 600
```

## External API Overview

Authenticate using `Authorization: Bearer <KEY>` or `X-API-Key: <KEY>` (supported on HTTP and `WS /ws`). See the full reference in [`docs/API.md`](docs/API.md) or the interactive [`api-docs.html`](api-docs.html).

| Method | Endpoint | Scope | Description |
|---|---|---|---|
| `GET` | `/api/health` | public | Lightweight health check |
| `GET` | `/api/stats` | `read` / `full` | Telemetry, speeds, RAM/cache, status counts |
| `WS` | `/ws` | `read` / `full` | Real-time `snapshot` + 1 Hz `delta` stream |
| `GET` | `/api/torrents` | `read` / `full` | List torrents (`?status`, `?q`, `?favorite`, `?min_ratio`, `?max_ratio`) |
| `GET` | `/api/torrents/:id` | `read` / `full` | Single torrent details |
| `GET` | `/api/torrents/:id/files` | `read` / `full` | File list with sizes and disk status |
| `GET` | `/api/torrents/:id/files/:idx` | `read` / `full` | File download / streaming (`HTTP 206`, `?inline=1`) |
| `GET` | `/api/torrents/:id/archive.tar` | `read` / `full` | Streaming uncompressed `PAX TAR` archive |
| `POST` | `/api/torrents/add` | `full` | Add magnets (JSON) or raw `.torrent` file |
| `POST` | `/api/torrents/action` | `full` | Bulk `pause` / `resume` / `delete` |
| `POST` | `/api/torrents/:id/pause` / `resume` | `full` | Single-torrent pause or resume |
| `DELETE` | `/api/torrents/:id?delete_files=true` | `full` | Remove torrent (optionally deleting files) |
| `POST` | `/api/torrents/favorite` | `full` | Toggle favorite star |
| `GET`/`POST` | `/api/settings` | `read` / `full` | Read or update runtime settings |
| `POST` | `/api/cache/evict` | `full` | Trigger idle Page Cache eviction |
| `GET`/`POST`/`DEL` | `/api/keys` | Web UI only | Create, list, and revoke API keys |

```bash
curl -H "Authorization: Bearer lts_YOUR_KEY" \
  "http://localhost:8080/api/torrents?status=seeding&min_ratio=1"
```

## Project Structure

```text
├── src/                  # C++20 daemon (auth, engine, http_router, smart_queue, server)
├── ui/                   # Modular Web UI (CSS layers, RU/EN locales, ES modules)
├── cmake/                # UI bundling, binary embedding, and patch helpers
├── patches/              # libtorrent 2.1.3 upload multiplier patch
├── tests/                # C++ domain, settings, smart queue, and API key unit tests
├── deploy/               # systemd unit (LimitNOFILE=1048576) and sysctl tuning
├── docs/                 # Demo UI screenshot
├── api-docs.html         # Interactive REST & WebSocket API documentation
├── Dockerfile            # Multi-stage Release build with LTO and unit tests
└── docker-compose.yml    # Ready-to-run container configuration
```

## Third-Party Dependencies

LT-Seed links against permissively licensed open-source libraries, all compatible with MIT:

- [libtorrent](https://github.com/arvidn/libtorrent) — BSD-3-Clause
- [Boost](https://www.boost.org/) (`Boost.Beast`, `Boost.Asio`) — BSL-1.0
- [OpenSSL](https://www.openssl.org/) — Apache-2.0
- [nlohmann/json](https://github.com/nlohmann/json) — MIT

## License

[MIT](LICENSE) © Mikhail Movchan
