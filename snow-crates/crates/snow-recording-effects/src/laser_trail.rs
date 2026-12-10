//! Recording-space adaptation of Excalidraw's laser effect with a two-pixel radius
//! and quadratic decay over the configured recording time window.
//! Unlike the reference, timestamps stay at the actual observation time. We smooth
//! the centerline with midpoint quadratics and round joins rather than its SVG
//! outline. This keeps sharp turns bounded and allows a reusable coverage union:
//! translucent overlaps are composited once, never darkened by repeated stamps.
use crate::surface::{RgbaSurface, Surface, TILE_SIZE};
use snow_recording_model::input::{
    DesktopPointerSample, PixelRect, PointerTrailEdge, PointerViewport,
};
use snow_recording_model::render::{DEFAULT_MOUSE_TRAIL_DURATION_MS, MOUSE_TRAIL_DURATION_MS};
use std::collections::VecDeque;

// Eight distinct reports per timestamp accommodate an 8 kHz mouse on the millisecond clock.
const MAX_SAMPLES_PER_MS: usize = 8;
const MAX_POINTS: usize = *MOUSE_TRAIL_DURATION_MS.end() as usize * MAX_SAMPLES_PER_MS + 1;
const RADIUS: f32 = 2.0;
// Retain the original 0.6 gain at the clock's one-millisecond resolution.
const SMOOTHING_TIME_MS: f64 = 0.4 / 0.6;
// A control must lie within half an output pixel of its time-interpolated position.
const LINE_TOLERANCE_PX: f32 = 0.35;

#[derive(Clone, Copy)]
struct Sample {
    // Smoothed in the input's coordinate system. x/y cache its projection for the rasterizer.
    position: (f64, f64),
    x: f32,
    y: f32,
    timestamp_ms: u64,
    connected: bool,
}

#[derive(Clone, Copy)]
struct Vertex {
    x: f32,
    y: f32,
    radius: f32,
}

impl Vertex {
    fn midpoint(self, other: Self) -> Self {
        Self {
            x: (self.x + other.x) * 0.5,
            y: (self.y + other.y) * 0.5,
            radius: (self.radius + other.radius) * 0.5,
        }
    }
}

/// A midpoint quadratic lies inside the bounds of its three control samples.
#[derive(Clone, Copy, Default)]
struct TrailVisibility {
    previous_sides: u8,
    last_two_sides: u8,
    last_candidate_ms: Option<u64>,
}

impl TrailVisibility {
    fn observe(&mut self, point: &Sample, connected: bool, clip: PixelRect) {
        let margin = RADIUS + 1.0;
        let sides = u8::from(point.x < clip.x as f32 - margin)
            | (u8::from(point.x > clip.x.saturating_add(clip.width) as f32 + margin) << 1)
            | (u8::from(point.y < clip.y as f32 - margin) << 2)
            | (u8::from(point.y > clip.y.saturating_add(clip.height) as f32 + margin) << 3);
        if connected {
            if self.last_two_sides & sides == 0 {
                self.last_candidate_ms = Some(point.timestamp_ms);
            }
            self.last_two_sides = self.previous_sides & sides;
        } else {
            self.last_two_sides = sides;
        }
        self.previous_sides = sides;
    }
}

pub struct LaserTrail {
    lifetime_ms: u64,
    points: VecDeque<Sample>,
    last_position: Option<(f64, f64)>,
    last_observation_ms: u64,
    coverage: Coverage,
    was_visible: bool,
    mapping: Option<TrailMapping>,
    // Excludes the replaceable last point of a same-millisecond burst.
    visibility_before_head: TrailVisibility,
}

#[derive(Clone, Copy, PartialEq)]
struct TrailMapping {
    desktop: Option<PointerViewport>,
    canvas: (u32, u32),
    output: (u32, u32),
}

impl TrailMapping {
    fn project(self, point: (f64, f64)) -> (f32, f32) {
        let (x, y) = self.desktop.map_or(point, |view| view.project(point));
        let coordinate = |v: f64| v.clamp(f64::from(i32::MIN), f64::from(i32::MAX)) as f32;
        (
            coordinate(x * f64::from(self.output.0) / f64::from(self.canvas.0.max(1))),
            coordinate(y * f64::from(self.output.1) / f64::from(self.canvas.1.max(1))),
        )
    }

    fn clip(self) -> PixelRect {
        let Some(view) = self.desktop else {
            return PixelRect::from_size(self.output);
        };
        let rect = view.content;
        let edge = |n: u32, src: u32, dst: u32| {
            (u64::from(n) * u64::from(dst)).div_ceil(u64::from(src)) as u32
        };
        let x = |n| edge(n, self.canvas.0, self.output.0);
        let y = |n| edge(n, self.canvas.1, self.output.1);
        PixelRect {
            x: x(rect.x),
            y: y(rect.y),
            width: x(rect.x + rect.width) - x(rect.x),
            height: y(rect.y + rect.height) - y(rect.y),
        }
    }
}

impl Default for LaserTrail {
    fn default() -> Self {
        Self::new(DEFAULT_MOUSE_TRAIL_DURATION_MS)
    }
}

impl LaserTrail {
    pub(crate) fn set_desktop_view(
        &mut self,
        view: PointerViewport,
        canvas: (u32, u32),
        output: (u32, u32),
    ) {
        self.set_mapping(TrailMapping {
            desktop: Some(view),
            canvas,
            output,
        });
    }

    pub(crate) fn desktop_viewport(&self) -> Option<PointerViewport> {
        self.mapping?.desktop
    }

