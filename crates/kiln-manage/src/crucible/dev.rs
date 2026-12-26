//! A Crucible running on this machine (development and the end-to-end test): its URLs are http://127.0.0.1:<port>, which
//! the launcher's network layer never reaches (https on public hosts only). A dev endpoint names each local origin
//! with a made-up https host (`https://api.crucible.test`); [`super::Endpoints::rewrite`] turns the service's own URLs into
//! those, and this transport sends a request for such a host to its loopback address, with the Host header the service
//! signed its upload URLs for. Only loopback addresses; the launcher builds this only from KILN_CRUCIBLE_DEV (debug
//! builds or the crucible-dev feature).

use crate::net::{self, Body, Method, Response, Transport, WireRequest};
use crate::{Error, ErrorCode, Result};
use std::io::{Read, Write};
use std::net::SocketAddr;

/// One local origin: the made-up https host, where it really is, and the Host header it expects.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Local {
    pub host: String,
    pub addr: SocketAddr,
    pub host_header: String,
}

pub struct LocalTransport {
    map: Vec<Local>,
}

impl LocalTransport {
    pub fn new(map: Vec<Local>) -> Result<LocalTransport> {
        if map.iter().any(|l| !l.addr.ip().is_loopback()) {
            return Err(Error::new(ErrorCode::Refused, "A local Crucible must be on this machine (a loopback address)."));
        }
        Ok(LocalTransport { map })
    }

    /// One more local origin.
    #[cfg(feature = "catalog")]
    pub(crate) fn and(mut self, local: Local) -> Result<LocalTransport> {
        self.map.push(local);
        LocalTransport::new(self.map)
    }

    /// Sends the request and reads the answer's head; the body's first bytes come along.
    fn start(&self, req: WireRequest) -> Result<(std::net::TcpStream, Response, Vec<u8>)> {
        let fail = || net::network_error(&req.url);
        let local = self.map.iter().find(|l| l.host == req.url.host).ok_or_else(|| {
            Error::new(ErrorCode::Refused, format!("{} is not a local Crucible host. Nothing was sent.", req.url.host))
        })?;
        let mut c = std::net::TcpStream::connect_timeout(&local.addr, std::time::Duration::from_secs(5)).map_err(|_| fail())?;
        c.set_read_timeout(Some(std::time::Duration::from_secs(60))).map_err(|_| fail())?;
        let mut head = format!("{} {} HTTP/1.1\r\nHost: {}\r\nConnection: close\r\n", req.method.as_str(), req.url.path_and_query, local.host_header);
        for (k, v) in &req.headers {
            head.push_str(&format!("{k}: {v}\r\n"));
        }
        let len = req.body.len();
        if len > 0 || matches!(req.method, Method::Post | Method::Put | Method::Patch | Method::Delete) {
            head.push_str(&format!("Content-Length: {len}\r\n"));
        }
        head.push_str("\r\n");
        c.write_all(head.as_bytes()).map_err(|_| fail())?;
        match req.body {
            Body::Empty => {}
            Body::Bytes(b) => c.write_all(&b).map_err(|_| fail())?,
            Body::File { file, len } => {
                std::io::copy(&mut net::Exactly::new(file, len), &mut c).map_err(|_| fail())?;
            }
            Body::Reader { reader, len } => {
                std::io::copy(&mut net::Exactly::new(reader, len), &mut c).map_err(|_| fail())?;
            }
        }
        let mut raw = Vec::new();
        let mut buf = [0u8; 8 * 1024];
        let end = loop {
            if let Some(end) = raw.windows(4).position(|w| w == b"\r\n\r\n") {
                break end;
            }
            let n = c.read(&mut buf).map_err(|_| fail())?;
            if n == 0 || raw.len() > 64 * 1024 {
                return Err(fail());
            }
            raw.extend_from_slice(&buf[..n]);
        };
        let text = String::from_utf8_lossy(&raw[..end]).into_owned();
        let mut lines = text.split("\r\n");
        let status: u16 = lines.next().and_then(|l| l.split(' ').nth(1)).and_then(|s| s.parse().ok()).ok_or_else(fail)?;
        let headers: Vec<(String, String)> = lines.filter_map(|l| l.split_once(':')).map(|(k, v)| (k.trim().to_string(), v.trim().to_string())).collect();
        Ok((c, Response { status, headers, body: Vec::new() }, raw[end + 4..].to_vec()))
    }

