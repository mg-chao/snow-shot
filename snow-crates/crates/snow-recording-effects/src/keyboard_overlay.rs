//! Recording-time key state and bounded, output-pixel overlay composition.
//! Native input and font APIs are adapters; animation uses only explicit timestamps.
use crate::surface::{RgbaSurface, Surface};
use snow_core::keycap_layout::InlineCount;
pub use snow_recording_model::{
    KeyEventRecord as KeyEvent, KeyboardOverlayConfig, KeyboardOverlayFont,
};
use std::collections::BTreeMap;
use std::sync::Arc;

pub use snow_recording_model::input::{KeyAction, ScrollDirection};
pub const SCROLL_GAP_MS: u64 = 250;

pub const MOVE_MS: u64 = 180;
pub const HOLD_MS: u64 = 1_200;
pub const FADE_MS: u64 = 400;
/// Native keycap height in output pixels for video and live preview.
pub const KEYCAP_SIZE: u32 = snow_core::keycap_layout::HEIGHT;
const KEYCAP_GAP: f32 = 10.0;
const KEYCAP_MARGIN: f32 = 48.0;
const ROW_PITCH: f32 = KEYCAP_SIZE as f32 + 12.0;
const HISTORY_OPACITY: [f32; 4] = [1.0, 0.8, 0.65, 0.5];
const MAX_ROWS: usize = HISTORY_OPACITY.len();
const MAX_CACHE: usize = 256;
const MAX_CACHE_BYTES: usize = 32 * 1024 * 1024;

pub fn modifier(key: u16) -> bool {
    matches!(key, 0x10..=0x12 | 0x5b..=0x5c | 0xa0..=0xa5)
}

mod history;
pub use history::KeyboardModel;
use history::{ContentId, Row, RowContent};

pub struct Keycap {
    pub width: u32,
    pub height: u32,
    /// Premultiplied RGBA, including rounded background, border and glyphs.
    pub pixels: Vec<u8>,
}

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
enum KeycapIcon {
    Mouse,
    Scroll(ScrollDirection),
}

impl KeycapIcon {
    fn from_key(key: u16) -> Option<Self> {
        if (0x200..=0x204).contains(&key) {
            Some(Self::Mouse)
        } else {
            ScrollDirection::from_key(key).map(Self::Scroll)
        }
    }

    fn covers(self, x: f32, y: f32) -> bool {
        match self {
            Self::Mouse => {
                // Capsule body, button divider and wheel, in keycap-height units.
                let dy = (y.abs() - 0.10).max(0.0);
                let distance = x.hypot(dy);
                let outline = (0.145..=0.18).contains(&distance);
                let divider = x.abs() <= 0.16 && (y + 0.065).abs() <= 0.0175;
                let wheel = x.abs() <= 0.018 && (-0.20..=-0.11).contains(&y);
                outline || divider || wheel
            }
            Self::Scroll(direction) => {
                let y = if direction == ScrollDirection::Up {
                    y
                } else {
                    -y
                };
                let shaft = x.abs() <= 0.025 && (-0.19..=0.22).contains(&y);
                let head = x.abs() <= 0.18 && (y - (x.abs() - 0.22)).abs() <= 0.035;
                shaft || head
            }
        }
    }
}

fn paint_keycap_icon(cap: &mut Keycap, icon: KeycapIcon, color: [u8; 4]) {
    let h = cap.height as f32;
    let cx = h * 0.65;
    let cy = h * 0.5;
    // Supersample geometry independently of font glyph coverage on every platform.
    for y in 0..cap.height {
        for x in 0..cap.width.min(cap.height) {
            let mut covered = 0u32;
            for sy in 0..4 {
                for sx in 0..4 {
                    let px = (x as f32 + (sx as f32 + 0.5) / 4.0 - cx) / h;
                    let py = (y as f32 + (sy as f32 + 0.5) / 4.0 - cy) / h;
                    covered += u32::from(icon.covers(px, py));
                }
            }
            if covered == 0 {
                continue;
            }
            let alpha = u32::from(color[3]) * covered / 16;
            let i = ((y * cap.width + x) * 4) as usize;
            for (channel, value) in color.iter().enumerate().take(3) {
                cap.pixels[i + channel] = ((u32::from(*value) * alpha
                    + u32::from(cap.pixels[i + channel]) * (255 - alpha)
                    + 127)
                    / 255) as u8;
            }
            cap.pixels[i + 3] = (alpha + u32::from(cap.pixels[i + 3]) * (255 - alpha) / 255) as u8;
        }
    }
}

pub trait KeycapRasterizer {
    /// Scale is relative to the default 64-pixel keycap height. Draw an optional
    /// repeat count as a second run only if the entire keycap fits its budget.
    fn rasterize(
        &mut self,
        label: &str,
        scale: f32,
        count: Option<InlineCount<'_>>,
    ) -> Result<Keycap, String>;
    fn rasterize_scroll(
        &mut self,
        label: &str,
        scale: f32,
        direction: ScrollDirection,
        color: [u8; 4],
    ) -> Result<Keycap, String> {
        let mut cap = self.rasterize(&format!("\u{2003}\u{2003}{label}"), scale, None)?;
        paint_keycap_icon(&mut cap, KeycapIcon::Scroll(direction), color);
        Ok(cap)
    }
    fn rasterize_mouse(
        &mut self,
        label: &str,
        scale: f32,
        color: [u8; 4],
    ) -> Result<Keycap, String> {
        let mut cap = self.rasterize(&format!("\u{2003}\u{2003}{label}"), scale, None)?;
        paint_keycap_icon(&mut cap, KeycapIcon::Mouse, color);
        Ok(cap)
    }
    /// A single playback-time glyph. Native adapters keep the requested font size.
    /// Bitmaps must share a vertical origin so numerals and punctuation retain one baseline.
    fn rasterize_glyph(&mut self, label: &str, font_pixels: f32) -> Result<Keycap, String> {
        self.rasterize(label, font_pixels / 32.0, None)
    }
}

// Composed labels and text stay out of the long-lived physical keycap cache.
// Only the current visible revisions retain their pixels.
struct RenderedRow {
    id: ContentId,
    caps: Vec<Arc<Keycap>>,
}

pub struct KeyboardOverlay {
    pub model: KeyboardModel,
    renderer: KeycapRenderer,
    output: (u32, u32),
    top_reservation: u32,
}

struct KeycapRenderer {
    rasterizer: Box<dyn KeycapRasterizer>,
    cache: BTreeMap<(Option<KeycapIcon>, String), (Arc<Keycap>, u64)>,
    rendered_rows: Vec<RenderedRow>,
    icon_color: [u8; 4],
    cache_bytes: usize,
    cache_clock: u64,
    #[cfg(feature = "bench-timing")]
    cache_hits: u64,
    #[cfg(feature = "bench-timing")]
    cache_misses: u64,
    scale: f32,
    max_width: u32,
}

struct TopClippedSurface<'a, S> {
    surface: &'a mut S,
    top: u32,
}

impl<S: Surface> Surface for TopClippedSurface<'_, S> {
    const OPAQUE: bool = S::OPAQUE;

    fn size(&self) -> (u32, u32) {
        self.surface.size()
    }

    fn span(&mut self, x: u32, y: u32, width: u32, visit: impl FnMut(&mut [u8], usize)) {
        if y >= self.top {
            self.surface.span(x, y, width, visit);
        }
    }
}

impl KeyboardOverlay {
    pub fn new(output: (u32, u32), rasterizer: Box<dyn KeycapRasterizer>) -> Self {
        Self {
            model: KeyboardModel::default(),
            renderer: KeycapRenderer {
                rasterizer,
                cache: BTreeMap::new(),
                rendered_rows: Vec::with_capacity(MAX_ROWS),
                icon_color: [255; 4],
                cache_bytes: 0,
                cache_clock: 0,
                #[cfg(feature = "bench-timing")]
                cache_hits: 0,
                #[cfg(feature = "bench-timing")]
                cache_misses: 0,
                scale: 1.0,
                max_width: output.0.saturating_sub(KEYCAP_MARGIN as u32),
            },
            output,
            top_reservation: 0,
        }
    }

