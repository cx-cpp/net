use http_body_util::Full;
use hyper::body::{Bytes, Incoming};
use hyper::{server::conn::http1, service::service_fn, Request, Response};
use hyper_util::rt::{TokioIo, TokioTimer};
use std::convert::Infallible;
use tokio::net::TcpListener;

async fn handle(_: Request<Incoming>) -> Result<Response<Full<Bytes>>, Infallible> {
    Ok(Response::builder().header("content-type", "text/plain").body(Full::new(Bytes::from_static(b"hello, world\n"))).unwrap())
}

// Usage: hyper_http <port> [threads]. One thread (the default) runs the current-thread runtime, more use tokio's multi-thread runtime (work stealing).
fn main() -> std::io::Result<()> {
    let port: u16 = std::env::args().nth(1).unwrap().parse().unwrap();
    let threads: usize = std::env::args().nth(2).map_or(1, |t| t.parse().unwrap());
    let runtime = if threads > 1 { tokio::runtime::Builder::new_multi_thread().worker_threads(threads).enable_all().build()? } else { tokio::runtime::Builder::new_current_thread().enable_all().build()? };
    runtime.block_on(serve(port))
}

async fn serve(port: u16) -> std::io::Result<()> {
    let listener = TcpListener::bind(("127.0.0.1", port)).await?;
    loop {
        let (stream, _) = listener.accept().await?;
        tokio::spawn(async move { let _ = http1::Builder::new().timer(TokioTimer::new()).auto_date_header(false).serve_connection(TokioIo::new(stream), service_fn(handle)).await; });
    }
}
