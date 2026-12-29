use crate::wire::{
    AppRequest, AppResponse, Descriptor, MAX_FRAME_BYTES, PROTOCOL, read_frame_async,
    write_frame_async,
};
use interprocess::local_socket::{
    GenericFilePath, GenericNamespaced,
    prelude::*,
    tokio::{SendHalf, Stream},
    traits::tokio::Stream as _,
};
use serde_json::Value;
use std::{
    collections::{HashMap, HashSet, VecDeque},
    fs,
    io::Read,
    path::{Path, PathBuf},
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, Ordering},
    },
    time::Duration,
};
use tokio::{
    sync::{Mutex as AsyncMutex, broadcast, oneshot},
    task::AbortHandle,
    time::timeout,
};
use tokio_util::sync::CancellationToken;
#[derive(Debug, thiserror::Error, Clone)]
pub enum AppClientError {
    #[error(
        "Snow Shot is not running or MCP is disabled. Start Snow Shot and enable MCP in Settings."
    )]
    Unavailable,
    #[error("Invalid or insecure Snow Shot MCP descriptor")]
    InvalidDescriptor,
    #[error("Snow Shot local protocol error")]
    Protocol,
    #[error(
        "Screenshot request timed out; its outcome may be unknown. Refresh the session state before editing."
    )]
    Timeout,
    #[error("Screenshot request canceled")]
    Canceled,
    #[error(
        "The local connection closed; the mutation was not replayed. Refresh the session state before editing."
    )]
    Disconnected,
    #[error("Snow Shot request capacity is full; retry after a pending request finishes")]
    QueueFull,
    #[error("Snow Shot request exceeds the maximum JSON size")]
    RequestTooLarge,
}
impl AppClientError {
    pub fn code(&self) -> &'static str {
        match self {
            Self::Unavailable => "unavailable",
            Self::InvalidDescriptor => "invalid_descriptor",
            Self::Protocol => "protocol_error",
            Self::Timeout => "timeout",
            Self::Canceled => "canceled",
            Self::Disconnected => "disconnected",
            Self::QueueFull => "queue_full",
            Self::RequestTooLarge => "invalid_parameters",
        }
    }
}
#[derive(Clone, Debug)]
pub struct AppReply {
    pub response: AppResponse,
    pub attachment: Vec<u8>,
    pub json_bytes: usize,
}
#[derive(Clone, Debug)]
pub struct AppEvent {
    pub uri: String,
}