    pub fn with_keycap_size(mut self, size: u32) -> Self {
        self.renderer.scale = size.clamp(32, 128) as f32 / KEYCAP_SIZE as f32;
        self
    }

    pub fn with_icon_color(mut self, color: [u8; 4]) -> Self {
        self.renderer.icon_color = color;
        self
    }

    /// Keep history below the playback badge without moving the bottom baseline.
    pub fn reserve_playback_time(
        mut self,
        enabled: bool,
        style: &KeyboardOverlayConfig,
    ) -> Result<Self, String> {
        if enabled {
            let timer = crate::playback::PlaybackRenderer::from_font(
                snow_recording_model::PlaybackOverlay::PlaybackTime { rgba: [255; 4] },
                self.output,
                style.font.clone(),
            )?;
            self.set_top_reservation(timer.top_reservation());
        }
        Ok(self)
    }

    pub fn set_top_reservation(&mut self, pixels: u32) {
        self.top_reservation = pixels.min(self.output.1);
    }

    #[cfg(feature = "bench-timing")]
    pub fn cache_stats(&self) -> (u64, u64) {
        (self.renderer.cache_hits, self.renderer.cache_misses)
    }
}

impl KeycapRenderer {
    fn keycap(&mut self, key: u16, label: &str) -> Result<Arc<Keycap>, String> {
        let icon = KeycapIcon::from_key(key);
        let cache_key = (icon, label.to_owned());
        self.cache_clock = self.cache_clock.wrapping_add(1);
        if let Some((cap, used)) = self.cache.get_mut(&cache_key) {
            #[cfg(feature = "bench-timing")]
            {
                self.cache_hits += 1;
            }
            *used = self.cache_clock;
            return Ok(Arc::clone(cap));
        }
        #[cfg(feature = "bench-timing")]
        {
            self.cache_misses += 1;
        }
        let cap = Arc::new(match icon {
            Some(KeycapIcon::Scroll(direction)) => {
                self.rasterizer
                    .rasterize_scroll(label, self.scale, direction, self.icon_color)?
            }
            Some(KeycapIcon::Mouse) => {
                self.rasterizer
                    .rasterize_mouse(label, self.scale, self.icon_color)?
            }
            None => self.rasterizer.rasterize(label, self.scale, None)?,
        });
        let bytes = cap.pixels.len();
        if bytes <= MAX_CACHE_BYTES {
            while !self.cache.is_empty()
                && (self.cache.len() >= MAX_CACHE || self.cache_bytes + bytes > MAX_CACHE_BYTES)
            {
                let key = self
                    .cache
                    .iter()
                    .min_by_key(|(_, (_, used))| *used)
                    .unwrap()
                    .0
                    .clone();
                self.cache_bytes -= self.cache.remove(&key).unwrap().0.pixels.len();
            }
            self.cache_bytes += bytes;
            self.cache
                .insert(cache_key, (Arc::clone(&cap), self.cache_clock));
        }
        Ok(cap)
    }

    fn composed(&mut self, label: &str, count: u32) -> Result<Arc<Keycap>, String> {
        let suffix = (count > 1).then(|| format!("×{count}"));
        let run = suffix.as_deref().map(|text| InlineCount {
            text,
            max_width: self.max_width,
        });
        #[cfg(feature = "bench-timing")]
        {
            self.cache_misses += 1;
        }
        self.rasterizer
            .rasterize(label, self.scale, run)
            .map(Arc::new)
    }

    fn chord_cap(&mut self, keys: &[(u16, String)], count: u32) -> Result<Arc<Keycap>, String> {
        let (key, first) = &keys[0];
        if keys.len() == 1 {
            return if count == 1 {
                self.keycap(*key, first)
            } else {
                self.composed(first, count)
            };
        }
        let mut label = first.clone();
        for (_, next) in &keys[1..] {
            label.push('+');
            label.push_str(next);
        }
        self.composed(&label, count)
    }

    fn row_caps(&mut self, row: &Row) -> Result<&[Arc<Keycap>], String> {
        if let Some(i) = self
            .rendered_rows
            .iter()
            .position(|cached| cached.id == row.content_id)
        {
            #[cfg(feature = "bench-timing")]
            {
                self.cache_hits += self.rendered_rows[i].caps.len() as u64;
            }
            return Ok(&self.rendered_rows[i].caps);
        }

        let caps = match &row.content {
            RowContent::Text {
                value,
                space_label: None,
            } => vec![self.composed(value, 1)?],
            RowContent::Text {
                value,
                space_label: Some(label),
            } => {
                // Preserve whitespace runs even when there is no ink to draw.
                let count = value.chars().count() as u32;
                vec![if count == 1 {
                    self.keycap(0x20, label)?
                } else {
                    self.composed(label, count)?
                }]
            }
            RowContent::Chord { keys, count } => {
                // Join adjacent keyboard labels without folding mouse icons into the text.
                let keyboard = |key: u16| KeycapIcon::from_key(key).is_none();
                keys.chunk_by(|a, b| keyboard(a.0) && keyboard(b.0))
                    .map(|group| self.chord_cap(group, *count))
                    .collect::<Result<_, _>>()?
            }
            RowContent::Scroll { key, label, .. } => vec![self.keycap(*key, label)?],
        };
        self.rendered_rows.push(RenderedRow {
            id: row.content_id,
            caps,
        });
        Ok(&self.rendered_rows.last().unwrap().caps)
    }
}

impl KeyboardOverlay {
    pub fn draw(&mut self, rgba: &mut [u8], now: u64) -> Result<(), String> {
        self.draw_to(
            &mut RgbaSurface {
                pixels: rgba,
                dimensions: self.output,
            },
            now,
        )
    }

    pub fn draw_to(&mut self, surface: &mut impl Surface, now: u64) -> Result<(), String> {
        self.model.advance(now);
        let available_height = self.output.1.saturating_sub(self.top_reservation);
        if available_height == 0 {
            self.renderer.rendered_rows.clear();
            return Ok(());
        }
        if self.top_reservation == 0 {
            return self.draw_rows_to(surface, now, available_height as f32);
        }
        self.draw_rows_to(
            &mut TopClippedSurface {
                surface,
                top: self.top_reservation,
            },
            now,
            available_height as f32,
        )
    }

    fn draw_rows_to(
        &mut self,
        surface: &mut impl Surface,
        now: u64,
        available_height: f32,
    ) -> Result<(), String> {
        let row_pitch = ROW_PITCH * self.renderer.scale;
        let keycap_size = KEYCAP_SIZE as f32 * self.renderer.scale;
        let gap = KEYCAP_GAP * self.renderer.scale;
        let margin = KEYCAP_MARGIN;
        let row_limit = ((available_height - 2.0 * margin + row_pitch - keycap_size) / row_pitch)
            .floor()
            .max(1.0) as usize;
        let visible = || {
            self.model
                .visible_rows()
                .take(row_limit)
                .filter(|row| row.born <= now)
        };
        self.renderer
            .rendered_rows
            .retain(|cached| visible().any(|row| row.content_id == cached.id));
        for row in visible() {
            let row_y = row.y(now);
            let opacity = row.opacity(now) * Row::history_opacity(row_y);
            let bottom = self.output.1 as f32 - margin - row_y * row_pitch;
            let right = self.output.0 as f32 - margin;

            let caps = self.renderer.row_caps(row)?;
            let width = caps.iter().map(|cap| cap.width as f32).sum::<f32>()
                + gap * caps.len().saturating_sub(1) as f32;
            let mut x = right - width;
            for cap in caps {
                blend_keycap_to(surface, cap, x, bottom - cap.height as f32, 1.0, opacity);
                x += cap.width as f32 + gap;
            }
        }
        Ok(())
    }
}

