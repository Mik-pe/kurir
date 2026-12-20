# kurir

*Data-oriented, shared-nothing HTTP/1.1, HTTPS & WebSocket server library in [Dunder](https://github.com/Mik-pe/dunder).*

`kurir` (*Swedish: "courier"*) is a zero-dependency, pure-Dunder 2.8 HTTP(S) server engineered from the ground up with **Data-Oriented Design (DOD)**: Structure-of-Arrays (SoA) connection slabs, 128-bit SIMD HTTP/1.1 parsing (`std.simd.U8x16`), a flat compiled two-tier router (O(1) static table + contiguous SoA radix trie), a shared-nothing thread-per-core `kqueue`/`epoll` reactor, runtime-loaded OpenSSL 3/4 TLS 1.2/1.3, pure-Dunder Gzip compression, static file serving, Server-Sent Events, and RFC 6455 WebSockets — compiling to a **~385 KB** native binary.

## Benchmarks (Apple M5, 4 workers per multi-worker server)

Full methodology, hardware details, and all 8 scenarios are in [BENCHMARKS.md](BENCHMARKS.md). Every server was benchmarked on identical hardware with the same multi-threaded `kqueue` + OpenSSL load generator (`0` errors across all runs):

| Server | `/plaintext` (64c, p=16) | `/plaintext` (256c, p=16) | `/users/:id` (64c, p=16) | `/users/:id` (64c, p=1) | HTTPS TLS 1.3 (64c, p=16) |
| --- | ---: | ---: | ---: | ---: | ---: |
| **`kurir` (Dunder 2.8)** | **2,266,481 req/s** | **2,326,688 req/s** | **2,340,384 req/s** | **160,166 req/s** | **2,125,808 req/s** |
| Rust `hyper` 1.13 (`tokio`) | 2,144,951 req/s | 1,748,592 req/s | 2,151,352 req/s | 153,449 req/s | 2,090,775 req/s (`rustls`) |
| Rust `actix-web` 4.24 | 2,056,815 req/s | 1,988,008 req/s | 2,036,618 req/s | 143,131 req/s | — |
| Rust `axum` 0.8.9 | 1,249,661 req/s | 1,242,852 req/s | 1,206,764 req/s | 146,463 req/s | — |
| Node.js 26 (`cluster` ×4) | 404,224 req/s | 284,071 req/s | 425,050 req/s | 137,319 req/s | 337,951 req/s |
| `Bun.serve` 1.4.4 | 318,801 req/s | 278,011 req/s | 319,144 req/s | 132,575 req/s | 298,947 req/s |
| Dunder `packages/http` | 94,329 req/s | 81,289 req/s | 94,442 req/s | 63,072 req/s | — |

At 256 concurrent connections (`p=16`), `kurir` hits **2.33M req/s** with **2.09 ms p99** latency (**+17%** over `actix-web 4`, **+33%** and **3.1× lower p99** than `hyper 1.x`, **1.87×** `axum 0.8`, **8.4×** `Bun.serve`, **8.2×** `Node 26`, and **28.6×** Dunder's bundled `http` package).

## Data-Oriented Architecture

- **Structure-of-Arrays (SoA) `ConnTable` + Contiguous Read Slab** (`kurir.slab`): Connection metadata lives in parallel hot arrays (`fds`, `states`, `flags`, `generations`, `read_off`, `read_len`, `last_active_ms`) separated from cold arrays (`tls_handles`, `overflow_in`, `pending_out`, `ws_handlers`). A dense sparse-set `active_slots` gives O(active) idle-timeout sweeps, and 32-bit generation counters in `kevent.udata`/`epoll_event.data` eliminate ABA races and hash lookups.
- **Shared-Nothing Thread-per-Core Reactor** (`kurir.reactor` + `kurir.server`):
  - **macOS**: `kqueue`/`kevent` with coalesced changelist submission + `EVFILT_USER` shutdown wake + round-robin multi-core acceptor.
  - **Linux**: `epoll_create1`/`epoll_ctl`/`epoll_wait` + `eventfd` wake + per-worker `SO_REUSEPORT` listeners.
  - Zero mutexes on the request/response path, optimistic direct writes straight from L1-hot per-worker scratch buffers (skipping `EVFILT_WRITE`/`EPOLLOUT` on 99.9% of responses), batched pipelined write coalescing, and per-second cached IMF-fixdate `Date:` headers (Howard Hinnant's O(1) civil calendar, `@no_alloc`).
- **SIMD HTTP/1.1 Parser** (`kurir.parser`): 16-byte `std.simd.U8x16` (ARM64 NEON / x86-64 SSE) line/delimiter scanning, 4-byte/8-byte method & version decoding, stack-allocated `ParsedHead` with zero heap allocations, RFC 9112 smuggling guards (`TE` + `CL`, duplicate conflicting `CL`, missing/duplicate `Host`, invalid header tokens, bare CR/LF), `Expect: 100-continue`, and incremental chunked `Transfer-Encoding` decoding.
- **Flat Compiled Two-Tier Router** (`kurir.router`):
  - **Tier 1**: Power-of-2 open-addressed FNV-1a static route table (single cache-line lookup, `@no_alloc`).
  - **Tier 2**: Contiguous SoA segment trie (`[]TrieNode` + flat byte pools, zero `Box` pointer chasing, `@no_alloc`) supporting `:param` captures and `*wildcard` catch-alls.
  - Route groups, per-route and global before/after middleware, automatic `HEAD` fallback to `GET`, `405 Method Not Allowed` with RFC `Allow:` header, automatic `OPTIONS`, and custom `404`/`405` handlers.
- **Batteries Included**:
  - **HTTPS / TLS 1.2 & 1.3** (`kurir.tls`): Runtime-loaded OpenSSL 3/4 via `std.dl` (zero compile-time link deps; pure HTTP apps never open `libssl`), PEM files & in-memory PEM bytes, `min_tls13`, optional mTLS client CA verification.
  - **Middleware Suite** (`kurir.middleware`): CORS (including preflight `OPTIONS`), Security Headers (`nosniff`, `X-Frame-Options`, `Referrer-Policy`, `HSTS`), pure-Dunder Fixed-Huffman LZ77 Gzip compression (`kurir.compress`), per-worker lock-free SoA token-bucket Rate Limiter (`429`), `X-Request-Id`, and microsecond access logging.
  - **Static File Server** (`kurir.static_files`): 30+ MIME types, strict path-traversal defense (raw + percent-decoded `..`, NUL, `\`), weak `ETag` + `If-None-Match` (`304`), `Accept-Ranges` / HTTP `Range` (`206` / `416`), directory index, and worker-local hot file cache.
  - **RFC 6455 WebSockets** (`kurir.ws`): Built-in FIPS 180-4 SHA-1 + Base64 upgrade handshake, 64-bit SWAR frame unmasking, text/binary/ping/pong/close frames over both `ws://` and `wss://`.
  - **Ergonomic Request & Response APIs**: Zero-alloc byte views (`param_bytes`, `header_bytes`, `query_bytes`, `cookie_bytes`, `send_parts3`, `write_str`) alongside high-level helpers (`json<T>`, `form_field`, `parse_multipart`, `SetCookie`, `bearer_token`, `basic_auth`, SSE `sse_event`, `redirect`).

## Installation

Add `kurir` to your `dunder.toml`:

```toml
[dependencies]
kurir = { git = "https://github.com/Mik-pe/kurir.git", capabilities = ["network", "filesystem", "stdio", "unsafe"] }
```

## Quick Start

### Minimal HTTP Server

```dunder
capability network, filesystem, stdio, unsafe

import kurir.{ Request, Response, Router, Server, ServerConfig }

fn index(_req: &mut Request, res: &mut Response) {
    res.text(200, "Hej från kurir!")
}

fn greet(req: &mut Request, res: &mut Response) {
    name := req.param("name").unwrap_or("världen")
    res.text(200, f"Hej, {name}!")
}

fn main() {
    mut router := Router::new()
    _ := router.get("/", index)
    _ := router.get("/hello/:name", greet)

    cfg := ServerConfig::bind("127.0.0.1", u16(8080))
    Server::new(move cfg, &router).serve().unwrap()
}
```

### HTTPS (TLS 1.3), JSON, Middleware, Static Files & WebSockets

```dunder
capability network, filesystem, stdio, unsafe

import std.json as json
import kurir.{
    CompressionConfig, CorsConfig, Request, Response, Router,
    SecurityHeaders, Server, ServerConfig, TlsConfig, WS_OP_TEXT, encode_server_frame,
}

@derive(Encode, Decode)
struct Item {
    id: i64,
    name: string,
}

fn get_item(req: &mut Request, res: &mut Response) {
    id := req.param_i64("id").unwrap_or(0)
    res.json(200, &Item { id: id, name: f"item-{id}" })
}

fn ws_echo(_conn_id: u64, _is_bin: bool, payload: &[]u8, reply: &mut []u8) -> bool {
    encode_server_frame(WS_OP_TEXT, payload, reply)
    true
}

fn main() {
    mut router := Router::new()
    _ := router.with_cors(CorsConfig::permissive())
    _ := router.with_security_headers(SecurityHeaders::defaults().with_hsts(31536000))
    _ := router.with_compression(CompressionConfig::defaults())
    _ := router.with_request_id(true)
    _ := router.get("/api/items/:id", get_item)
    _ := router.static_dir("/assets", "./public")
    _ := router.ws("/ws", ws_echo)

    cfg := ServerConfig::bind("0.0.0.0", u16(8443))
        .with_tls(TlsConfig::from_pem_files("cert.pem", "key.pem").with_min_tls13(true))
    Server::new(move cfg, &router).serve().unwrap()
}
```

### Zero-Allocation Hot-Path Handler

For latency-critical endpoints, use borrowed byte views (`param_bytes`, `header_bytes`, `body`) and single-pass slab emitters (`text`, `json_raw`, `bytes`, `send_parts3`):

```dunder
fn user_fast(req: &mut Request, res: &mut Response) {
    empty: [u8; 0] = []
    id := req.param_bytes("id").unwrap_or(&empty)
    res.send_parts3(200, "application/json", "{\"id\":\"", id, "\",\"ok\":true}")
}
```

### Embedded / Background Server & Graceful Shutdown

```dunder
cfg := ServerConfig::bind("127.0.0.1", u16(0)).with_workers(2)
mut srv := Server::new(move cfg, &router).start().unwrap()
port := srv.port()
// ... serve requests ...
stats := srv.stats()
srv.shutdown()
```

## Module Overview

| Module | Purpose |
| --- | --- |
| `kurir.http` | `Method`, `HttpVersion`, `Span`, `HeaderSpan`, `Params`, cookies, query/form/multipart, auth, RFC 9110 IMF-fixdate |
| `kurir.parser` | 128-bit SIMD (`U8x16`) HTTP/1.1 head parser, smuggling guards, incremental chunked decoder |
| `kurir.request` | Stack-scoped zero-copy `Request` view and per-request `Locals` |
| `kurir.response` | Single-pass slab-backed `Response` writer, JSON, cookies, redirects, SSE |
| `kurir.router` | `Router` builder & flat SoA `CompiledRouter` (O(1) static hash + `@no_alloc` trie) |
| `kurir.middleware` | CORS, Security Headers, Gzip Compression, SoA Rate Limiter, Request-ID, Access Logger |
| `kurir.compress` | Pure-Dunder RFC 1952 Gzip & RFC 1951 Fixed-Huffman LZ77 Deflate + IEEE CRC32 |
| `kurir.static_files` | Static file serving with MIME table, traversal defense, ETag/304, Byte Ranges, hot cache |
| `kurir.ws` | Pure-Dunder RFC 6455 WebSocket handshake (SHA-1 + Base64) & SWAR frame codec |
| `kurir.tls` | Runtime-loaded OpenSSL 3/4 non-blocking TLS 1.2/1.3 & mTLS |
| `kurir.reactor` | Cross-platform `kqueue` (macOS) & `epoll` (Linux) reactor + non-blocking socket ops |
| `kurir.slab` | Structure-of-Arrays `ConnTable`, contiguous read slab, ABA generations, dense active set |
| `kurir.server` | `ServerConfig`, `Server`, `RunningServer`, `ServerStats`, thread-per-core worker loop |

## Testing & Examples

```sh
# Run unit tests + live HTTP/1.1, pipelining, chunked, static, gzip, WebSocket & TLS 1.3 tests
dunder test

# Run examples
dunder run --example hello
dunder run --example full_api
dunder run --example bench_server -- --port 8080 --workers 4
```

## License

MIT — see [LICENSE](LICENSE).