type ReplySender = oneshot::Sender<Result<AppReply, AppClientError>>;
#[derive(Default)]
struct Requests {
    pending: HashMap<String, ReplySender>,
    controls: HashSet<String>,
    retired: VecDeque<String>,
}
impl Requests {
    fn retire(&mut self, id: String) {
        self.controls.remove(&id);
        if self.retired.len() >= 64 {
            self.retired.pop_front();
        }
        self.retired.push_back(id);
    }
}
struct Connection {
    writer: AsyncMutex<SendHalf>,
    requests: Mutex<Requests>,
    alive: AtomicBool,
    reader: Mutex<Option<AbortHandle>>,
}
impl Connection {
    async fn send(&self, request: &AppRequest) -> Result<(), AppClientError> {
        let result = timeout(Duration::from_secs(5), async {
            let mut writer = self.writer.lock().await;
            write_frame_async(&mut *writer, request, &[]).await
        })
        .await;
        if !matches!(result, Ok(Ok(()))) {
            self.abort_requests();
            return Err(AppClientError::Disconnected);
        }
        Ok(())
    }
    fn abort_requests(&self) {
        self.alive.store(false, Ordering::Release);
        if let Ok(mut requests) = self.requests.lock() {
            requests.controls.clear();
            for (_, sender) in requests.pending.drain() {
                let _ = sender.send(Err(AppClientError::Disconnected));
            }
        }
        if let Ok(reader) = self.reader.lock()
            && let Some(reader) = reader.as_ref()
        {
            reader.abort();
        }
    }
}
impl Drop for Connection {
    fn drop(&mut self) {
        if let Ok(reader) = self.reader.lock()
            && let Some(reader) = reader.as_ref()
        {
            reader.abort();
        }
    }
}
// Dropping a canceled MCP future must cancel the local operation too. The request remains
// retired until its late response arrives, so an unrelated/mismatched ID is still an error.
struct PendingGuard {
    connection: Arc<Connection>,
    id: String,
    session: Option<String>,
    armed: bool,
}
impl Drop for PendingGuard {
    fn drop(&mut self) {
        if !self.armed {
            return;
        }
        if let Ok(mut requests) = self.connection.requests.lock()
            && requests.pending.remove(&self.id).is_some()
        {
            requests.retire(self.id.clone());
        }
        let Ok(id) = request_id() else { return };
        if let Ok(mut requests) = self.connection.requests.lock() {
            requests.retire(id.clone());
        }
        let cancel = AppRequest {
            protocol: PROTOCOL.into(),
            request_id: id,
            method: "snow_shot_request_cancel".into(),
            session_id: self.session.clone(),
            expected_revision: None,
            idempotency_key: String::new(),
            params: serde_json::json!({"request_id":self.id}),
        };
        let connection = self.connection.clone();
        tokio::spawn(async move {
            let _ = connection.send(&cancel).await;
        });
    }
}
#[derive(Clone)]
pub struct AppClient {
    descriptor_path: Option<PathBuf>,
    connection: Arc<AsyncMutex<Option<Arc<Connection>>>>,
    timeout: Duration,
    launch_enabled: bool,
    launch_attempted: Arc<AsyncMutex<bool>>,
    events: broadcast::Sender<AppEvent>,
}
impl AppClient {
    pub fn new() -> Self {
        Self {
            descriptor_path: std::env::var_os("SNOW_SHOT_MCP_DESCRIPTOR").map(PathBuf::from),
            connection: Arc::new(AsyncMutex::new(None)),
            timeout: Duration::from_secs(65),
            launch_enabled: false,
            launch_attempted: Arc::new(AsyncMutex::new(false)),
            events: broadcast::channel(128).0,
        }
    }
    pub fn with_launch_app(mut self, enabled: bool) -> Self {
        self.launch_enabled = enabled;
        self
    }
    pub fn subscribe_events(&self) -> broadcast::Receiver<AppEvent> {
        self.events.subscribe()
    }
    pub async fn connect_events(&self) -> Result<(), AppClientError> {
        self.connect_or_launch().await.map(|_| ())
    }
    async fn connect_or_launch(&self) -> Result<Arc<Connection>, AppClientError> {
        match self.connect().await {
            Err(AppClientError::Unavailable) if self.launch_enabled => {}
            result => return result,
        }
        let mut attempted = self.launch_attempted.lock().await;
        if *attempted {
            return self.connect().await;
        }
        *attempted = true;
        let executable = std::env::current_exe().map_err(|_| AppClientError::Unavailable)?;
        let application = executable
            .parent()
            .ok_or(AppClientError::Unavailable)?
            .join(if cfg!(windows) {
                if crate::edition::MINI {
                    "snow_shot_mini.exe"
                } else {
                    "snow_shot.exe"
                }
            } else {
                crate::edition::APP_NAME
            });
        if !application.is_file() {
            return Err(AppClientError::Unavailable);
        }
        let mut command = std::process::Command::new(application);
        command
            .stdin(std::process::Stdio::null())
            .stdout(std::process::Stdio::null())
            .stderr(std::process::Stdio::null());
        #[cfg(windows)]
        {
            use std::os::windows::process::CommandExt;
            command.creation_flags(0x08000000); // No helper console window.
        }
        let child = command.spawn().map_err(|_| AppClientError::Unavailable)?;
        // Reap the child without tying the application lifetime to this bridge.
        std::thread::spawn(move || {
            let mut child = child;
            let _ = child.wait();
        });
        // The application reads its saved MCP preference. Never override it or replay requests.
        let deadline = tokio::time::Instant::now() + Duration::from_secs(10);
        loop {
            match self.connect().await {
                Err(AppClientError::Unavailable) if tokio::time::Instant::now() < deadline => {
                    tokio::time::sleep(Duration::from_millis(100)).await
                }
                result => return result,
            }
        }
    }
    async fn connect(&self) -> Result<Arc<Connection>, AppClientError> {
        let mut slot = self.connection.lock().await;
        if let Some(connection) = slot.as_ref().filter(|c| c.alive.load(Ordering::Acquire)) {
            return Ok(connection.clone());
        }
        let connection = match &self.descriptor_path {
            Some(path) => self.connect_at(path).await?,
            None => self.discover().await?,
        };
        *slot = Some(connection.clone());
        Ok(connection)
    }

    async fn discover(&self) -> Result<Arc<Connection>, AppClientError> {
        if cfg!(windows)
            && let Some(family) = package_family_name()
        {
            let local = std::env::var_os("LOCALAPPDATA")
                .map(PathBuf::from)
                .unwrap_or_default();
            return self
                .connect_at(&packaged_descriptor_path(local, &family))
                .await;
        }
        // Portable discovery intentionally follows only this bridge's marker, even
        // if single-instance forwarding sends the launch request to another copy.
        // The system descriptor covers launches that fall back to system storage.
        let portable = std::env::current_exe()
            .ok()
            .and_then(|exe| portable_descriptor_path(exe.parent()?));
        self.connect_standalone(portable.as_deref(), &system_descriptor_path())
            .await
    }

    async fn connect_standalone(
        &self,
        portable: Option<&Path>,
        system: &Path,
    ) -> Result<Arc<Connection>, AppClientError> {
        // A crashed portable process can leave a descriptor behind when the next
        // launch falls back to system storage. Only discovery can try another path.
        if let Some(path) = portable {
            match self.connect_at(path).await {
                Err(AppClientError::Unavailable | AppClientError::InvalidDescriptor) => {}
                result => return result,
            }
        }
        self.connect_at(system).await
    }

