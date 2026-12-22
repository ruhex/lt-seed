# LT-Seed External API Reference

Complete reference for the external HTTP REST and WebSocket API of **LT-Seed** (`libtorrent 2.1.3` + `Boost.Beast`) with API-key authentication.

> An interactive HTML version with live URL/key injection into all `curl` and Python snippets is also available in [`api-docs.html`](../api-docs.html).

## Table of Contents

- [Authentication & Scopes](#authentication--scopes)
- [HTTP Status Codes](#http-status-codes)
- [Monitoring & Telemetry](#monitoring--telemetry)
- [Torrent Management](#torrent-management)
- [Files & Streaming](#files--streaming)
- [Daemon Settings, Cache & Keys](#daemon-settings-cache--keys)
- [Integration Examples](#integration-examples)

---

## Authentication & Scopes

API keys are generated in the Web UI under **Settings (⚙) → API → Generate**. Keys use the format `lts_<64 hex>` (256 bits of entropy) and are shown **once** at creation time.

Pass your key using either header (works for both HTTP and WebSocket `/ws`):

```http
Authorization: Bearer lts_YOUR_API_KEY
```

or:

```http
X-API-Key: lts_YOUR_API_KEY
```

| Scope | Allowed Operations |
|---|---|
| `read` | Read-only (`GET`, `HEAD`, `WS /ws`). All `POST` / `DELETE` requests return `403`. |
| `full` | Full access to torrents, actions, cache eviction, and runtime settings. |

**Security properties:**
- Only the `SHA-256` hash is stored on disk (`state/api_keys.json`, mode `0600`).
- Key management (`/api/keys`) is restricted exclusively to Web UI cookie sessions (`403` when called via API key).
- When an invalid API key header is provided, the server **fails closed** with `401` (no fallback to browser cookies).

---

## HTTP Status Codes

| Code | Meaning | When Returned |
|---|---|---|
| `200 OK` | Success | Standard read or action response |
| `201 Created` | Created | API key successfully created |
| `206 Partial Content` | Partial range | Streaming/resuming a file with a `Range` header |
| `400 Bad Request` | Invalid input | Malformed JSON, invalid filter, or out-of-range parameter |
| `401 Unauthorized` | Unauthorized | Missing, invalid, or revoked API key / session |
| `403 Forbidden` | Forbidden | Write attempt with a `read` key or calling `/api/keys` via API key |
| `404 Not Found` | Not found | Torrent, file, or API key ID does not exist |

---

## Monitoring & Telemetry

### `GET /api/health`
Scope: **public**

Lightweight health check suitable for Docker `HEALTHCHECK` and uptime monitors.

```bash
curl -s http://localhost:8080/api/health
```

```json
{"ok": true}
```

### `GET /api/stats` (alias: `GET /api/telemetry`)
Scope: **`read` | `full`**

Returns live daemon telemetry and aggregated torrent counts by status.

```bash
curl -s -H "Authorization: Bearer lts_YOUR_API_KEY" \
  http://localhost:8080/api/stats
```

```json
{
  "counts": {
    "total": 420,
    "seeding": 380,
    "downloading": 4,
    "paused": 36,
    "queued": 0,
    "checking": 0,
    "favorites": 24,
    "totalSize": 4820410957824
  },
  "telemetry": {
    "upRate": 28410240,
    "dlRate": 12582912,
    "peers": 68,
    "processRssBytes": 98566144,
    "pageCacheBytes": 19327352832,
    "ramTotalBytes": 34359738368,
    "uploadMultiplier": 1.0,
    "blockTrackerStats": false,
    "smartQueueEnabled": true
  }
}
```

### `WS /ws`
Scope: **`read` | `full`**

Real-time update stream (1 Hz). On connect, the server sends a full snapshot:

```json
{"type": "snapshot", "torrents": [...], "telemetry": {...}}
```

Then compact 1 Hz deltas:

```json
{"type": "delta", "updated": [...], "removed": [...], "telemetry": {...}}
```

Accepts `Authorization: Bearer` and `X-API-Key` during the WebSocket upgrade handshake.

---

## Torrent Management

### `GET /api/torrents`
Scope: **`read` | `full`**

Lists torrents with optional server-side filters:

| Parameter | Type | Description |
|---|---|---|
| `status` | string | `seeding`, `downloading`, `paused`, `queued`, `checking` |
| `q` | string | Case-insensitive substring match on `name` and `trackerHost` |
| `favorite` | bool | `true` / `1` or `false` / `0` |
| `min_ratio` | float | Minimum `ratio` (inclusive) |
| `max_ratio` | float | Maximum `ratio` (inclusive) |

```bash
curl -s -H "X-API-Key: lts_YOUR_API_KEY" \
  "http://localhost:8080/api/torrents?status=seeding&max_ratio=0.99"
```

### `GET /api/torrents/:id`
Scope: **`read` | `full`**

Returns the JSON record for a single torrent by its 40-char hex `info_hash` (`404` if missing).

### `POST /api/torrents/add`
Scope: **`full`**

Add magnet links via JSON:

```bash
curl -s -X POST -H "Authorization: Bearer lts_YOUR_API_KEY" \
  -H "Content-Type: application/json" \
  -d '{"magnets":["magnet:?xt=urn:btih:..."]}' \
  http://localhost:8080/api/torrents/add
```

Or upload a raw `.torrent` file:

```bash
curl -s -X POST -H "Authorization: Bearer lts_YOUR_API_KEY" \
  -H "Content-Type: application/x-bittorrent" \
  --data-binary @movie.torrent \
  http://localhost:8080/api/torrents/add
```

### `POST /api/torrents/action`
Scope: **`full`**

Run a bulk action (`pause`, `resume`, or `delete`) on multiple torrent IDs:

```bash
curl -s -X POST -H "Authorization: Bearer lts_YOUR_API_KEY" \
  -H "Content-Type: application/json" \
  -d '{"action":"pause","ids":["<ID_1>","<ID_2>"],"delete_files":false}' \
  http://localhost:8080/api/torrents/action
```

```json
{"ok": true, "affected": 2}
```

### `POST /api/torrents/:id/pause` & `POST /api/torrents/:id/resume`
Scope: **`full`**

Single-torrent shortcuts (no request body required):

```bash
curl -s -X POST -H "Authorization: Bearer lts_YOUR_API_KEY" \
  http://localhost:8080/api/torrents/<INFO_HASH>/pause
```

### `DELETE /api/torrents/:id?delete_files=true|false`
Scope: **`full`**

Removes a torrent. Pass `delete_files=true` (or `1`) to also remove its files from disk.

```bash
curl -s -X DELETE -H "Authorization: Bearer lts_YOUR_API_KEY" \
  "http://localhost:8080/api/torrents/<INFO_HASH>?delete_files=true"
```

### `POST /api/torrents/favorite`
Scope: **`full`**

Sets or clears the favorite star (`★`) flag:

```bash
curl -s -X POST -H "Authorization: Bearer lts_YOUR_API_KEY" \
  -H "Content-Type: application/json" \
  -d '{"id":"<INFO_HASH>","favorite":true}' \
  http://localhost:8080/api/torrents/favorite
```

---

## Files & Streaming

### `GET /api/torrents/:id/files`
Scope: **`read` | `full`**

Returns the file list with relative `path`, `size`, downloaded bytes `done`, and on-disk `exists` flag.

### `GET / HEAD /api/torrents/:id/files/:idx?inline=1`
Scope: **`read` | `full`**

Streams or downloads a single file with `HTTP 206 Partial Content` (`Range` seeking) and `ETag`. Pass `inline=1` to return a media MIME type for inline browser playback.

### `GET / HEAD /api/torrents/:id/archive.tar`
Scope: **`read` | `full`**

Streams all downloaded files of a torrent as an uncompressed `PAX TAR` archive with a pre-calculated `Content-Length` and zero temporary files on disk.

---

## Daemon Settings, Cache & Keys

### `GET /api/settings` & `POST /api/settings`
Scope: `GET` (`read` | `full`), `POST` (`full`)

Read or partially update runtime settings (`upload_multiplier`, `block_tracker_stats`, `add_torrents_paused`, `idle_cache_evict_min`, Smart Queue parameters, and network options). Changes are persisted atomically to `state/settings.json`.

### `POST /api/cache/evict`
Scope: **`full`**

Triggers idle Linux Page Cache eviction (`POSIX_FADV_DONTNEED`) and closes inactive `mmap` handles for torrents with zero peers.

### `GET / POST /api/keys` & `DELETE /api/keys/:id`
Scope: **Web UI session cookie only** (`403` via API key)

- `GET /api/keys` — lists active key metadata (never returns hashes or raw secrets)
- `POST /api/keys` — `{"name":"Integration","scope":"full"}` → `201 Created` with one-time `key`
- `DELETE /api/keys/:id` — revokes a key immediately

---

## Integration Examples

### Python: Pause All Seeding Torrents with Ratio < 1

```python
import requests

BASE = "http://localhost:8080"
HEADERS = {"Authorization": "Bearer lts_YOUR_API_KEY"}

torrents = requests.get(
    f"{BASE}/api/torrents",
    params={"status": "seeding", "max_ratio": 0.999},
    headers=HEADERS,
).json()["torrents"]

ids = [t["id"] for t in torrents]
if ids:
    res = requests.post(
        f"{BASE}/api/torrents/action",
        json={"action": "pause", "ids": ids},
        headers=HEADERS,
    )
    print("Paused:", res.json())
```
