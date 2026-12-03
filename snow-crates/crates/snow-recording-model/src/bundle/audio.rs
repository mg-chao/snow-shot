//! Seekable lossless PCM assets. Raw version-2 and version-3 assets use the same reader.
use std::fs::File;
use std::io::{self, BufReader, Read, Seek, SeekFrom, Write};
use std::path::Path;

use super::{BundleAssetKind, BundleAssetRecord};

const HEADER_BYTES: u64 = 12;
const MIN_BLOCK_BYTES: u32 = 16 * 1024;
const MAX_BLOCK_BYTES: u32 = 256 * 1024;
const READ_BUFFER_BYTES: usize = 64 * 1024;
const INDEX_PAGE_BLOCKS: u64 = 512;
const PACKED_BLOCK_BYTES: u32 = 64 * 1024;
const COMPRESSION_LEVEL: i32 = 1;

pub(super) fn write_packed_audio(
    path: &Path,
    output: &mut (impl Write + Seek),
) -> io::Result<Option<u64>> {
    let mut input = File::open(path)?;
    let length = input.metadata()?.len();
    pack_audio(&mut input, length, output)
}

fn pack_audio(
    input: &mut impl Read,
    length: u64,
    output: &mut (impl Write + Seek),
) -> io::Result<Option<u64>> {
    if length < u64::from(MIN_BLOCK_BYTES) {
        return Ok(None);
    }
    let block_bytes = PACKED_BLOCK_BYTES;
    let origin = output.stream_position()?;
    let blocks = length.div_ceil(u64::from(block_bytes));
    let index_bytes = HEADER_BYTES + (blocks + 1) * 8;
    let header_end = origin.checked_add(index_bytes).ok_or_else(invalid_layout)?;
    // Write the payload first, then fill its index with offsets relative to the payload.
    output.seek(SeekFrom::Start(header_end))?;
    let mut compressor = zstd::bulk::Compressor::new(COMPRESSION_LEVEL)?;
    let mut raw = vec![0; block_bytes as usize];
    let mut compressed = Vec::with_capacity(zstd::zstd_safe::compress_bound(raw.len()));
    let mut offsets = Vec::new();
    offsets.push(0u64);
    let mut stored = 0u64;
    for block in 0..blocks {
        let size = (length - block * u64::from(block_bytes)).min(u64::from(block_bytes)) as usize;
        let raw = &mut raw[..size];
        input.read_exact(raw)?;
        compressor.compress_to_buffer(raw, &mut compressed)?;
        let payload = if compressed.len() < raw.len() {
            &compressed[..]
        } else {
            raw
        };
        let next_stored = stored + payload.len() as u64;
        // Stop before the trial would use as much space as the raw track.
        if index_bytes >= length - next_stored {
            output.seek(SeekFrom::Start(origin))?;
            return Ok(None);
        }
        output.write_all(payload)?;
        stored = next_stored;
        offsets.push(stored);
    }
    output.seek(SeekFrom::Start(origin))?;
    output.write_all(&length.to_le_bytes())?;
    output.write_all(&block_bytes.to_le_bytes())?;
    for offset in offsets {
        output.write_all(&offset.to_le_bytes())?;
    }
    let end = header_end.checked_add(stored).ok_or_else(invalid_layout)?;
    output.seek(SeekFrom::Start(end))?;
    Ok(Some(index_bytes + stored))
}

fn invalid_layout() -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, "invalid packed recording audio")
}

/// Exposes uncompressed PCM bytes and keeps at most one decoded block per track.
#[derive(Debug)]
pub struct BundleAudioReader {
    file: BufReader<File>,
    origin: u64,
    length: u64,
    position: Option<u64>,
    packed: Option<PackedAudio>,
}

#[derive(Debug)]
struct PackedAudio {
    block_bytes: u64,
    data_offset: u64,
    data_len: u64,
    index_page_start: Option<u64>,
    index_offsets: Vec<[u8; 8]>,
    payload_position: Option<u64>,
    cached_block: Option<u64>,
    decoded: Vec<u8>,
    encoded: Vec<u8>,
}