#[cfg(test)]
fn blend_keycap(
    rgba: &mut [u8],
    size: (u32, u32),
    cap: &Keycap,
    x: f32,
    y: f32,
    scale: f32,
    opacity: f32,
) {
    blend_keycap_to(
        &mut RgbaSurface {
            pixels: rgba,
            dimensions: size,
        },
        cap,
        x,
        y,
        scale,
        opacity,
    );
}

pub(crate) fn blend_keycap_to<S: Surface>(
    surface: &mut S,
    cap: &Keycap,
    x: f32,
    y: f32,
    scale: f32,
    opacity: f32,
) {
    let size = surface.size();
    let width = (cap.width as f32 * scale).round().max(1.0) as i32;
    let height = (cap.height as f32 * scale).round().max(1.0) as i32;
    let origin = (x.round() as i32, y.round() as i32);
    let opacity = (opacity * 255.0).round().clamp(0.0, 255.0) as u32;
    let left = (-origin.0).max(0).min(width);
    let right = (size.0 as i32 - origin.0).clamp(left, width);
    let top = (-origin.1).max(0).min(height);
    let bottom = (size.1 as i32 - origin.1).clamp(top, height);
    if left == right || top == bottom {
        return;
    }
    for dy in top..bottom {
        let target_y = origin.1 + dy;
        surface.span(
            (origin.0 + left) as u32,
            target_y as u32,
            (right - left) as u32,
            |destination, offset| {
                if width == cap.width as i32 && height == cap.height as i32 {
                    let start = (dy as usize * cap.width as usize + left as usize + offset) * 4;
                    let source = &cap.pixels[start..start + destination.len()];
                    if S::OPAQUE {
                        blend_span::<true>(destination, source, opacity);
                    } else {
                        blend_span::<false>(destination, source, opacity);
                    }
                } else {
                    for (index, dst) in destination.chunks_exact_mut(4).enumerate() {
                        let dx = left + (offset + index) as i32;
                        // Sample pixel centers so a badge fitted to a tiny canvas
                        // retains its content instead of its transparent corner.
                        let sx = ((2 * dx as u64 + 1) * u64::from(cap.width) / (2 * width as u64))
                            as usize;
                        let sy = ((2 * dy as u64 + 1) * u64::from(cap.height) / (2 * height as u64))
                            as usize;
                        let source = (sy * cap.width as usize + sx) * 4;
                        if S::OPAQUE {
                            blend_faded_pixel::<true>(
                                dst,
                                &cap.pixels[source..source + 4],
                                opacity,
                            );
                        } else {
                            blend_faded_pixel::<false>(
                                dst,
                                &cap.pixels[source..source + 4],
                                opacity,
                            );
                        }
                    }
                }
            },
        );
    }
}

fn blend_span<const OPAQUE: bool>(destination: &mut [u8], source: &[u8], opacity: u32) {
    assert_eq!(destination.len(), source.len());
    #[cfg(target_arch = "aarch64")]
    // SAFETY: AArch64 provides baseline NEON. The helper processes only full
    // vectors in the equal-sized, non-overlapping pixel slices.
    let offset = unsafe { blend_span_neon::<OPAQUE>(destination, source, opacity) };
    #[cfg(target_arch = "x86_64")]
    let mut offset = 0;
    #[cfg(not(any(target_arch = "x86_64", target_arch = "aarch64")))]
    let offset = 0;
    // SSE2 is part of the x86-64 baseline. Process four premultiplied pixels together;
    // use unaligned loads because rounded keycap widths need not be multiples of four.
    #[cfg(target_arch = "x86_64")]
    unsafe {
        use std::arch::x86_64::*;
        let zero = _mm_setzero_si128();
        let full = _mm_set1_epi16(255);
        let round = _mm_set1_epi16(127);
        let one = _mm_set1_epi16(1);
        let fade = _mm_set1_epi16(opacity as i16);
        let alpha_mask = _mm_set1_epi32(0xff000000u32 as i32);
        while offset + 16 <= destination.len() {
            let src = _mm_loadu_si128(source.as_ptr().add(offset).cast());
            let dst = _mm_loadu_si128(destination.as_ptr().add(offset).cast());
            let blend = |src16, dst16| {
                let alpha = _mm_shufflehi_epi16::<255>(_mm_shufflelo_epi16::<255>(src16));
                // Exact unsigned division by 255 for the rounded 16-bit product.
                let divide = |product| {
                    _mm_srli_epi16::<8>(_mm_add_epi16(
                        _mm_add_epi16(product, one),
                        _mm_srli_epi16::<8>(product),
                    ))
                };
                if opacity == 255 {
                    let product =
                        _mm_add_epi16(_mm_mullo_epi16(dst16, _mm_sub_epi16(full, alpha)), round);
                    _mm_add_epi16(src16, divide(product))
                } else {
                    let alpha = divide(_mm_add_epi16(_mm_mullo_epi16(alpha, fade), round));
                    let product = _mm_add_epi16(
                        _mm_mullo_epi16(src16, fade),
                        _mm_mullo_epi16(dst16, _mm_sub_epi16(full, alpha)),
                    );
                    divide(_mm_add_epi16(product, round))
                }
            };
            let low = blend(_mm_unpacklo_epi8(src, zero), _mm_unpacklo_epi8(dst, zero));
            let high = blend(_mm_unpackhi_epi8(src, zero), _mm_unpackhi_epi8(dst, zero));
            let packed = _mm_packus_epi16(low, high);
            let result = if OPAQUE {
                let rgb = _mm_andnot_si128(alpha_mask, packed);
                _mm_or_si128(rgb, _mm_and_si128(alpha_mask, dst))
            } else {
                packed
            };
            _mm_storeu_si128(destination.as_mut_ptr().add(offset).cast(), result);
            offset += 16;
        }
    }
    for (dst, src) in destination[offset..]
        .chunks_exact_mut(4)
        .zip(source[offset..].chunks_exact(4))
    {
        blend_faded_pixel::<OPAQUE>(dst, src, opacity);
    }
}

#[cfg(target_arch = "aarch64")]
#[target_feature(enable = "neon")]
unsafe fn blend_span_neon<const OPAQUE: bool>(
    destination: &mut [u8],
    source: &[u8],
    opacity: u32,
) -> usize {
    use std::arch::aarch64::*;
    let mut offset = 0;
    let fade = vdup_n_u8(opacity as u8);
    let full = vdupq_n_u8(255);
    let round = vdupq_n_u16(127);
    let one = vdupq_n_u16(1);
    let divide =
        |value| vshrq_n_u16::<8>(vaddq_u16(vaddq_u16(value, one), vshrq_n_u16::<8>(value)));
    let indices = [3, 3, 3, 3, 7, 7, 7, 7, 11, 11, 11, 11, 15, 15, 15, 15];
    let alpha_mask = [0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255, 0, 0, 0, 255];
    // SAFETY: both tables own sixteen initialized bytes.
    let indices = unsafe { vld1q_u8(indices.as_ptr()) };
    let alpha_mask = unsafe { vld1q_u8(alpha_mask.as_ptr()) };
    while offset + 16 <= destination.len() {
        // SAFETY: both slices have the same length and each iteration reads
        // and writes exactly four complete, potentially unaligned pixels.
        unsafe {
            let src = vld1q_u8(source.as_ptr().add(offset));
            let dst = vld1q_u8(destination.as_ptr().add(offset));
            let alpha = vqtbl1q_u8(src, indices);
            let low_alpha = divide(vaddq_u16(vmull_u8(vget_low_u8(alpha), fade), round));
            let high_alpha = divide(vaddq_u16(vmull_u8(vget_high_u8(alpha), fade), round));
            let inverse = vsubq_u8(
                full,
                vcombine_u8(vmovn_u16(low_alpha), vmovn_u16(high_alpha)),
            );
            let blend = |src, dst, inverse| {
                let numerator = vmlal_u8(vmull_u8(src, fade), dst, inverse);
                vqmovn_u16(divide(vaddq_u16(numerator, round)))
            };
            let low = blend(vget_low_u8(src), vget_low_u8(dst), vget_low_u8(inverse));
            let high = blend(vget_high_u8(src), vget_high_u8(dst), vget_high_u8(inverse));
            let pixels = vcombine_u8(low, high);
            let pixels = if OPAQUE {
                vbslq_u8(alpha_mask, dst, pixels)
            } else {
                pixels
            };
            vst1q_u8(destination.as_mut_ptr().add(offset), pixels);
        }
        offset += 16;
    }
    offset
}

