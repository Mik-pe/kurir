// Rust Axum 0.8 + Hyper 1.x + Tokio (and optional --mode actix or --mode hyper, plus --tls via rustls)
use actix_web::{web, App, HttpResponse, HttpServer};
use axum::{extract::Path, http::header, response::IntoResponse, routing::get, Router};
use bytes::Bytes;
use http_body_util::Full;
use hyper::server::conn::http1;
use hyper::service::service_fn;
use hyper::{Request, Response};
use hyper_util::rt::TokioIo;
use std::fs::File;
use std::io::BufReader;
use std::net::SocketAddr;
use std::sync::Arc;
use tokio::net::TcpListener;
use tokio_rustls::rustls::ServerConfig;
use tokio_rustls::TlsAcceptor;

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let mut mode = "axum".to_string();
    let mut port: u16 = 8080;
    let mut workers: usize = 6;
    let mut cert_path = String::new();
    let mut key_path = String::new();

    let mut i = 1;
    while i < args.len() {
        match args[i].as_str() {
            "--mode" => { mode = args[i + 1].clone(); i += 2; }
            "--port" => { port = args[i + 1].parse().unwrap(); i += 2; }
            "--workers" => { workers = args[i + 1].parse().unwrap(); i += 2; }
            "--cert" => { cert_path = args[i + 1].clone(); i += 2; }
            "--key" => { key_path = args[i + 1].clone(); i += 2; }
            _ => { i += 1; }
        }
    }

    if mode == "actix" {
        let rt = actix_web::rt::System::new();
        rt.block_on(async move {
            HttpServer::new(|| {
                App::new()
                    .route("/plaintext", web::get().to(|| async {
                        HttpResponse::Ok()
                            .content_type("text/plain; charset=utf-8")
                            .body("Hello, World!")
                    }))
                    .route("/json", web::get().to(|| async {
                        HttpResponse::Ok()
                            .content_type("application/json")
                            .body("{\"message\":\"Hello, World!\"}")
                    }))
                    .route("/users/{id}", web::get().to(|id: web::Path<String>| async move {
                        let body = format!("{{\"id\":\"{}\",\"ok\":true}}", id.into_inner());
                        HttpResponse::Ok()
                            .content_type("application/json")
                            .body(body)
                    }))
            })
            .workers(workers)
            .bind(("127.0.0.1", port))
            .unwrap()
            .run()
            .await
            .unwrap();
        });
        return;
    }

    let rt = tokio::runtime::Builder::new_multi_thread()
        .worker_threads(workers)
        .enable_all()
        .build()
        .unwrap();

    rt.block_on(async move {
        let addr = SocketAddr::from(([127, 0, 0, 1], port));
        let listener = TcpListener::bind(addr).await.unwrap();

        if mode == "hyper" {
            let tls_acceptor = if !cert_path.is_empty() && !key_path.is_empty() {
                let certs: Vec<_> = rustls_pemfile::certs(&mut BufReader::new(File::open(&cert_path).unwrap()))
                    .map(|c| c.unwrap())
                    .collect();
                let key = rustls_pemfile::private_key(&mut BufReader::new(File::open(&key_path).unwrap()))
                    .unwrap()
                    .unwrap();
                let cfg = ServerConfig::builder()
                    .with_no_client_auth()
                    .with_single_cert(certs, key)
                    .unwrap();
                Some(TlsAcceptor::from(Arc::new(cfg)))
            } else {
                None
            };

            loop {
                let (stream, _) = listener.accept().await.unwrap();
                let _ = stream.set_nodelay(true);
                let acceptor = tls_acceptor.clone();
                tokio::spawn(async move {
                    let svc = service_fn(|req: Request<hyper::body::Incoming>| async move {
                        let path = req.uri().path();
                        let resp = if path == "/plaintext" {
                            Response::builder()
                                .status(200)
                                .header("content-type", "text/plain; charset=utf-8")
                                .body(Full::new(Bytes::from_static(b"Hello, World!")))
                                .unwrap()
                        } else if path == "/json" {
                            Response::builder()
                                .status(200)
                                .header("content-type", "application/json")
                                .body(Full::new(Bytes::from_static(b"{\"message\":\"Hello, World!\"}")))
                                .unwrap()
                        } else if let Some(id) = path.strip_prefix("/users/") {
                            let body = format!("{{\"id\":\"{}\",\"ok\":true}}", id);
                            Response::builder()
                                .status(200)
                                .header("content-type", "application/json")
                                .body(Full::new(Bytes::from(body)))
                                .unwrap()
                        } else {
                            Response::builder()
                                .status(404)
                                .body(Full::new(Bytes::from_static(b"Not Found")))
                                .unwrap()
                        };
                        Ok::<_, hyper::Error>(resp)
                    });
                    if let Some(acc) = acceptor {
                        if let Ok(tls_stream) = acc.accept(stream).await {
                            let io = TokioIo::new(tls_stream);
                            let _ = http1::Builder::new().pipeline_flush(true).serve_connection(io, svc).await;
                        }
                    } else {
                        let io = TokioIo::new(stream);
                        let _ = http1::Builder::new().pipeline_flush(true).serve_connection(io, svc).await;
                    }
                });
            }
        } else {
            // Axum 0.8 mode
            let app = Router::new()
                .route("/plaintext", get(|| async {
                    ([(header::CONTENT_TYPE, "text/plain; charset=utf-8")], "Hello, World!")
                }))
                .route("/json", get(|| async {
                    ([(header::CONTENT_TYPE, "application/json")], "{\"message\":\"Hello, World!\"}")
                }))
                .route("/users/{id}", get(|Path(id): Path<String>| async move {
                    ([(header::CONTENT_TYPE, "application/json")], format!("{{\"id\":\"{}\",\"ok\":true}}", id)).into_response()
                }));
            axum::serve(listener, app).await.unwrap();
        }
    });
}