    pub(crate) fn desktop_clip(&self) -> Option<PixelRect> {
        self.mapping
            .filter(|mapping| mapping.desktop.is_some())
            .map(TrailMapping::clip)
    }

    pub(crate) fn forget_desktop_view(&mut self) {
        if self.desktop_viewport().is_some() {
            self.mapping = None;
        }
    }

    fn set_mapping(&mut self, mapping: TrailMapping) {
        if self.mapping == Some(mapping) {
            return;
        }
        if self.desktop_viewport().is_some() != mapping.desktop.is_some() {
            self.clear();
        }
        self.mapping = Some(mapping);
        self.coverage.clip = mapping.clip();
        for point in &mut self.points {
            (point.x, point.y) = mapping.project(point.position);
        }
        self.refresh_visibility();
    }

    pub(crate) fn observe_desktop(&mut self, sample: DesktopPointerSample) {
        if let Some(mapping) = self.mapping.filter(|m| m.desktop.is_some()) {
            self.admit(
                sample.position,
                sample.at_ms,
                sample.break_before,
                mapping,
                true,
            );
        }
    }

    pub(crate) fn observe_edge(&mut self, edge: PointerTrailEdge) {
        if let Some(mapping) = self.mapping.filter(|m| m.desktop.is_some()) {
            // Preserve the clipped intersection even when the smoothing anchor is far from it.
            self.admit(
                Some(edge.position),
                edge.at_ms,
                edge.break_before,
                mapping,
                false,
            );
        }
    }

    fn refresh_visibility(&mut self) {
        self.visibility_before_head = TrailVisibility::default();
        for (index, point) in self
            .points
            .iter()
            .take(self.points.len().saturating_sub(1))
            .enumerate()
        {
            self.visibility_before_head.observe(
                point,
                index != 0 && point.connected,
                self.coverage.clip,
            );
        }
    }

    pub fn reproject(
        &mut self,
        source: snow_recording_model::PointerTransform,
        output: snow_recording_model::PointerTransform,
    ) {
        if self.desktop_viewport().is_some() {
            return;
        }
        self.last_position = self.last_position.map(|(x, y)| {
            let (x, y) = source.project((x as i32, y as i32));
            (f64::from(x), f64::from(y))
        });
        for point in &mut self.points {
            point.position.0 = point.position.0 * source.scale[0] + source.offset[0];
            point.position.1 = point.position.1 * source.scale[1] + source.offset[1];
            point.x = (f64::from(point.x) * output.scale[0] + output.offset[0])
                .clamp(f64::from(i32::MIN), f64::from(i32::MAX)) as f32;
            point.y = (f64::from(point.y) * output.scale[1] + output.offset[1])
                .clamp(f64::from(i32::MIN), f64::from(i32::MAX)) as f32;
        }
        self.refresh_visibility();
    }
    pub fn new(lifetime_ms: u64) -> Self {
        Self {
            lifetime_ms: lifetime_ms.max(1),
            points: VecDeque::new(),
            last_position: None,
            last_observation_ms: 0,
            coverage: Coverage::default(),
            was_visible: false,
            mapping: None,
            visibility_before_head: TrailVisibility::default(),
        }
    }

    pub fn set_lifetime_ms(&mut self, lifetime_ms: u64) {
        self.lifetime_ms = lifetime_ms.max(1);
    }

    pub fn clear(&mut self) {
        self.points.clear();
        self.last_position = None;
        self.last_observation_ms = 0;
        self.was_visible = false;
        self.visibility_before_head = TrailVisibility::default();
    }

    pub fn observe(
        &mut self,
        position: Option<(i32, i32)>,
        source_size: (u32, u32),
        output_size: (u32, u32),
        timestamp_ms: u64,
    ) {
        let mapping = TrailMapping {
            desktop: None,
            canvas: source_size,
            output: output_size,
        };
        self.set_mapping(mapping);
        self.admit(
            position.map(|(x, y)| (f64::from(x), f64::from(y))),
            timestamp_ms,
            false,
            mapping,
            true,
        );
    }

    fn admit(
        &mut self,
        position: Option<(f64, f64)>,
        timestamp_ms: u64,
        break_before: bool,
        mapping: TrailMapping,
        smooth: bool,
    ) {
        // A delayed observation is valid until a newer observation from this stream has arrived.
        if timestamp_ms < self.last_observation_ms {
            return;
        }
        self.last_observation_ms = timestamp_ms;
        self.expire(timestamp_ms);
        let previous = std::mem::replace(&mut self.last_position, position);
        let Some(raw) = position.filter(|&raw| {
            break_before
                || previous != Some(raw)
                || (!smooth && self.points.back().is_some_and(|last| last.position != raw))
        }) else {
            return;
        };
        let len = self.points.len();
        let overflow = len >= MAX_SAMPLES_PER_MS
            && self.points[len - MAX_SAMPLES_PER_MS].timestamp_ms == timestamp_ms;
        if overflow {
            self.points.pop_back();
        } else if let Some(head) = self.points.back() {
            self.visibility_before_head.observe(
                head,
                len > 1 && head.connected,
                self.coverage.clip,
            );
        }
        let connected = !overflow && !break_before && previous.is_some() && !self.points.is_empty();
        let position = if connected && smooth {
            self.smooth(raw, timestamp_ms, mapping.desktop.is_some())
        } else {
            raw
        };
        let (x, y) = mapping.project(position);
        if self.points.len() == MAX_POINTS {
            self.points.pop_front();
        }
        self.points.push_back(Sample {
            position,
            x,
            y,
            timestamp_ms,
            connected,
        });
    }