fn blend_faded_pixel<const OPAQUE: bool>(dst: &mut [u8], src: &[u8], opacity: u32) {
    let inverse = 255 - (u32::from(src[3]) * opacity + 127) / 255;
    for channel in 0..if OPAQUE { 3 } else { 4 } {
        dst[channel] =
            ((u32::from(src[channel]) * opacity + u32::from(dst[channel]) * inverse + 127) / 255)
                .min(255) as u8;
    }
}

#[cfg(test)]
mod test_input {
    use super::*;

    pub(super) fn scroll(at_ms: u64, direction: ScrollDirection) -> KeyEvent {
        KeyEvent {
            action: KeyAction::Plain,
            at_ms,
            key: direction.key(),
            down: true,
            label: direction.label().into(),
            modifiers: vec![],
        }
    }
    pub(super) fn event(at: u64, key: u16, down: bool, mods: &[u16]) -> KeyEvent {
        KeyEvent {
            action: crate::keyboard_filter::key_action(key, mods.iter().copied(), false),
            at_ms: at,
            key,
            down,
            label: format!("{key}"),
            modifiers: mods.iter().map(|key| (*key, format!("{key}"))).collect(),
        }
    }
    pub(super) fn tap(model: &mut KeyboardModel, at: u64, key: u16, mods: &[u16]) {
        model.event(event(at, key, true, mods));
        model.event(event(at + 1, key, false, mods));
    }

    pub(super) fn typed(at: u64, key: u16, ch: char) -> KeyEvent {
        KeyEvent {
            action: KeyAction::Text(ch),
            ..event(at, key, true, &[])
        }
    }
}

#[cfg(test)]
mod tests {
    use super::test_input::*;
    use super::*;

    impl KeyboardOverlay {
        // Inspect pixels that actually reached the draw path without populating the cache.
        fn rendered_caps(&self, depth: usize) -> &[Arc<Keycap>] {
            let row = self.model.visible_rows().nth(depth).unwrap();
            &self
                .renderer
                .rendered_rows
                .iter()
                .find(|entry| entry.id == row.content_id)
                .unwrap()
                .caps
        }
    }

    #[cfg(windows)]
    #[test]
    fn native_scroll_keycaps_render_all_localized_labels() {
        let style = KeyboardOverlayConfig {
            font: None,
            keycap_size: 64,
            merge_consecutive_text: false,
            background_rgba: [0, 0, 0, 204],
            text_rgba: [255; 4],
            border_rgba: [64, 64, 64, 204],
            labels: Default::default(),
        };
        let mut rasterizer = crate::keyboard_rasterizer::create(&style).unwrap();
        for (index, label) in [
            "Scroll up",
            "Scroll down",
            "向上滚动",
            "向下滚动",
            "向上捲動",
            "向下捲動",
        ]
        .iter()
        .enumerate()
        {
            let direction = if index % 2 == 0 {
                ScrollDirection::Up
            } else {
                ScrollDirection::Down
            };
            let cap = rasterizer
                .rasterize_scroll(label, 1.0, direction, style.text_rgba)
                .unwrap();
            assert_eq!(cap.height, 64);
            assert!(cap.width > 100);
            if let Some(path) = std::env::var_os("SNOW_SCROLL_KEYCAP_SNAPSHOT_DIR") {
                let path = std::path::PathBuf::from(path);
                std::fs::create_dir_all(&path).unwrap();
                std::fs::write(
                    path.join(format!("scroll-{index}-{}-{}.rgba", cap.width, cap.height)),
                    &cap.pixels,
                )
                .unwrap();
            }
        }
    }

    // Leave text transparent so only the renderer's mouse and scroll icons produce pixels.
    struct Blank;
    impl KeycapRasterizer for Blank {
        fn rasterize(
            &mut self,
            _: &str,
            scale: f32,
            _: Option<InlineCount<'_>>,
        ) -> Result<Keycap, String> {
            let height = (KEYCAP_SIZE as f32 * scale) as u32;
            Ok(Keycap {
                width: height * 4,
                height,
                pixels: vec![0; (height * height * 16) as usize],
            })
        }
    }

    #[test]
    fn mouse_icons_are_scaled_tinted_and_distinct_from_keyboard_and_scroll() {
        for size in [32, 64, 128] {
            let mut overlay = KeyboardOverlay::new((640, 480), Box::new(Blank))
                .with_keycap_size(size)
                .with_icon_color([240, 80, 40, 128]);
            let keyboard = overlay.renderer.keycap(0x25, "Left").unwrap();
            let mouse = overlay.renderer.keycap(0x200, "Left").unwrap();
            assert_eq!(mouse.height, size);
            assert_ne!(mouse.pixels, keyboard.pixels);
            assert!(
                mouse
                    .pixels
                    .chunks_exact(4)
                    .any(|p| p == [120, 40, 20, 128])
            );
            assert!(
                mouse
                    .pixels
                    .chunks_exact(4)
                    .all(|p| p[0] <= p[3] && p[3] <= 128)
            );
            assert!(
                mouse
                    .pixels
                    .chunks_exact((mouse.width * 4) as usize)
                    .all(|row| row[(size * 4) as usize..].iter().all(|v| *v == 0))
            );
            for key in 0x200..=0x204 {
                assert!(Arc::ptr_eq(
                    &mouse,
                    &overlay.renderer.keycap(key, "Left").unwrap()
                ));
            }
            let scroll = overlay.renderer.keycap(0x205, "Left").unwrap();
            assert_ne!(mouse.pixels, scroll.pixels);
            assert_eq!(overlay.renderer.cache.len(), 3);
        }
    }

    #[cfg(windows)]
    #[test]
    fn native_mouse_keycaps_render_localized_labels_at_all_sizes() {
        let style = KeyboardOverlayConfig {
            font: None,
            keycap_size: 64,
            merge_consecutive_text: false,
            background_rgba: [0, 0, 0, 204],
            text_rgba: [255; 4],
            border_rgba: [64, 64, 64, 204],
            labels: Default::default(),
        };
        let mut rasterizer = crate::keyboard_rasterizer::create(&style).unwrap();
        for size in [32, 64, 128] {
            for (index, label) in [
                "Left", "Right", "Middle", "Button 4", "Button 5", "左键", "右键", "中键",
                "按键 4", "按键 5", "左鍵", "右鍵", "中鍵", "按鍵 4", "按鍵 5",
            ]
            .iter()
            .enumerate()
            {
                let scale = size as f32 / 64.0;
                let plain = rasterizer
                    .rasterize(&format!("\u{2003}\u{2003}{label}"), scale, None)
                    .unwrap();
                let cap = rasterizer
                    .rasterize_mouse(label, scale, style.text_rgba)
                    .unwrap();
                assert_eq!(cap.height, size);
                assert_eq!(cap.width, plain.width);
                assert_ne!(cap.pixels, plain.pixels);
                for (actual, expected) in cap
                    .pixels
                    .chunks_exact((cap.width * 4) as usize)
                    .zip(plain.pixels.chunks_exact((plain.width * 4) as usize))
                {
                    assert_eq!(
                        &actual[(size * 4) as usize..],
                        &expected[(size * 4) as usize..]
                    );
                }
                if let Ok(path) = std::env::var("SNOW_MOUSE_KEYCAP_DUMP") {
                    let path = std::path::PathBuf::from(path);
                    std::fs::create_dir_all(&path).unwrap();
                    std::fs::write(
                        path.join(format!("mouse-{index}-{}-{}.rgba", cap.width, cap.height)),
                        &cap.pixels,
                    )
                    .unwrap();
                }
            }
        }
    }