    fn send(&self, req: WireRequest) -> Result<(Response, Vec<u8>)> {
        let (url, max) = (req.url.clone(), req.max_response);
        let fail = || net::network_error(&url);
        let (c, answer, mut body) = self.start(req)?;
        c.take(max + 64 * 1024).read_to_end(&mut body).map_err(|_| fail())?;
        if header(&answer, "transfer-encoding").is_some_and(|v| v.eq_ignore_ascii_case("chunked")) {
            body = dechunk(&body).ok_or_else(fail)?;
        } else if let Some(n) = header(&answer, "content-length").and_then(|v| v.parse::<usize>().ok()) {
            if body.len() < n {
                return Err(fail());
            }
            body.truncate(n);
        }
        if body.len() as u64 > max {
            return Err(net::too_large(&url));
        }
        Ok((answer, body))
    }
}

fn header<'a>(r: &'a Response, name: &str) -> Option<&'a str> {
    r.headers.iter().find(|(k, _)| k.eq_ignore_ascii_case(name)).map(|(_, v)| v.as_str())
}

fn dechunk(mut b: &[u8]) -> Option<Vec<u8>> {
    let mut out = Vec::new();
    loop {
        let line = b.windows(2).position(|w| w == b"\r\n")?;
        let size = usize::from_str_radix(std::str::from_utf8(&b[..line]).ok()?.split(';').next()?.trim(), 16).ok()?;
        b = &b[line + 2..];
        if size == 0 {
            return Some(out);
        }
        if b.len() < size + 2 {
            return None;
        }
        out.extend_from_slice(&b[..size]);
        b = &b[size + 2..];
    }
}

impl Transport for LocalTransport {
    fn exchange(&self, req: WireRequest) -> Result<Response> {
        let (mut r, body) = self.send(req)?;
        r.body = body;
        Ok(r)
    }

    /// What arrives goes to `sink` at once, so a download a dying service breaks off leaves what it had (as with the
    /// real transport). Even without a content length the body never has to fit in memory.
    fn download(&self, req: WireRequest, sink: &mut dyn Write) -> Result<Response> {
        let (url, max) = (req.url.clone(), req.max_response);
        let fail = || net::network_error(&url);
        let tail = req.tail();
        let (mut c, answer, first) = self.start(req)?;
        if !(200..300).contains(&answer.status) || tail.is_some_and(|(start, size)| !answer.is_tail(start, size)) {
            return Ok(answer);
        }
        use std::io::{BufRead, BufReader};
        let mut input = BufReader::with_capacity(64 << 10, first.as_slice().chain(&mut c));
        let chunked = header(&answer, "transfer-encoding").is_some_and(|v| v.eq_ignore_ascii_case("chunked"));
        let mut left = max;
        loop {
            let length = if chunked {
                let mut line = String::new();
                input.by_ref().take(1024).read_line(&mut line).map_err(|_| fail())?;
                let line = line.strip_suffix("\r\n").ok_or_else(fail)?;
                let n = u64::from_str_radix(line.split(';').next().unwrap_or("").trim(), 16).map_err(|_| fail())?;
                if n == 0 { break; }
                Some(n)
            } else {
                header(&answer, "content-length").map(str::parse::<u64>).transpose().map_err(|_| fail())?
            };
            if length.is_some_and(|n| n > left) { return Err(net::too_large(&url)); }
            let mut remaining = length.unwrap_or(u64::MAX);
            while remaining > 0 {
                let buf = input.fill_buf().map_err(|_| fail())?;
                if buf.is_empty() {
                    if length.is_some() { return Err(fail()); }
                    break;
                }
                let n = remaining.min(buf.len() as u64);
                if n > left { return Err(net::too_large(&url)); }
                sink.write_all(&buf[..n as usize])?;
                input.consume(n as usize);
                left -= n;
                remaining -= n;
            }
            if !chunked { break; }
            let mut end = [0; 2];
            input.read_exact(&mut end).map_err(|_| fail())?;
            if end != *b"\r\n" { return Err(fail()); }
        }
        Ok(answer)
    }
}