    async fn connect_at(&self, descriptor_path: &Path) -> Result<Arc<Connection>, AppClientError> {
        let file = fs::File::open(descriptor_path).map_err(|_| AppClientError::Unavailable)?;
        let metadata = file
            .metadata()
            .map_err(|_| AppClientError::InvalidDescriptor)?;
        if !metadata.is_file() || metadata.len() > 16384 {
            return Err(AppClientError::InvalidDescriptor);
        }
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            if metadata.permissions().mode() & 0o077 != 0 {
                return Err(AppClientError::InvalidDescriptor);
            }
        }
        let mut bytes = Vec::new();
        file.take(16385)
            .read_to_end(&mut bytes)
            .map_err(|_| AppClientError::InvalidDescriptor)?;
        if bytes.len() > 16384 {
            return Err(AppClientError::InvalidDescriptor);
        }
        let descriptor: Descriptor =
            serde_json::from_slice(&bytes).map_err(|_| AppClientError::InvalidDescriptor)?;
        validate_descriptor(&descriptor)?;
        #[cfg(all(unix, not(target_os = "macos")))]
        if PathBuf::from(&descriptor.socket).parent() != descriptor_path.parent() {
            return Err(AppClientError::InvalidDescriptor);
        }
        #[cfg(target_os = "macos")]
        {
            use std::os::unix::fs::MetadataExt;
            validate_socket_directory(&descriptor, metadata.uid())?;
        }
        let name = if cfg!(windows) {
            descriptor.socket.as_str().to_ns_name::<GenericNamespaced>()
        } else {
            descriptor.socket.as_str().to_fs_name::<GenericFilePath>()
        }
        .map_err(|_| AppClientError::InvalidDescriptor)?;
        let stream = timeout(Duration::from_secs(5), async {
            let mut stream = Stream::connect(name)
                .await
                .map_err(|_| AppClientError::Unavailable)?;
            let handshake = AppRequest {
                protocol: PROTOCOL.into(),
                request_id: request_id()?,
                method: "handshake".into(),
                session_id: None,
                expected_revision: None,
                idempotency_key: String::new(),
                params: serde_json::json!({"token":descriptor.token,"client_protocol":PROTOCOL}),
            };
            write_frame_async(&mut stream, &handshake, &[])
                .await
                .map_err(|_| AppClientError::Unavailable)?;
            let frame = read_frame_async(&mut stream)
                .await
                .map_err(|_| AppClientError::Protocol)?
                .ok_or(AppClientError::Protocol)?;
            let response: AppResponse =
                serde_json::from_value(frame.value).map_err(|_| AppClientError::Protocol)?;
            validate_response(&response, &handshake.request_id, frame.attachment.len())?;
            if !response.ok
                || response.result.get("protocol").and_then(Value::as_str) != Some(PROTOCOL)
            {
                return Err(AppClientError::Protocol);
            }
            Ok(stream)
        })
        .await
        .map_err(|_| AppClientError::Timeout)??;
        let (mut reader, writer) = stream.split();
        let connection = Arc::new(Connection {
            writer: AsyncMutex::new(writer),
            requests: Mutex::new(Requests::default()),
            alive: AtomicBool::new(true),
            reader: Mutex::new(None),
        });
        let events = self.events.clone();
        let weak = Arc::downgrade(&connection);
        let task = tokio::spawn(async move {
            loop {
                // Idle connections may remain open indefinitely; a partial response has a deadline.
                let mut first = [0u8; 1];
                if tokio::io::AsyncReadExt::read_exact(&mut reader, &mut first)
                    .await
                    .is_err()
                {
                    break;
                }
                let mut prefixed =
                    tokio::io::AsyncReadExt::chain(std::io::Cursor::new(first), &mut reader);
                let Ok(Ok(Some(frame))) =
                    timeout(Duration::from_secs(10), read_frame_async(&mut prefixed)).await
                else {
                    break;
                };
                if frame.value.get("kind").and_then(Value::as_str) == Some("event") {
                    if !frame.attachment.is_empty()
                        || frame.value.get("protocol").and_then(Value::as_str) != Some(PROTOCOL)
                        || frame.value.get("event").and_then(Value::as_str)
                            != Some("resource_changed")
                    {
                        break;
                    }
                    let Some(uri) = frame
                        .value
                        .get("uri")
                        .and_then(Value::as_str)
                        .filter(|u| u.starts_with("snow-shot://") && u.len() <= 1024)
                    else {
                        break;
                    };
                    let _ = events.send(AppEvent {
                        uri: uri.to_owned(),
                    });
                    continue;
                }
                let Ok(response) = serde_json::from_value::<AppResponse>(frame.value) else {
                    break;
                };
                if validate_response(&response, &response.request_id, frame.attachment.len())
                    .is_err()
                {
                    break;
                }
                let Some(connection) = weak.upgrade() else {
                    break;
                };
                let Ok(mut requests) = connection.requests.lock() else {
                    break;
                };
                if let Some(sender) = requests.pending.remove(&response.request_id) {
                    requests.controls.remove(&response.request_id);
                    let _ = sender.send(Ok(AppReply {
                        response,
                        attachment: frame.attachment,
                        json_bytes: frame.json_bytes,
                    }));
                } else if let Some(index) = requests
                    .retired
                    .iter()
                    .position(|id| id == &response.request_id)
                {
                    requests.retired.remove(index);
                } else {
                    break;
                }
            }
            // Owned handles expire on disconnect. Invalidate subscriptions without
            // transmitting private state, even when no request was pending.
            let _ = events.send(AppEvent { uri: String::new() });
            if let Some(connection) = weak.upgrade() {
                connection.abort_requests();
            }
        });
        *connection
            .reader
            .lock()
            .map_err(|_| AppClientError::Disconnected)? = Some(task.abort_handle());
        Ok(connection)
    }
    pub async fn request(
        &self,
        method: &str,
        session_id: Option<String>,
        expected_revision: Option<u64>,
        params: Value,
        canceled: CancellationToken,
    ) -> Result<AppReply, AppClientError> {
        let id = request_id()?;
        let key = params
            .get("idempotency_key")
            .and_then(Value::as_str)
            .unwrap_or(&id)
            .to_owned();
        let request = AppRequest {
            protocol: PROTOCOL.into(),
            request_id: id.clone(),
            method: method.into(),
            session_id: session_id.clone(),
            expected_revision,
            idempotency_key: key,
            params,
        };
        if serde_json::to_vec(&request)
            .map_err(|_| AppClientError::Protocol)?
            .len()
            > crate::wire::MAX_REQUEST_JSON_BYTES
        {
            return Err(AppClientError::RequestTooLarge);
        }
        // Only connection establishment may be retried. No application request is replayed.
        let connection = tokio::select! {
            _=canceled.cancelled()=>return Err(AppClientError::Canceled),
            result=self.connect_or_launch()=>result?,
        };
        let (sender, receiver) = oneshot::channel();
        {
            let mut requests = connection
                .requests
                .lock()
                .map_err(|_| AppClientError::Disconnected)?;
            let control = is_control(method);
            if (control && requests.controls.len() >= 4)
                || (!control && requests.pending.len() - requests.controls.len() >= 8)
            {
                return Err(AppClientError::QueueFull);
            }
            if control {
                requests.controls.insert(id.clone());
            }
            requests.pending.insert(id.clone(), sender);
        }
        let mut guard = PendingGuard {
            connection: connection.clone(),
            id,
            session: session_id,
            armed: true,
        };
        connection.send(&request).await?;
        let reply = tokio::select! {
            _=canceled.cancelled()=>return Err(AppClientError::Canceled),
            result=timeout(self.timeout,receiver)=>result.map_err(|_|AppClientError::Timeout)?.map_err(|_|AppClientError::Disconnected)?,
        };
        guard.armed = false;
        let reply = reply?;
        if (method == "snow_shot_artifact_read" && reply.attachment.len() > 262144)
            || (method != "snow_shot_artifact_read"
                && !reply.attachment.is_empty()
                && reply.response.attachment_mime.as_deref() != Some("image/png"))
        {
            return Err(AppClientError::Protocol);
        }
        Ok(reply)
    }
}
fn is_control(method: &str) -> bool {
    matches!(
        method,
        "snow_shot_mcp_status"
            | "snow_shot_screenshot_state"
            | "snow_shot_screenshot_cancel"
            | "snow_shot_screenshot_operation"
            | "snow_shot_app_status"
            | "snow_shot_document_state"
            | "snow_shot_job_get"
            | "snow_shot_job_cancel"
            | "snow_shot_recording_state"
            | "snow_shot_recording_control"
    )
}
// The server creates this short directory atomically with mode 0700 and owns it
// for one endpoint generation. Never follow a replacement directory symlink.
#[cfg(target_os = "macos")]
fn validate_socket_directory(d: &Descriptor, descriptor_owner: u32) -> Result<(), AppClientError> {
    use std::os::unix::fs::{MetadataExt, PermissionsExt};
    let socket = PathBuf::from(&d.socket);
    let directory = socket.parent().ok_or(AppClientError::InvalidDescriptor)?;
    let prefix = format!("{}-{}-", crate::edition::MCP_NAME, d.generation);
    let suffix = directory
        .file_name()
        .and_then(|name| name.to_str())
        .and_then(|name| name.strip_prefix(&prefix))
        .ok_or(AppClientError::InvalidDescriptor)?;
    if directory.parent() != Some(std::path::Path::new("/tmp"))
        || suffix.len() != 6
        || !suffix.bytes().all(|byte| byte.is_ascii_alphanumeric())
        || socket.file_name().and_then(|name| name.to_str()) != Some("socket")
    {
        return Err(AppClientError::InvalidDescriptor);
    }
    let owner = fs::symlink_metadata(directory).map_err(|_| AppClientError::InvalidDescriptor)?;
    if !owner.file_type().is_dir()
        || owner.uid() != descriptor_owner
        || owner.permissions().mode() & 0o777 != 0o700
    {
        return Err(AppClientError::InvalidDescriptor);
    }
    Ok(())
}

