//! The one-time Wi-Fi step for pairing an older LUMIX camera (docs/PROTOCOL.md). After the card has
//! introduced itself over Bluetooth, the camera opens its own Wi-Fi access point; the user joins it
//! by hand, and the app registers the same identity and device name the card showed, over the
//! camera's local HTTP service. The app connects only to the camera's own address (192.168.54.1),
//! its one SSDP search leaves only through the camera's network, and nothing goes to the internet.
//! Plain `TcpStream`, no HTTP library.
//!
//! The byte encoding and the request sequence: docs/PROTOCOL.md ("Older dialect: the one-time Wi-Fi
//! step"). The User-Agent here is a neutral one, not the older app's name; the S5II accepts it.

use std::io::{self, Read, Write};
use std::net::{IpAddr, Ipv4Addr, SocketAddr, TcpStream, UdpSocket};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, PoisonError};
use std::time::{Duration, Instant};

use serde::Serialize;
use socket2::{Domain, Protocol, Socket, Type};

use crate::Problem;

/// The camera's address on its own access point, and the UPnP port and SSDP address of the warm-up,
/// whose description read also says which registration the camera takes.
pub struct Target {
    pub camera: SocketAddr,
    pub upnp_port: u16,
    pub ssdp: SocketAddr,
}

/// The camera on its access point: always 192.168.54.1, HTTP on 80, UPnP on 60606; the SSDP search
/// goes to the standard SSDP multicast group.
pub fn camera_target() -> Target {
    Target {
        camera: SocketAddr::new(IpAddr::V4(Ipv4Addr::new(192, 168, 54, 1)), 80),
        upnp_port: 60606,
        ssdp: SocketAddr::new(IpAddr::V4(Ipv4Addr::new(239, 255, 255, 250)), 1900),
    }
}

/// How long each stage may take. `live()` is what the app uses; the tests use short values.
pub struct Timing {
    pub network_wait: Duration, // total time to wait for the user to join the camera's network
    pub network_poll: Duration, // between "are we on the network yet?" checks
    pub connect_timeout: Duration,
    pub io_timeout: Duration, // each request with its whole reply
    pub tries: u32,           // registration attempts (req_acc_e or req_acc) while the camera has not decided
    pub gap: Duration,        // between those attempts
    // The warm-up before the registration: a UPnP read, `after_read`, the SSDP search (its socket
    // open for `search_open`), `before_second_read`, a second UPnP read, `after_read`.
    pub upnp_timeout: Duration, // the connection, and the request with its whole reply, of each UPnP read
    pub after_read: Duration,
    pub search_open: Duration,
    pub before_second_read: Duration,
}

impl Timing {
    pub fn live() -> Timing {
        Timing {
            network_wait: Duration::from_secs(300), // the card waits as long for the camera's 01
            network_poll: Duration::from_secs(1),
            connect_timeout: Duration::from_secs(3),
            io_timeout: Duration::from_secs(6),
            tries: 25,
            gap: Duration::from_millis(500),
            // the gaps the older app used: the two UPnP reads about 2 s apart
            upnp_timeout: Duration::from_secs(2),
            after_read: Duration::from_millis(100),
            search_open: Duration::from_millis(200),
            before_second_read: Duration::from_millis(1900),
        }
    }
}

/// What the page is told while the step runs (test/app_words.json); the final answer is the `Outcome`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize)]
#[serde(tag = "kind", rename_all = "kebab-case")]
pub enum Progress {
    OnNetwork,   // reached the camera
    Registering, // sent the registration; the camera (and the user) must accept
}

/// How the step ended, as the word the page explains (test/app_words.json).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize)]
#[serde(rename_all = "kebab-case")]
pub enum Outcome {
    Accepted,     // the camera took the card
    NotConfirmed, // reached the camera, but it never accepted (the user did not confirm in time)
    NotOnNetwork, // never reached the camera's Wi-Fi
    Failed,       // an unexpected reply or a connection problem
    Cancelled,    // the user stopped the step
}

const USER_AGENT: &str = "gpxcam-card";
const UPNP_PATH: &str = "/Lumix/Server0/ddd";

/// Far more than the step needs: the registration's replies are a few dozen bytes (docs/PROTOCOL.md),
/// and of the UPnP description only X_CamCapability counts.
const MAX_REPLY: usize = 64 * 1024;

/// The identity text the card shows (device_identity::identityText): the 10-byte prefix and the
/// 6-byte seed as 36 upper-case characters. The app registers exactly this.
pub fn check_identity(identity: &str) -> Result<(), Problem> {
    const PREFIX: &str = "4D454930-0100-1000-8001-";
    if identity.len() == 36
        && identity.starts_with(PREFIX)
        && identity[PREFIX.len()..].bytes().all(|b| b.is_ascii_hexdigit())
    {
        Ok(())
    } else {
        Err(Problem::BadIdentity)
    }
}

/// The device name the card shows: printable ASCII, 1 to 16 characters (device_identity name field).
pub fn check_name(name: &str) -> Result<(), Problem> {
    if (1..=16).contains(&name.len()) && name.bytes().all(|b| b.is_ascii_graphic()) {
        Ok(())
    } else {
        Err(Problem::BadName)
    }
}

