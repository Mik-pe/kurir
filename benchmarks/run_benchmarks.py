#!/usr/bin/env python3
"""Fair, reproducible HTTP/1.1 & HTTPS benchmark suite comparing kurir against
Rust (Actix-Web, Hyper, Axum), Bun, Node.js (single + cluster), Dunder std http, and Python."""
import json
import os
import signal
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOADGEN = os.path.join(ROOT, "benchmarks", "bin", "loadgen")
CERTS_DIR = os.path.join(ROOT, "benchmarks", "certs")
CERT = os.path.join(CERTS_DIR, "cert.pem")
KEY = os.path.join(CERTS_DIR, "key.pem")
RUST_BIN = os.path.join(ROOT, "benchmarks", "bin", "rust_servers")
KURIR_BIN = os.path.join(ROOT, "build", "bench_server")
DUNDER_HTTP_BIN = os.path.join(ROOT, "benchmarks", "bin", "dunder_http_bench")


def ensure_certs():
    os.makedirs(CERTS_DIR, exist_ok=True)
    if not (os.path.exists(CERT) and os.path.exists(KEY)):
        subprocess.check_call([
            "openssl", "req", "-x509", "-newkey", "ec",
            "-pkeyopt", "ec_paramgen_curve:prime256v1",
            "-keyout", KEY, "-out", CERT,
            "-days", "7", "-nodes", "-subj", "/CN=127.0.0.1",
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def wait_port(port, timeout=5.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return True
        except OSError:
            time.sleep(0.03)
    return False


def run_case(label, cmd, port, path, conns, pipeline, duration, use_tls=False, client_threads=4):
    proc = subprocess.Popen(
        cmd,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        preexec_fn=os.setsid,
    )
    try:
        if not wait_port(port):
            print(f"  [FAIL] {label}: server did not listen on {port}", flush=True)
            return None
        time.sleep(0.15)
        # Warmup 0.7s
        warm = [
            LOADGEN, "--port", str(port), "--path", path,
            "--threads", str(client_threads), "--conns", str(min(conns, 32)),
            "--pipeline", str(pipeline), "--duration", "0.7",
        ]
        if use_tls:
            warm.append("--tls")
        subprocess.run(warm, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=15)

        # Timed measurement
        meas = [
            LOADGEN, "--port", str(port), "--path", path,
            "--threads", str(client_threads), "--conns", str(conns),
            "--pipeline", str(pipeline), "--duration", str(duration),
        ]
        if use_tls:
            meas.append("--tls")
        out = subprocess.check_output(meas, text=True, timeout=30).strip()
        data = json.loads(out)
        print(
            f"  {label:<24} {data['rps']:>12,.1f} req/s | "
            f"p50={data['p50_us']:>5}us p95={data['p95_us']:>5}us p99={data['p99_us']:>5}us | "
            f"err={data['errors']}",
            flush=True,
        )
        return data
    except Exception as e:
        print(f"  [ERR]  {label}: {e}", flush=True)
        return None
    finally:
        try:
            os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
        except Exception:
            pass
        try:
            proc.wait(timeout=2)
        except Exception:
            try:
                os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
            except Exception:
                pass
        time.sleep(0.2)


def main():
    ensure_certs()
    workers = 4  # Identical 4-worker P-core config for all multi-worker servers (4 threads left for loadgen)
    duration = float(sys.argv[1]) if len(sys.argv) > 1 else 4.0

    http_servers = [
        ("kurir (Dunder)",       lambda p: [KURIR_BIN, "--port", str(p), "--workers", str(workers)]),
        ("Rust actix-web 4",     lambda p: [RUST_BIN, "--mode", "actix", "--port", str(p), "--workers", str(workers)]),
        ("Rust hyper 1.x",       lambda p: [RUST_BIN, "--mode", "hyper", "--port", str(p), "--workers", str(workers)]),
        ("Rust axum 0.8",        lambda p: [RUST_BIN, "--mode", "axum", "--port", str(p), "--workers", str(workers)]),
        ("Bun.serve 1.4",        lambda p: ["bun", os.path.join(ROOT, "benchmarks/servers/bun_server.js"), "--port", str(p)]),
        ("Node 26 (cluster x4)", lambda p: ["node", os.path.join(ROOT, "benchmarks/servers/node_server.mjs"), "--port", str(p), "--workers", str(workers)]),
        ("Node 26 (single)",     lambda p: ["node", os.path.join(ROOT, "benchmarks/servers/node_server.mjs"), "--port", str(p), "--workers", "1"]),
        ("Dunder std http",      lambda p: [DUNDER_HTTP_BIN, "--port", str(p)]),
        ("Python 3.15 asyncio",  lambda p: ["python3", os.path.join(ROOT, "benchmarks/servers/py_server.py"), "--port", str(p)]),
    ]

    tls_servers = [
        ("kurir HTTPS (OpenSSL)", lambda p: [KURIR_BIN, "--port", str(p), "--workers", str(workers), "--cert", CERT, "--key", KEY]),
        ("Rust hyper+rustls",     lambda p: [RUST_BIN, "--mode", "hyper", "--port", str(p), "--workers", str(workers), "--cert", CERT, "--key", KEY]),
        ("Bun.serve HTTPS",       lambda p: ["bun", os.path.join(ROOT, "benchmarks/servers/bun_server.js"), "--port", str(p), "--cert", CERT, "--key", KEY]),
        ("Node 26 HTTPS (x4)",    lambda p: ["node", os.path.join(ROOT, "benchmarks/servers/node_server.mjs"), "--port", str(p), "--workers", str(workers), "--cert", CERT, "--key", KEY]),
        ("Python 3.15 HTTPS",     lambda p: ["python3", os.path.join(ROOT, "benchmarks/servers/py_server.py"), "--port", str(p), "--cert", CERT, "--key", KEY]),
    ]

    scenarios = [
        ("http_plaintext_p1",      "HTTP/1.1 /plaintext (64 conns, pipeline=1)",        "/plaintext", 64,  1,  False, http_servers),
        ("http_plaintext_p16",     "HTTP/1.1 /plaintext (64 conns, pipeline=16)",       "/plaintext", 64,  16, False, http_servers),
        ("http_plaintext_c256_p16","HTTP/1.1 /plaintext (256 conns, pipeline=16)",      "/plaintext", 256, 16, False, http_servers),
        ("http_json_p1",           "HTTP/1.1 /json (64 conns, pipeline=1)",             "/json",      64,  1,  False, http_servers),
        ("http_param_p1",          "HTTP/1.1 /users/42 dynamic (64 conns, pipeline=1)", "/users/42",  64,  1,  False, http_servers),
        ("http_param_p16",         "HTTP/1.1 /users/42 dynamic (64 conns, pipe=16)",    "/users/42",  64,  16, False, http_servers),
        ("https_plaintext_p1",     "HTTPS TLS 1.3 /plaintext (64 conns, pipeline=1)",   "/plaintext", 64,  1,  True,  tls_servers),
        ("https_plaintext_p16",    "HTTPS TLS 1.3 /plaintext (64 conns, pipeline=16)",  "/plaintext", 64,  16, True,  tls_servers),
    ]

    all_results = {}
    base_port = 18200
    for key, title, path, conns, pipe, use_tls, srvs in scenarios:
        print(f"\n=== {title} ===", flush=True)
        res = {}
        for name, cmd_fn in srvs:
            base_port += 1
            # Dunder std http is single-threaded blocking: skip p=16 pipelining if it doesn't support it well, still run it!
            r = run_case(name, cmd_fn(base_port), base_port, path, conns, pipe, duration, use_tls=use_tls)
            if r is not None:
                res[name] = r
        all_results[key] = {"title": title, "results": res}

    os.makedirs(os.path.join(ROOT, "benchmarks", "results"), exist_ok=True)
    out_path = os.path.join(ROOT, "benchmarks", "results", "latest.json")
    with open(out_path, "w") as f:
        json.dump(all_results, f, indent=2)
    print(f"\nSaved full results to {out_path}")


if __name__ == "__main__":
    main()
