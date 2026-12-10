//! Shared deterministic composition for live observations and recorded input replay.
use std::collections::{BTreeMap, HashMap, VecDeque};
use std::sync::Arc;

use snow_recording_model::input::PixelRect;
use snow_recording_model::{
    CursorFrameRecord, CursorShapeCompositionMode, CursorShapeRecord, FinalizedTimeline,
    InputMouseButton, PointerSample, RecordedInput, RecordedInputEvent, RenderConfig, RenderFrame,
};

use crate::keyboard_overlay::{KeyboardOverlay, KeyboardOverlayConfig, KeycapRasterizer};
use crate::mouse_effects::{
    RenderClick, draw_highlight_to, scale_cursor_coordinate, scale_point, scaled_cursor_axis_at,
};
use crate::mouse_hook::ObservedMouseButton;
use crate::playback::PlaybackRenderer;
use crate::state::{CoalescedPointer, InputEffectsState};
use crate::surface::{ClippedSurface, RgbaSurface, Surface, Tile, TileSurface};

const MAX_CURSOR_SHAPES: usize = 128;
const MAX_CURSOR_BYTES: usize = 32 * 1024 * 1024;

pub struct RecordedEffects {
    config: RenderConfig,
    source_size: (u32, u32),
    timeline: Option<FinalizedTimeline>,
    playback_origin_ms: u64,
    cursor: Option<CursorFrameRecord>,
    shapes: HashMap<u64, Arc<CursorShapeRecord>>,
    shape_order: VecDeque<u64>,
    shape_bytes: usize,
    pub input_effects: InputEffectsState,
    continuity: u64,
    pointer: CoalescedPointer,
    sampled_pointer: Option<PointerSample>,
    last_admission: Option<(u64, u64)>,
    last_frame: Option<u64>,
    playback: PlaybackRenderer,
    tiles: TileSurface,
    webcam: crate::webcam::WebcamOverlay,
    observation_revision: u64,
}

impl RecordedEffects {
    pub fn new(
        config: RenderConfig,
        source_size: (u32, u32),
        rasterizer: Option<Box<dyn KeycapRasterizer>>,
    ) -> Result<Self, String> {
        let playback_rasterizer = if matches!(
            config.playback_overlay,
            snow_recording_model::PlaybackOverlay::PlaybackTime { .. }
        ) {
            let style = KeyboardOverlayConfig {
                font: config
                    .effects
                    .keyboard
                    .as_ref()
                    .and_then(|style| style.font.clone()),
                keycap_size: 64,
                background_rgba: [0; 4],
                text_rgba: [255; 4],
                border_rgba: [0; 4],
                labels: BTreeMap::new(),
            };
            Some(crate::keyboard_rasterizer::create(&style)?)
        } else {
            None
        };
        Self::new_with_rasterizers(config, source_size, rasterizer, playback_rasterizer)
    }

    pub fn new_with_rasterizers(
        config: RenderConfig,
        source_size: (u32, u32),
        rasterizer: Option<Box<dyn KeycapRasterizer>>,
        playback_rasterizer: Option<Box<dyn KeycapRasterizer>>,
    ) -> Result<Self, String> {
        config.validate()?;
        if [source_size.0, source_size.1]
            .into_iter()
            .any(|value| value == 0 || value > 32768)
        {
            return Err("effect source dimensions must be between 1 and 32768 pixels".into());
        }
        let output = (config.output_width, config.output_height);
        let playback = PlaybackRenderer::new(config.playback_overlay, output, playback_rasterizer)?;
        let mut keyboard = if config.effects.show_keyboard
            || config.effects.record_mouse_clicks
            || config.effects.record_mouse_scrolling
        {
            let style = config
                .effects
                .keyboard
                .as_ref()
                .ok_or("keyboard effects require a style")?;
            let rasterizer = match rasterizer {
                Some(value) => value,
                None => crate::keyboard_rasterizer::create(style)?,
            };
            Some(
                KeyboardOverlay::new(output, rasterizer)
                    .with_keycap_size(style.keycap_size)
                    .with_icon_color(style.text_rgba),
            )
        } else {
            None
        };
        if let Some(keyboard) = &mut keyboard {
            keyboard.set_top_reservation(playback.top_reservation());
        }
        let input_effects =
            InputEffectsState::new(config.effects.mouse_trail_duration_ms).with_keyboard(keyboard);
        Ok(Self {
            config,
            source_size,
            timeline: None,
            playback_origin_ms: 0,
            cursor: None,
            shapes: HashMap::new(),
            shape_order: VecDeque::new(),
            shape_bytes: 0,
            input_effects,
            continuity: 0,
            pointer: CoalescedPointer::new(),
            sampled_pointer: None,
            last_admission: None,
            last_frame: None,
            playback,
            tiles: TileSurface::new(output),
            webcam: crate::webcam::WebcamOverlay::default(),
            observation_revision: 0,
        })
    }

    pub fn with_timeline(mut self, timeline: FinalizedTimeline) -> Self {
        self.timeline = Some(timeline);
        self
    }

    pub fn set_webcam_frame(
        &mut self,
        frame: Option<&snow_webcam::Frame>,
        style: snow_recording_model::WebcamStyle,
    ) {
        if self.webcam.prepare(
            frame,
            style,
            (self.config.output_width, self.config.output_height),
        ) {
            self.observation_revision = self.observation_revision.wrapping_add(1);
        }
    }

    /// Changes outside the clocked keycap model, admitted through `observe` and
    /// `set_webcam_frame`. Keycap invalidation follows the source clock in
    /// `needs_frame`; direct `input_effects` mutations are not tracked here.
    pub fn observation_revision(&self) -> u64 {
        self.observation_revision
    }

    /// Clock-driven invalidation, including pointer observations admitted ahead
    /// of their source timestamp. Observation revisions are checked separately.
    pub fn needs_frame(&mut self, now: u64) -> bool {
        self.input_effects
            .has_active_animation(&self.config.effects, now)
            || (self.config.effects.mouse_trail_rgba[3] != 0
                && self.pointer.has_due_observation(now))
    }

    /// Input observations stay on the source clock; the playback badge uses clip time.
    pub fn with_playback_origin(mut self, origin_ms: u64) -> Self {
        self.playback_origin_ms = origin_ms;
        self
    }