/// The Wi-Fi value encoding: pad the ASCII text with 0xFF to a multiple of four bytes, then for each
/// four-byte word XOR it with the session token and emit the byte-swapped result as eight lower-case
/// hex digits. The same XOR-and-byte-swap as the card's Bluetooth identity (device_identity), here
/// over the text form, with the token the camera gives in reply to req_acc_g.
fn encode(text: &str, token: u32) -> String {
    let mut data = text.as_bytes().to_vec();
    while data.len() % 4 != 0 {
        data.push(0xFF);
    }
    let mut out = String::with_capacity(data.len() * 2);
    for chunk in data.chunks_exact(4) {
        let word = u32::from_be_bytes([chunk[0], chunk[1], chunk[2], chunk[3]]);
        out.push_str(&format!("{:08x}", (word ^ token).swap_bytes()));
    }
    out
}

/// A value in the clear as the older app puts it into the URL: every byte but letters, digits, '-',
/// '.' and '_' as %XX.
fn url_encode(text: &str) -> String {
    text.bytes()
        .map(|byte| match byte {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'.' | b'_' => (byte as char).to_string(),
            _ => format!("%{byte:02X}"),
        })
        .collect()
}

/// The X_CamCapability of the camera's UPnP description (any namespace prefix, any case), trimmed.
fn cam_capability(description: &str) -> Option<&str> {
    const TAG: &str = "x_camcapability>";
    let lower = description.to_ascii_lowercase(); // ASCII only: the same byte offsets as `description`
    let name = lower.find(TAG)?;
    let opening = lower[..name].trim_end_matches(|c: char| c.is_ascii_alphanumeric() || c == ':');
    if !opening.ends_with('<') {
        return None; // the first one is a closing tag
    }
    let start = name + TAG.len();
    let end = start + lower[start..].find('<')?;
    Some(description[start..end].trim())
}

/// As the older app: the encrypted registration (req_acc_e) where the camera's description has an
/// X_CamCapability ending in 1 (the S5II), else the one in the clear (req_acc). Without a
/// description to go by, the encrypted one, which the S5II takes.
fn encrypted_registration(description: Option<&str>) -> bool {
    description.is_none_or(|description| cam_capability(description).is_some_and(|value| value.ends_with('1')))
}

/// The Host header: the bare IP for port 80 (as the camera uses), else "ip:port".
fn host_header(addr: &SocketAddr) -> String {
    if addr.port() == 80 {
        addr.ip().to_string()
    } else {
        addr.to_string()
    }
}

fn find(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    haystack.windows(needle.len()).position(|window| window == needle)
}

fn content_length(headers: &[u8]) -> Option<usize> {
    for line in String::from_utf8_lossy(headers).split("\r\n") {
        if let Some((name, value)) = line.split_once(':') {
            if name.trim().eq_ignore_ascii_case("content-length") {
                return value.trim().parse().ok();
            }
        }
    }
    None
}

fn too_long() -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, "a reply longer than the camera's")
}

/// Adds what has come to `reply`, waiting until `deadline` at most; 0 at the end of the stream.
fn read_more(stream: &mut TcpStream, reply: &mut Vec<u8>, deadline: Instant) -> io::Result<usize> {
    let left = deadline.saturating_duration_since(Instant::now());
    if left.is_zero() {
        return Err(io::ErrorKind::TimedOut.into());
    }
    stream.set_read_timeout(Some(left))?;
    let mut chunk = [0u8; 512];
    let read = stream.read(&mut chunk)?;
    reply.extend_from_slice(&chunk[..read]);
    if reply.len() > MAX_REPLY {
        return Err(too_long());
    }
    Ok(read)
}

/// The status code of a reply's first line, "HTTP/1.1 200 OK".
fn status_code(headers: &[u8]) -> Option<u16> {
    let line = String::from_utf8_lossy(headers.split(|&byte| byte == b'\r').next()?).into_owned();
    line.split_whitespace().nth(1)?.parse().ok()
}

/// One HTTP/1.1 GET on an open connection, returning the status code and the body as trimmed text:
/// the request and the whole reply within `limit`, the reply at most MAX_REPLY bytes. No gzip is asked
/// for, so the camera's short replies come as plain text.
fn http_get(stream: &mut TcpStream, host: &str, path: &str, limit: Duration) -> io::Result<(u16, String)> {
    let deadline = Instant::now() + limit;
    let request =
        format!("GET {path} HTTP/1.1\r\nUser-Agent: {USER_AGENT}\r\nHost: {host}\r\nConnection: Keep-Alive\r\n\r\n");
    stream.set_write_timeout(Some(limit))?;
    stream.write_all(request.as_bytes())?;
    stream.flush()?;
    let mut reply = Vec::new();
    let header_end = loop {
        if let Some(position) = find(&reply, b"\r\n\r\n") {
            break position;
        }
        if read_more(stream, &mut reply, deadline)? == 0 {
            return Err(io::ErrorKind::UnexpectedEof.into());
        }
    };
    let status = status_code(&reply[..header_end]).ok_or(io::ErrorKind::InvalidData)?;
    let body_start = header_end + 4;
    if let Some(length) = content_length(&reply[..header_end]) {
        if length > MAX_REPLY - body_start {
            return Err(too_long());
        }
        while reply.len() < body_start + length {
            if read_more(stream, &mut reply, deadline)? == 0 {
                break;
            }
        }
        reply.truncate(body_start + length);
    }
    Ok((status, String::from_utf8_lossy(&reply[body_start..]).trim().to_string()))
}

