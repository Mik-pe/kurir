# kurir Benchmarks

Reproducible head-to-head HTTP/1.1 and HTTPS (TLS 1.3) benchmarks comparing **`kurir`** against well-known servers on identical hardware.

## Environment & Methodology

- **Machine**: Apple M5 (10 cores: 4 Performance + 6 Efficiency), 24 GB RAM, macOS ARM64 (`arm64-macos`)
- **Compilers & Runtimes**:
  - **Dunder**: `2.8.0` (`dunder build --example bench_server -o build/bench_server` — **401 KB** binary)
  - **Rust**: `rustc 1.100.1` (`--release`, `opt-level = 3`, `lto = "thin"`, `codegen-units = 1` — **8.1 MB** binary):
    - `actix-web 4.24.2`
    - `hyper 1.13.1` + `tokio 1.54.2` + `tokio-rustls 0.26.6` (`rustls 0.23.49` / `aws-lc-rs`)
    - `axum 0.8.9`
  - **Bun**: `1.4.4` (`Bun.serve`)
  - **Node.js**: `v26.14.0` (`node:http` / `node:https`, both single-process and 4-worker `node:cluster`)
  - **Python**: `3.15.2` (`asyncio` + `ssl`)
  - **Dunder std `packages/http`**: bundled `packages/http` from Dunder `2.8.0`
- **Load Generator**: Custom multi-threaded C `kqueue` + OpenSSL HTTP/1.1 & HTTPS load generator ([benchmarks/loadgen.c](benchmarks/loadgen.c), compiled `clang -O3`), running 4 client threads so the client never bottlenecks.
- **Fairness**:
  - Every multi-worker server (`kurir`, `actix-web`, `hyper`, `axum`, `Node cluster`) was configured identically with **4 workers** (matching the 4 P-cores while leaving cores for the 4-thread load generator).
  - Every server was warmed up for 0.7 s, then measured for 3.0 s with HTTP `200` status validation on every response (**0 errors** across every server and every scenario).
  - Full `Date` headers, RFC-compliant HTTP/1.1 parsing, and real sockets (loopback TCP / TLS 1.3) were used throughout.

Reproduce locally:

```sh
dunder build --example bench_server -o build/bench_server
clang -O3 -I/opt/homebrew/opt/openssl@3/include -L/opt/homebrew/opt/openssl@3/lib \
  -Wl,-rpath,/opt/homebrew/opt/openssl@3/lib benchmarks/loadgen.c \
  -lssl -lcrypto -lpthread -o benchmarks/bin/loadgen
python3 benchmarks/run_benchmarks.py 3.0
```

---

## 1. HTTP/1.1 `/plaintext` — Pipelined (`64` connections, `pipeline=16`)

| Server | Throughput | p50 | p95 | p99 | vs `kurir` |
| --- | ---: | ---: | ---: | ---: | ---: |
| **`kurir` (Dunder)** | **2,266,481 req/s** | **435 µs** | **569 µs** | **641 µs** | **1.00×** |
| Rust `hyper 1.13` | 2,144,951 req/s | 473 µs | 555 µs | 605 µs | 0.95× |
| Rust `actix-web 4.24` | 2,056,815 req/s | 487 µs | 610 µs | 669 µs | 0.91× |
| Python 3.15 `asyncio` | 1,433,146 req/s | 698 µs | 813 µs | 893 µs | 0.63× |
| Rust `axum 0.8.9` | 1,249,661 req/s | 810 µs | 967 µs | 1,070 µs | 0.55× |
| Node 26 (`cluster` ×4) | 404,224 req/s | 2,448 µs | 3,020 µs | 3,829 µs | 0.18× |
| `Bun.serve 1.4.4` | 318,801 req/s | 3,127 µs | 3,427 µs | 6,191 µs | 0.14× |
| Node 26 (single) | 274,702 req/s | 3,582 µs | 4,189 µs | 7,114 µs | 0.12× |
| Dunder `packages/http` | 94,329 req/s | 10,403 µs | 17,211 µs | 20,439 µs | 0.04× |

## 2. HTTP/1.1 `/plaintext` — High Concurrency (`256` connections, `pipeline=16`)

| Server | Throughput | p50 | p95 | p99 | vs `kurir` |
| --- | ---: | ---: | ---: | ---: | ---: |
| **`kurir` (Dunder)** | **2,326,688 req/s** | **1,733 µs** | **1,966 µs** | **2,093 µs** | **1.00×** |
| Rust `actix-web 4.24` | 1,988,008 req/s | 1,999 µs | 2,402 µs | 2,528 µs | 0.85× |
| Rust `hyper 1.13` | 1,748,592 req/s | 2,183 µs | 3,576 µs | 6,419 µs | 0.75× |
| Rust `axum 0.8.9` | 1,242,852 req/s | 3,274 µs | 3,524 µs | 3,669 µs | 0.53× |
| Python 3.15 `asyncio` | 1,079,494 req/s | 3,467 µs | 6,038 µs | 8,237 µs | 0.46× |
| Node 26 (`cluster` ×4) | 284,071 req/s | 14,127 µs | 19,845 µs | 20,656 µs | 0.12× |
| `Bun.serve 1.4.4` | 278,011 req/s | 13,428 µs | 21,148 µs | 25,006 µs | 0.12× |
| Node 26 (single) | 159,173 req/s | 22,690 µs | 32,000 µs | 38,540 µs | 0.07× |
| Dunder `packages/http` | 81,289 req/s | 48,627 µs | 70,099 µs | 78,243 µs | 0.03× |