fn validate_descriptor(d: &Descriptor) -> Result<(), AppClientError> {
    if d.product
        .as_deref()
        .map_or(crate::edition::MINI, |product| {
            product != crate::edition::PRODUCT
        })
        || d.protocol != PROTOCOL
        || d.max_frame_bytes != MAX_FRAME_BYTES
        || d.pid == 0
        || (d.generation.len() != 36
            || !d.generation.bytes().enumerate().all(|(i, b)| {
                if [8, 13, 18, 23].contains(&i) {
                    b == b'-'
                } else {
                    b.is_ascii_hexdigit()
                }
            }))
        || d.token.len() != 64
        || !d.token.bytes().all(|b| b.is_ascii_hexdigit())
        || d.socket.is_empty()
        || d.socket.len() > 240
    {
        return Err(AppClientError::InvalidDescriptor);
    }
    #[cfg(windows)]
    if !d
        .socket
        .starts_with(&format!("{}-", crate::edition::MCP_NAME))
        || !d
            .socket
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'-')
    {
        return Err(AppClientError::InvalidDescriptor);
    }
    Ok(())
}
fn validate_response(r: &AppResponse, id: &str, attachment: usize) -> Result<(), AppClientError> {
    if r.protocol != PROTOCOL
        || r.request_id != id
        || id.is_empty()
        || r.attachment_length != attachment
        || !r.result.is_object()
        || (attachment > 0 && !r.attachment_mime.as_deref().is_some_and(valid_mime))
    {
        return Err(AppClientError::Protocol);
    }
    Ok(())
}
fn valid_mime(value: &str) -> bool {
    let essence = value.split(';').next().unwrap_or_default().trim();
    value.len() <= 128
        && value.bytes().all(|b| b.is_ascii_graphic() || b == b' ')
        && essence.split_once('/').is_some_and(|(kind, subtype)| {
            !kind.is_empty()
                && !subtype.is_empty()
                && !subtype.contains('/')
                && kind
                    .bytes()
                    .chain(subtype.bytes())
                    .all(|b| b.is_ascii_alphanumeric() || b"!#$&^_.+-".contains(&b))
        })
}
fn request_id() -> Result<String, AppClientError> {
    let mut bytes = [0u8; 16];
    getrandom::fill(&mut bytes).map_err(|_| AppClientError::Unavailable)?;
    Ok(bytes.iter().map(|b| format!("{b:02x}")).collect())
}
fn portable_descriptor_path(bin: &Path) -> Option<PathBuf> {
    let name = if crate::edition::MINI {
        "__mini_data_directory"
    } else {
        "__data_directory"
    };
    let mut marker = String::new();
    fs::File::open(bin.join(name))
        .ok()?
        .take(32_769)
        .read_to_string(&mut marker)
        .ok()?;
    if marker.len() > 32_768 || marker.contains('\0') {
        return None;
    }
    let value = marker.trim_start_matches('\u{feff}').trim();
    if value.is_empty() {
        return None;
    }
    let path = bin
        .join(value)
        .join(".snow-shot-device-state/mcp")
        .join(format!("{}.json", crate::edition::MCP_NAME));
    path.is_file().then_some(path)
}

