//! Keep cancellation responsive while a transport waits for the next bytes.
use super::{Response, Transport, WireRequest};
use crate::{Error, ErrorCode, Result};
use std::io::Write;
use std::sync::{mpsc, Arc};

/// How long a request of [`Cancelable`] waits for its thread before it looks whether the player canceled.
const CANCEL_LOOK: std::time::Duration = std::time::Duration::from_millis(200);

/// A transport whose downloads end when the player cancels, also while the connection gives nothing: reaching the host,
/// its answer and every read may each take a minute before they are given up ([`crate::net::UreqTransport`]), and the
/// sink, which is what knows of a cancel ([`crate::fetch`]), is only written to when bytes arrive. The request runs on
/// a thread of its own, and while that is silent the sink gets empty writes. The thread writes nothing itself: after a
/// cancel its connection ends with its next read.
pub struct Cancelable(Arc<dyn Transport>);

enum Piece {
    Bytes(Vec<u8>),
    End(Result<Response>),
}

struct Pipe(mpsc::SyncSender<Piece>);

impl Write for Pipe {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        self.0.send(Piece::Bytes(buf.to_vec())).map_err(|_| std::io::Error::other("the download was given up"))?;
        Ok(buf.len())
    }

    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

impl Cancelable {
    pub fn new(inner: Arc<dyn Transport>) -> Cancelable {
        Cancelable(inner)
    }
}

impl Transport for Cancelable {
    fn exchange(&self, req: WireRequest) -> Result<Response> {
        self.0.exchange(req)
    }

    fn download(&self, req: WireRequest, sink: &mut dyn Write) -> Result<Response> {
        let (inner, url) = (self.0.clone(), req.url.clone());
        // few pieces wait: a slow disk holds the connection back, not the memory
        let (send, pieces) = mpsc::sync_channel(8);
        std::thread::Builder::new().name("kiln-download".into()).spawn(move || {
            let end = inner.download(req, &mut Pipe(send.clone()));
            let _ = send.send(Piece::End(end));
        }).map_err(|_| crate::net::network_error(&url))?;
        let kept = |r: std::io::Result<()>| r.map_err(|_| Error::new(ErrorCode::Io, format!("The download from {} could not be kept.", url.redacted())));
        loop {
            match pieces.recv_timeout(CANCEL_LOOK) {
                Ok(Piece::Bytes(b)) => kept(sink.write_all(&b))?,
                Ok(Piece::End(r)) => return r,
                Err(mpsc::RecvTimeoutError::Timeout) => kept(sink.write(&[]).map(drop))?,
                Err(mpsc::RecvTimeoutError::Disconnected) => return Err(crate::net::network_error(&url)),
            }
        }
    }
}