    #[test]
    fn scrolling_icons_are_geometric_and_cached_by_direction() {
        let mut overlay = KeyboardOverlay::new((640, 480), Box::new(Blank));
        let up = overlay
            .renderer
            .keycap(0x205, "Same localized label")
            .unwrap();
        let same = overlay
            .renderer
            .keycap(0x205, "Same localized label")
            .unwrap();
        let down = overlay
            .renderer
            .keycap(0x206, "Same localized label")
            .unwrap();
        assert!(Arc::ptr_eq(&up, &same));
        assert_ne!(up.pixels, down.pixels);
        assert!(up.pixels.iter().any(|v| *v != 0));
        assert!(
            up.pixels
                .chunks_exact(up.width as usize * 4)
                .all(|row| row[up.height as usize * 4..].iter().all(|v| *v == 0))
        );
        assert_eq!(overlay.renderer.cache.len(), 2);
    }

    #[test]
    fn scrolling_stays_visible_in_a_single_row_across_modifier_release() {
        let mut overlay = KeyboardOverlay::new((640, 200), Box::new(Blank));
        let mut pixels = vec![0; 640 * 200 * 4];
        overlay.model.event(event(0, 0xa2, true, &[0xa2]));
        overlay.model.event(scroll(10, ScrollDirection::Up));
        overlay.draw(&mut pixels, 10 + MOVE_MS).unwrap();
        assert!(
            pixels.iter().any(|v| *v != 0),
            "wheel icon while Ctrl is held"
        );

        pixels.fill(0);
        overlay.model.event(event(200, 0xa2, false, &[]));
        overlay.draw(&mut pixels, 200 + MOVE_MS).unwrap();
        assert!(
            pixels.iter().any(|v| *v != 0),
            "wheel icon after Ctrl release"
        );
    }

    struct Solid;
    impl KeycapRasterizer for Solid {
        fn rasterize(
            &mut self,
            _: &str,
            _: f32,
            _: Option<InlineCount<'_>>,
        ) -> Result<Keycap, String> {
            Ok(Keycap {
                width: 40,
                height: 20,
                pixels: [100, 0, 0, 128].repeat(800),
            })
        }
    }

    struct FixedSquare;
    impl KeycapRasterizer for FixedSquare {
        fn rasterize(
            &mut self,
            label: &str,
            scale: f32,
            count: Option<InlineCount<'_>>,
        ) -> Result<Keycap, String> {
            assert_eq!(scale, 1.0, "output resolution must not scale keycaps");
            assert_eq!(count, None);
            let red = match label {
                "65+66" => 66,
                "Left Ctrl+Left Shift+S" => 83,
                _ => label.parse().unwrap(),
            };
            Ok(Keycap {
                width: 64,
                height: 64,
                pixels: [red, 0, 0, 255].repeat(64 * 64),
            })
        }
    }

    struct HistoryCaps;
    impl KeycapRasterizer for HistoryCaps {
        fn rasterize(
            &mut self,
            label: &str,
            scale: f32,
            count: Option<InlineCount<'_>>,
        ) -> Result<Keycap, String> {
            assert_eq!(scale, 1.0);
            let (width, color) = match label {
                "8" => (64, [255, 0, 0, 255]),
                "162+8" | "162+90" => (128, [255, 0, 0, 255]),
                "162+89" => (128, [255, 255, 0, 255]),
                "aa" => (64, [0, 0, 255, 255]),
                _ => panic!("unexpected legend {label}"),
            };
            let mut row = color.repeat(width);
            if let Some(count) = count.filter(|run| width as u32 + 32 <= run.max_width) {
                assert_eq!(count.text, "×2");
                row.extend([0, 255, 0, 255].repeat(32));
            }
            Ok(Keycap {
                width: (row.len() / 4) as u32,
                height: 64,
                pixels: row.repeat(64),
            })
        }
    }

    #[test]
    fn repeated_key_and_text_are_cached_and_fade_as_complete_caps() {
        let mut overlay = KeyboardOverlay::new((320, 260), Box::new(HistoryCaps));
        tap(&mut overlay.model, 0, 8, &[]);
        let mut pixels = [0, 0, 0, 255].repeat(320 * 260);
        let pixel = |image: &[u8], x: usize, y: usize| {
            let start = (320 * y + x) * 4;
            <[u8; 3]>::try_from(&image[start..start + 3]).unwrap()
        };
        overlay.draw(&mut pixels, 20).unwrap();
        assert_eq!(overlay.rendered_caps(0)[0].width, 64);
        tap(&mut overlay.model, 40, 8, &[]);
        pixels.fill(0);
        overlay.draw(&mut pixels, 250).unwrap();
        let [cap] = overlay.rendered_caps(0) else {
            panic!("expected one keycap")
        };
        let cap = Arc::clone(cap);
        assert_eq!((cap.width, cap.height), (96, 64));
        assert_eq!(pixel(&pixels, 239, 180), [255, 0, 0]);
        assert_eq!(pixel(&pixels, 240, 180), [0, 255, 0]);
        assert_eq!(pixel(&pixels, 272, 180), [0; 3]);

        for at in [300, 350] {
            overlay.model.event(typed(at, 65, 'a'));
            overlay.model.event(event(at + 1, 65, false, &[]));
        }
        for (at, intensity) in [(600, 204), (41 + HOLD_MS + FADE_MS / 2, 102)] {
            pixels.fill(0);
            overlay.draw(&mut pixels, at).unwrap();
            assert_eq!(pixel(&pixels, 215, 104), [intensity, 0, 0]);
            assert_eq!(pixel(&pixels, 271, 104), [0, intensity, 0]);
            assert_eq!(pixel(&pixels, 271, 180), [0, 0, 255]);
            assert!(Arc::ptr_eq(&cap, &overlay.rendered_caps(1)[0]));
        }
        assert_eq!(overlay.renderer.rendered_rows.len(), 2);
        overlay.draw(&mut pixels, 2_000).unwrap();
        assert!(overlay.renderer.rendered_rows.is_empty());
        assert_eq!(
            overlay.renderer.cache.len(),
            1,
            "only the physical key legend persists"
        );
        assert!(overlay.renderer.cache.contains_key(&(None, "8".into())));
    }

    #[test]
    fn repeated_shortcuts_with_equal_counts_keep_their_own_labels() {
        let mut overlay = KeyboardOverlay::new((320, 260), Box::new(HistoryCaps));
        for (at, key) in [(0, 90), (40, 90), (80, 89), (120, 89)] {
            tap(&mut overlay.model, at, key, &[0xa2]);
        }
        let mut pixels = [0, 0, 0, 255].repeat(320 * 260);
        overlay.draw(&mut pixels, 400).unwrap();
        for (i, color) in [[255, 0, 0, 255], [255, 255, 0, 255]]
            .into_iter()
            .enumerate()
        {
            let [cap] = overlay.rendered_caps(1 - i) else {
                panic!("expected one shortcut")
            };
            assert_eq!(cap.width, 160);
            assert_eq!(&cap.pixels[..4], &color);
        }
        assert!(overlay.renderer.cache.is_empty());
    }