/// "ok,<hex>" from req_acc_g gives the four-byte session token.
fn parse_token(reply: &str) -> Option<u32> {
    let mut parts = reply.split(',');
    if parts.next()? != "ok" {
        return None;
    }
    u32::from_str_radix(parts.next()?.trim(), 16).ok()
}

/// req_acc_g then req_acc_e (encrypted), or req_acc alone (in the clear), until the camera decides.
/// A reply of "ok_under_research" or "err_user_refused" means it is still waiting for the user; any
/// other reply is final.
fn request_access(
    target: &Target,
    identity: &str,
    name: &str,
    encrypted: bool,
    timing: &Timing,
    cancel: &AtomicBool,
) -> io::Result<Outcome> {
    let mut stream = TcpStream::connect_timeout(&target.camera, timing.connect_timeout)?;
    let host = host_header(&target.camera);
    let path = if encrypted {
        let (_, reply) = http_get(
            &mut stream,
            &host,
            "/cam.cgi?mode=accctrl&type=req_acc_g",
            timing.io_timeout,
        )?;
        let Some(token) = parse_token(&reply) else {
            eprintln!("older camera Wi-Fi step: req_acc_g answered {reply:?}");
            return Ok(Outcome::Failed);
        };
        format!(
            "/cam.cgi?mode=accctrl&type=req_acc_e&value={}&value2={}",
            encode(identity, token),
            encode(name, token)
        )
    } else {
        format!(
            "/cam.cgi?mode=accctrl&type=req_acc&value={identity}&value2={}",
            url_encode(name)
        )
    };
    for attempt in 0..timing.tries {
        if cancel.load(Ordering::SeqCst) {
            return Ok(Outcome::Cancelled);
        }
        let (_, reply) = http_get(&mut stream, &host, &path, timing.io_timeout)?;
        if reply.starts_with("ok_under_research") || reply.starts_with("err_user_refused") {
            if attempt + 1 < timing.tries {
                std::thread::sleep(timing.gap);
            }
            continue;
        }
        if reply.starts_with("ok") {
            return Ok(Outcome::Accepted);
        }
        eprintln!("older camera Wi-Fi step: the registration answered {reply:?}");
        return Ok(Outcome::Failed);
    }
    Ok(Outcome::NotConfirmed) // the camera kept saying "wait" for every attempt
}

/// Waits until a connection to the camera succeeds (the user has joined its network) or the time
/// runs out, and returns that connection.
fn wait_for_network(target: &Target, timing: &Timing, cancel: &AtomicBool) -> Option<TcpStream> {
    let deadline = Instant::now() + timing.network_wait;
    loop {
        if cancel.load(Ordering::SeqCst) {
            return None;
        }
        if let Ok(stream) = TcpStream::connect_timeout(&target.camera, timing.connect_timeout) {
            return Some(stream);
        }
        if Instant::now() >= deadline {
            return None;
        }
        std::thread::sleep(timing.network_poll);
    }
}

/// This computer's address on the camera's network: the local end of a connection that reached the
/// camera, if it is an IPv4 address in the camera's /24 (192.168.54.x). Anything else means the
/// camera was reached some other way, and the SSDP search is not sent.
fn camera_network_address(local: IpAddr, camera: IpAddr) -> Option<Ipv4Addr> {
    match (local, camera) {
        (IpAddr::V4(local), IpAddr::V4(camera)) if local.octets()[..3] == camera.octets()[..3] => Some(local),
        _ => None,
    }
}

/// Best-effort replay of the UPnP description read and an SSDP search, with the older app's gaps
/// (`Timing`), before the registration. Every error is ignored; it nudges the camera, and the
/// description (the first one read with 200; an error page is none) says which registration it
/// takes. The search goes out only through `local`, this computer's address on the camera's network.
fn warm_up(target: &Target, local: Option<Ipv4Addr>, timing: &Timing) -> Option<String> {
    let upnp = SocketAddr::new(target.camera.ip(), target.upnp_port);
    let ddd = || {
        let description = TcpStream::connect_timeout(&upnp, timing.upnp_timeout)
            .and_then(|mut stream| http_get(&mut stream, &host_header(&upnp), UPNP_PATH, timing.upnp_timeout))
            .ok()
            .and_then(|(status, body)| (status == 200).then_some(body));
        std::thread::sleep(timing.after_read);
        description
    };
    let first = ddd();
    if let Some(local) = local {
        let _ = ssdp_search(local, target.ssdp, timing.search_open);
    }
    std::thread::sleep(timing.before_second_read);
    let second = ddd();
    first.or(second)
}