impl BundleAudioReader {
    pub fn open(path: &Path, asset: &BundleAssetRecord) -> io::Result<Self> {
        let mut file = BufReader::with_capacity(READ_BUFFER_BYTES, File::open(path)?);
        let file_len = file.get_ref().metadata()?.len();
        if asset
            .offset
            .checked_add(asset.len)
            .is_none_or(|end| end > file_len)
            || !matches!(
                asset.kind,
                BundleAssetKind::AudioTrack | BundleAssetKind::PackedAudioTrack
            )
        {
            return Err(invalid_layout());
        }
        file.seek(SeekFrom::Start(asset.offset))?;
        let (length, packed) = if asset.kind == BundleAssetKind::PackedAudioTrack {
            let (length, packed) = PackedAudio::open(&mut file, asset.len)?;
            (length, Some(packed))
        } else {
            (asset.len, None)
        };
        Ok(Self {
            file,
            origin: asset.offset,
            length,
            position: Some(0),
            packed,
        })
    }

    pub fn len(&self) -> u64 {
        self.length
    }

    pub fn is_empty(&self) -> bool {
        self.length == 0
    }

    pub fn read_exact_at(&mut self, offset: u64, mut dest: &mut [u8]) -> io::Result<()> {
        if offset > self.length || dest.len() as u64 > self.length - offset {
            return Err(io::ErrorKind::UnexpectedEof.into());
        }
        let Some(packed) = &mut self.packed else {
            if self.position.take() != Some(offset) {
                self.file.seek(SeekFrom::Start(self.origin + offset))?;
            }
            self.file.read_exact(dest)?;
            self.position = Some(offset + dest.len() as u64);
            return Ok(());
        };
        let mut position = offset;
        while !dest.is_empty() {
            let block = position / packed.block_bytes;
            let block_start = block * packed.block_bytes;
            let block_len = (self.length - block_start).min(packed.block_bytes);
            packed.load(&mut self.file, self.origin, block, block_len)?;
            let within_block = (position - block_start) as usize;
            let count = dest.len().min(packed.decoded.len() - within_block);
            let (out, remaining) = dest.split_at_mut(count);
            out.copy_from_slice(&packed.decoded[within_block..within_block + count]);
            dest = remaining;
            position += count as u64;
        }
        Ok(())
    }
}

impl PackedAudio {
    fn open(file: &mut impl Read, stored_len: u64) -> io::Result<(u64, Self)> {
        if stored_len < HEADER_BYTES {
            return Err(invalid_layout());
        }
        let mut block = [0; 4];
        let length = read_u64(file)?;
        file.read_exact(&mut block)?;
        let block = u32::from_le_bytes(block);
        if length == 0
            || !block.is_power_of_two()
            || !(MIN_BLOCK_BYTES..=MAX_BLOCK_BYTES).contains(&block)
        {
            return Err(invalid_layout());
        }
        let block_bytes = u64::from(block);
        let data_offset = HEADER_BYTES + (length.div_ceil(block_bytes) + 1) * 8;
        let data_len = stored_len
            .checked_sub(data_offset)
            .ok_or_else(invalid_layout)?;
        if data_len == 0 {
            return Err(invalid_layout());
        }
        Ok((
            length,
            Self {
                block_bytes,
                data_offset,
                data_len,
                index_page_start: None,
                index_offsets: Vec::new(),
                payload_position: None,
                cached_block: None,
                decoded: Vec::with_capacity(block as usize),
                encoded: Vec::new(),
            },
        ))
    }

    fn block_offsets(
        &mut self,
        file: &mut (impl Read + Seek),
        origin: u64,
        block: u64,
    ) -> io::Result<(u64, u64)> {
        let page_start = block - block % INDEX_PAGE_BLOCKS;
        if self.index_page_start != Some(page_start) {
            // Cache a page of offsets and its final boundary so reads can stay in the payload.
            let index_offset = HEADER_BYTES + page_start * 8;
            let entries = ((self.data_offset - index_offset) / 8).min(INDEX_PAGE_BLOCKS + 1);
            self.index_page_start = None;
            self.payload_position = None;
            file.seek(SeekFrom::Start(origin + index_offset))?;
            self.index_offsets.resize(entries as usize, [0; 8]);
            file.read_exact(self.index_offsets.as_flattened_mut())?;
            self.index_page_start = Some(page_start);
        }
        let entry = (block - page_start) as usize;
        Ok((
            u64::from_le_bytes(self.index_offsets[entry]),
            u64::from_le_bytes(self.index_offsets[entry + 1]),
        ))
    }