    #[test]
    fn whitespace_keeps_its_count_until_the_run_contains_visible_text() {
        struct Spaces;
        impl KeycapRasterizer for Spaces {
            fn rasterize(
                &mut self,
                label: &str,
                _: f32,
                count: Option<InlineCount<'_>>,
            ) -> Result<Keycap, String> {
                let width = match (label, count.map(|run| run.text)) {
                    ("Space", None) => 1,
                    ("Space", Some("×2")) => 2,
                    ("  a", None) => 3,
                    _ => panic!("unexpected run {label:?} {count:?}"),
                };
                Ok(Keycap {
                    width,
                    height: 1,
                    pixels: vec![255; 4 * width as usize],
                })
            }
        }
        let mut overlay = KeyboardOverlay::new((320, 160), Box::new(Spaces));
        let mut pixels = vec![0; 320 * 160 * 4];
        for (i, ch) in [' ', ' ', 'a'].into_iter().enumerate() {
            let at = i as u64 * 100;
            let mut input = typed(at, ch as u16, ch);
            if ch == ' ' {
                input.label = "Space".into();
            }
            overlay.model.event(input);
            overlay.model.event(event(at + 1, ch as u16, false, &[]));
            overlay.draw(&mut pixels, at + 20).unwrap();
            assert_eq!(overlay.renderer.rendered_rows.len(), 1);
            assert_eq!(
                overlay.renderer.rendered_rows[0].caps[0].width,
                i as u32 + 1
            );
        }
    }

    #[cfg(feature = "bench-timing")]
    #[test]
    fn cache_counters_track_visible_caps_and_ignore_scroll_deadline_changes() {
        let mut overlay = KeyboardOverlay::new((320, 480), Box::new(Solid));
        let mut pixels = vec![0; 320 * 480 * 4];
        tap(&mut overlay.model, 0, 90, &[0xa2]);
        overlay.draw(&mut pixels, 10).unwrap();
        assert_eq!(overlay.cache_stats(), (0, 1));
        tap(&mut overlay.model, 20, 90, &[0xa2]);
        overlay.model.event(typed(30, 65, 'a'));
        overlay.model.scroll_event(scroll(40, ScrollDirection::Up));
        overlay.draw(&mut pixels, 50).unwrap();
        assert_eq!(overlay.cache_stats(), (0, 4));
        assert!(!overlay.model.scroll_event(scroll(60, ScrollDirection::Up)));
        overlay.draw(&mut pixels, 70).unwrap();
        assert_eq!(overlay.cache_stats(), (3, 4));
        overlay
            .model
            .scroll_event(scroll(80, ScrollDirection::Down));
        overlay.draw(&mut pixels, 90).unwrap();
        assert_eq!(overlay.cache_stats(), (5, 5));
        overlay.set_top_reservation(480);
        overlay.draw(&mut pixels, 100).unwrap();
        assert!(overlay.renderer.rendered_rows.is_empty());
    }

    #[test]
    fn narrow_outputs_prioritize_the_action_over_its_counter() {
        for (label_width, mods) in [(64, &[][..]), (128, &[0xa2][..])] {
            for (extra, show_count) in [(0, false), (31, false), (32, true)] {
                let width = label_width + extra + 48;
                let mut overlay = KeyboardOverlay::new((width, 160), Box::new(HistoryCaps));
                tap(&mut overlay.model, 0, 8, mods);
                tap(&mut overlay.model, 40, 8, mods);
                let mut pixels = [0, 0, 0, 255].repeat(width as usize * 160);
                overlay.draw(&mut pixels, 250).unwrap();
                #[cfg(feature = "bench-timing")]
                assert_eq!(overlay.cache_stats(), (0, 1));
                assert_eq!(
                    pixels.chunks_exact(4).filter(|px| px[0] == 255).count(),
                    label_width as usize * 64
                );
                assert_eq!(pixels.chunks_exact(4).any(|px| px[1] == 255), show_count);
            }
        }
    }

    #[test]
    fn animated_keycaps_and_history_clip_below_the_top_badge() {
        struct ScaledSquare;
        impl KeycapRasterizer for ScaledSquare {
            fn rasterize(
                &mut self,
                _: &str,
                scale: f32,
                _: Option<InlineCount<'_>>,
            ) -> Result<Keycap, String> {
                let side = (KEYCAP_SIZE as f32 * scale).round() as u32;
                Ok(Keycap {
                    width: side,
                    height: side,
                    pixels: [255, 0, 0, 255].repeat(side as usize * side as usize),
                })
            }
        }
        struct BadgeGlyph;
        impl KeycapRasterizer for BadgeGlyph {
            fn rasterize(
                &mut self,
                _: &str,
                _: f32,
                _: Option<InlineCount<'_>>,
            ) -> Result<Keycap, String> {
                Ok(Keycap {
                    width: 4,
                    height: 12,
                    pixels: [255; 4].repeat(4 * 12),
                })
            }
        }
        for size in [
            (120, 100),
            (640, 480),
            (1920, 1080),
            (8, 100),
            (16, 22),
            (1, 1),
        ] {
            let playback = crate::playback::PlaybackRenderer::new(
                snow_recording_model::PlaybackOverlay::PlaybackTime { rgba: [255; 4] },
                size,
                Some(Box::new(BadgeGlyph)),
            )
            .unwrap();
            let reservation = playback.top_reservation();
            for keycap_size in [32, 64, 128] {
                let mut overlay = KeyboardOverlay::new(size, Box::new(ScaledSquare))
                    .with_keycap_size(keycap_size);
                overlay.set_top_reservation(reservation);
                for index in 0..MAX_ROWS as u64 {
                    overlay.model.event(event(index * 30, 65, true, &[]));
                    overlay.model.event(event(index * 30 + 1, 65, false, &[]));
                }
                for now in [MOVE_MS, MOVE_MS * 2, MOVE_MS * 3] {
                    let mut pixels = [20, 40, 60, 255].repeat(size.0 as usize * size.1 as usize);
                    overlay.draw(&mut pixels, now).unwrap();
                    let reserved = reservation as usize * size.0 as usize * 4;
                    assert!(
                        pixels[..reserved]
                            .chunks_exact(4)
                            .all(|pixel| pixel == [20, 40, 60, 255]),
                        "key history enters timer at {size:?}, size {keycap_size}, time {now}"
                    );
                    if size.1.saturating_sub(KEYCAP_MARGIN as u32) > reservation
                        && size.0 > KEYCAP_MARGIN as u32
                    {
                        assert!(
                            pixels[reserved..]
                                .chunks_exact(4)
                                .any(|pixel| pixel[0] == 255)
                        );
                    }
                    let mut tiles = crate::surface::TileSurface::new(size);
                    overlay.draw_to(&mut tiles, now).unwrap();
                    for tile in tiles.snapshot() {
                        for (index, pixel) in tile.pixels.chunks_exact(4).enumerate() {
                            let y = tile.y + index as u32 / crate::surface::TILE_SIZE;
                            if y < reservation {
                                assert_eq!(pixel, [0; 4]);
                            }
                        }
                    }
                }
            }
        }
    }

    #[test]
    fn shortcut_uses_one_cap_with_joined_labels_in_modifier_order_at_every_resolution() {
        for size in [
            (320, 240),
            (1280, 720),
            (1920, 1080),
            (3840, 2160),
            (1080, 1920),
        ] {
            let mut overlay = KeyboardOverlay::new(size, Box::new(FixedSquare));
            overlay.model.event(KeyEvent {
                label: "S".into(),
                action: KeyAction::Shortcut,
                modifiers: vec![(0xa0, "Left Shift".into()), (0xa2, "Left Ctrl".into())],
                ..event(0, 83, true, &[])
            });
            let mut pixels = [0, 0, 0, 255].repeat(size.0 as usize * size.1 as usize);
            overlay.draw(&mut pixels, MOVE_MS).unwrap();
            assert_eq!(overlay.rendered_caps(0).len(), 1);
            assert_eq!(
                pixels.chunks_exact(4).filter(|p| p[0] == 83).count(),
                64 * 64
            );
        }
    }