const SSDP_SEARCH: &str = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\n\
                           ST: urn:schemas-upnp-org:device:MediaServer:1\r\n\r\n";
const SSDP_TTL: u32 = 2;

/// A socket that sends only from `local`. Without IP_MULTICAST_IF the system picks the interface for
/// a multicast from its routing table, which may be another network; IP_MULTICAST_IF set to `local`
/// sends it out through the camera's network (ip(7) on Linux, ip(4) on macOS, IPPROTO_IP socket
/// options in Winsock). The bind makes `local` the packet's source as well.
fn ssdp_socket(local: Ipv4Addr) -> io::Result<UdpSocket> {
    let socket = Socket::new(Domain::IPV4, Type::DGRAM, Some(Protocol::UDP))?;
    socket.set_multicast_if_v4(&local)?;
    socket.set_multicast_ttl_v4(SSDP_TTL)?;
    socket.bind(&SocketAddr::new(IpAddr::V4(local), 0).into())?;
    Ok(socket.into())
}

/// One SSDP search from `local`. The socket stays open for `open`; the camera's answer is not read.
fn ssdp_search(local: Ipv4Addr, destination: SocketAddr, open: Duration) -> io::Result<()> {
    let socket = ssdp_socket(local)?;
    socket.send_to(SSDP_SEARCH.as_bytes(), destination)?;
    std::thread::sleep(open);
    Ok(())
}

/// The whole step: wait for the camera's network, warm it up, register, and report the stages
/// through `progress`. Assumes `identity` and `name` were already checked.
pub fn register(
    target: &Target,
    identity: &str,
    name: &str,
    timing: &Timing,
    cancel: &AtomicBool,
    progress: &mut dyn FnMut(Progress),
) -> Outcome {
    let Some(reached) = wait_for_network(target, timing, cancel) else {
        return if cancel.load(Ordering::SeqCst) {
            Outcome::Cancelled
        } else {
            Outcome::NotOnNetwork
        };
    };
    let local = reached
        .local_addr()
        .ok()
        .and_then(|address| camera_network_address(address.ip(), target.camera.ip()));
    drop(reached);
    progress(Progress::OnNetwork);
    let description = warm_up(target, local, timing);
    progress(Progress::Registering);
    let encrypted = encrypted_registration(description.as_deref());
    request_access(target, identity, name, encrypted, timing, cancel).unwrap_or_else(|error| {
        eprintln!("older camera Wi-Fi step: {error}");
        Outcome::Failed
    })
}

/// The Wi-Fi steps the page starts, one at a time. A new step asks the one before to stop and runs
/// after it has ended: after a reconnect the page can start the step again, and two registrations
/// never run at once.
#[derive(Clone, Default)]
pub struct Steps {
    newest: Arc<Mutex<Option<Arc<AtomicBool>>>>, // the cancel flag of the newest step
    running: Arc<Mutex<()>>,                     // held while a step runs
}

impl Steps {
    /// The cancel flag of a new step; the step before is asked to stop.
    pub fn begin(&self) -> Arc<AtomicBool> {
        let cancel = Arc::new(AtomicBool::new(false));
        let before = self
            .newest
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .replace(Arc::clone(&cancel));
        if let Some(before) = before {
            before.store(true, Ordering::SeqCst);
        }
        cancel
    }

    /// Runs `step` once the step before has ended.
    pub fn run<T>(&self, step: impl FnOnce() -> T) -> T {
        let _one_at_a_time = self.running.lock().unwrap_or_else(PoisonError::into_inner);
        step()
    }

