//! The fake site: a transport inside the test that answers from a table by address, records every request, and can be
//! out of reach, slow, lose a download in the middle or send a redirect. It never opens a socket.

use crate::net::{self, Body, Method, Response, Transport, WireRequest};
use crate::{Error, ErrorCode, Result};
use std::collections::{BTreeSet, HashMap, VecDeque};
use std::io::Write;
use std::sync::Mutex;

#[derive(Clone)]
pub enum Answer {
    Respond { status: u16, headers: Vec<(String, String)>, body: Vec<u8> },
    /// No connection.
    Down,
    /// Slower than the client waits for an answer.
    Slow,
    /// A download that breaks off after this many bytes.
    Cut { body: Vec<u8>, after: usize },
}

pub fn ok(body: impl Into<Vec<u8>>) -> Answer {
    Answer::Respond { status: 200, headers: Vec::new(), body: body.into() }
}

pub fn status(status: u16) -> Answer {
    Answer::Respond { status, headers: Vec::new(), body: Vec::new() }
}

pub fn with_header(status: u16, name: &str, value: &str, body: impl Into<Vec<u8>>) -> Answer {
    Answer::Respond { status, headers: vec![(name.into(), value.into())], body: body.into() }
}

#[derive(Debug, Clone)]
pub struct Seen {
    pub method: Method,
    pub url: String,
    pub headers: Vec<(String, String)>,
    pub body_len: u64,
}

impl Seen {
    pub fn header(&self, name: &str) -> Option<&str> {
        self.headers.iter().find(|(k, _)| k.eq_ignore_ascii_case(name)).map(|(_, v)| v.as_str())
    }
}

#[derive(Default)]
pub struct Site {
    /// Per address: answers that play once in order; the last one stays.
    routes: Mutex<HashMap<String, VecDeque<Answer>>>,
    down: Mutex<BTreeSet<String>>,
    seen: Mutex<Vec<Seen>>,
}

impl Site {
    /// What this address answers from now on.
    pub fn put(&self, url: &str, answer: Answer) {
        self.routes.lock().unwrap().insert(url.to_string(), VecDeque::from([answer]));
    }

    /// An answer before the ones the address has: it plays once.
    pub fn first(&self, url: &str, answer: Answer) {
        self.routes.lock().unwrap().entry(url.to_string()).or_default().push_front(answer);
    }

    /// Every address of this host is out of reach (`false`: back again).
    pub fn set_down(&self, host: &str, down: bool) {
        if down {
            self.down.lock().unwrap().insert(host.to_string());
        } else {
            self.down.lock().unwrap().remove(host);
        }
    }

    pub fn seen(&self) -> Vec<Seen> {
        self.seen.lock().unwrap().clone()
    }

    pub fn forget(&self) {
        self.seen.lock().unwrap().clear();
    }

    /// The addresses asked for, in order.
    pub fn urls(&self) -> Vec<String> {
        self.seen().into_iter().map(|s| s.url).collect()
    }

    pub fn asked(&self, url: &str) -> usize {
        self.seen().iter().filter(|s| s.url == url).count()
    }

    fn answer(&self, req: &WireRequest) -> Result<Answer> {
        let url = req.url.wire();
        let body_len = match &req.body {
            Body::Empty => 0,
            b => b.len(),
        };
        self.seen.lock().unwrap().push(Seen { method: req.method, url: url.clone(), headers: req.headers.clone(), body_len });
        if self.down.lock().unwrap().contains(&req.url.host) {
            return Err(net::network_error(&req.url));
        }
        let mut routes = self.routes.lock().unwrap();
        let Some(queue) = routes.get_mut(&url) else { return Ok(status(404)) };
        Ok(if queue.len() > 1 { queue.pop_front().unwrap() } else { queue.front().cloned().unwrap_or_else(|| status(404)) })
    }
}

impl Transport for Site {
    fn exchange(&self, req: WireRequest) -> Result<Response> {
        match self.answer(&req)? {
            Answer::Respond { status, headers, body } => {
                if body.len() as u64 > req.max_response {
                    return Err(net::too_large(&req.url));
                }
                Ok(Response { status, headers, body })
            }
            Answer::Down | Answer::Cut { .. } => Err(net::network_error(&req.url)),
            Answer::Slow => Err(Error::new(ErrorCode::Timeout, "The request took too long.")),
        }
    }

    fn download(&self, req: WireRequest, sink: &mut dyn Write) -> Result<Response> {
        let write = |sink: &mut dyn Write, bytes: &[u8]| -> Result<()> {
            for chunk in bytes.chunks(7) {
                sink.write_all(chunk).map_err(|e| Error::new(ErrorCode::Io, e.to_string()))?;
            }
            Ok(())
        };
        // the rest of a file asked for with `Range: bytes=N-`
        let from = req.headers.iter().find(|(k, _)| k.eq_ignore_ascii_case("range")).and_then(|(_, v)| v.strip_prefix("bytes=")?.strip_suffix('-')?.parse::<usize>().ok());
        match self.answer(&req)? {
            Answer::Respond { status: 200, mut headers, body } => {
                let (status, sent) = match from {
                    Some(n) if n < body.len() => {
                        headers.push(("content-range".into(), format!("bytes {n}-{}/{}", body.len() - 1, body.len())));
                        (206, &body[n..])
                    }
                    _ => (200, &body[..]),
                };
                if sent.len() as u64 > req.max_response {
                    return Err(net::too_large(&req.url));
                }
                write(sink, sent)?;
                Ok(Response { status, headers, body: Vec::new() })
            }
            Answer::Respond { status, headers, .. } => Ok(Response { status, headers, body: Vec::new() }),
            Answer::Cut { body, after } => {
                write(sink, &body[..after])?;
                Err(net::network_error(&req.url))
            }
            Answer::Down => Err(net::network_error(&req.url)),
            Answer::Slow => Err(Error::new(ErrorCode::Timeout, "The request took too long.")),
        }
    }
}