fn system_descriptor_path() -> PathBuf {
    if cfg!(windows) {
        std::env::var_os("LOCALAPPDATA")
            .map(PathBuf::from)
            .unwrap_or_default()
            .join(format!(
                "{}/mcp/{}.json",
                crate::edition::REGISTRY_NAME,
                crate::edition::MCP_NAME
            ))
    } else if cfg!(target_os = "macos") {
        std::env::var_os("HOME")
            .map(PathBuf::from)
            .unwrap_or_default()
            .join(format!(
                "Library/Application Support/{}/mcp/{}.json",
                crate::edition::REGISTRY_NAME,
                crate::edition::MCP_NAME
            ))
    } else {
        std::env::var_os("XDG_DATA_HOME")
            .map(PathBuf::from)
            .unwrap_or_else(|| {
                std::env::var_os("HOME")
                    .map(PathBuf::from)
                    .unwrap_or_default()
                    .join(".local/share")
            })
            .join(format!(
                "{}/mcp/{}.json",
                crate::edition::REGISTRY_NAME,
                crate::edition::MCP_NAME
            ))
    }
}

fn packaged_descriptor_path(local: PathBuf, family: &str) -> PathBuf {
    if !local.is_absolute() {
        return PathBuf::new();
    }
    local
        .join("Packages")
        .join(family)
        .join("LocalState/mcp/snow-shot-mcp.json")
}