    #[test]
    fn fixed_pixel_keyboard_inset_does_not_depend_on_output_dimensions() {
        for size in [
            (640, 480),
            (1280, 720),
            (1920, 1080),
            (3840, 2160),
            (1080, 1920),
        ] {
            let mut overlay = KeyboardOverlay::new(size, Box::new(FixedSquare));
            overlay.model.event(event(0, 65, true, &[]));
            let mut tiles = crate::surface::TileSurface::new(size);
            overlay.draw_to(&mut tiles, MOVE_MS).unwrap();
            let (mut right, mut bottom) = (0, 0);
            for tile in tiles.snapshot() {
                for (index, pixel) in tile.pixels.chunks_exact(4).enumerate() {
                    if pixel[3] != 0 {
                        right = right.max(tile.x + index as u32 % crate::surface::TILE_SIZE);
                        bottom = bottom.max(tile.y + index as u32 / crate::surface::TILE_SIZE);
                    }
                }
            }
            assert_eq!(size.0 - right - 1, 48, "right inset at {size:?}");
            assert_eq!(size.1 - bottom - 1, 48, "bottom inset at {size:?}");
        }
    }

    #[test]
    fn mouse_icons_keep_their_own_cap_next_to_a_shortcut() {
        struct VariableWidth;
        impl KeycapRasterizer for VariableWidth {
            fn rasterize(
                &mut self,
                label: &str,
                scale: f32,
                count: Option<InlineCount<'_>>,
            ) -> Result<Keycap, String> {
                assert_eq!(scale, 1.0);
                assert_eq!(count, None);
                let (width, red) = match label {
                    "162+65" => (113, 65),
                    "\u{2003}\u{2003}512" => (187, 66),
                    _ => panic!("unexpected legend {label}"),
                };
                Ok(Keycap {
                    width,
                    height: 64,
                    pixels: [red, 0, 0, 255].repeat(width as usize * 64),
                })
            }
        }
        for size in [(100, 180), (640, 480), (1920, 1080), (3840, 2160)] {
            let mut overlay = KeyboardOverlay::new(size, Box::new(VariableWidth));
            overlay.model.event(event(0, 65, true, &[0xa2]));
            overlay.model.event(event(0, 0x200, true, &[0xa2]));
            let mut pixels = [0, 0, 0, 255].repeat(size.0 as usize * size.1 as usize);
            overlay.draw(&mut pixels, MOVE_MS).unwrap();
            let caps = overlay.rendered_caps(0);
            assert_eq!(caps.len(), 2);
            assert!(
                caps[1].pixels.chunks_exact(4).any(|p| p[1] > 0),
                "missing icon"
            );
            let right = size.0 as usize - 48;
            let top = size.1 as usize - 48 - 64;
            let row = &pixels[top * size.0 as usize * 4..][..size.0 as usize * 4];
            let mut end = right;
            for (key, width) in [(66, 187), (65, 113)] {
                let start = end.saturating_sub(width);
                for (x, pixel) in row.chunks_exact(4).enumerate() {
                    assert_eq!(pixel[0] == key, (start..end).contains(&x));
                }
                end = start.saturating_sub(10);
            }
        }
    }

    #[test]
    fn narrow_outputs_clip_chords_instead_of_shrinking_keys() {
        for size in [(100, 100), (40, 100), (2, 2)] {
            let mut overlay = KeyboardOverlay::new(size, Box::new(FixedSquare));
            overlay.model.event(event(0, 65, true, &[]));
            overlay.model.event(event(0, 66, true, &[]));
            let mut pixels = [0, 0, 0, 255].repeat(size.0 as usize * size.1 as usize);
            overlay.draw(&mut pixels, MOVE_MS).unwrap();
            let rows: Vec<_> = pixels
                .chunks_exact(size.0 as usize * 4)
                .filter(|row| row.chunks_exact(4).any(|p| p[0] == 66))
                .collect();
            let visible_width = 64.min(size.0.saturating_sub(48) as usize);
            let visible_height = if visible_width == 0 {
                0
            } else {
                64.min(size.1.saturating_sub(48) as usize)
            };
            assert_eq!(rows.len(), visible_height);
            // Fixed insets and key dimensions are clipped by the canvas bounds.
            for row in rows {
                assert_eq!(
                    row.chunks_exact(4).filter(|p| p[0] == 66).count(),
                    visible_width
                );
            }
        }
    }

    #[test]
    fn fixed_height_history_rows_do_not_overlap_at_low_resolution() {
        let size = (320, 400);
        let mut overlay = KeyboardOverlay::new(size, Box::new(FixedSquare));
        for key in 65..=68 {
            let at = u64::from(key - 65) * 20;
            overlay.model.event(event(at, key, true, &[]));
            overlay.model.event(event(at + 1, key, false, &[]));
        }
        let mut pixels = [0, 0, 0, 255].repeat(size.0 as usize * size.1 as usize);
        overlay.draw(&mut pixels, 300).unwrap();
        let mut previous_bottom = None;
        // Oldest to newest, the four rows retain their heights and gaps at
        // 50%, 65%, 80% and 100% opacity over black.
        for (key, alpha) in [(65u32, 128u32), (66, 166), (67, 204), (68, 255)] {
            let red = ((key * alpha + 127) / 255) as u8;
            let rows: Vec<_> = pixels
                .chunks_exact(size.0 as usize * 4)
                .enumerate()
                .filter_map(|(y, row)| row.chunks_exact(4).any(|p| p[0] == red).then_some(y))
                .collect();
            assert_eq!(rows.len(), 64);
            if let Some(bottom) = previous_bottom {
                assert_eq!(rows[0] - bottom - 1, 12);
            }
            previous_bottom = Some(rows[63]);
        }
    }

    #[test]
    fn keycap_cache_is_bounded_and_keeps_recent_labels() {
        let mut overlay = KeyboardOverlay::new((3840, 2160), Box::new(Solid));
        for index in 0..1000 {
            overlay
                .renderer
                .keycap(0, &format!("Label {index}"))
                .unwrap();
        }
        assert_eq!(overlay.renderer.cache.len(), MAX_CACHE);
        assert!(overlay.renderer.cache_bytes <= MAX_CACHE_BYTES);
        assert!(
            overlay
                .renderer
                .cache
                .contains_key(&(None, "Label 999".into()))
        );
        assert!(
            !overlay
                .renderer
                .cache
                .contains_key(&(None, "Label 0".into()))
        );
    }

    #[test]
    fn cache_evicts_by_bytes_and_does_not_retain_oversized_keycaps() {
        struct Large;
        impl KeycapRasterizer for Large {
            fn rasterize(
                &mut self,
                label: &str,
                _: f32,
                _: Option<InlineCount<'_>>,
            ) -> Result<Keycap, String> {
                let height = if label == "oversized" { 8193 } else { 4096 };
                Ok(Keycap {
                    width: 1024,
                    height,
                    pixels: vec![0; (1024 * height * 4) as usize],
                })
            }
        }
        let mut overlay = KeyboardOverlay::new((3840, 2160), Box::new(Large));
        overlay.renderer.keycap(0, "a").unwrap();
        overlay.renderer.keycap(0, "b").unwrap();
        overlay.renderer.keycap(0, "a").unwrap();
        overlay.renderer.keycap(0, "c").unwrap();
        assert_eq!(overlay.renderer.cache_bytes, MAX_CACHE_BYTES);
        assert_eq!(overlay.renderer.cache.len(), 2);
        assert!(overlay.renderer.cache.contains_key(&(None, "a".into())));
        assert!(!overlay.renderer.cache.contains_key(&(None, "b".into())));
        let cap = overlay.renderer.keycap(0, "oversized").unwrap();
        assert!(cap.pixels.len() > MAX_CACHE_BYTES);
        assert!(
            !overlay
                .renderer
                .cache
                .contains_key(&(None, "oversized".into()))
        );
        assert_eq!(overlay.renderer.cache_bytes, MAX_CACHE_BYTES);
    }

