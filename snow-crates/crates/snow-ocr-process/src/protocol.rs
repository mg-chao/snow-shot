use std::io::{self, Read, Write};
use std::sync::Mutex;

pub const MAGIC: [u8; 4] = *b"SOCR";
pub const VERSION: u16 = 8;
pub const MAX_FRAME: usize = 1024 * 1024;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u16)]
pub enum Kind {
    Hello = 1,
    Ready = 2,
    Submit = 3,
    Cancel = 4,
    Complete = 5,
    Shutdown = 6,
    ShutdownAck = 7,
    PrepareSession = 8,
    SessionReady = 9,
    ReleaseSession = 10,
    SessionReleased = 11,
    AttachBuffer = 12,
    BufferAttached = 13,
    Recognize = 14,
    ImageConsumed = 15,
    DetachBuffer = 16,
    BufferDetached = 17,
    DiscardImage = 18,
    ConfigureAcceleration = 19,
    AccelerationReady = 20,
    GroupParagraphs = 21,
    ParagraphsComplete = 22,
    ExecutionStarted = 23,
}

impl TryFrom<u16> for Kind {
    type Error = io::Error;
    fn try_from(value: u16) -> io::Result<Self> {
        match value {
            1 => Ok(Self::Hello),
            2 => Ok(Self::Ready),
            3 => Ok(Self::Submit),
            4 => Ok(Self::Cancel),
            5 => Ok(Self::Complete),
            6 => Ok(Self::Shutdown),
            7 => Ok(Self::ShutdownAck),
            8 => Ok(Self::PrepareSession),
            9 => Ok(Self::SessionReady),
            10 => Ok(Self::ReleaseSession),
            11 => Ok(Self::SessionReleased),
            12 => Ok(Self::AttachBuffer),
            13 => Ok(Self::BufferAttached),
            14 => Ok(Self::Recognize),
            15 => Ok(Self::ImageConsumed),
            16 => Ok(Self::DetachBuffer),
            17 => Ok(Self::BufferDetached),
            18 => Ok(Self::DiscardImage),
            19 => Ok(Self::ConfigureAcceleration),
            20 => Ok(Self::AccelerationReady),
            21 => Ok(Self::GroupParagraphs),
            22 => Ok(Self::ParagraphsComplete),
            23 => Ok(Self::ExecutionStarted),
            _ => Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "unknown OCR protocol message",
            )),
        }
    }
}

#[derive(Debug)]
pub struct Frame {
    pub kind: Kind,
    pub request_id: u64,
    pub payload: Vec<u8>,
}

pub fn read_frame<R: Read>(reader: &mut R) -> io::Result<Frame> {
    let mut header = [0_u8; 20];
    reader.read_exact(&mut header)?;
    if header[..4] != MAGIC {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "invalid OCR protocol magic",
        ));
    }
    let version = u16::from_le_bytes([header[4], header[5]]);
    if version != VERSION {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "unsupported OCR protocol version",
        ));
    }
    let kind = Kind::try_from(u16::from_le_bytes([header[6], header[7]]))?;
    let request_id = u64::from_le_bytes(header[8..16].try_into().unwrap());
    let length = u32::from_le_bytes(header[16..20].try_into().unwrap()) as usize;
    if length > MAX_FRAME {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "OCR protocol frame is too large",
        ));
    }
    let mut payload = vec![0_u8; length];
    reader.read_exact(&mut payload)?;
    Ok(Frame {
        kind,
        request_id,
        payload,
    })
}

// The command and inference threads share stdout. Lock through the flush so even a
// large completion cannot be interleaved with an execution notification.
pub struct Replies<W>(Mutex<W>);

impl<W: Write> Replies<W> {
    pub fn new(writer: W) -> Self {
        Self(Mutex::new(writer))
    }

    pub fn send(&self, kind: Kind, id: u64, payload: &[u8]) -> io::Result<()> {
        let mut writer = self
            .0
            .lock()
            .map_err(|_| io::Error::other("OCR output poisoned"))?;
        write_frame(&mut *writer, kind, id, payload)
    }

    pub fn execution_started(&self, command: Kind, id: u64, gpu: bool) -> io::Result<()> {
        let [lo, hi] = (command as u16).to_le_bytes();
        self.send(Kind::ExecutionStarted, id, &[lo, hi, u8::from(gpu)])
    }
}

fn write_frame<W: Write>(
    writer: &mut W,
    kind: Kind,
    request_id: u64,
    payload: &[u8],
) -> io::Result<()> {
    if payload.len() > MAX_FRAME {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            "OCR protocol payload is too large",
        ));
    }
    let mut header = [0_u8; 20];
    header[..4].copy_from_slice(&MAGIC);
    header[4..6].copy_from_slice(&VERSION.to_le_bytes());
    header[6..8].copy_from_slice(&(kind as u16).to_le_bytes());
    header[8..16].copy_from_slice(&request_id.to_le_bytes());
    header[16..20].copy_from_slice(&(payload.len() as u32).to_le_bytes());
    writer.write_all(&header)?;
    writer.write_all(payload)?;
    writer.flush()
}

pub struct Decoder<'a> {
    data: &'a [u8],
    offset: usize,
}