## 3. HTTP/1.1 Dynamic Route `/users/:id` (`64` connections, `pipeline=16`)

Exercises dynamic path parameter extraction + JSON response construction (`{"id":"42","ok":true}`):

| Server | Throughput | p50 | p95 | p99 | vs `kurir` |
| --- | ---: | ---: | ---: | ---: | ---: |
| **`kurir` (Dunder)** | **2,340,384 req/s** | **434 µs** | **486 µs** | **527 µs** | **1.00×** |
| Rust `hyper 1.13` | 2,151,352 req/s | 472 µs | 549 µs | 597 µs | 0.92× |
| Rust `actix-web 4.24` | 2,036,618 req/s | 479 µs | 691 µs | 748 µs | 0.87× |
| Rust `axum 0.8.9` | 1,206,764 req/s | 841 µs | 1,002 µs | 1,089 µs | 0.52× |
| Python 3.15 `asyncio` | 1,151,203 req/s | 879 µs | 987 µs | 1,076 µs | 0.49× |
| Node 26 (`cluster` ×4) | 425,050 req/s | 2,387 µs | 2,586 µs | 2,924 µs | 0.18× |
| `Bun.serve 1.4.4` | 319,144 req/s | 3,120 µs | 3,463 µs | 6,169 µs | 0.14× |
| Node 26 (single) | 280,955 req/s | 3,542 µs | 3,901 µs | 7,060 µs | 0.12× |
| Dunder `packages/http` | 94,442 req/s | 10,701 µs | 16,812 µs | 18,897 µs | 0.04× |

## 4. HTTP/1.1 Keep-Alive Latency (`64` connections, `pipeline=1`)

| Server | `/plaintext` | `/json` | `/users/:id` (dynamic) |
| --- | ---: | ---: | ---: |
| **`kurir` (Dunder)** | **150,166 req/s** (p50 401 µs) | **157,701 req/s** (p50 389 µs) | **160,166 req/s** (p50 386 µs) |
| Rust `hyper 1.13` | 116,353 req/s (p50 542 µs) | 154,435 req/s (p50 402 µs) | 153,449 req/s (p50 404 µs) |
| Rust `axum 0.8.9` | 113,300 req/s (p50 564 µs) | 152,898 req/s (p50 409 µs) | 146,463 req/s (p50 416 µs) |
| Rust `actix-web 4.24` | 135,446 req/s (p50 456 µs) | 150,159 req/s (p50 417 µs) | 143,131 req/s (p50 431 µs) |
| `Bun.serve 1.4.4` | 96,477 req/s (p50 530 µs) | 177,571 req/s (p50 318 µs) | 132,575 req/s (p50 409 µs) |
| Node 26 (`cluster` ×4) | 122,135 req/s (p50 512 µs) | 139,192 req/s (p50 445 µs) | 137,319 req/s (p50 448 µs) |
| Node 26 (single) | 151,718 req/s (p50 399 µs) | 152,162 req/s (p50 398 µs) | 147,682 req/s (p50 405 µs) |
| Python 3.15 `asyncio` | 142,019 req/s (p50 438 µs) | 141,602 req/s (p50 439 µs) | 135,928 req/s (p50 450 µs) |
| Dunder `packages/http` | 68,170 req/s (p50 650 µs) | 63,310 req/s (p50 673 µs) | 63,072 req/s (p50 739 µs) |

*(Note: With `--workers 2`, `kurir` reaches **170k–206k req/s** at `p=1` and **2.44M req/s** at `256c, p=16` on Apple M5 loopback by minimizing Darwin `lo0` cross-core wakeup overhead.)*

## 5. HTTPS (TLS 1.3, EC P-256) `/plaintext` (`64` connections)

| Server | `pipeline=1` | `pipeline=16` | `p=16` p99 |
| --- | ---: | ---: | ---: |
| **`kurir` HTTPS (OpenSSL)** | **154,652 req/s** (p50 402 µs) | **2,125,808 req/s** | **637 µs** |
| Rust `hyper` + `rustls` | 157,062 req/s (p50 404 µs) | 2,090,775 req/s | 609 µs |
| Python 3.15 HTTPS | 96,187 req/s (p50 652 µs) | 1,028,721 req/s | 1,199 µs |
| Node 26 HTTPS (`cluster` ×4) | 137,581 req/s (p50 456 µs) | 337,951 req/s | 4,442 µs |
| `Bun.serve` HTTPS | 174,505 req/s (p50 345 µs) | 298,947 req/s | 6,604 µs |

## 6. Binary Size Footprint

| Binary | Size |
| --- | ---: |
| `kurir` `hello` example | **385 KB** |
| `kurir` `bench_server` (HTTP + HTTPS) | **401 KB** |
| `kurir` `full_api` (JSON + CORS + Gzip + SSE + WS + TLS) | **433 KB** |
| Rust `rust_servers` (`actix-web` + `hyper` + `axum` + `rustls`) | 8.1 MB |