    fn load(
        &mut self,
        file: &mut (impl Read + Seek),
        origin: u64,
        block: u64,
        block_len: u64,
    ) -> io::Result<()> {
        if self.cached_block == Some(block) {
            return Ok(());
        }
        self.cached_block = None;
        let (start, end) = self.block_offsets(file, origin, block)?;
        if (block == 0 && start != 0)
            || end > self.data_len
            || start >= end
            || end - start > block_len
        {
            return Err(invalid_layout());
        }
        let packed_size = (end - start) as usize;
        if self.payload_position.take() != Some(start) {
            file.seek(SeekFrom::Start(origin + self.data_offset + start))?;
        }
        let block_len = block_len as usize;
        self.decoded.resize(block_len, 0);
        if packed_size == block_len {
            file.read_exact(&mut self.decoded)?;
        } else {
            self.encoded.resize(packed_size, 0);
            file.read_exact(&mut self.encoded)?;
            if zstd::bulk::decompress_to_buffer(&self.encoded, &mut self.decoded[..])? != block_len
            {
                return Err(invalid_layout());
            }
        }
        self.payload_position = Some(end);
        self.cached_block = Some(block);
        Ok(())
    }
}

fn read_u64(input: &mut impl Read) -> io::Result<u64> {
    let mut bytes = [0; 8];
    input.read_exact(&mut bytes)?;
    Ok(u64::from_le_bytes(bytes))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{BufWriter, Cursor};

    #[test]
    fn packed_audio_falls_back_when_only_the_raw_bundle_fits() {
        let mut random = 0x6673_ded5u32;
        let pcm = (0..3 * PACKED_BLOCK_BYTES)
            .map(|_| {
                random ^= random << 13;
                random ^= random >> 17;
                random ^= random << 5;
                random.to_le_bytes()[0]
            })
            .collect::<Vec<_>>();
        let video = b"video";
        let footer = b"footer";
        let mut bytes = vec![0; video.len() + pcm.len() + footer.len()];
        {
            let mut output = BufWriter::new(Cursor::new(bytes.as_mut_slice()));
            output.write_all(video).unwrap();
            assert_eq!(
                pack_audio(&mut pcm.as_slice(), pcm.len() as u64, &mut output).unwrap(),
                None,
            );
            assert_eq!(output.stream_position().unwrap(), video.len() as u64);
            output.write_all(&pcm).unwrap();
            output.write_all(footer).unwrap();
            output.flush().unwrap();
        }
        assert_eq!(bytes, [&video[..], &pcm, &footer[..]].concat());
    }

    struct CountingReader {
        cursor: Cursor<Vec<u8>>,
        bytes_read: u64,
    }

    impl Read for CountingReader {
        fn read(&mut self, dest: &mut [u8]) -> io::Result<usize> {
            let count = self.cursor.read(dest)?;
            self.bytes_read += count as u64;
            Ok(count)
        }
    }

    impl Seek for CountingReader {
        fn seek(&mut self, to: SeekFrom) -> io::Result<u64> {
            self.cursor.seek(to)
        }
    }

    #[test]
    fn packed_audio_reuses_index_and_payload_reads_across_blocks() {
        let block_bytes = u64::from(PACKED_BLOCK_BYTES);
        let first_page_bytes = INDEX_PAGE_BLOCKS * block_bytes;
        let length = first_page_bytes + block_bytes + 16;
        let mut input = io::repeat(0x31)
            .take(first_page_bytes)
            .chain(io::repeat(0x42));
        let mut output = Cursor::new(Vec::new());
        let stored_len = pack_audio(&mut input, length, &mut output)
            .unwrap()
            .unwrap();
        output.set_position(0);
        let mut file = BufReader::with_capacity(
            READ_BUFFER_BYTES,
            CountingReader {
                cursor: output,
                bytes_read: 0,
            },
        );
        let (decoded_len, mut packed) = PackedAudio::open(&mut file, stored_len).unwrap();
        assert_eq!(decoded_len, length);
        for block in 0..length.div_ceil(block_bytes) {
            let size = (length - block * block_bytes).min(block_bytes);
            packed.load(&mut file, 0, block, size).unwrap();
            let expected = if block < INDEX_PAGE_BLOCKS {
                0x31
            } else {
                0x42
            };
            assert_eq!(packed.decoded.len(), size as usize);
            assert!(packed.decoded.iter().all(|&byte| byte == expected));
        }
        // Reading each index page should cost only a few reads of this small asset.
        assert!(file.get_ref().bytes_read <= 4 * stored_len);

        packed
            .load(&mut file, 0, INDEX_PAGE_BLOCKS - 1, block_bytes)
            .unwrap();
        assert!(packed.decoded.iter().all(|&byte| byte == 0x31));
        packed
            .load(&mut file, 0, INDEX_PAGE_BLOCKS, block_bytes)
            .unwrap();
        assert!(packed.decoded.iter().all(|&byte| byte == 0x42));
    }
}