    fn smooth(&self, raw: (f64, f64), timestamp_ms: u64, desktop: bool) -> (f64, f64) {
        let mut index = self.points.len() - 1;
        let gain = if desktop {
            // Reports in one millisecond share the same filter anchor. The per-ms
            // capacity bounds the search, including when a path starts during a burst.
            while self.points[index].timestamp_ms == timestamp_ms {
                if index == 0 || !self.points[index].connected {
                    return raw;
                }
                index -= 1;
            }
            let elapsed = (timestamp_ms - self.points[index].timestamp_ms) as f64;
            elapsed / (SMOOTHING_TIME_MS + elapsed)
        } else {
            // Legacy canvas inputs retain their fixed gain per movement.
            0.6
        };
        let anchor = self.points[index].position;
        (
            anchor.0 * (1.0 - gain) + raw.0 * gain,
            anchor.1 * (1.0 - gain) + raw.1 * gain,
        )
    }

    fn expire(&mut self, timestamp_ms: u64) {
        // Keep one expired predecessor for a continuous taper at the time boundary.
        while self.points.len() > 1
            && timestamp_ms.saturating_sub(self.points[1].timestamp_ms) >= self.lifetime_ms
        {
            self.points.pop_front();
        }
        if self.points.back().is_some_and(|point| {
            timestamp_ms.saturating_sub(point.timestamp_ms) >= self.lifetime_ms
        }) {
            self.points.clear();
        }
    }

    pub fn has_active_animation(&self, timestamp_ms: u64) -> bool {
        // The last visible frame needs a clean successor even if a frame interval
        // skips over the exact expiry time. A lone initial observation is invisible.
        self.was_visible || self.has_visible_geometry(timestamp_ms)
    }

    fn has_visible_geometry(&self, now: u64) -> bool {
        if self.points.len() < 2 {
            return false;
        }
        let head = self.points.back().unwrap();
        let mut visibility = self.visibility_before_head;
        visibility.observe(head, head.connected, self.coverage.clip);
        visibility.last_candidate_ms.is_some_and(|at| {
            now.saturating_sub(at) < self.lifetime_ms && at >= self.points[0].timestamp_ms
        })
    }

    fn vertex(&self, index: usize, timestamp_ms: u64) -> Vertex {
        let point = self.points[index];
        let age = timestamp_ms.saturating_sub(point.timestamp_ms);
        let elapsed = age.min(self.lifetime_ms) as f32 / self.lifetime_ms as f32;
        Vertex {
            x: point.x,
            y: point.y,
            radius: RADIUS * (1.0 - elapsed * elapsed),
        }
    }

    /// The midpoint curves are convex combinations of these control samples. A run
    /// that follows a straight line at the observed times can share one raster span.
    /// Limit the time span as well so linear radius interpolation tracks quadratic decay.
    fn straight_run_end(&self, start: usize, end: usize) -> usize {
        let first = &self.points[start];
        let mut last = (start + 32).min(end - 1);
        while last >= start + 3 {
            let endpoint = &self.points[last];
            let duration = endpoint.timestamp_ms.saturating_sub(first.timestamp_ms);
            if duration != 0 && duration <= self.lifetime_ms / 8 {
                let vx = (endpoint.x - first.x) / duration as f32;
                let vy = (endpoint.y - first.y) / duration as f32;
                if (start + 1..last).all(|i| {
                    let p = &self.points[i];
                    let t = p.timestamp_ms.saturating_sub(first.timestamp_ms) as f32;
                    ((p.x - first.x) - vx * t).abs() <= LINE_TOLERANCE_PX
                        && ((p.y - first.y) - vy * t).abs() <= LINE_TOLERANCE_PX
                }) {
                    return last;
                }
            }
            last = start + (last - start) / 2;
        }
        start + 2 // Draw the original quadratic through the next control.
    }

    pub fn draw(&mut self, rgba: &mut [u8], size: (u32, u32), timestamp_ms: u64, color: [u8; 4]) {
        self.render::<true>(
            &mut RgbaSurface {
                pixels: rgba,
                dimensions: size,
            },
            timestamp_ms,
            color,
        );
    }
    pub fn draw_to(&mut self, surface: &mut impl Surface, timestamp_ms: u64, color: [u8; 4]) {
        self.render::<false>(surface, timestamp_ms, color);
    }
    /// Preserve dense video coverage storage while allowing damage-tracked writes.
    pub fn draw_dense_to(&mut self, surface: &mut impl Surface, timestamp_ms: u64, color: [u8; 4]) {
        self.render::<true>(surface, timestamp_ms, color);
    }
    fn render<const DENSE: bool>(
        &mut self,
        surface: &mut impl Surface,
        timestamp_ms: u64,
        color: [u8; 4],
    ) {
        let size = surface.size();
        self.was_visible = false;
        if self.desktop_viewport().is_none() && self.coverage.clip != PixelRect::from_size(size) {
            self.coverage.clip = PixelRect::from_size(size);
            self.refresh_visibility();
        }
        if color[3] == 0 || !self.has_visible_geometry(timestamp_ms) || size.0 == 0 || size.1 == 0 {
            return;
        }
        self.coverage.prepare_with_storage::<DENSE>(size);
        // Drawing may precede the admission of a delayed sample. Keep history on its
        // observation clock and select the visible suffix (plus its predecessor) for this frame.
        let cutoff = timestamp_ms.saturating_sub(self.lifetime_ms);
        let mut start = self
            .points
            .partition_point(|point| {
                timestamp_ms.saturating_sub(point.timestamp_ms) >= self.lifetime_ms
            })
            .saturating_sub(1);
        while start < self.points.len() {
            let mut end = start + 1;
            while end < self.points.len() && self.points[end].connected {
                end += 1;
            }
            if end - start >= 2 {
                let mut from = self.vertex(start, timestamp_ms);
                let first = &self.points[start];
                if first.timestamp_ms < cutoff {
                    // Expiry leaves one predecessor so the zero-width tail can move
                    // continuously between observations, even on a sparse input stream.
                    let next = &self.points[start + 1];
                    let t = (cutoff - first.timestamp_ms) as f32
                        / (next.timestamp_ms - first.timestamp_ms) as f32;
                    from.x += (next.x - first.x) * t;
                    from.y += (next.y - first.y) * t;
                }
                let mut index = start + 1;
                while index < end - 1 {
                    let through = self.straight_run_end(index - 1, end);
                    let control = self.vertex(through - 1, timestamp_ms);
                    let to = control.midpoint(self.vertex(through, timestamp_ms));
                    if through == index + 1 {
                        self.coverage.quadratic::<DENSE>(from, control, to, 0);
                    } else {
                        self.coverage.segment_with_storage::<DENSE>(from, to);
                    }
                    from = to;
                    index = through;
                }
                self.coverage
                    .segment_with_storage::<DENSE>(from, self.vertex(end - 1, timestamp_ms));
            }
            start = end;
        }
        self.was_visible = self.coverage.blend::<DENSE>(surface, color);
    }
}