impl<'a> Decoder<'a> {
    pub fn new(data: &'a [u8]) -> Self {
        Self { data, offset: 0 }
    }
    fn take(&mut self, count: usize) -> io::Result<&'a [u8]> {
        let end = self
            .offset
            .checked_add(count)
            .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidData, "payload overflow"))?;
        if end > self.data.len() {
            return Err(io::Error::new(
                io::ErrorKind::UnexpectedEof,
                "truncated OCR payload",
            ));
        }
        let value = &self.data[self.offset..end];
        self.offset = end;
        Ok(value)
    }
    pub fn u8(&mut self) -> io::Result<u8> {
        Ok(self.take(1)?[0])
    }
    pub fn u32(&mut self) -> io::Result<u32> {
        Ok(u32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    pub fn u64(&mut self) -> io::Result<u64> {
        Ok(u64::from_le_bytes(self.take(8)?.try_into().unwrap()))
    }
    pub fn f32(&mut self) -> io::Result<f32> {
        Ok(f32::from_le_bytes(self.take(4)?.try_into().unwrap()))
    }
    pub fn string(&mut self) -> io::Result<&'a str> {
        let length = self.u32()? as usize;
        std::str::from_utf8(self.take(length)?).map_err(|_| {
            io::Error::new(
                io::ErrorKind::InvalidData,
                "OCR payload string is not UTF-8",
            )
        })
    }
    pub fn done(&self) -> bool {
        self.offset == self.data.len()
    }
}

pub fn put_u8(out: &mut Vec<u8>, value: u8) {
    out.push(value);
}
pub fn put_u32(out: &mut Vec<u8>, value: u32) {
    out.extend_from_slice(&value.to_le_bytes());
}
pub fn put_f32(out: &mut Vec<u8>, value: f32) {
    out.extend_from_slice(&value.to_le_bytes());
}
pub fn put_string(out: &mut Vec<u8>, value: &str) {
    put_u32(out, value.len() as u32);
    out.extend_from_slice(value.as_bytes());
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Cursor;

    #[test]
    fn decoder_borrows_strings_from_the_request() {
        let mut payload = Vec::new();
        put_string(&mut payload, "recognizer.onnx");
        let mut decoder = Decoder::new(&payload);
        let path = decoder.string().unwrap();
        assert!(decoder.done());
        assert_eq!(path, "recognizer.onnx");
        assert_eq!(path.as_ptr(), payload[4..].as_ptr());
    }

    #[test]
    fn frame_round_trip() {
        let mut encoded = Vec::new();
        write_frame(&mut encoded, Kind::Submit, 42, b"payload").unwrap();
        let decoded = read_frame(&mut Cursor::new(encoded)).unwrap();
        assert_eq!(decoded.kind, Kind::Submit);
        assert_eq!(decoded.request_id, 42);
        assert_eq!(decoded.payload, b"payload");
    }

    #[test]
    fn execution_notification_is_flushed_with_its_command_and_full_token() {
        let replies = Replies::new(io::BufWriter::new(Vec::new()));
        let id = u64::MAX - 1;
        for (command, gpu) in [
            (Kind::PrepareSession, true),
            (Kind::Recognize, true),
            (Kind::Recognize, false),
            (Kind::GroupParagraphs, true),
        ] {
            replies.execution_started(command, id, gpu).unwrap();
            let mut writer = replies.0.lock().unwrap();
            let bytes = std::mem::take(writer.get_mut());
            let mut stream = Cursor::new(&bytes);
            let frame = read_frame(&mut stream).unwrap();
            assert_eq!(frame.kind, Kind::ExecutionStarted);
            assert_eq!(frame.request_id, id);
            assert_eq!(frame.payload, [command as u8, 0, u8::from(gpu)]);
            assert_eq!(stream.position() as usize, bytes.len());
        }
    }

    #[test]
    fn invalid_magic_and_version_are_rejected() {
        let mut header = [0_u8; 20];
        header[4..6].copy_from_slice(&VERSION.to_le_bytes());
        header[6..8].copy_from_slice(&(Kind::Ready as u16).to_le_bytes());
        assert!(read_frame(&mut Cursor::new(header)).is_err());

        header[..4].copy_from_slice(&MAGIC);
        header[4..6].copy_from_slice(&(VERSION - 1).to_le_bytes());
        assert!(read_frame(&mut Cursor::new(header)).is_err());
        header[4..6].copy_from_slice(&(VERSION + 1).to_le_bytes());
        assert!(read_frame(&mut Cursor::new(header)).is_err());
    }

    #[test]
    fn oversized_and_truncated_frames_are_rejected() {
        let oversized = vec![0_u8; MAX_FRAME + 1];
        assert!(write_frame(&mut Vec::new(), Kind::Submit, 0, &oversized).is_err());

        let mut truncated = Vec::new();
        truncated.extend_from_slice(&MAGIC);
        truncated.extend_from_slice(&VERSION.to_le_bytes());
        truncated.extend_from_slice(&(Kind::Ready as u16).to_le_bytes());
        truncated.extend_from_slice(&0_u64.to_le_bytes());
        truncated.extend_from_slice(&4_u32.to_le_bytes());
        truncated.extend_from_slice(&[1, 2]);
        assert!(read_frame(&mut Cursor::new(truncated)).is_err());
    }

    #[test]
    fn decoder_rejects_trailing_and_invalid_utf8() {
        let mut payload = Vec::new();
        put_u32(&mut payload, 1);
        payload.push(0xff);
        let mut decoder = Decoder::new(&payload);
        assert!(decoder.string().is_err());
        let mut decoder = Decoder::new(&[1_u8]);
        assert!(!decoder.done());
        assert!(decoder.u32().is_err());
    }
}