/// A local Crucible from a spec (`KILN_CRUCIBLE_DEV`): `api=http://127.0.0.1:<port>/kiln/crucible/api/v1
/// cdn=http://127.0.0.1:<port>/<bucket> key=<base64 public key>` (spaces or semicolons between). The API becomes
/// `https://api.crucible.test`, the CDN (and the S3 uploads, same origin) `https://cdn.crucible.test`. The dev key is
/// added to the compiled-in ones.
pub fn from_spec(spec: &str) -> Result<(super::Endpoints, LocalTransport)> {
    let mut api = None;
    let mut cdn = None;
    let mut keys: Vec<super::PublicKey> = super::Endpoints::production().keys;
    for part in spec.split([' ', ';']).filter(|p| !p.is_empty()) {
        match part.split_once('=') {
            Some(("api", v)) => api = Some(v.to_string()),
            Some(("cdn", v)) => cdn = Some(v.to_string()),
            Some(("key", v)) => keys.push(super::PublicKey::from_base64(v)?),
            // read by the builds that have the mod site (catalog::dev)
            Some(("catalog" | "catalog-api", _)) => {}
            _ => return Err(Error::invalid(format!("KILN_CRUCIBLE_DEV: unknown part {part:?}"))),
        }
    }
    let split = |u: &str| -> Result<(String, SocketAddr, String)> {
        let rest = u.strip_prefix("http://").ok_or_else(|| Error::invalid("KILN_CRUCIBLE_DEV: a local Crucible is http://127.0.0.1:<port>"))?;
        let (auth, path) = rest.split_at(rest.find('/').unwrap_or(rest.len()));
        let addr: SocketAddr = auth.parse().map_err(|_| Error::invalid("KILN_CRUCIBLE_DEV: give an IP and port (127.0.0.1:<port>)"))?;
        Ok((format!("http://{auth}"), addr, path.trim_end_matches('/').to_string()))
    };
    let (api_origin, api_addr, api_path) = split(&api.ok_or_else(|| Error::invalid("KILN_CRUCIBLE_DEV: api= is missing"))?)?;
    let (cdn_origin, cdn_addr, cdn_path) = split(&cdn.ok_or_else(|| Error::invalid("KILN_CRUCIBLE_DEV: cdn= is missing"))?)?;
    let transport = LocalTransport::new(vec![
        Local { host: "api.crucible.test".into(), addr: api_addr, host_header: api_origin.trim_start_matches("http://").into() },
        Local { host: "cdn.crucible.test".into(), addr: cdn_addr, host_header: cdn_origin.trim_start_matches("http://").into() },
    ])?;
    let ep = super::Endpoints {
        api: format!("https://api.crucible.test{api_path}"),
        cdn: format!("https://cdn.crucible.test{cdn_path}"),
        upload_hosts: vec!["cdn.crucible.test".into()],
        keys,
        rewrites: vec![(api_origin, "https://api.crucible.test".into()), (cdn_origin, "https://cdn.crucible.test".into())],
        dev: true,
    };
    Ok((ep, transport))
}

#[cfg(test)]
mod tests {
    #[test]
    fn a_dev_spec_names_the_local_origins() {
        let key = "AQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQE=";
        let (ep, _) = from_spec(&format!("api=http://127.0.0.1:20001/kiln/crucible/api/v1 cdn=http://127.0.0.1:9000/crucible-e2e key={key}")).unwrap();
        assert_eq!(ep.api, "https://api.crucible.test/kiln/crucible/api/v1");
        assert_eq!(ep.cdn, "https://cdn.crucible.test/crucible-e2e");
        assert_eq!(ep.rewrite("http://127.0.0.1:9000/crucible-e2e/up/u1/abc?X-Amz-Signature=1"), "https://cdn.crucible.test/crucible-e2e/up/u1/abc?X-Amz-Signature=1");
        assert!(ep.enabled() && ep.dev);
        assert!(from_spec("api=http://192.168.1.5:1/x cdn=http://127.0.0.1:2/b").is_err());
        assert!(from_spec("api=https://frostdev.io/x cdn=http://127.0.0.1:2/b").is_err());
    }

    use super::*;

    #[test]
    fn chunked_bodies_are_put_together() {
        assert_eq!(dechunk(b"5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n").unwrap(), b"hello world");
        assert!(dechunk(b"5\r\nhel").is_none());
    }

    #[test]
    fn only_loopback_addresses() {
        let l = |a: &str| Local { host: "api.crucible.test".into(), addr: a.parse().unwrap(), host_header: "x".into() };
        assert!(LocalTransport::new(vec![l("127.0.0.1:8080")]).is_ok());
        assert!(LocalTransport::new(vec![l("192.168.1.2:8080")]).is_err());
    }
}