struct CoverageTile {
    pixels: Box<[u8]>,
    touched: Vec<u16>,
}

impl Default for CoverageTile {
    fn default() -> Self {
        const {
            assert!(TILE_SIZE * TILE_SIZE <= u16::MAX as u32 + 1);
        }
        Self {
            pixels: vec![0; (TILE_SIZE * TILE_SIZE) as usize].into_boxed_slice(),
            touched: Vec::new(),
        }
    }
}

#[derive(Default)]
struct Coverage {
    clip: PixelRect,
    // Inclusive raster limits, intersected with the actual allocation once per frame.
    limits: [i32; 4],
    size: (u32, u32),
    tiles: Vec<Option<Box<CoverageTile>>>,
    pixels: Vec<u8>,
    touched: Vec<usize>,
}

impl Coverage {
    #[cfg(test)]
    fn prepare(&mut self, size: (u32, u32)) {
        self.clip = PixelRect::from_size(size);
        self.prepare_with_storage::<true>(size);
    }
    fn prepare_with_storage<const DENSE: bool>(&mut self, size: (u32, u32)) {
        self.size = size;
        self.limits = [
            self.clip.x as i32,
            self.clip.y as i32,
            self.clip.x.saturating_add(self.clip.width).min(size.0) as i32 - 1,
            self.clip.y.saturating_add(self.clip.height).min(size.1) as i32 - 1,
        ];
        if DENSE {
            self.pixels.resize(size.0 as usize * size.1 as usize, 0);
        } else {
            let count = size.0.div_ceil(TILE_SIZE) as usize * size.1.div_ceil(TILE_SIZE) as usize;
            self.tiles.resize_with(count, || None);
        }
    }

    fn quadratic<const DENSE: bool>(
        &mut self,
        from: Vertex,
        control: Vertex,
        to: Vertex,
        depth: u8,
    ) {
        let middle = from.midpoint(to);
        let dx = control.x - middle.x;
        let dy = control.y - middle.y;
        // Bound both tessellation and raster work, including off-screen extremes.
        let margin = RADIUS + 1.0;
        if from.x.max(control.x).max(to.x) < -margin
            || from.y.max(control.y).max(to.y) < -margin
            || from.x.min(control.x).min(to.x) > self.size.0 as f32 + margin
            || from.y.min(control.y).min(to.y) > self.size.1 as f32 + margin
        {
            return;
        }
        if depth == 10
            || (dx * dx + dy * dy <= 0.09 && (control.radius - middle.radius).abs() <= 0.1)
        {
            self.segment_with_storage::<DENSE>(from, to);
            return;
        }
        let left = from.midpoint(control);
        let right = control.midpoint(to);
        let center = left.midpoint(right);
        self.quadratic::<DENSE>(from, left, center, depth + 1);
        self.quadratic::<DENSE>(center, right, to, depth + 1);
    }