    pub fn observe(&mut self, event: &RecordedInputEvent) -> Result<(), String> {
        event.validate().map_err(|error| error.to_string())?;
        if self
            .last_admission
            .is_some_and(|(at, sequence)| event.timestamp_ms < at || event.sequence <= sequence)
        {
            return Err("effect input admission order is not monotonic".into());
        }
        let effects = &self.config.effects;
        let changes_pixels = match &event.event {
            RecordedInput::CursorShape(shape) => {
                self.store_shape(shape);
                self.config.effects.show_cursor
            }
            // Capture may sample a stationary cursor on every slot. Its timestamp
            // does not affect rendering; only its visual state invalidates pixels.
            RecordedInput::Cursor(next) => {
                let mut next = next.clone();
                if next.visible
                    && let Some(view) = self.input_effects.trail.desktop_viewport()
                {
                    // Older deferred writers could round the final source pixel to
                    // the exclusive edge, even though the hotspot was visible.
                    let rect = view.content;
                    if next.x == (rect.x + rect.width) as i32 {
                        next.x -= 1;
                    }
                    if next.y == (rect.y + rect.height) as i32 {
                        next.y -= 1;
                    }
                }
                let changed = effects.show_cursor
                    && self.cursor.as_ref().is_none_or(|previous| {
                        (previous.x, previous.y, previous.visible, previous.shape_id)
                            != (next.x, next.y, next.visible, next.shape_id)
                    });
                self.cursor = Some(next);
                changed
            }
            RecordedInput::DesktopPointerSample(sample) => {
                if self.input_effects.trail.desktop_viewport().is_none() {
                    return Err("desktop pointer sample has no viewport".into());
                }
                let trail = effects.mouse_trail_rgba[3] != 0;
                let moved = self.input_effects.observe_desktop(*sample, trail);
                let projected = self.input_effects.desktop_sample_in_view();
                let previous_center = self
                    .sampled_pointer
                    .and_then(PointerSample::highlight_position);
                self.sampled_pointer = projected;
                (trail && moved && self.input_effects.trail.has_active_animation(sample.at_ms))
                    || (effects.show_cursor
                        && effects.mouse_highlight_rgba[3] != 0
                        && previous_center != projected.and_then(PointerSample::highlight_position))
            }
            RecordedInput::PointerTrailEdge(edge) => {
                let view = self
                    .input_effects
                    .trail
                    .desktop_viewport()
                    .ok_or("pointer trail edge has no viewport")?;
                let rect = view.desktop;
                let (x, y) = edge.position;
                if x < rect.x || x > rect.right() || y < rect.y || y > rect.bottom() {
                    return Err("pointer trail edge is outside its viewport".into());
                }
                if effects.mouse_trail_rgba[3] != 0 {
                    self.input_effects.trail.observe_edge(*edge);
                    self.input_effects
                        .trail
                        .has_active_animation(event.timestamp_ms)
                } else {
                    false
                }
            }
            RecordedInput::Pointer {
                position,
                continuity,
                at_ms,
            } => {
                let broken = self.continuity != *continuity;
                if broken {
                    self.pointer.break_path();
                }
                self.continuity = *continuity;
                let moved = self.pointer.observe(*position, *at_ms);
                effects.mouse_trail_rgba[3] != 0 && (moved || broken)
            }
            RecordedInput::PointerSample(sample) => {
                let previous = self.sampled_pointer.replace(*sample);
                let trail = effects.mouse_trail_rgba[3] != 0;
                if trail {
                    self.input_effects.observe_pointer_sample(
                        *sample,
                        self.source_size,
                        (self.config.output_width, self.config.output_height),
                    );
                }
                let moved = sample.break_before
                    || previous.and_then(|previous| previous.position) != sample.position;
                let highlight_changed = effects.show_cursor
                    && effects.mouse_highlight_rgba[3] != 0
                    && previous.is_none_or(|previous| {
                        previous.highlight_position() != sample.highlight_position()
                    });
                (trail && moved) || highlight_changed
            }
            RecordedInput::DesktopPointerViewport(view) => {
                let rect = view.content;
                if rect.x + rect.width > self.source_size.0
                    || rect.y + rect.height > self.source_size.1
                {
                    return Err("pointer content rectangle exceeds the recorded canvas".into());
                }
                if let Some(previous) = self.input_effects.trail.desktop_viewport() {
                    let transform = snow_recording_model::PointerTransform::between(
                        previous.desktop,
                        previous.content,
                        view.desktop,
                        view.content,
                    )
                    .map_err(|e| e.to_string())?;
                    self.reproject_pointer(transform);
                }
                self.input_effects.set_desktop_view(
                    *view,
                    self.source_size,
                    (self.config.output_width, self.config.output_height),
                );
                if let Some(projected) = self.input_effects.desktop_sample_in_view() {
                    self.sampled_pointer = Some(projected);
                }
                true
            }
            RecordedInput::PointerViewport(transform) => {
                self.reproject_pointer(*transform);
                // Earlier writers could pan using relative transforms before the first
                // desktop sample after a reset. The next absolute view is a new baseline.
                if self.input_effects.desktop_sample_in_view().is_none() {
                    self.input_effects.trail.forget_desktop_view();
                }
                true
            }
            // Keycap invalidation follows the source clock after the whole batch is queued.
            RecordedInput::Scroll(key) => {
                if effects.record_mouse_scrolling {
                    self.input_effects.queue_key(key.clone());
                }
                false
            }
            RecordedInput::Click(click) => {
                let button = observed_button(click.button);
                let draw_ring = click.down && button.has_ring() && effects.mouse_click_rgba[3] != 0;
                if draw_ring {
                    self.input_effects.click(RenderClick {
                        timestamp_ms: click.key.at_ms,
                        x: click.x,
                        y: click.y,
                        button,
                    });
                }
                if effects.record_mouse_clicks {
                    self.input_effects.queue_key(click.key.clone());
                }
                draw_ring
            }
            RecordedInput::Key(key) => {
                if effects.show_keyboard {
                    self.input_effects.queue_key(key.clone());
                }
                false
            }
            RecordedInput::Reset => {
                self.input_effects.reset_inputs(event.timestamp_ms);
                self.cursor = None;
                self.pointer.clear();
                if let Some(sample) = &mut self.sampled_pointer {
                    sample.position = None;
                }
                true
            }
            RecordedInput::KeyboardReset => {
                self.input_effects.reset_keyboard(event.timestamp_ms);
                effects.show_keyboard
                    || effects.record_mouse_clicks
                    || effects.record_mouse_scrolling
            }
        };
        self.last_admission = Some((event.timestamp_ms, event.sequence));
        if changes_pixels {
            self.observation_revision = self.observation_revision.wrapping_add(1);
        }
        Ok(())
    }

    fn reproject_pointer(&mut self, transform: snow_recording_model::PointerTransform) {
        self.input_effects.reproject_pointer(
            transform,
            transform.for_output(
                self.source_size,
                (self.config.output_width, self.config.output_height),
            ),
        );
        self.pointer.reproject(transform);
        if let Some(sample) = &mut self.sampled_pointer {
            sample.position = sample.position.map(|point| transform.project(point));
        }
        if let Some(cursor) = &mut self.cursor {
            (cursor.x, cursor.y) = transform.project((cursor.x, cursor.y));
        }
    }

    fn store_shape(&mut self, shape: &CursorShapeRecord) {
        if let Some(previous) = self.shapes.remove(&shape.shape_id) {
            self.shape_bytes -= previous.shape_rgba.len();
            self.shape_order.retain(|id| *id != shape.shape_id);
        }
        while self.shapes.len() >= MAX_CURSOR_SHAPES
            || self.shape_bytes + shape.shape_rgba.len() > MAX_CURSOR_BYTES
        {
            let Some(id) = self.shape_order.pop_front() else {
                break;
            };
            if let Some(shape) = self.shapes.remove(&id) {
                self.shape_bytes -= shape.shape_rgba.len();
            }
        }
        self.shape_bytes += shape.shape_rgba.len();
        self.shape_order.push_back(shape.shape_id);
        self.shapes.insert(shape.shape_id, Arc::new(shape.clone()));
    }

    /// The destination is pristine source content; old overlays must never be fed back.
    pub fn apply_rgba(&mut self, pixels: &mut [u8], frame: RenderFrame) -> Result<(), String> {
        self.apply_rgba_at_playback_time(
            pixels,
            frame,
            frame.timestamp_ms.saturating_sub(self.playback_origin_ms),
        )
    }

    /// Input effects retain source time while playback overlays use the exported clock.
    pub fn apply_rgba_at_playback_time(
        &mut self,
        pixels: &mut [u8],
        frame: RenderFrame,
        playback_ms: u64,
    ) -> Result<(), String> {
        let size = (self.config.output_width, self.config.output_height);
        if pixels.len() != size.0 as usize * size.1 as usize * 4 {
            return Err("effect destination size disagrees with rendering policy".into());
        }
        self.draw_to_at_playback_time(
            &mut RgbaSurface {
                pixels,
                dimensions: size,
            },
            frame,
            playback_ms,
        )
    }

    pub fn draw_to<S: Surface>(
        &mut self,
        surface: &mut S,
        frame: RenderFrame,
    ) -> Result<(), String> {
        self.draw_to_at_playback_time(
            surface,
            frame,
            frame.timestamp_ms.saturating_sub(self.playback_origin_ms),
        )
    }

    fn draw_to_at_playback_time<S: Surface>(
        &mut self,
        surface: &mut S,
        frame: RenderFrame,
        playback_ms: u64,
    ) -> Result<(), String> {
        if surface.size() != (self.config.output_width, self.config.output_height) {
            return Err("effect destination dimensions disagree with rendering policy".into());
        }
        if self
            .last_frame
            .is_some_and(|last| frame.timestamp_ms < last)
        {
            return Err("effect rendering cannot move backwards on the timeline".into());
        }
        self.last_frame = Some(frame.timestamp_ms);
        self.webcam.draw_to(surface);
        let now = frame.timestamp_ms;
        if self.config.effects.mouse_trail_rgba[3] != 0 && self.sampled_pointer.is_none() {
            self.pointer.advance(
                &mut self.input_effects,
                self.source_size,
                surface.size(),
                now,
            );
        }
        let effects = &self.config.effects;
        let clip = self
            .input_effects
            .trail
            .desktop_clip()
            .unwrap_or_else(|| PixelRect::from_size(surface.size()));
        let desktop = &mut ClippedSurface::new(surface, clip);
        if effects.show_cursor
            && effects.mouse_highlight_rgba[3] != 0
            && let Some((x, y)) = self
                .sampled_pointer
                .map_or_else(
                    || {
                        self.cursor
                            .as_ref()
                            .filter(|cursor| cursor.visible)
                            .map(|cursor| (cursor.x, cursor.y))
                    },
                    PointerSample::highlight_position,
                )
                .filter(|&(x, y)| {
                    x >= 0
                        && y >= 0
                        && x < self.source_size.0 as i32
                        && y < self.source_size.1 as i32
                })
        {
            draw_highlight_to(
                desktop,
                scale_point(x, y, self.source_size, desktop.size()),
                effects.mouse_highlight_rgba,
                cfg!(windows) && S::OPAQUE,
                effects.mouse_highlight_radius,
            );
        }
        self.input_effects
            .draw_mouse_to(desktop, now, self.source_size, effects);
        if effects.show_cursor
            && let Some(cursor) = self.cursor.as_ref().filter(|cursor| cursor.visible)
            && let Some(id) = cursor.shape_id
        {
            let mut cursor = cursor.clone();
            if effects.mouse_highlight_rgba[3] != 0
                && let Some(sample) = self.sampled_pointer
            {
                if let Some(position) = sample.highlight_position() {
                    (cursor.x, cursor.y) = position;
                } else {
                    cursor.visible = false;
                }
            }
            if cursor.visible {
                let shape = self
                    .shapes
                    .get(&id)
                    .ok_or("recorded cursor references an unavailable shape")?;
                let source_content = self
                    .input_effects
                    .trail
                    .desktop_viewport()
                    .map(|view| view.content);
                draw_cursor_to(
                    surface,
                    &cursor,
                    shape,
                    self.source_size,
                    source_content,
                    clip,
                )?;
            }
        }
        self.input_effects.draw_keyboard_to(surface, now)?;
        let playback_frame = RenderFrame {
            timestamp_ms: playback_ms,
            ..frame
        };
        self.playback
            .draw_to(surface, playback_frame, self.timeline)?;
        Ok(())
    }