fn package_family_name() -> Option<String> {
    #[cfg(windows)]
    {
        #[link(name = "kernel32")]
        unsafe extern "system" {
            fn GetCurrentPackageFamilyName(length: *mut u32, name: *mut u16) -> i32;
        }
        let mut length = 0u32;
        // The first call queries the required UTF-16 buffer, including its terminator.
        if unsafe { GetCurrentPackageFamilyName(&mut length, std::ptr::null_mut()) } == 122
            && length > 1
        {
            let mut name = vec![0u16; length as usize];
            if unsafe { GetCurrentPackageFamilyName(&mut length, name.as_mut_ptr()) } == 0 {
                return String::from_utf16(&name[..length as usize - 1]).ok();
            }
        }
    }
    cfg!(feature = "store").then(|| "SnowApps.SnowShot_3pp9w6ncw7bs0".to_owned())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::wire::{read_frame, write_frame};
    use interprocess::local_socket::{ListenerOptions, Stream};
    use serde_json::json;
    #[test]
    fn portable_discovery_is_read_only_and_follows_publication() {
        let bin = std::env::temp_dir().join(format!("mcp-storage-{}", request_id().unwrap()));
        fs::create_dir(&bin).unwrap();
        assert!(portable_descriptor_path(&bin).is_none());
        let marker = bin.join(if crate::edition::MINI {
            "__mini_data_directory"
        } else {
            "__data_directory"
        });
        fs::write(&marker, "\u{feff}portable\n").unwrap();
        assert!(portable_descriptor_path(&bin).is_none());
        assert!(!bin.join("portable").exists());
        let path = bin
            .join("portable/.snow-shot-device-state/mcp")
            .join(format!("{}.json", crate::edition::MCP_NAME));
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(&path, b"{}").unwrap();
        assert_eq!(portable_descriptor_path(&bin), Some(path.clone()));
        fs::write(&marker, bin.join("portable").to_string_lossy().as_bytes()).unwrap();
        assert_eq!(portable_descriptor_path(&bin), Some(path.clone()));
        fs::write(&marker, format!("portable{}", " ".repeat(32_768))).unwrap();
        assert!(portable_descriptor_path(&bin).is_none());
        for invalid in [b"portable\0other".as_slice(), b"\xff"] {
            fs::write(&marker, invalid).unwrap();
            assert!(portable_descriptor_path(&bin).is_none());
        }
        fs::write(&marker, b"portable").unwrap();
        fs::remove_file(&path).unwrap();
        assert!(portable_descriptor_path(&bin).is_none());
        fs::remove_dir_all(bin).unwrap();
    }

    #[test]
    fn store_descriptor_is_stable_and_separate_from_desktop() {
        let local = std::env::temp_dir().join("snow-shot-store-descriptor-test");
        assert!(local.is_absolute());
        let family = "SnowApps.SnowShot_3pp9w6ncw7bs0";
        let path = packaged_descriptor_path(local.clone(), family);
        assert_eq!(
            path,
            local
                .join("Packages")
                .join(family)
                .join("LocalState/mcp/snow-shot-mcp.json")
        );
        assert_ne!(path, local.join("SnowShot/mcp/snow-shot-mcp.json"));
        assert_ne!(
            path,
            packaged_descriptor_path(local, "Other.Package_family")
        );
        assert!(!path.to_string_lossy().contains("WindowsApps"));
    }
    #[test]
    fn store_descriptor_rejects_missing_or_relative_local_data() {
        for local in [PathBuf::new(), PathBuf::from("local-data")] {
            assert!(
                packaged_descriptor_path(local, "SnowApps.SnowShot_family")
                    .as_os_str()
                    .is_empty()
            );
        }
        #[cfg(windows)]
        for local in [
            PathBuf::from(r"\local-data"),
            PathBuf::from(r"C:local-data"),
        ] {
            assert!(
                packaged_descriptor_path(local, "SnowApps.SnowShot_family")
                    .as_os_str()
                    .is_empty()
            );
        }
    }
    fn response(request: &AppRequest) -> AppResponse {
        AppResponse {
            protocol: PROTOCOL.into(),
            request_id: request.request_id.clone(),
            ok: true,
            session_id: request.session_id.clone(),
            revision: Some(1),
            result: json!({"protocol":PROTOCOL}),
            error: None,
            attachment_mime: None,
            attachment_length: 0,
        }
    }
    fn fixture(
        handler: impl FnOnce(Stream) + Send + 'static,
    ) -> (AppClient, std::thread::JoinHandle<()>, PathBuf) {
        let id = request_id().unwrap();
        let generation = format!(
            "{}-{}-{}-{}-{}",
            &id[..8],
            &id[8..12],
            &id[12..16],
            &id[16..20],
            &id[20..]
        );
        #[cfg(target_os = "macos")]
        let directory = PathBuf::from(format!(
            "/tmp/{}-{generation}-{}",
            crate::edition::MCP_NAME,
            &id[..6]
        ));
        #[cfg(not(target_os = "macos"))]
        let directory = std::env::temp_dir().join(format!("snow-shot-mcp-test-{id}"));
        #[cfg(unix)]
        {
            use std::os::unix::fs::DirBuilderExt;
            fs::DirBuilder::new()
                .mode(0o700)
                .create(&directory)
                .unwrap();
        }
        #[cfg(not(unix))]
        fs::create_dir(&directory).unwrap();
        #[cfg(windows)]
        let socket = format!("{}-{id}", crate::edition::MCP_NAME);
        #[cfg(unix)]
        let socket = directory.join("socket").to_string_lossy().into_owned();
        let name = if cfg!(windows) {
            socket.as_str().to_ns_name::<GenericNamespaced>()
        } else {
            socket.as_str().to_fs_name::<GenericFilePath>()
        }
        .unwrap();
        let listener = ListenerOptions::new().name(name).create_sync().unwrap();
        let descriptor = Descriptor {
            product: Some(crate::edition::PRODUCT.to_owned()),
            protocol: PROTOCOL.into(),
            socket,
            token: "a".repeat(64),
            pid: std::process::id(),
            generation,
            max_frame_bytes: MAX_FRAME_BYTES,
        };
        let path = directory.join("snow-shot-mcp.json");
        fs::write(&path, serde_json::to_vec(&descriptor).unwrap()).unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            fs::set_permissions(&path, fs::Permissions::from_mode(0o600)).unwrap();
        }
        let client = AppClient {
            descriptor_path: Some(path),
            connection: Arc::new(AsyncMutex::new(None)),
            timeout: Duration::from_millis(250),
            launch_enabled: false,
            launch_attempted: Arc::new(AsyncMutex::new(false)),
            events: broadcast::channel(128).0,
        };
        let thread = std::thread::spawn(move || {
            let mut stream = listener.accept().unwrap();
            let frame = read_frame(&mut stream).unwrap().unwrap();
            let hello: AppRequest = serde_json::from_slice(&frame.json).unwrap();
            assert_eq!(hello.method, "handshake");
            assert_eq!(hello.params["token"], "a".repeat(64));
            write_frame(&mut stream, &response(&hello), &[]).unwrap();
            handler(stream);
        });
        (client, thread, directory)
    }
    fn request(stream: &mut Stream) -> AppRequest {
        serde_json::from_slice(&read_frame(stream).unwrap().unwrap().json).unwrap()
    }
    #[tokio::test]
    async fn persistent_connection_preserves_ids_and_does_not_replay_mutations() {
        let (client, thread, dir) = fixture(|mut stream| {
            let one = request(&mut stream);
            assert_eq!(one.method, "snow_shot_screenshot_begin");
            write_frame(&mut stream, &response(&one), &[]).unwrap();
            let two = request(&mut stream);
            assert_eq!(two.method, "snow_shot_screenshot_set_selection");
            assert_ne!(one.request_id, two.request_id);
            assert!(!two.idempotency_key.is_empty());
            // Close after accepting a mutation. The client must surface the ambiguous outcome.
        });
        assert!(
            client
                .request(
                    "snow_shot_screenshot_begin",
                    None,
                    None,
                    json!({}),
                    CancellationToken::new()
                )
                .await
                .is_ok()
        );
        assert!(matches!(
            client
                .request(
                    "snow_shot_screenshot_set_selection",
                    Some("session".into()),
                    Some(1),
                    json!({}),
                    CancellationToken::new()
                )
                .await,
            Err(AppClientError::Disconnected)
        ));
        tokio::task::spawn_blocking(move || thread.join().unwrap())
            .await
            .unwrap();
        drop(client);
        fs::remove_dir_all(dir).unwrap();
    }
    #[tokio::test]
    async fn status_and_cancel_capacity_survive_work_saturation() {
        let (filled_tx, filled_rx) = oneshot::channel();
        let (mut client, thread, dir) = fixture(move |mut stream| {
            let work: Vec<_> = (0..8).map(|_| request(&mut stream)).collect();
            filled_tx.send(()).unwrap();
            let status = request(&mut stream);
            assert_eq!(status.method, "snow_shot_mcp_status");
            write_frame(&mut stream, &response(&status), &[]).unwrap();
            let cancel = request(&mut stream);
            assert_eq!(cancel.method, "snow_shot_screenshot_cancel");
            write_frame(&mut stream, &response(&cancel), &[]).unwrap();
            for item in work {
                write_frame(&mut stream, &response(&item), &[]).unwrap();
            }
        });
        client.timeout = Duration::from_secs(5);
        let mut workers = Vec::new();
        for _ in 0..8 {
            let client = client.clone();
            workers.push(tokio::spawn(async move {
                client
                    .request(
                        "snow_shot_screenshot_render",
                        Some("s".into()),
                        Some(1),
                        json!({}),
                        CancellationToken::new(),
                    )
                    .await
            }));
        }
        filled_rx.await.unwrap();
        assert!(matches!(
            client
                .request(
                    "snow_shot_screenshot_render",
                    Some("s".into()),
                    Some(1),
                    json!({}),
                    CancellationToken::new()
                )
                .await,
            Err(AppClientError::QueueFull)
        ));
        for method in ["snow_shot_mcp_status", "snow_shot_screenshot_cancel"] {
            assert!(
                client
                    .request(method, None, None, json!({}), CancellationToken::new())
                    .await
                    .is_ok()
            );
        }
        for worker in workers {
            assert!(worker.await.unwrap().is_ok());
        }
        tokio::task::spawn_blocking(move || thread.join().unwrap())
            .await
            .unwrap();
        drop(client);
        fs::remove_dir_all(dir).unwrap();
    }
    #[tokio::test]
    async fn stale_portable_descriptor_does_not_hide_the_live_system_endpoint() {
        for malformed in [false, true] {
            let (client, server, dir) = fixture(|_| {});
            let system = client.descriptor_path.as_ref().unwrap();
            let stale = dir.join("stale.json");
            fs::copy(system, &stale).unwrap();
            if malformed {
                fs::write(&stale, b"{}").unwrap();
            } else {
                let mut descriptor: Descriptor =
                    serde_json::from_slice(&fs::read(&stale).unwrap()).unwrap();
                #[cfg(windows)]
                {
                    descriptor.socket =
                        format!("{}-{}", crate::edition::MCP_NAME, request_id().unwrap());
                }
                #[cfg(unix)]
                {
                    descriptor.socket = dir.join("absent").to_string_lossy().into_owned();
                }
                fs::write(&stale, serde_json::to_vec(&descriptor).unwrap()).unwrap();
            }
            let error = client.connect_at(&stale).await.err().unwrap();
            assert_eq!(
                error.code(),
                if malformed || cfg!(target_os = "macos") {
                    "invalid_descriptor"
                } else {
                    "unavailable"
                }
            );
            let connection = client
                .connect_standalone(Some(&stale), system)
                .await
                .unwrap();
            drop(connection);
            server.join().unwrap();
            fs::remove_dir_all(dir).unwrap();
        }
    }

    #[tokio::test]
    async fn oversized_request_fails_before_discovery_or_connection() {
        let mut client = AppClient::new();
        client.descriptor_path =
            Some(std::env::temp_dir().join(format!("absent-{}", request_id().unwrap())));
        assert!(matches!(
            client
                .request(
                    "snow_shot_settings_update",
                    None,
                    Some(1),
                    json!({"values":{"text":"x".repeat(crate::wire::MAX_REQUEST_JSON_BYTES)}}),
                    CancellationToken::new()
                )
                .await,
            Err(AppClientError::RequestTooLarge)
        ));
    }
    #[tokio::test]
    async fn events_interleave_with_responses_and_cancel_requests() {
        let (client, thread, dir) = fixture(|mut stream| {
            let pending = request(&mut stream);
            assert_eq!(pending.method, "snow_shot_document_render");
            write_frame(&mut stream,&json!({"protocol":PROTOCOL,"kind":"event","event":"resource_changed","uri":"snow-shot://documents/one","attachment_length":0}),&[]).unwrap();
            let mut canceled = false;
            for _ in 0..2 {
                let control = request(&mut stream);
                if control.method == "snow_shot_request_cancel" {
                    assert_eq!(control.params["request_id"], pending.request_id);
                    canceled = true;
                    write_frame(&mut stream, &response(&pending), &[]).unwrap();
                } else {
                    assert_eq!(control.method, "snow_shot_mcp_status");
                }
                write_frame(&mut stream, &response(&control), &[]).unwrap();
            }
            assert!(canceled);
        });
        let mut events = client.subscribe_events();
        assert!(matches!(
            client
                .request(
                    "snow_shot_document_render",
                    None,
                    Some(1),
                    json!({"document_id":"one"}),
                    CancellationToken::new()
                )
                .await,
            Err(AppClientError::Timeout)
        ));
        assert_eq!(
            events.recv().await.unwrap().uri,
            "snow-shot://documents/one"
        );
        assert!(
            client
                .request(
                    "snow_shot_mcp_status",
                    None,
                    None,
                    json!({}),
                    CancellationToken::new()
                )
                .await
                .is_ok()
        );
        tokio::task::spawn_blocking(move || thread.join().unwrap())
            .await
            .unwrap();
        drop(client);
        fs::remove_dir_all(dir).unwrap();
    }
    #[tokio::test]
    async fn timeout_propagates_request_cancellation() {
        let (client, thread, dir) = fixture(|mut stream| {
            let pending = request(&mut stream);
            let cancel = request(&mut stream);
            assert_eq!(cancel.method, "snow_shot_request_cancel");
            assert_eq!(cancel.params["request_id"], pending.request_id);
        });
        assert!(matches!(
            client
                .request(
                    "snow_shot_screenshot_render",
                    Some("session".into()),
                    Some(1),
                    json!({}),
                    CancellationToken::new()
                )
                .await,
            Err(AppClientError::Timeout)
        ));
        tokio::task::spawn_blocking(move || thread.join().unwrap())
            .await
            .unwrap();
        drop(client);
        fs::remove_dir_all(dir).unwrap();
    }
    #[cfg(target_os = "macos")]
    #[test]
    fn socket_directory_rejects_insecure_or_mismatched_endpoints() {
        use std::os::unix::fs::{DirBuilderExt, MetadataExt, PermissionsExt, symlink};
        let id = request_id().unwrap();
        let generation = format!(
            "{}-{}-{}-{}-{}",
            &id[..8],
            &id[8..12],
            &id[12..16],
            &id[16..20],
            &id[20..]
        );
        let directory = PathBuf::from(format!(
            "/tmp/{}-{generation}-ABC123",
            crate::edition::MCP_NAME
        ));
        fs::DirBuilder::new()
            .mode(0o700)
            .create(&directory)
            .unwrap();
        let uid = fs::metadata(&directory).unwrap().uid();
        let mut d = Descriptor {
            product: Some(crate::edition::PRODUCT.to_owned()),
            protocol: PROTOCOL.into(),
            socket: directory.join("socket").to_string_lossy().into_owned(),
            token: "f".repeat(64),
            pid: std::process::id(),
            generation: generation.clone(),
            max_frame_bytes: MAX_FRAME_BYTES,
        };
        assert!(validate_descriptor(&d).is_ok());
        assert!(validate_socket_directory(&d, uid).is_ok());
        assert!(validate_socket_directory(&d, uid.wrapping_add(1)).is_err());
        fs::set_permissions(&directory, fs::Permissions::from_mode(0o755)).unwrap();
        assert!(validate_socket_directory(&d, uid).is_err());
        fs::set_permissions(&directory, fs::Permissions::from_mode(0o700)).unwrap();
        d.generation = "00000000-0000-4000-8000-000000000000".into();
        assert!(validate_socket_directory(&d, uid).is_err());
        d.generation = generation;
        d.socket = directory
            .join("wrong-socket")
            .to_string_lossy()
            .into_owned();
        assert!(validate_socket_directory(&d, uid).is_err());
        d.socket = directory.join("socket").to_string_lossy().into_owned();
        for invalid in [
            format!("/tmp/snow-shot-mcp-{}-ABC12/socket", d.generation),
            format!("/tmp/snow-shot-mcp-{}-ABC12_/socket", d.generation),
            format!("/var/tmp/snow-shot-mcp-{}-ABC123/socket", d.generation),
        ] {
            d.socket = invalid;
            assert!(validate_socket_directory(&d, uid).is_err());
        }
        d.socket = directory.join("socket").to_string_lossy().into_owned();
        fs::remove_dir(&directory).unwrap();
        // A regular file and a directory symlink are both invalid endpoints.
        fs::write(&directory, []).unwrap();
        assert!(validate_socket_directory(&d, uid).is_err());
        fs::remove_file(&directory).unwrap();
        let target = std::env::temp_dir();
        symlink(target, &directory).unwrap();
        assert!(validate_socket_directory(&d, uid).is_err());
        fs::remove_file(&directory).unwrap();
        assert!(validate_socket_directory(&d, uid).is_err());
    }

    #[test]
    fn descriptor_and_protocol_reject_invalid_values() {
        assert!(valid_mime("application/json"));
        assert!(valid_mime("text/plain; charset=\"utf-8\""));
        for invalid in [
            "image",
            "text/",
            "/json",
            "a/b/c",
            "text/plain\r\nInjected:yes",
        ] {
            assert!(!valid_mime(invalid));
        }
        let mut d = Descriptor {
            product: Some(crate::edition::PRODUCT.to_owned()),
            protocol: PROTOCOL.into(),
            socket: format!("{}-test", crate::edition::MCP_NAME),
            token: "f".repeat(64),
            pid: 1,
            generation: "11111111-1111-4111-8111-111111111111".into(),
            max_frame_bytes: MAX_FRAME_BYTES,
        };
        assert!(validate_descriptor(&d).is_ok());
        let own_product = d.product.clone();
        d.product = Some(
            if crate::edition::MINI {
                "snow-shot"
            } else {
                "snow-shot-mini"
            }
            .to_owned(),
        );
        assert!(validate_descriptor(&d).is_err());
        d.product = None;
        assert_eq!(validate_descriptor(&d).is_ok(), !crate::edition::MINI);
        d.product = own_product;
        d.token = "short".into();
        assert!(validate_descriptor(&d).is_err());
        let request = AppRequest {
            protocol: PROTOCOL.into(),
            request_id: "id".into(),
            method: "status".into(),
            session_id: None,
            expected_revision: None,
            idempotency_key: String::new(),
            params: json!({}),
        };
        let mut r = response(&request);
        assert!(validate_response(&r, "other", 0).is_err());
        r.protocol = "future".into();
        assert!(validate_response(&r, "id", 0).is_err());
    }
}