    #[test]
    fn transparent_simd_blending_updates_alpha_and_matches_scalar() {
        let src = [80, 20, 10, 128].repeat(37);
        for opacity in [0, 1, 127, 128, 254, 255] {
            let mut pixels = [15, 30, 45, 64].repeat(37);
            let mut expected = pixels.clone();
            for (dst, src) in expected.chunks_exact_mut(4).zip(src.chunks_exact(4)) {
                blend_faded_pixel::<false>(dst, src, opacity);
            }
            blend_span::<false>(&mut pixels, &src, opacity);
            assert_eq!(pixels, expected);
        }
    }

    #[cfg(target_arch = "aarch64")]
    #[test]
    fn neon_blending_executes_unaligned_vectors_and_preserves_bounds() {
        fn check<const OPAQUE: bool>() {
            for offset in 0..16 {
                for count in [0, 1, 3, 4, 5, 7, 8, 9, 31, 32, 33] {
                    for opacity in [0, 1, 63, 127, 128, 254, 255] {
                        let mut source = vec![0; offset];
                        for i in 0..count {
                            let alpha = (i * 71 % 256) as u8;
                            source.extend_from_slice(&[alpha, alpha / 2, alpha / 3, alpha]);
                        }
                        let mut actual = vec![0xa5; offset + count * 4 + 17];
                        for (i, pixel) in actual[offset..offset + count * 4]
                            .chunks_exact_mut(4)
                            .enumerate()
                        {
                            pixel.copy_from_slice(&[17, 230, 91, (i * 37 % 256) as u8]);
                        }
                        let mut expected = actual.clone();
                        let end = unsafe {
                            blend_span_neon::<OPAQUE>(
                                &mut actual[offset..offset + count * 4],
                                &source[offset..],
                                opacity,
                            )
                        };
                        assert_eq!(end, count / 4 * 16);
                        for (dst, src) in expected[offset..offset + end]
                            .chunks_exact_mut(4)
                            .zip(source[offset..offset + end].chunks_exact(4))
                        {
                            blend_faded_pixel::<OPAQUE>(dst, src, opacity);
                        }
                        assert_eq!(
                            actual, expected,
                            "offset {offset}, count {count}, opacity {opacity}"
                        );
                    }
                }
            }
        }
        check::<false>();
        check::<true>();
    }

    #[cfg(target_arch = "aarch64")]
    #[test]
    #[ignore = "run explicitly in the performance Release build"]
    fn keycap_simd_performance_comparison() {
        use std::hint::black_box;
        use std::time::{Duration, Instant};
        if cfg!(debug_assertions) {
            panic!("use the performance Release build");
        }
        println!("pair,kernel,width,opacity,nanoseconds_per_span");
        for width in [65, 325] {
            let source: Vec<_> = (0..width)
                .flat_map(|i| {
                    let alpha = (i * 71 % 256) as u8;
                    [alpha, alpha / 2, alpha / 3, alpha]
                })
                .collect();
            for opacity in [127, 255] {
                let original = [17, 230, 91, 255].repeat(width);
                let mut expected = original.clone();
                let scalar = |destination: &mut [u8]| {
                    for (dst, src) in destination.chunks_exact_mut(4).zip(source.chunks_exact(4)) {
                        blend_faded_pixel::<true>(dst, src, opacity);
                    }
                };
                scalar(&mut expected);
                let mut selected = original.clone();
                blend_span::<true>(&mut selected, &source, opacity);
                assert_eq!(selected, expected);
                for pair in 0..5 {
                    for position in 0..2 {
                        let neon = (position + pair) % 2 != 0;
                        let mut pixels = original.clone();
                        let started = Instant::now();
                        let mut count = 0;
                        while started.elapsed() < Duration::from_millis(100) {
                            if neon {
                                blend_span::<true>(
                                    black_box(&mut pixels),
                                    black_box(&source),
                                    black_box(opacity),
                                );
                            } else {
                                scalar(black_box(&mut pixels));
                            }
                            black_box(&pixels);
                            count += 1;
                        }
                        let kernel = if neon { "neon" } else { "portable" };
                        println!(
                            "{},{kernel},{width},{opacity},{}",
                            pair + 1,
                            started.elapsed().as_nanos() / count
                        );
                    }
                }
            }
        }
    }
    #[test]
    fn offscreen_composition_is_bounded_blended_and_cleared() {
        for size in [(1920, 1080), (100, 100), (40, 100), (2, 2), (1080, 1920)] {
            let mut overlay = KeyboardOverlay::new(size, Box::new(Solid));
            overlay.model.event(event(0, 65, true, &[]));
            overlay.model.event(event(1, 65, false, &[]));
            let original = [20, 40, 60, 255].repeat(size.0 as usize * size.1 as usize);
            let mut pixels = original.clone();
            overlay.draw(&mut pixels, 200).unwrap();
            assert_eq!(pixels != original, size.0 > 48 && size.1 > 48);
            let mut cleared = original.clone();
            overlay.draw(&mut cleared, 1601).unwrap();
            assert_eq!(cleared, original);
        }
    }

    #[test]
    fn premultiplied_blend_handles_clipping_and_fades_without_dark_fringe() {
        let cap = Solid.rasterize("A", 1.0, None).unwrap();
        let mut pixels = [20, 40, 60, 255].repeat(100);
        let original = pixels.clone();
        blend_keycap(&mut pixels, (10, 10), &cap, -100.0, 0.0, 1.0, 1.0);
        blend_keycap(&mut pixels, (10, 10), &cap, 100.0, 0.0, 1.0, 1.0);
        assert_eq!(pixels, original);
        blend_keycap(&mut pixels, (10, 10), &cap, 0.0, 0.0, 1.0, 1.0);
        assert_eq!(&pixels[..4], &[110, 20, 30, 255]);
        pixels.copy_from_slice(&original);
        blend_keycap(&mut pixels, (10, 10), &cap, 0.0, 0.0, 1.0, 0.5);
        assert_eq!(&pixels[..4], &[65, 30, 45, 255]);
    }

    #[test]
    fn wide_keycap_blending_matches_scalar_alpha_contract_including_unaligned_tails() {
        let mut source = Vec::new();
        let mut destination = Vec::new();
        for alpha in 0..=255u8 {
            source.extend_from_slice(&[alpha, alpha / 2, alpha / 3, alpha]);
            destination.extend_from_slice(&[17, 230, 91, alpha]);
        }
        for (start, opacity) in
            (0..4).flat_map(|start| [0, 1, 127, 128, 254, 255].map(|opacity| (start, opacity)))
        {
            let mut actual = destination[start * 4..destination.len() - 4].to_vec();
            let source = &source[start * 4..source.len() - 4];
            let mut expected = actual.clone();
            for (dst, src) in expected.chunks_exact_mut(4).zip(source.chunks_exact(4)) {
                let inverse = 255 - (u32::from(src[3]) * opacity + 127) / 255;
                for channel in 0..3 {
                    dst[channel] = ((u32::from(src[channel]) * opacity
                        + u32::from(dst[channel]) * inverse
                        + 127)
                        / 255) as u8;
                }
            }
            blend_span::<true>(&mut actual, source, opacity);
            assert_eq!(actual, expected);
        }
    }
}