    /// Premultiplied SDR layers for native HDR composition. Masked cursor pixels need a
    /// background-aware backend and are rejected instead of silently changing their meaning.
    pub fn render_tiles(&mut self, frame: RenderFrame) -> Result<Vec<Tile>, String> {
        self.render_tiles_at_playback_time(
            frame,
            frame.timestamp_ms.saturating_sub(self.playback_origin_ms),
        )
    }

    /// HDR layers share the same independent source and playback clocks as SDR composition.
    pub fn render_tiles_at_playback_time(
        &mut self,
        frame: RenderFrame,
        playback_ms: u64,
    ) -> Result<Vec<Tile>, String> {
        let mut tiles = std::mem::replace(
            &mut self.tiles,
            TileSurface::new((self.config.output_width, self.config.output_height)),
        );
        tiles.clear();
        let result = self.draw_to_at_playback_time(&mut tiles, frame, playback_ms);
        let snapshot = result.map(|()| tiles.snapshot());
        self.tiles = tiles;
        snapshot
    }

    pub fn retained_shape_bytes(&self) -> usize {
        self.shape_bytes
    }
    pub fn playback_caption(&self) -> &str {
        self.playback.caption()
    }
}

fn observed_button(button: InputMouseButton) -> ObservedMouseButton {
    match button {
        InputMouseButton::Left => ObservedMouseButton::Left,
        InputMouseButton::Right => ObservedMouseButton::Right,
        InputMouseButton::Middle => ObservedMouseButton::Middle,
        InputMouseButton::Button4 => ObservedMouseButton::Button4,
        InputMouseButton::Button5 => ObservedMouseButton::Button5,
    }
}