    /// Asks the newest step to stop.
    pub fn cancel(&self) {
        if let Some(newest) = self.newest.lock().unwrap_or_else(PoisonError::into_inner).as_ref() {
            newest.store(true, Ordering::SeqCst);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::{HashMap, VecDeque};
    use std::net::TcpListener;
    use std::sync::mpsc;
    use std::thread;

    // The made-up identity and name of test/device_identity_vectors.txt, shared with the card's
    // C++ test, so the app encodes exactly the identity the card shows.
    const VECTORS: &str = include_str!("../../../test/device_identity_vectors.txt");

    fn vectors() -> HashMap<String, String> {
        VECTORS
            .lines()
            .filter(|line| !line.trim_start().starts_with('#'))
            .filter_map(|line| line.split_once('='))
            .map(|(name, value)| (name.trim().to_string(), value.trim().to_string()))
            .collect()
    }

    fn test_timing() -> Timing {
        Timing {
            network_wait: Duration::from_millis(500),
            network_poll: Duration::from_millis(20),
            connect_timeout: Duration::from_millis(300),
            io_timeout: Duration::from_millis(500),
            tries: 4,
            gap: Duration::from_millis(5),
            upnp_timeout: Duration::from_millis(200),
            after_read: Duration::ZERO,
            search_open: Duration::ZERO,
            before_second_read: Duration::ZERO,
        }
    }

    fn read_request(stream: &mut TcpStream) -> Option<String> {
        let mut buffer = Vec::new();
        let mut chunk = [0u8; 256];
        loop {
            if let Some(position) = find(&buffer, b"\r\n\r\n") {
                return Some(String::from_utf8_lossy(&buffer[..position]).to_string());
            }
            match stream.read(&mut chunk) {
                Ok(0) | Err(_) => return None,
                Ok(read) => buffer.extend_from_slice(&chunk[..read]),
            }
        }
    }

    fn respond(stream: &mut TcpStream, body: &str) {
        respond_with(stream, "200 OK", body);
    }

    fn respond_with(stream: &mut TcpStream, status: &str, body: &str) {
        let message = format!(
            "HTTP/1.1 {status}\r\nContent-Length: {}\r\nConnection: keep-alive\r\n\r\n{body}",
            body.len()
        );
        let _ = stream.write_all(message.as_bytes());
        let _ = stream.flush();
    }

    // The camera's HTTP and UPnP on one port, and `ssdp` for the search.
    fn target_at(camera: SocketAddr, ssdp: &UdpSocket) -> Target {
        Target {
            camera,
            upnp_port: camera.port(),
            ssdp: ssdp.local_addr().unwrap(),
        }
    }

    // UPnP descriptions, made up but for the field that counts: the S5II takes the encrypted
    // registration, its X_CamCapability ends in 1.
    const DESCRIPTION_ENCRYPTED: &str = "<root><device><modelName>DC-S5M2</modelName>\
        <X_CamCapability>0001</X_CamCapability></device></root>";
    const DESCRIPTION_IN_THE_CLEAR: &str = "<root><device><modelName>DC-S5</modelName>\
        <X_CamCapability>0010</X_CamCapability></device></root>";

    // What the camera answers to the UPnP read.
    enum Upnp {
        Description(&'static str),
        NotFound(&'static str), // a 404 with this page
        Closed,                 // it closes the connection
    }

    // A camera on 127.0.0.1 that answers req_acc_g with `g_reply`, req_acc_e and req_acc with the
    // scripted replies in order (the last one repeats) and the UPnP read as `upnp` says. It keeps the
    // first line of each request in `requests` and the SSDP search in `ssdp`; it ends when the process
    // does.
    struct FakeCamera {
        target: Target,
        requests: Arc<Mutex<Vec<String>>>,
        ssdp: UdpSocket,
    }

    fn fake_camera(g_reply: &'static str, acc: &[&'static str]) -> FakeCamera {
        fake_camera_described(Upnp::Description(DESCRIPTION_ENCRYPTED), g_reply, acc)
    }

    fn fake_camera_described(upnp: Upnp, g_reply: &'static str, acc: &[&'static str]) -> FakeCamera {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let ssdp = UdpSocket::bind("127.0.0.1:0").unwrap();
        let target = target_at(listener.local_addr().unwrap(), &ssdp);
        let requests = Arc::new(Mutex::new(Vec::new()));
        let seen = Arc::clone(&requests);
        let mut replies: VecDeque<String> = acc.iter().map(|reply| reply.to_string()).collect();
        thread::spawn(move || {
            for stream in listener.incoming() {
                let Ok(mut stream) = stream else { break };
                let _ = stream.set_read_timeout(Some(Duration::from_secs(2)));
                while let Some(request) = read_request(&mut stream) {
                    seen.lock()
                        .unwrap()
                        .push(request.lines().next().unwrap_or_default().to_string());
                    if request.contains(UPNP_PATH) {
                        match upnp {
                            Upnp::Description(description) => respond(&mut stream, description),
                            Upnp::NotFound(page) => respond_with(&mut stream, "404 Not Found", page),
                            Upnp::Closed => break,
                        }
                    } else if request.contains("type=req_acc_g") {
                        respond(&mut stream, g_reply);
                    } else if request.contains("type=req_acc_e") || request.contains("type=req_acc&") {
                        let reply = if replies.len() > 1 {
                            replies.pop_front().unwrap()
                        } else {
                            replies.front().cloned().unwrap_or_default()
                        };
                        respond(&mut stream, &reply);
                    } else {
                        respond(&mut stream, "ok");
                    }
                }
            }
        });
        FakeCamera { target, requests, ssdp }
    }

    // A camera at a closed port: connecting is refused, so the step never reaches the UPnP port or
    // the SSDP address.
    fn unreachable_camera() -> Target {
        let camera = TcpListener::bind("127.0.0.1:0").unwrap().local_addr().unwrap();
        Target {
            camera,
            upnp_port: camera.port(),
            ssdp: camera,
        }
    }

    fn run(target: &Target, cancelled: bool) -> (Outcome, Vec<Progress>) {
        run_named(target, &vectors()["name"], cancelled)
    }

    fn run_named(target: &Target, name: &str, cancelled: bool) -> (Outcome, Vec<Progress>) {
        let cancel = AtomicBool::new(cancelled);
        let mut events = Vec::new();
        let outcome = register(
            target,
            &vectors()["identity_text"],
            name,
            &test_timing(),
            &cancel,
            &mut |event| events.push(event),
        );
        (outcome, events)
    }

    // What the camera was asked after the two UPnP reads.
    fn registration(camera: &FakeCamera) -> Vec<String> {
        let requests = camera.requests.lock().unwrap();
        assert_eq!(
            requests[..2],
            [format!("GET {UPNP_PATH} HTTP/1.1"), format!("GET {UPNP_PATH} HTTP/1.1")]
        );
        requests[2..].to_vec()
    }

    const REQ_ACC_G: &str = "GET /cam.cgi?mode=accctrl&type=req_acc_g HTTP/1.1";

    #[test]
    fn keeps_the_encrypted_registration_where_x_camcapability_ends_in_1() {
        let camera = fake_camera("ok,deadbeef", &["ok,CAM"]);
        assert_eq!(run(&camera.target, false).0, Outcome::Accepted);
        let asked = registration(&camera);
        assert_eq!(asked[0], REQ_ACC_G);
        assert!(
            asked[1].starts_with("GET /cam.cgi?mode=accctrl&type=req_acc_e&value="),
            "{asked:?}"
        );
    }

    // As the older app: without the 1, the identity and the name in the clear, no token.
    #[test]
    fn registers_in_the_clear_where_x_camcapability_does_not_end_in_1() {
        let camera = fake_camera_described(Upnp::Description(DESCRIPTION_IN_THE_CLEAR), "ok,deadbeef", &["ok,CAM"]);
        assert_eq!(run(&camera.target, false).0, Outcome::Accepted);
        assert_eq!(
            registration(&camera),
            [
                "GET /cam.cgi?mode=accctrl&type=req_acc&value=4D454930-0100-1000-8001-A1B2C3D4E5F6\
              &value2=T1000-E HTTP/1.1"
            ]
        );
    }

    #[test]
    fn registers_in_the_clear_where_the_description_has_no_x_camcapability() {
        let description = "<root><device><modelName>DC-S5</modelName></device></root>";
        let camera = fake_camera_described(Upnp::Description(description), "ok,deadbeef", &["ok,CAM"]);
        assert_eq!(run(&camera.target, false).0, Outcome::Accepted);
        assert!(registration(&camera)[0].contains("type=req_acc&"));
    }

    // Any namespace prefix and case, and spaces around the value.
    #[test]
    fn reads_x_camcapability_with_a_prefix_in_any_case() {
        let description = "<root><device><pana:X_CAMCAPABILITY> 0101 </pana:X_CAMCAPABILITY></device></root>";
        let camera = fake_camera_described(Upnp::Description(description), "ok,deadbeef", &["ok,CAM"]);
        assert_eq!(run(&camera.target, false).0, Outcome::Accepted);
        assert_eq!(registration(&camera)[0], REQ_ACC_G);
    }

    // Without a description to go by, the registration the S5II takes.
    #[test]
    fn keeps_the_encrypted_registration_where_the_description_cannot_be_read() {
        let camera = fake_camera_described(Upnp::Closed, "ok,deadbeef", &["ok,CAM"]);
        assert_eq!(run(&camera.target, false).0, Outcome::Accepted);
        let requests = camera.requests.lock().unwrap();
        assert!(requests.iter().any(|request| request == REQ_ACC_G), "{requests:?}");
    }

    // A page that comes with an error is no description, whatever it holds.
    #[test]
    fn keeps_the_encrypted_registration_where_the_description_is_an_error_page() {
        let camera = fake_camera_described(Upnp::NotFound(DESCRIPTION_IN_THE_CLEAR), "ok,deadbeef", &["ok,CAM"]);
        assert_eq!(run(&camera.target, false).0, Outcome::Accepted);
        assert_eq!(registration(&camera)[0], REQ_ACC_G);
    }

    // Every byte but letters, digits, '-', '.' and '_' as %XX, as the older app encodes the name.
    #[test]
    fn the_name_in_the_clear_is_encoded_as_a_url_value() {
        let camera = fake_camera_described(Upnp::Description(DESCRIPTION_IN_THE_CLEAR), "ok,deadbeef", &["ok,CAM"]);
        assert_eq!(run_named(&camera.target, "T1000/E~x+1", false).0, Outcome::Accepted);
        assert!(registration(&camera)[0].ends_with("&value2=T1000%2FE%7Ex%2B1 HTTP/1.1"));
    }

    #[test]
    fn encode_matches_the_shared_identity_and_name_vectors() {
        let vectors = vectors();
        let token = 0x1a2b_3c4d;
        assert_eq!(
            encode(&vectors["identity_text"], token),
            "78086f2e7d0f122e7d0d1b377d0d062a75111b2a600d1b2a7f7e1a5b797818597b7a1e5f"
        );
        assert_eq!(encode(&vectors["name"], token), "7d0c1a4eb279062a");
    }

    #[test]
    fn checks_the_identity_and_the_name() {
        assert_eq!(check_identity("4D454930-0100-1000-8001-A1B2C3D4E5F6"), Ok(()));
        for wrong in [
            "4D454930-0100-1000-8001-A1B2C3D4E5",   // too short
            "00000000-0100-1000-8001-A1B2C3D4E5F6", // wrong prefix
            "4D454930-0100-1000-8001-A1B2C3D4E5FZ", // non-hex seed
        ] {
            assert_eq!(check_identity(wrong), Err(Problem::BadIdentity), "{wrong}");
        }
        assert_eq!(check_name("T1000-E"), Ok(()));
        assert_eq!(check_name(""), Err(Problem::BadName));
        assert_eq!(check_name("a name with spaces"), Err(Problem::BadName));
    }

    #[test]
    fn accepts_once_the_camera_says_ok() {
        let camera = fake_camera("ok,deadbeef", &["ok_under_research,x", "ok,CAM,remote,open,abcd"]);
        let (outcome, events) = run(&camera.target, false);
        assert_eq!(outcome, Outcome::Accepted);
        assert_eq!(events, [Progress::OnNetwork, Progress::Registering]);
    }

    #[test]
    fn accepts_after_the_user_was_asked_on_the_camera() {
        let camera = fake_camera("ok,deadbeef", &["err_user_refused,x", "ok,CAM,remote,open,abcd"]);
        assert_eq!(run(&camera.target, false).0, Outcome::Accepted);
    }

    #[test]
    fn not_confirmed_when_the_camera_never_decides() {
        let camera = fake_camera("ok,deadbeef", &["ok_under_research,x"]);
        assert_eq!(run(&camera.target, false).0, Outcome::NotConfirmed);
    }

    #[test]
    fn fails_on_an_unexpected_reply() {
        let camera = fake_camera("ok,deadbeef", &["err_something_else"]);
        assert_eq!(run(&camera.target, false).0, Outcome::Failed);
    }

    #[test]
    fn fails_when_req_acc_g_has_no_token() {
        let camera = fake_camera("err", &["ok,CAM"]);
        assert_eq!(run(&camera.target, false).0, Outcome::Failed);
    }

    #[test]
    fn warms_up_with_two_upnp_reads_and_one_ssdp_search_before_registering() {
        let camera = fake_camera("ok,deadbeef", &["ok,CAM,remote,open,abcd"]);
        assert_eq!(run(&camera.target, false).0, Outcome::Accepted);

        let requests = camera.requests.lock().unwrap();
        assert_eq!(
            requests[..3],
            [
                "GET /Lumix/Server0/ddd HTTP/1.1",
                "GET /Lumix/Server0/ddd HTTP/1.1",
                "GET /cam.cgi?mode=accctrl&type=req_acc_g HTTP/1.1",
            ]
        );
        assert_eq!(requests.len(), 4, "then req_acc_e: {requests:?}");

        let mut buffer = [0u8; 512];
        camera.ssdp.set_read_timeout(Some(Duration::from_millis(200))).unwrap();
        let (length, from) = camera.ssdp.recv_from(&mut buffer).unwrap();
        assert_eq!(&buffer[..length], SSDP_SEARCH.as_bytes());
        assert_eq!(from.ip(), IpAddr::V4(Ipv4Addr::LOCALHOST)); // the local end of the connection to the camera
        assert!(camera.ssdp.recv_from(&mut buffer).is_err(), "only one search");
    }

    #[test]
    fn the_ssdp_search_is_sent_only_from_an_address_on_the_cameras_network() {
        let camera = IpAddr::V4(Ipv4Addr::new(192, 168, 54, 1));
        let on_camera_network = Ipv4Addr::new(192, 168, 54, 10);
        assert_eq!(
            camera_network_address(IpAddr::V4(on_camera_network), camera),
            Some(on_camera_network)
        );
        assert_eq!(camera_network_address("192.168.1.10".parse().unwrap(), camera), None);
        assert_eq!(camera_network_address("10.0.0.2".parse().unwrap(), camera), None);
        assert_eq!(camera_network_address("fe80::1".parse().unwrap(), camera), None);
    }

    #[test]
    fn the_ssdp_socket_sends_multicast_only_through_the_given_address() {
        let local = Ipv4Addr::LOCALHOST;
        let socket = ssdp_socket(local).unwrap();
        let options = socket2::SockRef::from(&socket);
        assert_eq!(options.multicast_if_v4().unwrap(), local);
        assert_eq!(options.multicast_ttl_v4().unwrap(), SSDP_TTL);
        assert_eq!(socket.local_addr().unwrap().ip(), IpAddr::V4(local));
    }

    // The user joins the camera's network a moment after the step starts: the connection that then succeeds is used.
    #[test]
    fn waits_until_the_cameras_network_is_there() {
        let target = unreachable_camera();
        let address = target.camera;
        let camera = thread::spawn(move || {
            thread::sleep(Duration::from_millis(150));
            TcpListener::bind(address).unwrap().accept().is_ok()
        });
        assert!(wait_for_network(&target, &test_timing(), &AtomicBool::new(false)).is_some());
        assert!(camera.join().unwrap());
    }

    // The camera's own port 80 goes without the port, as the camera expects; any other port with it.
    #[test]
    fn the_host_header_has_the_port_only_when_it_is_not_80() {
        assert_eq!(host_header(&"192.168.54.1:80".parse().unwrap()), "192.168.54.1");
        assert_eq!(
            host_header(&"192.168.54.1:60606".parse().unwrap()),
            "192.168.54.1:60606"
        );
    }

    #[test]
    fn not_on_network_when_the_camera_cannot_be_reached() {
        let (outcome, events) = run(&unreachable_camera(), false);
        assert_eq!(outcome, Outcome::NotOnNetwork);
        assert_eq!(events, []);
    }

    #[test]
    fn cancelled_stops_the_step() {
        // already cancelled: it stops before the network
        assert_eq!(run(&unreachable_camera(), true).0, Outcome::Cancelled);
    }

    // The whole reply, its headers included, may be 64 KiB; a byte more is refused.
    #[test]
    fn reads_a_reply_of_64_kib_and_refuses_a_byte_more() {
        const LIMIT: usize = 64 * 1024;
        for (total, read) in [(LIMIT, true), (LIMIT + 1, false)] {
            let mut body = total;
            let header = |body: usize| format!("HTTP/1.1 200 OK\r\nContent-Length: {body}\r\n\r\n");
            while header(body).len() + body != total {
                body = total - header(body).len();
            }
            let listener = TcpListener::bind("127.0.0.1:0").unwrap();
            let address = listener.local_addr().unwrap();
            let reply = format!("{}{}", header(body), "x".repeat(body));
            thread::spawn(move || {
                let (mut stream, _) = listener.accept().unwrap();
                let _ = read_request(&mut stream);
                let _ = stream.write_all(reply.as_bytes());
                thread::sleep(Duration::from_secs(2));
            });
            let mut stream = TcpStream::connect(address).unwrap();
            let result = http_get(&mut stream, "127.0.0.1", "/", Duration::from_secs(2));
            assert_eq!(result.is_ok(), read, "a reply of {total} bytes");
            if read {
                assert_eq!(result.unwrap().1.len(), body);
            }
        }
    }

    #[test]
    fn fails_on_a_reply_longer_than_the_cameras() {
        let long = format!("ok,deadbeef,{}", "x".repeat(MAX_REPLY));
        let camera = fake_camera(long.leak(), &["ok,CAM,remote,open,abcd"]);
        assert_eq!(run(&camera.target, false).0, Outcome::Failed);
    }

    #[test]
    fn fails_in_time_on_replies_that_trickle_in() {
        // A camera that answers every request with 100 bytes, one every 50 ms: 5 s for each reply.
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let ssdp = UdpSocket::bind("127.0.0.1:0").unwrap();
        let target = target_at(listener.local_addr().unwrap(), &ssdp);
        thread::spawn(move || {
            for stream in listener.incoming() {
                let Ok(mut stream) = stream else { break };
                thread::spawn(move || {
                    while read_request(&mut stream).is_some() {
                        let mut reply = b"HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n".to_vec();
                        reply.resize(reply.len() + 100, b'x');
                        for byte in reply {
                            if stream.write_all(&[byte]).is_err() {
                                return;
                            }
                            thread::sleep(Duration::from_millis(50));
                        }
                    }
                });
            }
        });
        let start = Instant::now();
        assert_eq!(run(&target, false).0, Outcome::Failed);
        // Two UPnP reads of upnp_timeout and req_acc_g of io_timeout (test_timing), with some leeway.
        assert!(start.elapsed() < Duration::from_secs(2), "{:?}", start.elapsed());
    }

    #[test]
    fn fails_when_the_camera_does_not_answer() {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let ssdp = UdpSocket::bind("127.0.0.1:0").unwrap();
        let target = target_at(listener.local_addr().unwrap(), &ssdp);
        thread::spawn(move || {
            for stream in listener.incoming() {
                let Ok(mut stream) = stream else { break };
                let _ = stream.set_read_timeout(Some(Duration::from_secs(2)));
                let _ = read_request(&mut stream); // read, then never answer
                thread::sleep(Duration::from_millis(300));
            }
        });
        assert_eq!(run(&target, false).0, Outcome::Failed);
    }

    #[test]
    fn a_new_step_stops_the_one_before_and_runs_after_it() {
        let steps = Steps::default();
        let first = steps.begin();
        let order = Arc::new(Mutex::new(Vec::new()));
        let (started, has_started) = mpsc::channel();
        let running = {
            let (steps, first, order) = (steps.clone(), Arc::clone(&first), Arc::clone(&order));
            thread::spawn(move || {
                steps.run(|| {
                    started.send(()).unwrap();
                    let deadline = Instant::now() + Duration::from_secs(5);
                    while !first.load(Ordering::SeqCst) && Instant::now() < deadline {
                        thread::sleep(Duration::from_millis(5));
                    }
                    order.lock().unwrap().push("first ended");
                });
            })
        };
        has_started.recv().unwrap();
        let second = steps.begin();
        assert!(first.load(Ordering::SeqCst), "the step before is asked to stop");
        assert!(!second.load(Ordering::SeqCst));
        steps.run(|| order.lock().unwrap().push("second ran"));
        running.join().unwrap();
        assert_eq!(*order.lock().unwrap(), ["first ended", "second ran"]);
    }

    #[test]
    fn cancel_stops_the_newest_step() {
        let steps = Steps::default();
        steps.cancel(); // no step yet: nothing to stop
        let cancel = steps.begin();
        assert!(!cancel.load(Ordering::SeqCst));
        steps.cancel();
        assert!(cancel.load(Ordering::SeqCst));
    }
}