    #[cfg(test)]
    fn segment(&mut self, from: Vertex, to: Vertex) {
        self.segment_with_storage::<true>(from, to);
    }
    fn segment_with_storage<const DENSE: bool>(&mut self, from: Vertex, to: Vertex) {
        if from.radius.max(to.radius) <= 0.0 {
            return;
        }
        let dx = to.x - from.x;
        let dy = to.y - from.y;
        let length_squared = dx * dx + dy * dy;
        let inverse_length_squared = if length_squared > 0.000001 {
            length_squared.recip()
        } else {
            0.0
        };
        let margin = from.radius.max(to.radius) + 0.5;
        let [left_edge, top, right_edge, bottom] = self.limits;
        let min_y = ((from.y.min(to.y) - margin).floor() as i32).max(top);
        let max_y = ((from.y.max(to.y) + margin).ceil() as i32).min(bottom);
        // Intersect the capsule's bounding box with its infinite line strip on each row.
        // f64 keeps the strip edges conservative even for distant offscreen endpoints.
        let (slope, half_span) = if dy.abs() > 0.0001 {
            let slope =
                (f64::from(to.x) - f64::from(from.x)) / (f64::from(to.y) - f64::from(from.y));
            (slope, f64::from(margin) * (1.0 + slope * slope).sqrt())
        } else {
            (0.0, f64::INFINITY)
        };
        let box_left = ((from.x.min(to.x) - margin).floor() as i32).max(left_edge);
        let box_right = ((from.x.max(to.x) + margin).ceil() as i32).min(right_edge);
        for y in min_y..=max_y {
            let py = y as f32 + 0.5;
            let center = f64::from(from.x) + (f64::from(py) - f64::from(from.y)) * slope;
            let min_x = ((center - half_span).floor() as i32).max(box_left);
            let max_x = ((center + half_span).ceil() as i32).min(box_right);
            for x in min_x..=max_x {
                let px = x as f32 + 0.5;
                let t = if inverse_length_squared > 0.0 {
                    (((px - from.x) * dx + (py - from.y) * dy) * inverse_length_squared)
                        .clamp(0.0, 1.0)
                } else {
                    1.0
                };
                let distance_x = px - (from.x + dx * t);
                let distance_y = py - (from.y + dy * t);
                let radius = from.radius + (to.radius - from.radius) * t;
                let distance_squared = distance_x * distance_x + distance_y * distance_y;
                if distance_squared >= (radius + 0.5) * (radius + 0.5) {
                    continue;
                }
                let coverage =
                    if radius >= 0.5 && distance_squared <= (radius - 0.5) * (radius - 0.5) {
                        255
                    } else {
                        ((radius + 0.5 - distance_squared.sqrt()).clamp(0.0, 1.0)
                            * (radius * 2.0).min(1.0)
                            * 255.0)
                            .round() as u8
                    };
                let index = y as usize * self.size.0 as usize + x as usize;
                if DENSE {
                    if coverage > self.pixels[index] {
                        if self.pixels[index] == 0 {
                            self.touched.push(index);
                        }
                        self.pixels[index] = coverage;
                    }
                } else {
                    let (tile, local) = self.address(x as u32, y as u32);
                    let tile = self.tiles[tile].get_or_insert_with(Box::default);
                    if coverage > tile.pixels[local] {
                        if tile.pixels[local] == 0 {
                            tile.touched.push(local as u16);
                        }
                        tile.pixels[local] = coverage;
                    }
                }
            }
        }
    }

    fn address(&self, x: u32, y: u32) -> (usize, usize) {
        let columns = self.size.0.div_ceil(TILE_SIZE);
        (
            (y / TILE_SIZE * columns + x / TILE_SIZE) as usize,
            (y % TILE_SIZE * TILE_SIZE + x % TILE_SIZE) as usize,
        )
    }