fn draw_cursor_to<S: Surface>(
    surface: &mut S,
    cursor: &CursorFrameRecord,
    shape: &CursorShapeRecord,
    source: (u32, u32),
    source_content: Option<PixelRect>,
    clip: PixelRect,
) -> Result<(), String> {
    if clip.width == 0 || clip.height == 0 {
        return Ok(());
    }
    let output = surface.size();
    let mut hotspot_x = scale_cursor_coordinate(cursor.x, source.0, output.0);
    let mut hotspot_y = scale_cursor_coordinate(cursor.y, source.1, output.1);
    let clip_right = (clip.x + clip.width) as i32;
    let clip_bottom = (clip.y + clip.height) as i32;
    if let Some(content) = source_content
        && (content.x as i32..(content.x + content.width) as i32).contains(&cursor.x)
        && (content.y as i32..(content.y + content.height) as i32).contains(&cursor.y)
    {
        // The clip rounds its edges up while the hotspot rounds to the nearest pixel.
        hotspot_x = hotspot_x.clamp(clip.x as i32, clip_right - 1);
        hotspot_y = hotspot_y.clamp(clip.y as i32, clip_bottom - 1);
    }
    let (x, width) =
        scaled_cursor_axis_at(hotspot_x, shape.hotspot_x, shape.width, source.0, output.0);
    let (y, height) =
        scaled_cursor_axis_at(hotspot_y, shape.hotspot_y, shape.height, source.1, output.1);
    let left = i64::from(x).max(i64::from(clip.x));
    let top = i64::from(y).max(i64::from(clip.y));
    let right = (i64::from(x) + i64::from(width)).min(i64::from(clip_right));
    let bottom = (i64::from(y) + i64::from(height)).min(i64::from(clip_bottom));
    for target_y in top..bottom {
        let sy = (target_y - i64::from(y)) as u64 * u64::from(shape.height) / u64::from(height);
        for target_x in left..right {
            let sx = (target_x - i64::from(x)) as u64 * u64::from(shape.width) / u64::from(width);
            let index = ((sy * u64::from(shape.width) + sx) * 4) as usize;
            let color: [u8; 4] = shape.shape_rgba[index..index + 4]
                .try_into()
                .expect("validated cursor pixel");
            match (shape.mode, color[3]) {
                (CursorShapeCompositionMode::AlphaBlend, _)
                | (CursorShapeCompositionMode::MaskedColor, 1..=254) => {
                    surface.blend_pixel(target_x as i32, target_y as i32, color)
                }
                (CursorShapeCompositionMode::MaskedColor, 0 | 255) => {
                    if color == [0, 0, 0, 255] {
                        continue;
                    }
                    if !S::OPAQUE && color[3] == 255 {
                        return Err("masked XOR cursor needs a background-aware compositor".into());
                    }
                    surface.span(target_x as u32, target_y as u32, 1, |pixel, _| {
                        for channel in 0..3 {
                            pixel[channel] = (pixel[channel] & color[3]) ^ color[channel];
                        }
                        pixel[3] = 255;
                    });
                }
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::keyboard_overlay::KeyEvent;
    use crate::mouse_effects::draw_clicks_to;
    use snow_recording_model::input::{
        DesktopPointerSample, DesktopRect, DesktopSpace, PointerViewport,
    };
    use snow_recording_model::{EffectsConfig, PlaybackOverlay, RecordedMouseClick};
    #[test]
    fn follow_mouse_replay_reprojects_clicks_and_pending_pointer_without_resetting_keys() {
        let mut config = config(PlaybackOverlay::None);
        config.effects.mouse_click_rgba = [255, 0, 0, 255];
        let mut effects = RecordedEffects::new(config, (120, 100), None).unwrap();
        effects.input_effects.click(RenderClick {
            timestamp_ms: 10,
            x: 60,
            y: 40,
            button: ObservedMouseButton::Left,
        });
        effects.input_effects.pending_keys.push_back(KeyEvent {
            at_ms: 10,
            key: 0x41,
            down: true,
            label: "A".into(),
            modifiers: vec![],
        });
        effects.pointer.observe(Some((60, 40)), 10);
        effects
            .observe(&input(
                0,
                20,
                RecordedInput::PointerViewport(snow_recording_model::PointerTransform {
                    scale: [1.0; 2],
                    offset: [-20.0, -10.0],
                }),
            ))
            .unwrap();
        let click = &effects.input_effects.clicks[0];
        assert_eq!((click.x, click.y, click.timestamp_ms), (40, 30, 10));
        assert_eq!(effects.input_effects.pending_keys.len(), 1);
        effects
            .pointer
            .advance(&mut effects.input_effects, (120, 100), (120, 100), 20);
        // Reprojection is pixel-identical to admitting the original desktop observation
        // directly in the destination viewport, including its original age.
        let mut expected = InputEffectsState::default();
        expected.observe_pointer(Some((40, 30)), (120, 100), (120, 100), 10);
        let mut actual_pixels = pixels();
        let mut expected_pixels = pixels();
        effects
            .input_effects
            .trail
            .draw(&mut actual_pixels, (120, 100), 20, [255, 0, 0, 255]);
        expected
            .trail
            .draw(&mut expected_pixels, (120, 100), 20, [255, 0, 0, 255]);
        assert_eq!(actual_pixels, expected_pixels);
    }
    fn config(overlay: PlaybackOverlay) -> RenderConfig {
        RenderConfig {
            output_width: 120,
            output_height: 100,
            output_fps: 30,
            effects: EffectsConfig::default(),
            playback_overlay: overlay,
        }
    }
    fn input(sequence: u64, at: u64, event: RecordedInput) -> RecordedInputEvent {
        RecordedInputEvent {
            sequence,
            timestamp_ms: at,
            event,
        }
    }
    fn frame(index: u64, at: u64, progress: f64) -> RenderFrame {
        RenderFrame {
            index,
            pts: index,
            timestamp_ms: at,
            progress,
        }
    }
    fn pixels() -> Vec<u8> {
        [20, 40, 60, 255].repeat(120 * 100)
    }

    fn desktop_view(left: f64) -> PointerViewport {
        PointerViewport {
            desktop: DesktopRect {
                space: DesktopSpace::PhysicalPixels,
                x: left,
                y: 0.0,
                width: 120.0,
                height: 100.0,
            },
            content: PixelRect::from_size((120, 100)),
        }
    }

    #[test]
    fn full_display_follow_replay_clips_pointer_effects_to_the_fitted_monitor() {
        let mut policy = config(PlaybackOverlay::None);
        policy.effects.show_cursor = true;
        policy.effects.mouse_highlight_rgba = [255, 0, 0, 255];
        let mut effects = RecordedEffects::new(policy, (120, 100), None).unwrap();
        let mut view = desktop_view(-40.0);
        view.desktop.width = 40.0;
        view.content = PixelRect {
            x: 40,
            y: 0,
            width: 40,
            height: 100,
        };
        effects
            .observe(&input(0, 0, RecordedInput::DesktopPointerViewport(view)))
            .unwrap();
        effects
            .observe(&input(
                1,
                1,
                RecordedInput::DesktopPointerSample(DesktopPointerSample {
                    position: Some((-40.0, 50.0)),
                    at_ms: 1,
                    cursor_visible: true,
                    break_before: true,
                }),
            ))
            .unwrap();
        let original = pixels();
        let mut painted = original.clone();
        effects.apply_rgba(&mut painted, frame(1, 1, 0.0)).unwrap();
        assert_ne!(painted, original);
        for y in 0..100 {
            for x in 0..120 {
                if !(40..80).contains(&x) {
                    let i = (y * 120 + x) * 4;
                    assert_eq!(&painted[i..i + 4], &original[i..i + 4], "bar at {x},{y}");
                }
            }
        }
    }

    #[test]
    fn full_display_follow_replay_keeps_a_saved_edge_cursor_inside_the_monitor() {
        let mut view = desktop_view(0.0);
        view.desktop.width = 40.0;
        view.desktop.height = 60.0;
        view.content = PixelRect {
            x: 40,
            y: 20,
            width: 40,
            height: 60,
        };
        let color = [255, 0, 0, 255];
        for ((width, height), (x, y), expected_hotspot) in [
            ((120, 100), (80, 80), Some((79, 79))), // Legacy exclusive-edge coordinates.
            ((60, 50), (79, 79), Some((39, 39))),
            ((40, 32), (40, 20), Some((14, 7))),
            ((60, 50), (81, 30), None), // Hotspot outside the monitor.
            ((1, 1), (40, 20), None),   // The fitted monitor covers no output pixels.
        ] {
            let mut policy = config(PlaybackOverlay::None);
            policy.effects.show_cursor = true;
            policy.output_width = width;
            policy.output_height = height;
            let mut effects = RecordedEffects::new(policy, (120, 100), None).unwrap();
            for (sequence, event) in [
                RecordedInput::DesktopPointerViewport(view),
                RecordedInput::CursorShape(CursorShapeRecord {
                    shape_id: 1,
                    width: 1,
                    height: 1,
                    hotspot_x: 0,
                    hotspot_y: 0,
                    mode: CursorShapeCompositionMode::AlphaBlend,
                    shape_rgba: color.to_vec(),
                }),
                RecordedInput::Cursor(CursorFrameRecord {
                    timestamp_ms: 0,
                    x,
                    y,
                    visible: true,
                    shape_id: Some(1),
                }),
            ]
            .into_iter()
            .enumerate()
            {
                effects.observe(&input(sequence as u64, 0, event)).unwrap();
            }
            let mut actual = [20, 40, 60, 255].repeat((width * height) as usize);
            let mut expected = actual.clone();
            if let Some((hotspot_x, hotspot_y)) = expected_hotspot {
                let pixel = ((hotspot_y * width + hotspot_x) * 4) as usize;
                expected[pixel..pixel + 4].copy_from_slice(&color);
            }
            effects.apply_rgba(&mut actual, frame(0, 0, 0.0)).unwrap();
            assert!(
                actual == expected,
                "cursor at ({x}, {y}) on a {width}x{height} output"
            );
        }
    }

    #[test]
    fn rejected_viewport_leaves_admission_order_and_frame_revision_unchanged() {
        let mut effects =
            RecordedEffects::new(config(PlaybackOverlay::None), (120, 100), None).unwrap();
        let mut oversized = desktop_view(0.0);
        oversized.content.x = 1;
        assert!(
            effects
                .observe(&input(
                    0,
                    0,
                    RecordedInput::DesktopPointerViewport(oversized)
                ))
                .is_err()
        );
        assert_eq!(effects.observation_revision(), 0);
        effects
            .observe(&input(
                0,
                0,
                RecordedInput::DesktopPointerViewport(desktop_view(0.0)),
            ))
            .unwrap();
        assert_eq!(effects.observation_revision(), 1);
    }

    #[test]
    fn absolute_viewport_after_a_legacy_relative_pan_moves_clicks_only_once() {
        let mut policy = config(PlaybackOverlay::None);
        policy.effects.mouse_click_rgba = [255; 4];
        let mut replay = RecordedEffects::new(policy, (120, 100), None).unwrap();
        for (sequence, event) in [
            RecordedInput::DesktopPointerViewport(desktop_view(0.0)),
            RecordedInput::Reset,
            RecordedInput::Click(RecordedMouseClick {
                x: 60,
                y: 20,
                button: InputMouseButton::Left,
                down: true,
                key: KeyEvent {
                    at_ms: 2,
                    key: 1,
                    down: true,
                    label: "Left".into(),
                    modifiers: vec![],
                },
            }),
            RecordedInput::PointerViewport(snow_recording_model::PointerTransform {
                scale: [1.0; 2],
                offset: [-20.0, 0.0],
            }),
            RecordedInput::DesktopPointerViewport(desktop_view(20.0)),
            RecordedInput::DesktopPointerSample(DesktopPointerSample {
                at_ms: 5,
                position: Some((60.0, 20.0)),
                cursor_visible: true,
                break_before: false,
            }),
        ]
        .into_iter()
        .enumerate()
        {
            replay
                .observe(&input(sequence as u64, sequence as u64, event))
                .unwrap();
        }
        assert_eq!(replay.input_effects.clicks[0].x, 40);
        assert_eq!(
            replay
                .input_effects
                .desktop_sample_in_view()
                .unwrap()
                .position,
            Some((40, 20))
        );
    }

    #[test]
    fn delayed_desktop_samples_render_the_same_after_an_intermediate_cleanup_frame() {
        let mut policy = config(PlaybackOverlay::None);
        policy.effects.mouse_trail_rgba = [255, 0, 0, 255];
        let mut frequent = RecordedEffects::new(policy.clone(), (120, 100), None).unwrap();
        let mut sparse = RecordedEffects::new(policy, (120, 100), None).unwrap();
        let sample = |at_ms, x| {
            RecordedInput::DesktopPointerSample(DesktopPointerSample {
                position: Some((x, 30.0)),
                at_ms,
                cursor_visible: true,
                break_before: false,
            })
        };
        let draw = |replay: &mut RecordedEffects, at| {
            let mut rgba = pixels();
            replay.apply_rgba(&mut rgba, frame(at, at, 0.0)).unwrap();
            rgba
        };
        for replay in [&mut frequent, &mut sparse] {
            replay
                .observe(&input(
                    0,
                    0,
                    RecordedInput::DesktopPointerViewport(desktop_view(0.0)),
                ))
                .unwrap();
            replay.observe(&input(1, 0, sample(0, 10.0))).unwrap();
            replay.observe(&input(2, 50, sample(50, 50.0))).unwrap();
            assert_ne!(draw(replay, 50), pixels());
        }
        assert_eq!(draw(&mut frequent, 550), pixels());
        for replay in [&mut frequent, &mut sparse] {
            replay.observe(&input(3, 560, sample(540, 100.0))).unwrap();
        }
        let actual = draw(&mut frequent, 560);
        assert_ne!(actual, pixels());
        assert_eq!(actual, draw(&mut sparse, 560));

        // An older observation can arrive later in the store. It must not rewind
        // the current pointer or break the stroke made by the newer observation.
        let revision = frequent.observation_revision();
        frequent
            .observe(&input(
                4,
                570,
                RecordedInput::DesktopPointerSample(DesktopPointerSample {
                    at_ms: 510,
                    position: None,
                    cursor_visible: false,
                    break_before: true,
                }),
            ))
            .unwrap();
        assert_eq!(frequent.observation_revision(), revision);
        assert_eq!(
            frequent
                .input_effects
                .desktop_sample_in_view()
                .unwrap()
                .highlight_position(),
            Some((100, 30))
        );
        assert_eq!(draw(&mut frequent, 570), draw(&mut sparse, 570));
        assert_eq!(draw(&mut frequent, 1040), pixels());
        assert!(!frequent.needs_frame(1040));
    }

    #[test]
    fn stationary_cursor_samples_do_not_invalidate_visible_pixels() {
        let mut effects =
            RecordedEffects::new(config(PlaybackOverlay::None), (120, 100), None).unwrap();
        let cursor = CursorFrameRecord {
            timestamp_ms: 0,
            x: 10,
            y: 20,
            visible: true,
            shape_id: Some(1),
        };
        effects
            .observe(&input(0, 0, RecordedInput::Cursor(cursor.clone())))
            .unwrap();
        let revision = effects.observation_revision();
        effects
            .observe(&input(
                1,
                33,
                RecordedInput::Cursor(CursorFrameRecord {
                    timestamp_ms: 33,
                    ..cursor.clone()
                }),
            ))
            .unwrap();
        assert_eq!(effects.observation_revision(), revision);
        for (i, cursor) in [
            CursorFrameRecord {
                x: 11,
                ..cursor.clone()
            },
            CursorFrameRecord {
                visible: false,
                ..cursor.clone()
            },
            CursorFrameRecord {
                shape_id: Some(2),
                ..cursor
            },
        ]
        .into_iter()
        .enumerate()
        {
            let revision = effects.observation_revision();
            effects
                .observe(&input(i as u64 + 2, 34, RecordedInput::Cursor(cursor)))
                .unwrap();
            assert_ne!(effects.observation_revision(), revision);
        }
    }
    #[test]
    fn stationary_pointer_observations_keep_settled_frames_reusable() {
        let mut policy = config(PlaybackOverlay::None);
        policy.effects.show_cursor = false;
        policy.effects.mouse_trail_rgba = [255; 4];
        let mut effects = RecordedEffects::new(policy, (120, 100), None).unwrap();
        let mut sequence = 0;
        for position in [Some((30, 40)), None] {
            effects
                .observe(&input(
                    sequence,
                    sequence * 10,
                    RecordedInput::Pointer {
                        position,
                        continuity: 0,
                        at_ms: sequence * 10,
                    },
                ))
                .unwrap();
            effects
                .apply_rgba(&mut pixels(), frame(sequence, sequence * 10, 0.0))
                .unwrap();
            let revision = effects.observation_revision();
            for _ in 0..100 {
                sequence += 1;
                let at = sequence * 10;
                effects
                    .observe(&input(
                        sequence,
                        at,
                        RecordedInput::Pointer {
                            position,
                            continuity: 0,
                            at_ms: at,
                        },
                    ))
                    .unwrap();
                assert_eq!(effects.observation_revision(), revision);
                assert!(
                    !effects.needs_frame(at),
                    "stationary input cannot animate a settled trail"
                );
            }
            sequence += 1;
        }
    }

    #[test]
    fn held_pointer_composition_matches_redraw_across_breaks_future_input_and_expiry() {
        let mut policy = config(PlaybackOverlay::None);
        policy.effects.show_cursor = false;
        policy.effects.mouse_trail_rgba = [255, 40, 60, 180];
        let mut held = RecordedEffects::new(policy.clone(), (120, 100), None).unwrap();
        let mut reference = RecordedEffects::new(policy, (120, 100), None).unwrap();
        let mut previous = None;
        let mut previous_idle = false;
        let mut retained = pixels();
        let mut skipped = 0;
        let mut sequence = 0;
        for index in 0..400 {
            let at = index * 10;
            let position = match index {
                0..20 => Some((20, 40)),
                20..40 => Some((20 + index as i32, 40)),
                40..100 => Some((60, 40)),
                100..110 => None,
                110..120 => Some((70, 40)),
                120..140 => Some((70, 40 + (index - 120) as i32)),
                _ => Some((70, 60)),
            };
            // An exit followed by re-entry in the same output slot must break the path.
            if index == 125 {
                let event = input(
                    sequence,
                    at,
                    RecordedInput::Pointer {
                        position: None,
                        continuity: 0,
                        at_ms: at,
                    },
                );
                held.observe(&event).unwrap();
                reference.observe(&event).unwrap();
                sequence += 1;
            }
            let event = input(
                sequence,
                at,
                RecordedInput::Pointer {
                    position,
                    continuity: u64::from(index >= 130),
                    at_ms: if index == 20 { at + 30 } else { at },
                },
            );
            held.observe(&event).unwrap();
            reference.observe(&event).unwrap();
            sequence += 1;
            let revision = held.observation_revision();
            if previous == Some(revision) && previous_idle && !held.needs_frame(at) {
                skipped += 1;
            } else {
                retained = pixels();
                held.apply_rgba(&mut retained, frame(index, at, 0.0))
                    .unwrap();
            }
            let mut expected = pixels();
            reference
                .apply_rgba(&mut expected, frame(index, at, 0.0))
                .unwrap();
            assert_eq!(retained, expected, "pointer output at {at} ms");
            previous = Some(revision);
            previous_idle = !held.needs_frame(at);
        }
        assert!(
            skipped > 200,
            "settled observations should retain their composition"
        );
    }

    #[test]
    fn future_pointer_observation_wakes_idle_replay_on_its_source_clock() {
        let mut policy = config(PlaybackOverlay::None);
        policy.effects.show_cursor = false;
        policy.effects.mouse_trail_rgba = [255; 4];
        let mut effects = RecordedEffects::new(policy, (120, 100), None).unwrap();
        effects
            .observe(&input(
                0,
                0,
                RecordedInput::Pointer {
                    position: Some((30, 40)),
                    continuity: 0,
                    at_ms: 100,
                },
            ))
            .unwrap();
        effects.apply_rgba(&mut pixels(), frame(0, 0, 0.0)).unwrap();
        assert!(!effects.needs_frame(99));
        assert!(effects.needs_frame(100));
        effects
            .apply_rgba(&mut pixels(), frame(3, 100, 0.0))
            .unwrap();
        assert!(!effects.pointer.has_due_observation(100));
    }
    #[test]
    fn observation_revision_tracks_visible_inputs_and_webcam_replacement() {
        let mut policy = config(PlaybackOverlay::None);
        policy.effects.show_cursor = false;
        let mut effects = RecordedEffects::new(policy.clone(), (120, 100), None).unwrap();
        effects
            .observe(&input(
                0,
                0,
                RecordedInput::Pointer {
                    position: Some((10, 10)),
                    continuity: 0,
                    at_ms: 0,
                },
            ))
            .unwrap();
        effects
            .observe(&input(
                1,
                0,
                RecordedInput::Key(KeyEvent {
                    at_ms: 0,
                    key: 65,
                    down: true,
                    label: "A".into(),
                    modifiers: Vec::new(),
                }),
            ))
            .unwrap();
        assert_eq!(
            effects.observation_revision(),
            0,
            "disabled effects cannot change output"
        );
        let camera = snow_webcam::Frame {
            revision: 1,
            at: std::time::Instant::now(),
            size: 1,
            rgba: Arc::new(vec![255; 4]),
        };
        let style = snow_recording_model::WebcamStyle::default();
        effects.set_webcam_frame(Some(&camera), style);
        let revision = effects.observation_revision();
        effects.set_webcam_frame(Some(&camera), style);
        assert_eq!(effects.observation_revision(), revision);
        effects.set_webcam_frame(None, style);
        assert_ne!(
            effects.observation_revision(),
            revision,
            "hiding a webcam changes pixels"
        );

        policy.effects.show_cursor = true;
        policy.effects.mouse_trail_rgba = [255; 4];
        policy.effects.mouse_click_rgba = [255; 4];
        let mut effects = RecordedEffects::new(policy, (120, 100), None).unwrap();
        for (sequence, event) in [
            RecordedInput::CursorShape(CursorShapeRecord {
                shape_id: 1,
                hotspot_x: 0,
                hotspot_y: 0,
                width: 1,
                height: 1,
                mode: CursorShapeCompositionMode::AlphaBlend,
                shape_rgba: vec![255; 4],
            }),
            RecordedInput::Cursor(CursorFrameRecord {
                timestamp_ms: 0,
                x: 10,
                y: 10,
                visible: true,
                shape_id: Some(1),
            }),
            RecordedInput::Pointer {
                position: Some((10, 10)),
                continuity: 0,
                at_ms: 0,
            },
            RecordedInput::Click(RecordedMouseClick {
                x: 10,
                y: 10,
                button: InputMouseButton::Left,
                down: true,
                key: KeyEvent {
                    at_ms: 0,
                    key: 0x200,
                    down: true,
                    label: "Left click".into(),
                    modifiers: Vec::new(),
                },
            }),
            RecordedInput::Reset,
        ]
        .into_iter()
        .enumerate()
        {
            let revision = effects.observation_revision();
            effects.observe(&input(sequence as u64, 0, event)).unwrap();
            assert_ne!(effects.observation_revision(), revision);
        }
    }
    #[test]
    fn recorded_highlight_uses_configured_output_pixel_radius() {
        let mut policy = config(PlaybackOverlay::None);
        policy.effects.mouse_highlight_rgba = [255, 255, 0, 255];
        policy.effects.mouse_highlight_radius = 8;
        let mut effects = RecordedEffects::new(policy, (240, 200), None).unwrap();
        effects
            .observe(&input(
                0,
                0,
                RecordedInput::Cursor(CursorFrameRecord {
                    timestamp_ms: 0,
                    x: 120,
                    y: 100,
                    visible: true,
                    shape_id: None,
                }),
            ))
            .unwrap();
        let mut output = pixels();
        effects.apply_rgba(&mut output, frame(0, 0, 0.0)).unwrap();
        assert_eq!(
            &output[(50 * 120 + 66) * 4..(50 * 120 + 66) * 4 + 4],
            &if cfg!(windows) {
                [20, 40, 0, 255]
            } else {
                [255, 255, 0, 255]
            }
        );
        assert_eq!(
            &output[(50 * 120 + 68) * 4..(50 * 120 + 68) * 4 + 4],
            &[20, 40, 60, 255]
        );
    }
    struct Glyph;
    impl KeycapRasterizer for Glyph {
        fn rasterize(
            &mut self,
            _: &str,
            _: f32,
        ) -> Result<crate::keyboard_overlay::Keycap, String> {
            Ok(crate::keyboard_overlay::Keycap {
                width: 8,
                height: 12,
                pixels: [255; 4].repeat(8 * 12),
            })
        }
    }

    #[test]
    fn held_keycap_frames_match_redraw_across_bursts_future_reversal_and_reset() {
        let size = (320, 240);
        let mut policy = config(PlaybackOverlay::None);
        policy.output_width = size.0;
        policy.output_height = size.1;
        policy.effects.show_cursor = false;
        policy.effects.show_keyboard = true;
        policy.effects.record_mouse_scrolling = true;
        policy.effects.keyboard = Some(KeyboardOverlayConfig {
            font: None,
            keycap_size: 64,
            background_rgba: [0; 4],
            text_rgba: [255; 4],
            border_rgba: [0; 4],
            labels: Default::default(),
        });
        let mut held = RecordedEffects::new(policy.clone(), size, Some(Box::new(Glyph))).unwrap();
        let mut reference = RecordedEffects::new(policy, size, Some(Box::new(Glyph))).unwrap();
        let pristine = || [20, 40, 60, 255].repeat((size.0 * size.1) as usize);
        let mut retained = pristine();
        let mut previous = None;
        let mut previous_idle = false;
        let mut sequence = 0;
        let mut skipped = 0;
        for index in 0..400 {
            let now = index * 10;
            let event = match index {
                0 | 230 => Some(RecordedInput::Key(KeyEvent {
                    at_ms: now,
                    key: 65,
                    down: true,
                    label: "A".into(),
                    modifiers: vec![],
                })),
                1..=60 | 210 => Some(RecordedInput::Scroll(KeyEvent {
                    at_ms: if index == 210 { 2200 } else { now },
                    key: if index <= 30 || index == 210 {
                        0x205
                    } else {
                        0x206
                    },
                    down: true,
                    label: "Scroll".into(),
                    modifiers: vec![],
                })),
                211 => Some(RecordedInput::KeyboardReset),
                _ => None,
            };
            if let Some(event) = event {
                let event = input(sequence, now, event);
                held.observe(&event).unwrap();
                reference.observe(&event).unwrap();
                sequence += 1;
            }
            let revision = held.observation_revision();
            if previous == Some(revision) && previous_idle && !held.needs_frame(now) {
                skipped += 1;
            } else {
                retained = pristine();
                held.apply_rgba(&mut retained, frame(index, now, 0.0))
                    .unwrap();
            }
            let mut expected = pristine();
            reference
                .apply_rgba(&mut expected, frame(index, now, 0.0))
                .unwrap();
            assert_eq!(retained, expected, "held keycaps at {now} ms");
            previous = Some(revision);
            previous_idle = !held.needs_frame(now);
        }
        assert!(
            skipped > 250,
            "unchanged scroll observations must keep settled pixels reusable"
        );
    }
    #[test]
    fn actual_live_preview_and_replay_match_clocked_inputs_resets_and_expiry() {
        use crate::preview::{EffectsPreview, PreviewConfig};
        use crate::surface::TILE_SIZE;

        let size = (512, 256);
        let style = KeyboardOverlayConfig {
            font: None,
            keycap_size: 32,
            background_rgba: [0; 4],
            text_rgba: [255; 4],
            border_rgba: [0; 4],
            labels: BTreeMap::new(),
        };
        let effects = EffectsConfig {
            show_cursor: false,
            keyboard: Some(style.clone()),
            show_keyboard: true,
            mouse_trail_rgba: [255, 40, 60, 180],
            mouse_click_rgba: [40, 180, 255, 160],
            ..EffectsConfig::default()
        };
        let mut live = EffectsPreview::new(
            PreviewConfig {
                keyboard_filter: Default::default(),
                webcam: None,
                region: (0, 0, size.0, size.1),
                canvas: size,
                output: size,
                trail: effects.mouse_trail_rgba,
                trail_duration_ms: effects.mouse_trail_duration_ms,
                click: effects.mouse_click_rgba,
                highlight_radius: snow_recording_model::render::DEFAULT_MOUSE_HIGHLIGHT_RADIUS,
                highlight: [0; 4],
                record_mouse_clicks: false,
                record_mouse_scrolling: false,
                show_keyboard: true,
                keyboard: Some(style),
                generation: 0,
            },
            Some(Box::new(Glyph)),
        );
        let mut replay = RecordedEffects::new_with_rasterizers(
            RenderConfig {
                output_width: size.0,
                output_height: size.1,
                output_fps: 60,
                effects,
                playback_overlay: PlaybackOverlay::None,
            },
            size,
            Some(Box::new(Glyph)),
            None,
        )
        .unwrap();
        let viewport =
            RecordedInput::DesktopPointerViewport(live.trail.desktop_viewport().unwrap());
        replay.observe(&input(0, 0, viewport)).unwrap();
        let mut sequence = 1;
        for (index, at) in [0, 17, 34, 51, 100, 200, 500, 800, 2000]
            .into_iter()
            .enumerate()
        {
            let position = (30 + index as i32 * 20, 60);
            let continuity = u64::from(at >= 51);
            live.observe_input(Some(position), at, continuity);
            replay
                .observe(&input(
                    sequence,
                    at,
                    RecordedInput::DesktopPointerSample(DesktopPointerSample {
                        position: Some((f64::from(position.0), f64::from(position.1))),
                        cursor_visible: true,
                        break_before: at == 51,
                        at_ms: at,
                    }),
                ))
                .unwrap();
            sequence += 1;
            if at == 17 {
                live.click(RenderClick {
                    timestamp_ms: at,
                    x: position.0,
                    y: position.1,
                    button: ObservedMouseButton::Left,
                });
                replay
                    .observe(&input(
                        sequence,
                        at,
                        RecordedInput::Click(RecordedMouseClick {
                            x: position.0,
                            y: position.1,
                            button: InputMouseButton::Left,
                            down: true,
                            key: KeyEvent {
                                at_ms: at,
                                key: 0x200,
                                down: true,
                                label: "Left click".into(),
                                modifiers: vec![],
                            },
                        }),
                    ))
                    .unwrap();
                sequence += 1;
                // Both adapters must sort observation times stably, while
                // retaining equal-time press/release admission order.
                for (at_ms, down) in [(100, false), (34, true), (34, false)] {
                    let key = KeyEvent {
                        at_ms,
                        key: 65,
                        down,
                        label: "Captured A".into(),
                        modifiers: vec![(0x11, "Ctrl".into())],
                    };
                    live.key_event(key.clone());
                    replay
                        .observe(&input(sequence, at, RecordedInput::Key(key)))
                        .unwrap();
                    sequence += 1;
                }
            }
            if at == 500 {
                live.input_effects.reset_inputs(at);
                live.observe(None, at);
                replay
                    .observe(&input(sequence, at, RecordedInput::Reset))
                    .unwrap();
                sequence += 1;
            }
            let live = live.render(at).unwrap();
            let replay = replay.render_tiles(frame(index as u64, at, 0.0)).unwrap();
            let mut expected = HashMap::new();
            for tile in live.iter() {
                let pixels = expected
                    .entry((tile.x, tile.y))
                    .or_insert_with(|| vec![0u8; (TILE_SIZE * TILE_SIZE * 4) as usize]);
                for (destination, source) in
                    pixels.chunks_exact_mut(4).zip(tile.pixels.chunks_exact(4))
                {
                    for channel in 0..4 {
                        destination[channel] = (u32::from(source[channel])
                            + (u32::from(destination[channel]) * (255 - u32::from(source[3]))
                                + 127)
                                / 255)
                            .min(255) as u8;
                    }
                }
            }
            assert_eq!(replay.len(), expected.len(), "sparse layer count at {at}");
            for tile in replay {
                assert_eq!(
                    tile.pixels.as_slice(),
                    expected[&(tile.x, tile.y)].as_slice(),
                    "sparse live/replay pixels at {at}"
                );
            }
        }
    }
    #[test]
    fn cursor_samples_do_not_double_count_trail_and_coalesced_points_keep_observation_age() {
        let mut policy = config(PlaybackOverlay::None);
        policy.effects.show_cursor = false;
        policy.effects.mouse_trail_rgba = [255, 40, 60, 180];
        policy.effects.mouse_trail_duration_ms = 100;
        let mut replay = RecordedEffects::new(policy, (120, 100), None).unwrap();
        let mut sequence = 0;
        let mut reference = InputEffectsState::new(100);
        for (at, x, visible) in [
            (0, 10, true),
            (10, 20, true),
            (15, 80, false),
            (20, 90, true),
        ] {
            replay
                .observe(&input(
                    sequence,
                    at,
                    RecordedInput::Cursor(CursorFrameRecord {
                        timestamp_ms: at,
                        x,
                        y: 50,
                        visible,
                        shape_id: None,
                    }),
                ))
                .unwrap();
            sequence += 1;
        }
        assert!(replay.render_tiles(frame(0, 20, 0.0)).unwrap().is_empty());
        for (index, observed) in [20, 40].into_iter().enumerate() {
            for (at_ms, x) in [(observed - 10, 50), (observed, 30 + index as i32 * 50)] {
                replay
                    .observe(&input(
                        sequence,
                        50 + index as u64 * 20,
                        RecordedInput::Pointer {
                            position: Some((x, 50)),
                            continuity: 0,
                            at_ms,
                        },
                    ))
                    .unwrap();
                sequence += 1;
            }
            reference.observe_pointer(
                Some((30 + index as i32 * 50, 50)),
                (120, 100),
                (120, 100),
                observed,
            );
            let rendered = 50 + index as u64 * 20;
            let actual = replay
                .render_tiles(frame(index as u64 + 1, rendered, 0.0))
                .unwrap();
            let mut surface = TileSurface::new((120, 100));
            reference
                .trail
                .draw_to(&mut surface, rendered, [255, 40, 60, 180]);
            let expected = surface.snapshot();
            assert_eq!(actual.len(), expected.len());
            for (actual, expected) in actual.iter().zip(expected) {
                assert_eq!(actual.pixels, expected.pixels);
            }
        }
        assert!(replay.render_tiles(frame(3, 140, 0.0)).unwrap().is_empty());
    }

    #[test]
    fn independently_sampled_replay_preserves_turns_and_sample_ages() {
        const SIZE: (u32, u32) = (120, 100);
        const COLOR: [u8; 4] = [255, 40, 60, 180];
        let mut policy = config(PlaybackOverlay::None);
        policy.effects.show_cursor = false;
        policy.effects.mouse_trail_rgba = COLOR;
        policy.effects.mouse_trail_duration_ms = 100;
        let mut replay = RecordedEffects::new(policy.clone(), SIZE, None).unwrap();
        let mut coalesced = RecordedEffects::new(policy, SIZE, None).unwrap();
        let mut live = InputEffectsState::new(100);
        let points = [(5, (10, 10)), (14, (105, 10)), (22, (105, 90))];
        for (sequence, (at_ms, position)) in points.into_iter().enumerate() {
            let sample = PointerSample {
                position: Some(position),
                at_ms,
                cursor_visible: true,
                break_before: false,
            };
            replay
                .observe(&input(
                    sequence as u64,
                    at_ms,
                    RecordedInput::PointerSample(sample),
                ))
                .unwrap();
            live.observe_pointer_sample(sample, SIZE, SIZE);
            if sequence != 1 {
                coalesced
                    .observe(&input(
                        sequence as u64,
                        at_ms,
                        RecordedInput::PointerSample(sample),
                    ))
                    .unwrap();
            }
        }
        let mut surface = TileSurface::new(SIZE);
        live.trail.draw_to(&mut surface, 41, COLOR);
        let tiles = |tiles: Vec<Tile>| {
            tiles
                .into_iter()
                .map(|tile| (tile.x, tile.y, tile.pixels))
                .collect::<Vec<_>>()
        };
        let rendered = tiles(replay.render_tiles(frame(0, 41, 0.0)).unwrap());
        assert!(!rendered.is_empty());
        assert_eq!(rendered, tiles(surface.snapshot()));
        assert_ne!(
            rendered,
            tiles(coalesced.render_tiles(frame(0, 41, 0.0)).unwrap())
        );
        let revision = replay.observation_revision();
        let stationary = PointerSample {
            position: Some((105, 90)),
            at_ms: 118,
            cursor_visible: true,
            break_before: false,
        };
        replay
            .observe(&input(3, 118, RecordedInput::PointerSample(stationary)))
            .unwrap();
        assert_eq!(replay.observation_revision(), revision);
        assert!(replay.render_tiles(frame(1, 122, 0.0)).unwrap().is_empty());
    }

    #[test]
    fn sampled_highlight_and_cursor_use_the_latest_visible_position() {
        let mut policy = config(PlaybackOverlay::None);
        policy.effects.mouse_highlight_rgba = [255, 255, 0, 128];
        policy.effects.mouse_highlight_radius = 8;
        let mut effects = RecordedEffects::new(policy, (120, 100), None).unwrap();
        let cursor_rgba = [15, 35, 255, 255];
        for (sequence, event) in [
            RecordedInput::CursorShape(CursorShapeRecord {
                shape_id: 1,
                hotspot_x: 0,
                hotspot_y: 0,
                width: 1,
                height: 1,
                mode: CursorShapeCompositionMode::AlphaBlend,
                shape_rgba: cursor_rgba.to_vec(),
            }),
            RecordedInput::Cursor(CursorFrameRecord {
                timestamp_ms: 0,
                x: 20,
                y: 20,
                visible: true,
                shape_id: Some(1),
            }),
        ]
        .into_iter()
        .enumerate()
        {
            effects.observe(&input(sequence as u64, 0, event)).unwrap();
        }
        for (sequence, position, at_ms, cursor_visible) in [
            (2, (55, 50), 10, true),
            (3, (95, 60), 20, true),
            (4, (95, 60), 35, false),
        ] {
            effects
                .observe(&input(
                    sequence,
                    at_ms,
                    RecordedInput::PointerSample(PointerSample {
                        position: Some(position),
                        at_ms,
                        cursor_visible,
                        break_before: false,
                    }),
                ))
                .unwrap();
            if at_ms == 20 {
                let tiles = effects.render_tiles(frame(1, 30, 0.0)).unwrap();
                assert_eq!(tiles.len(), 1);
                let pixel = |x: usize, y: usize| &tiles[0].pixels[(y * 128 + x) * 4..][..4];
                assert_eq!(pixel(95, 60), cursor_rgba);
                assert_ne!(pixel(96, 60), [0; 4]);
                assert_eq!(pixel(20, 20), [0; 4]);
                assert_eq!(pixel(55, 50), [0; 4]);
            }
        }
        assert!(effects.render_tiles(frame(2, 40, 0.0)).unwrap().is_empty());
    }

    #[test]
    fn masked_cursor_preserves_exact_copy_xor_and_clipped_hotspots() {
        let mut effects =
            RecordedEffects::new(config(PlaybackOverlay::None), (120, 100), None).unwrap();
        effects
            .observe(&input(
                0,
                0,
                RecordedInput::CursorShape(CursorShapeRecord {
                    shape_id: 1,
                    hotspot_x: 0,
                    hotspot_y: 0,
                    width: 3,
                    height: 1,
                    mode: CursorShapeCompositionMode::MaskedColor,
                    shape_rgba: vec![200, 100, 50, 0, 255, 255, 255, 255, 0, 0, 0, 255],
                }),
            ))
            .unwrap();
        effects
            .observe(&input(
                1,
                0,
                RecordedInput::Cursor(CursorFrameRecord {
                    timestamp_ms: 0,
                    x: 0,
                    y: 0,
                    visible: true,
                    shape_id: Some(1),
                }),
            ))
            .unwrap();
        let mut output = pixels();
        effects.apply_rgba(&mut output, frame(0, 0, 0.0)).unwrap();
        assert_eq!(
            &output[..12],
            &[200, 100, 50, 255, 235, 215, 195, 255, 20, 40, 60, 255]
        );
        assert!(effects.render_tiles(frame(0, 0, 0.0)).is_err());
    }
    #[test]
    fn replayed_click_matches_shared_live_rasterizer_and_reset_clears_history() {
        let mut policy = config(PlaybackOverlay::None);
        policy.effects.show_cursor = false;
        policy.effects.mouse_click_rgba = [30, 180, 255, 180];
        let mut effects = RecordedEffects::new(policy, (120, 100), None).unwrap();
        effects
            .observe(&input(
                0,
                0,
                RecordedInput::Click(RecordedMouseClick {
                    x: 60,
                    y: 50,
                    button: InputMouseButton::Left,
                    down: true,
                    key: KeyEvent {
                        at_ms: 0,
                        key: 0x200,
                        down: true,
                        label: "Left click".into(),
                        modifiers: vec![],
                    },
                }),
            ))
            .unwrap();
        let mut expected = pixels();
        draw_clicks_to(
            &mut RgbaSurface {
                pixels: &mut expected,
                dimensions: (120, 100),
            },
            &VecDeque::from([RenderClick {
                timestamp_ms: 0,
                x: 60,
                y: 50,
                button: ObservedMouseButton::Left,
            }]),
            200,
            [30, 180, 255, 180],
            (120, 100),
        );
        let mut output = pixels();
        effects.apply_rgba(&mut output, frame(6, 200, 0.0)).unwrap();
        assert_eq!(output, expected);
        effects
            .observe(&input(1, 201, RecordedInput::Reset))
            .unwrap();
        let mut reset = pixels();
        effects.apply_rgba(&mut reset, frame(7, 234, 0.0)).unwrap();
        assert_eq!(reset, pixels());
    }
    #[test]
    fn playback_bar_advances_when_source_is_static_and_replay_is_idempotent() {
        let mut effects = RecordedEffects::new(
            config(PlaybackOverlay::ProgressBar {
                height: PlaybackOverlay::DEFAULT_BAR_HEIGHT,
                rgba: [22, 119, 255, 255],
            }),
            (120, 100),
            None,
        )
        .unwrap();
        let mut start = pixels();
        effects.apply_rgba(&mut start, frame(0, 0, 0.0)).unwrap();
        let mut end = pixels();
        effects.apply_rgba(&mut end, frame(1, 33, 1.0)).unwrap();
        assert_eq!(
            &end[(99 * 120) * 4..(99 * 120) * 4 + 4],
            &[22, 119, 255, 255]
        );
        assert_ne!(start, end);
        let mut repeated = pixels();
        effects
            .apply_rgba(&mut repeated, frame(1, 33, 1.0))
            .unwrap();
        assert_eq!(end, repeated);
        assert!(effects.apply_rgba(&mut repeated, frame(0, 0, 0.0)).is_err());
    }
    #[test]
    fn captured_mouse_buttons_and_key_labels_survive_admission_and_future_timing() {
        let mut policy = config(PlaybackOverlay::None);
        policy.effects.show_cursor = false;
        policy.effects.record_mouse_clicks = true;
        policy.effects.keyboard = Some(KeyboardOverlayConfig {
            font: None,
            keycap_size: 32,
            background_rgba: [0; 4],
            text_rgba: [255; 4],
            border_rgba: [0; 4],
            labels: BTreeMap::new(),
        });
        let mut effects = RecordedEffects::new(policy, (120, 100), Some(Box::new(Glyph))).unwrap();
        effects
            .observe(&input(
                0,
                0,
                RecordedInput::Click(RecordedMouseClick {
                    x: 60,
                    y: 50,
                    button: InputMouseButton::Button5,
                    down: true,
                    key: KeyEvent {
                        at_ms: 100,
                        key: 0x204,
                        down: true,
                        label: "Captured fifth button".into(),
                        modifiers: vec![],
                    },
                }),
            ))
            .unwrap();
        assert_eq!(effects.observation_revision(), 0);
        assert!(!effects.needs_frame(99));
        let mut before = pixels();
        effects.apply_rgba(&mut before, frame(0, 99, 0.0)).unwrap();
        assert_eq!(before, pixels());
        assert!(effects.needs_frame(100));
        let mut after = pixels();
        effects.apply_rgba(&mut after, frame(1, 100, 0.0)).unwrap();
        assert_ne!(after, pixels());
    }
    #[test]
    fn time_badge_requires_timeline_and_uses_finalized_duration() {
        let policy = config(PlaybackOverlay::PlaybackTime { rgba: [255; 4] });
        let mut effects =
            RecordedEffects::new_with_rasterizers(policy, (120, 100), None, Some(Box::new(Glyph)))
                .unwrap()
                .with_timeline(FinalizedTimeline::new(3_600_000, 30).unwrap());
        let mut output = pixels();
        effects
            .apply_rgba(&mut output, frame(30, 1000, 0.001))
            .unwrap();
        assert_eq!(effects.playback_caption(), "0:00:01 / 1:00:00");
        assert_ne!(output, pixels());
    }
    #[test]
    fn trimmed_time_badge_uses_a_rebased_clock_and_trimmed_total() {
        let policy = config(PlaybackOverlay::PlaybackTime { rgba: [255; 4] });
        let mut effects =
            RecordedEffects::new_with_rasterizers(policy, (120, 100), None, Some(Box::new(Glyph)))
                .unwrap()
                .with_timeline(FinalizedTimeline::new(3000, 30).unwrap())
                .with_playback_origin(5000);
        effects
            .apply_rgba(&mut pixels(), frame(0, 5000, 0.0))
            .unwrap();
        assert_eq!(effects.playback_caption(), "00:00 / 00:03");
        effects
            .apply_rgba(&mut pixels(), frame(30, 6000, 0.5))
            .unwrap();
        assert_eq!(effects.playback_caption(), "00:01 / 00:03");
    }

    #[test]
    fn retimed_playback_badge_and_source_effects_use_independent_clocks() {
        let mut policy = config(PlaybackOverlay::PlaybackTime { rgba: [255; 4] });
        policy.effects.show_cursor = false;
        policy.effects.mouse_click_rgba = [30, 180, 255, 180];
        let mut source_policy = policy.clone();
        source_policy.playback_overlay = PlaybackOverlay::None;
        let mut retimed =
            RecordedEffects::new_with_rasterizers(policy, (120, 100), None, Some(Box::new(Glyph)))
                .unwrap()
                .with_timeline(FinalizedTimeline::new(4000, 30).unwrap());
        let mut source = RecordedEffects::new(source_policy, (120, 100), None).unwrap();
        let click = input(
            0,
            5000,
            RecordedInput::Click(RecordedMouseClick {
                x: 60,
                y: 80,
                button: InputMouseButton::Left,
                down: true,
                key: KeyEvent {
                    at_ms: 5000,
                    key: 0x200,
                    down: true,
                    label: "Left click".into(),
                    modifiers: vec![],
                },
            }),
        );
        retimed.observe(&click).unwrap();
        source.observe(&click).unwrap();
        let mut actual = pixels();
        let mut expected = pixels();
        retimed
            .apply_rgba_at_playback_time(&mut actual, frame(30, 5200, 0.25), 1000)
            .unwrap();
        source
            .apply_rgba(&mut expected, frame(30, 5200, 0.25))
            .unwrap();
        assert_eq!(retimed.playback_caption(), "00:01 / 00:04");
        let below_badge = 65 * 120 * 4;
        assert_eq!(actual[below_badge..], expected[below_badge..]);
        assert_ne!(expected[below_badge..], pixels()[below_badge..]);
        retimed
            .render_tiles_at_playback_time(frame(60, 6000, 0.5), 2000)
            .unwrap();
        assert_eq!(retimed.playback_caption(), "00:02 / 00:04");
    }
    #[test]
    fn top_badge_preserves_keycap_layout_and_fixed_insets_clip_tiny_frames() {
        struct RedGlyph;
        impl KeycapRasterizer for RedGlyph {
            fn rasterize(
                &mut self,
                _: &str,
                _: f32,
            ) -> Result<crate::keyboard_overlay::Keycap, String> {
                Ok(crate::keyboard_overlay::Keycap {
                    width: 8,
                    height: 12,
                    pixels: [255, 0, 0, 255].repeat(8 * 12),
                })
            }
        }
        for size in [(120, 180), (640, 480), (8, 24), (16, 22), (1, 1)] {
            let mut policy = config(PlaybackOverlay::PlaybackTime { rgba: [255; 4] });
            policy.output_width = size.0;
            policy.output_height = size.1;
            policy.effects.show_keyboard = true;
            policy.effects.keyboard = Some(KeyboardOverlayConfig {
                font: None,
                keycap_size: 32,
                background_rgba: [0; 4],
                text_rgba: [255; 4],
                border_rgba: [0; 4],
                labels: BTreeMap::new(),
            });
            let mut keyboard_policy = policy.clone();
            keyboard_policy.playback_overlay = PlaybackOverlay::None;
            let mut keyboard_only = RecordedEffects::new_with_rasterizers(
                keyboard_policy,
                size,
                Some(Box::new(RedGlyph)),
                None,
            )
            .unwrap();
            let mut badge_policy = policy.clone();
            badge_policy.effects.show_keyboard = false;
            let mut badge_only = RecordedEffects::new_with_rasterizers(
                badge_policy,
                size,
                None,
                Some(Box::new(Glyph)),
            )
            .unwrap()
            .with_timeline(FinalizedTimeline::new(10_000, 30).unwrap());
            let mut effects = RecordedEffects::new_with_rasterizers(
                policy,
                size,
                Some(Box::new(RedGlyph)),
                Some(Box::new(Glyph)),
            )
            .unwrap()
            .with_timeline(FinalizedTimeline::new(10_000, 30).unwrap());
            let key = input(
                0,
                0,
                RecordedInput::Key(KeyEvent {
                    at_ms: 0,
                    key: 65,
                    down: true,
                    label: "A".into(),
                    modifiers: vec![],
                }),
            );
            effects.observe(&key).unwrap();
            keyboard_only.observe(&key).unwrap();
            for (index, now) in [0, 80, 160, 240].into_iter().enumerate() {
                let background = [20, 40, 60, 255].repeat(size.0 as usize * size.1 as usize);
                let mut output = background.clone();
                let mut keyboard_pixels = background.clone();
                let mut badge_pixels = background.clone();
                let frame = frame(index as u64, now, 0.0);
                effects.apply_rgba(&mut output, frame).unwrap();
                keyboard_only
                    .apply_rgba(&mut keyboard_pixels, frame)
                    .unwrap();
                badge_only.apply_rgba(&mut badge_pixels, frame).unwrap();
                if size.1 < 100 {
                    assert_eq!(badge_pixels, background, "fixed timer inset clips {size:?}");
                    assert_eq!(output, background, "fixed overlay insets clip {size:?}");
                    continue;
                }
                assert_ne!(badge_pixels, background, "visible timer at {size:?}");
                let badge_bottom = badge_pixels
                    .chunks_exact(4)
                    .enumerate()
                    .filter(|(_, pixel)| *pixel != [20, 40, 60, 255])
                    .map(|(index, _)| index / size.0 as usize)
                    .max()
                    .unwrap();
                let keyboard_top = keyboard_pixels
                    .chunks_exact(4)
                    .enumerate()
                    .filter(|(_, pixel)| *pixel != [20, 40, 60, 255])
                    .map(|(index, _)| index / size.0 as usize)
                    .min()
                    .expect("visible keyboard overlay");
                assert!(badge_bottom < keyboard_top, "overlays overlap at {size:?}");
                let keyboard_start = (badge_bottom + 1) * size.0 as usize * 4;
                assert_eq!(output[keyboard_start..], keyboard_pixels[keyboard_start..]);
            }
        }
    }
    #[test]
    fn source_shapes_remain_bounded_and_missing_visible_references_fail() {
        let mut effects =
            RecordedEffects::new(config(PlaybackOverlay::None), (120, 100), None).unwrap();
        for sequence in 0..1000 {
            effects
                .observe(&input(
                    sequence,
                    0,
                    RecordedInput::CursorShape(CursorShapeRecord {
                        shape_id: sequence,
                        hotspot_x: 0,
                        hotspot_y: 0,
                        width: 1,
                        height: 1,
                        mode: CursorShapeCompositionMode::AlphaBlend,
                        shape_rgba: vec![255; 4],
                    }),
                ))
                .unwrap();
        }
        assert_eq!(effects.shapes.len(), MAX_CURSOR_SHAPES);
        assert_eq!(effects.retained_shape_bytes(), MAX_CURSOR_SHAPES * 4);
        effects
            .observe(&input(
                1000,
                0,
                RecordedInput::Cursor(CursorFrameRecord {
                    timestamp_ms: 0,
                    x: 0,
                    y: 0,
                    visible: true,
                    shape_id: Some(0),
                }),
            ))
            .unwrap();
        assert!(effects.apply_rgba(&mut pixels(), frame(0, 0, 0.0)).is_err());
    }
}
