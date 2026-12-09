use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpListener;

// Usage: tokio_echo <port> [threads]. One thread (the default) runs the current-thread runtime, more use tokio's multi-thread runtime (work stealing).
fn main() -> std::io::Result<()> {
    let port: u16 = std::env::args().nth(1).unwrap().parse().unwrap();
    let threads: usize = std::env::args().nth(2).map_or(1, |t| t.parse().unwrap());
    let runtime = if threads > 1 { tokio::runtime::Builder::new_multi_thread().worker_threads(threads).enable_all().build()? } else { tokio::runtime::Builder::new_current_thread().enable_all().build()? };
    runtime.block_on(serve(port))
}

async fn serve(port: u16) -> std::io::Result<()> {
    let listener = TcpListener::bind(("127.0.0.1", port)).await?;
    loop {
        let (mut stream, _) = listener.accept().await?;
        tokio::spawn(async move {
            let mut buffer = [0u8; 4096];
            while let Ok(n) = stream.read(&mut buffer).await {
                if n == 0 || stream.write_all(&buffer[..n]).await.is_err() { break; }
            }
        });
    }
}