    fn blend<const DENSE: bool>(&mut self, surface: &mut impl Surface, color: [u8; 4]) -> bool {
        if DENSE {
            let mut visible = false;
            for index in self.touched.drain(..) {
                let alpha = (u32::from(self.pixels[index]) * u32::from(color[3]) + 127) / 255;
                self.pixels[index] = 0;
                if alpha != 0 {
                    visible = true;
                    surface.blend_index(index, [color[0], color[1], color[2], alpha as u8]);
                }
            }
            return visible;
        }
        let mut visible = false;
        let columns = self.size.0.div_ceil(TILE_SIZE);
        for (index, slot) in self.tiles.iter_mut().enumerate() {
            let Some(tile) = slot else { continue };
            if tile.touched.is_empty() {
                *slot = None;
                continue;
            }
            let left = index as u32 % columns * TILE_SIZE;
            let top = index as u32 / columns * TILE_SIZE;
            for local in tile.touched.drain(..) {
                let coverage = std::mem::take(&mut tile.pixels[usize::from(local)]);
                let alpha = (u32::from(coverage) * u32::from(color[3]) + 127) / 255;
                if alpha != 0 {
                    visible = true;
                    let x = left + u32::from(local) % TILE_SIZE;
                    let y = top + u32::from(local) / TILE_SIZE;
                    surface.blend_pixel(
                        x as i32,
                        y as i32,
                        [color[0], color[1], color[2], alpha as u8],
                    );
                }
            }
        }
        visible
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn follow_mouse_reprojects_trail_without_renewing_observation_ages() {
        let mut trail = LaserTrail::new(500);
        trail.observe(Some((20, 30)), (100, 100), (200, 200), 10);
        trail.observe(Some((30, 40)), (100, 100), (200, 200), 20);
        let source = snow_recording_model::PointerTransform {
            scale: [1.0; 2],
            offset: [-10.0, -20.0],
        };
        trail.reproject(source, source.for_output((100, 100), (200, 200)));
        assert_eq!(trail.last_position, Some((20.0, 20.0)));
        assert_eq!(
            trail
                .points
                .iter()
                .map(|p| p.timestamp_ms)
                .collect::<Vec<_>>(),
            [10, 20]
        );
        assert_eq!((trail.points[1].x, trail.points[1].y), (32.0, 32.0));
        // The same absolute cursor at its reprojected coordinate must not renew the trail.
        trail.observe(Some((20, 20)), (100, 100), (200, 200), 100);
        assert_eq!(trail.points.back().unwrap().timestamp_ms, 20);
    }

    const SIZE: (u32, u32) = (160, 100);
    const COLOR: [u8; 4] = [255, 0, 0, 128];

    fn observe(trail: &mut LaserTrail, position: Option<(i32, i32)>, time: u64) {
        trail.observe(position, SIZE, SIZE, time);
    }

    fn render(trail: &mut LaserTrail, time: u64) -> Vec<u8> {
        let mut pixels = [0, 0, 0, 255].repeat((SIZE.0 * SIZE.1) as usize);
        trail.draw(&mut pixels, SIZE, time, COLOR);
        pixels
    }

    fn red_sum(pixels: &[u8]) -> u64 {
        pixels
            .chunks_exact(4)
            .map(|pixel| u64::from(pixel[0]))
            .sum()
    }

    #[test]
    fn configured_lifetime_controls_decay_and_final_cleanup() {
        for lifetime in [100, 500, 2000] {
            let mut trail = LaserTrail::new(lifetime);
            observe(&mut trail, Some((10, 50)), 0);
            observe(&mut trail, Some((100, 50)), 10);
            let initial = red_sum(&render(&mut trail, 10));
            let faded = red_sum(&render(&mut trail, 10 + lifetime / 2));
            assert!(initial > faded && faded > 0);
            assert!(trail.has_active_animation(10 + lifetime));
            assert_eq!(red_sum(&render(&mut trail, 10 + lifetime)), 0);
            assert!(!trail.has_active_animation(10 + lifetime));
            observe(&mut trail, None, 10 + lifetime);
            assert!(trail.points.is_empty());
        }
    }

    #[test]
    fn sparse_and_dense_coverage_produce_identical_video_pixels() {
        for size in [(257, 131), (1920, 1080)] {
            let mut dense = LaserTrail::default();
            let mut sparse = LaserTrail::default();
            for (index, position) in [
                Some((2, 2)),
                Some((220, 110)),
                Some((5, 110)),
                Some((220, 2)),
                None,
                Some((250, 100)),
                Some((240, 80)),
            ]
            .into_iter()
            .enumerate()
            {
                dense.observe(position, (257, 131), size, index as u64 * 20);
                sparse.observe(position, (257, 131), size, index as u64 * 20);
            }
            for at in [130, 300, 490, 621] {
                for alpha in [1, 128, 255] {
                    let mut expected = [20, 40, 60, 255].repeat((size.0 * size.1) as usize);
                    let mut actual = expected.clone();
                    dense.draw(&mut expected, size, at, [220, 80, 40, alpha]);
                    sparse.draw_to(
                        &mut RgbaSurface {
                            pixels: &mut actual,
                            dimensions: size,
                        },
                        at,
                        [220, 80, 40, alpha],
                    );
                    assert_eq!(
                        actual, expected,
                        "coverage parity at {size:?}, {at}ms, alpha={alpha}"
                    );
                }
            }
        }
    }

    #[test]
    fn initial_and_repeated_stationary_observations_do_not_animate() {
        let mut trail = LaserTrail::default();
        for time in 0..1200 {
            observe(&mut trail, Some((20, 20)), time);
            assert!(!trail.has_active_animation(time));
            assert_eq!(red_sum(&render(&mut trail, time)), 0);
        }
        assert!(trail.points.is_empty());
        assert!(trail.coverage.pixels.is_empty());
    }

    #[test]
    fn stationary_tail_shrinks_expires_and_emits_a_final_clean_frame() {
        let mut trail = LaserTrail::default();
        observe(&mut trail, Some((20, 20)), 0);
        observe(&mut trail, Some((100, 20)), 100);
        let fresh = red_sum(&render(&mut trail, 100));
        let older = red_sum(&render(&mut trail, 450));
        assert!(fresh > older && older > 0);
        assert!(
            trail.has_active_animation(650),
            "last visible frame must be cleared"
        );
        observe(&mut trail, Some((100, 20)), 650);
        assert_eq!(red_sum(&render(&mut trail, 650)), 0);
        assert!(!trail.has_active_animation(650));
        observe(&mut trail, Some((100, 20)), 700);
        assert!(
            trail.points.is_empty(),
            "expiry must not renew a stationary head"
        );
        observe(&mut trail, Some((110, 20)), 1400);
        assert_eq!(
            trail.points.len(),
            1,
            "new movement must not bridge expired geometry"
        );
        observe(&mut trail, Some((120, 20)), 1500);
        assert!(red_sum(&render(&mut trail, 1500)) > 0);
    }

    #[test]
    fn width_depends_only_on_observation_age() {
        let mut trail = LaserTrail::default();
        for t in 0..=250 {
            observe(&mut trail, Some((t, 20)), t as u64);
        }
        assert_eq!(trail.vertex(250, 250).radius, RADIUS);
        assert_eq!(trail.vertex(0, 250).radius, 1.5);
        assert!((trail.vertex(0, 400).radius - 0.72).abs() < 0.00001);
        assert!(trail.vertex(0, 499).radius > 0.0);
        assert_eq!(trail.vertex(0, 500).radius, 0.0);
        assert_eq!(trail.vertex(250, u64::MAX).radius, 0.0);
    }

    fn red_at(pixels: &[u8], x: u32, y: u32) -> u8 {
        pixels[((y * SIZE.0 + x) * 4) as usize]
    }

    #[test]
    fn two_second_turn_survives_at_each_sample_and_frame_rate() {
        for hz in [30, 60, 120, 1000] {
            for fps in [30, 120] {
                let mut trail = LaserTrail::new(2000);
                let mut frame = 0;
                for i in 0..=2 * hz {
                    let t = i * 1000 / hz;
                    while frame * 1000 / fps < t {
                        render(&mut trail, frame * 1000 / fps);
                        frame += 1;
                    }
                    let x = 10 + (90 * t.min(1000) / 1000) as i32;
                    let y = 20 + (70 * t.saturating_sub(1000) / 1000) as i32;
                    observe(&mut trail, Some((x, y)), t);
                }
                let full = render(&mut trail, 2000);
                for (x, y) in [(60, 20), (96, 20), (100, 52)] {
                    assert!(
                        red_at(&full, x, y) > 0,
                        "missing path at {x},{y} for {hz} Hz/{fps} fps"
                    );
                }
                assert_eq!(red_at(&full, 80, 36), 0, "the turn must not be cut across");
                let faded = render(&mut trail, 3000);
                assert_eq!(red_at(&faded, 60, 20), 0, "the old leg must expire");
                assert!(red_at(&faded, 100, 52) > 0);
                assert!(trail.has_active_animation(4000));
                assert_eq!(red_sum(&render(&mut trail, 4000)), 0);
                assert!(!trail.has_active_animation(4000));
            }
        }
    }

    #[test]
    fn sparse_trail_starts_at_the_interpolated_expiry_boundary() {
        let mut trail = LaserTrail::new(100);
        observe(&mut trail, Some((10, 20)), 0);
        observe(&mut trail, Some((110, 20)), 80); // Smoothed head at x = 70.
        let pixels = render(&mut trail, 140);
        assert_eq!(red_at(&pixels, 32, 20), 0);
        assert!(red_at(&pixels, 52, 20) > 0);
    }

    #[test]
    fn overflowing_one_timestamp_preserves_older_geometry_and_breaks_the_gap() {
        let mut trail = LaserTrail::new(2000);
        observe(&mut trail, Some((5, 20)), 0);
        observe(&mut trail, Some((25, 20)), 10);
        for i in 0..MAX_SAMPLES_PER_MS {
            observe(&mut trail, Some((8 + i as i32, 20)), 500);
        }
        observe(&mut trail, Some((150, 20)), 500);
        assert_eq!(trail.points.len(), 2 + MAX_SAMPLES_PER_MS);
        assert_eq!(trail.points.front().unwrap().timestamp_ms, 0);
        observe(&mut trail, Some((151, 20)), 501);
        let pixels = render(&mut trail, 501);
        assert!(red_at(&pixels, 13, 20) > 0);
        assert!((30..145).all(|x| red_at(&pixels, x, 20) == 0));
        assert!(red_at(&pixels, 150, 20) > 0);
    }

    #[test]
    fn history_stays_ordered_and_bounded_under_repeated_and_regressing_timestamps() {
        let mut trail = LaserTrail::new(u64::MAX);
        for at in 1..=MAX_POINTS as u64 {
            observe(&mut trail, Some((at as i32, 20)), at);
            observe(&mut trail, None, at - 1);
            observe(&mut trail, Some((-1, 50)), at - 1);
        }
        let at = MAX_POINTS as u64 + 1;
        for i in 0..100 {
            observe(&mut trail, Some((i, 40)), at);
        }
        assert_eq!(trail.points.len(), MAX_POINTS);
        assert!(trail.points.iter().is_sorted_by_key(|p| p.timestamp_ms));
        assert_eq!(
            trail.points.iter().filter(|p| p.timestamp_ms == at).count(),
            MAX_SAMPLES_PER_MS
        );
        assert_eq!(trail.points.back().unwrap().position, (99.0, 40.0));
        assert!(
            trail
                .points
                .iter()
                .skip(1)
                .take(MAX_POINTS - MAX_SAMPLES_PER_MS)
                .all(|p| p.connected)
        );
        trail.clear();
        observe(&mut trail, Some((1, 2)), 0);
        assert_eq!(trail.points[0].position, (1.0, 2.0));
    }

    #[test]
    fn simplification_checks_the_time_of_each_control_point() {
        let mut trail = LaserTrail::new(2000);
        // Already-smoothed controls on a straight line with a change of speed.
        for i in 0..=32_u64 {
            let x = i as f32 + i.saturating_sub(16) as f32 * 5.0;
            trail.points.push_back(Sample {
                x,
                y: 20.0,
                timestamp_ms: i,
                connected: i != 0,
                position: (f64::from(x), 20.0),
            });
        }
        assert_eq!(trail.straight_run_end(0, 33), 16);
        assert_eq!(trail.straight_run_end(16, 33), 32);
    }

    #[test]
    fn downscaling_keeps_distinct_raw_movements_and_subpixel_streamlining() {
        let mut trail = LaserTrail::default();
        trail.observe(Some((0, 0)), (1000, 1000), (100, 100), 0);
        trail.observe(Some((1, 1)), (1000, 1000), (100, 100), 100);
        assert_eq!(trail.points.len(), 2);
        assert!((trail.points[1].x - 0.06).abs() < 0.00001);
        assert_eq!(trail.points[1].timestamp_ms, 100);
        trail.observe(Some((1, 1)), (1000, 1000), (100, 100), 450);
        assert_eq!(trail.points.len(), 2);
        assert_eq!(trail.points[1].timestamp_ms, 100);
    }

    #[test]
    fn invisible_cursor_breaks_path_without_erasing_the_fading_tail() {
        let mut trail = LaserTrail::default();
        observe(&mut trail, Some((10, 20)), 0);
        observe(&mut trail, Some((30, 20)), 10);
        observe(&mut trail, None, 20);
        assert!(red_sum(&render(&mut trail, 20)) > 0);
        observe(&mut trail, Some((120, 20)), 30);
        observe(&mut trail, Some((140, 20)), 40);
        let pixels = render(&mut trail, 40);
        for x in 40..110 {
            assert_eq!(
                pixels[(20 * SIZE.0 as usize + x) * 4],
                0,
                "visibility gap must not connect"
            );
        }
    }

    #[test]
    fn antialiased_crossings_blend_user_opacity_once_and_clear_scratch() {
        let mut trail = LaserTrail::default();
        for (index, point) in [(20, 20), (100, 80), (20, 80), (100, 20), (20, 20)]
            .into_iter()
            .enumerate()
        {
            observe(&mut trail, Some(point), index as u64 * 20);
        }
        let pixels = render(&mut trail, 100);
        assert!(pixels.chunks_exact(4).any(|pixel| pixel[0] == 128));
        assert!(
            pixels
                .chunks_exact(4)
                .any(|pixel| pixel[0] > 0 && pixel[0] < 128)
        );
        assert!(pixels.chunks_exact(4).all(|pixel| pixel[0] <= 128));
        assert!(trail.coverage.touched.is_empty());
        assert!(trail.coverage.pixels.iter().all(|value| *value == 0));
        assert_eq!(
            pixels,
            render(&mut trail, 100),
            "scratch reuse must be deterministic"
        );
        assert_eq!(red_sum(&render(&mut trail, 1100)), 0);
    }

    #[test]
    fn coverage_union_is_invariant_under_repeated_spans() {
        let mut coverage = Coverage::default();
        coverage.prepare(SIZE);
        let from = Vertex {
            x: 10.25,
            y: 10.25,
            radius: 2.0,
        };
        let to = Vertex {
            x: 80.75,
            y: 70.75,
            radius: 1.0,
        };
        coverage.segment(from, to);
        let single = coverage.pixels.clone();
        for _ in 0..50 {
            coverage.segment(from, to);
        }
        assert_eq!(coverage.pixels, single);
        assert_eq!(
            coverage.touched.len(),
            single.iter().filter(|value| **value > 0).count()
        );
    }

    #[test]
    fn scanline_clipping_matches_exhaustive_pixel_coverage() {
        let size = (32, 24);
        for (a, b) in [
            ((-10.0, 10.2), (40.0, 11.8)),
            ((-10.0, 11.8), (40.0, 10.2)),
            ((10.2, -10.0), (11.8, 40.0)),
            ((31.7, 1.3), (0.3, 23.7)),
            ((-1.0, -1.0), (-1.0, -1.0)),
            ((32.5, 24.5), (32.5, 24.5)),
            ((1.25, 1.25), (30.75, 21.25)),
        ] {
            for (start_radius, end_radius) in [(2.0, 2.0), (0.0, 2.0), (2.0, 0.0), (0.1, 0.2)] {
                let from = Vertex {
                    x: a.0,
                    y: a.1,
                    radius: start_radius,
                };
                let to = Vertex {
                    x: b.0,
                    y: b.1,
                    radius: end_radius,
                };
                let mut coverage = Coverage::default();
                coverage.prepare(size);
                coverage.segment(from, to);
                // Independent f64 oracle visits the entire surface, with no clipping
                // shortcuts. Any omitted antialiased edge/cap pixel must still match.
                let dx = f64::from(to.x) - f64::from(from.x);
                let dy = f64::from(to.y) - f64::from(from.y);
                let length_squared = dx * dx + dy * dy;
                for y in 0..size.1 {
                    for x in 0..size.0 {
                        let px = f64::from(x) + 0.5 - f64::from(from.x);
                        let py = f64::from(y) + 0.5 - f64::from(from.y);
                        let t = if length_squared == 0.0 {
                            1.0
                        } else {
                            ((px * dx + py * dy) / length_squared).clamp(0.0, 1.0)
                        };
                        let radius =
                            f64::from(start_radius) * (1.0 - t) + f64::from(end_radius) * t;
                        let distance = (px - t * dx).hypot(py - t * dy);
                        let expected = ((radius + 0.5 - distance).clamp(0.0, 1.0)
                            * (radius * 2.0).min(1.0)
                            * 255.0)
                            .round() as u8;
                        let actual = coverage.pixels[(y * size.0 + x) as usize];
                        assert!(
                            actual.abs_diff(expected) <= 1,
                            "{a:?}->{b:?}, radius {start_radius}->{end_radius}, pixel {x},{y}: {actual} vs {expected}"
                        );
                    }
                }
            }
        }
    }

    #[test]
    fn clipped_extreme_coordinates_and_resize_remain_bounded() {
        let mut trail = LaserTrail::default();
        for (index, point) in [
            (i32::MIN, i32::MIN),
            (i32::MAX, i32::MAX),
            (i32::MIN, i32::MAX),
            (i32::MAX, i32::MIN),
        ]
        .into_iter()
        .enumerate()
        {
            observe(&mut trail, Some(point), index as u64);
        }
        render(&mut trail, 10);
        assert_eq!(trail.coverage.pixels.len(), (SIZE.0 * SIZE.1) as usize);
        for size in [(1, 1), (0, 0), (32, 16)] {
            let mut pixels = vec![0; (size.0 * size.1 * 4) as usize];
            trail.draw(&mut pixels, size, 20, COLOR);
            assert!(trail.coverage.touched.is_empty());
        }
    }

    #[test]
    fn disabled_color_is_noop_and_clear_resets_observations() {
        let mut trail = LaserTrail::default();
        observe(&mut trail, Some((10, 20)), 0);
        observe(&mut trail, Some((30, 20)), 10);
        let mut pixels = vec![37; (SIZE.0 * SIZE.1 * 4) as usize];
        trail.draw(&mut pixels, SIZE, 10, [255, 0, 0, 0]);
        assert!(pixels.iter().all(|value| *value == 37));
        assert!(trail.coverage.pixels.is_empty());
        trail.clear();
        assert!(!trail.has_active_animation(10));
        observe(&mut trail, Some((30, 20)), 20);
        assert_eq!(trail.points.len(), 1);
        assert!(!trail.has_active_animation(20));
    }
}
