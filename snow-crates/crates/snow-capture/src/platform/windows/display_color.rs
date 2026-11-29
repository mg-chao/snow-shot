use std::mem::size_of;

use windows::Win32::Devices::Display::{
    DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO,
    DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
    DISPLAYCONFIG_DEVICE_INFO_HEADER, DISPLAYCONFIG_DEVICE_INFO_TYPE,
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO, DISPLAYCONFIG_MODE_INFO, DISPLAYCONFIG_PATH_INFO,
    DISPLAYCONFIG_PATH_TARGET_INFO, DISPLAYCONFIG_SDR_WHITE_LEVEL,
    DISPLAYCONFIG_SOURCE_DEVICE_NAME, DisplayConfigGetDeviceInfo, GetDisplayConfigBufferSizes,
    QDC_ONLY_ACTIVE_PATHS, QueryDisplayConfig,
};
use windows::Win32::Foundation::{
    ERROR_ACCESS_DENIED, ERROR_CALL_NOT_IMPLEMENTED, ERROR_INSUFFICIENT_BUFFER,
    ERROR_INVALID_FUNCTION, ERROR_NOT_SUPPORTED, ERROR_SUCCESS, LUID, WIN32_ERROR,
};
use windows::Win32::Graphics::Dxgi::Common::DXGI_COLOR_SPACE_TYPE;
use windows::Win32::Graphics::Gdi::DISPLAYCONFIG_COLOR_ENCODING;

use windows::Wdk::Graphics::Direct3D::{
    D3DKMT_CLOSEADAPTER, D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME, D3DKMTCloseAdapter,
    D3DKMTOpenAdapterFromGdiDisplayName,
};

use super::monitor::luid_to_u64;

// Windows SDK wingdi.h declarations missing from the windows crate's metadata.
const GET_ADVANCED_COLOR_INFO_2: DISPLAYCONFIG_DEVICE_INFO_TYPE =
    DISPLAYCONFIG_DEVICE_INFO_TYPE(15);
const ADVANCED_COLOR_MODE_SDR: i32 = 0;
const ADVANCED_COLOR_MODE_WCG: i32 = 1;
const ADVANCED_COLOR_MODE_HDR: i32 = 2;

#[repr(C)]
struct AdvancedColorInfo2 {
    header: DISPLAYCONFIG_DEVICE_INFO_HEADER,
    flags: u32,
    color_encoding: DISPLAYCONFIG_COLOR_ENCODING,
    bits_per_color_channel: u32,
    active_color_mode: i32,
}

pub(super) struct DisplayColors {
    targets: Result<Vec<TargetColor>, WIN32_ERROR>,
}

fn display_query_is_unavailable(status: WIN32_ERROR) -> bool {
    matches!(
        status,
        ERROR_NOT_SUPPORTED
            | ERROR_CALL_NOT_IMPLEMENTED
            | ERROR_INVALID_FUNCTION
            | ERROR_ACCESS_DENIED
    )
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(super) enum ColorReading<T> {
    Known(T),
    #[default]
    Unavailable,
    Retry,
}

impl<T> ColorReading<T> {
    pub(super) fn value(self) -> Option<T> {
        match self {
            Self::Known(value) => Some(value),
            Self::Unavailable | Self::Retry => None,
        }
    }

    fn failed(status: WIN32_ERROR) -> Self {
        if display_query_is_unavailable(status) {
            Self::Unavailable
        } else {
            Self::Retry
        }
    }
}

pub(super) type HdrStatus = ColorReading<bool>;
pub(super) type SdrWhiteLevel = ColorReading<f32>;
type SourceName = ColorReading<String>;

impl SdrWhiteLevel {
    fn from_query(status: WIN32_ERROR, level: u32) -> Self {
        match status {
            ERROR_SUCCESS if level != 0 => Self::Known(level as f32 * 80.0 / 1000.0),
            ERROR_SUCCESS => Self::Unavailable,
            error => Self::failed(error),
        }
    }
}

impl SourceName {
    fn from_query(status: WIN32_ERROR, name: &[u16]) -> Self {
        match status {
            ERROR_SUCCESS => {
                let name = utf16z_to_string(name);
                if name.is_empty() {
                    Self::Unavailable
                } else {
                    Self::Known(name)
                }
            }
            error => Self::failed(error),
        }
    }
}

struct TargetColor {
    source: SourceName,
    source_id: DisplaySourceId,
    target: DISPLAYCONFIG_PATH_TARGET_INFO,
    active_hdr: Result<Option<bool>, WIN32_ERROR>,
    legacy_hdr: HdrStatus,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct DisplaySourceId {
    adapter: u64,
    id: u32,
}

impl TargetColor {
    fn is_source(&self, name: &str) -> bool {
        matches!(&self.source, SourceName::Known(source) if source.eq_ignore_ascii_case(name))
    }

    fn hdr(&self, dxgi_hdr: HdrStatus) -> HdrStatus {
        match self.active_hdr {
            Ok(Some(hdr)) => HdrStatus::Known(hdr),
            // GetDesc1 can supply default SDR fields even when legacy DisplayConfig confirms HDR.
            Err(ERROR_NOT_SUPPORTED | ERROR_CALL_NOT_IMPLEMENTED | ERROR_INVALID_FUNCTION)
                if self.legacy_hdr == HdrStatus::Known(true) =>
            {
                HdrStatus::Known(true)
            }
            // INVALID_PARAMETER can also mean the active path changed during the query.
            // Leave conflicting fallback evidence inconclusive for that target.
            _ => {
                let transient = self
                    .active_hdr
                    .is_err_and(|status| !display_query_is_unavailable(status))
                    || self.legacy_hdr == HdrStatus::Retry
                    || dxgi_hdr == HdrStatus::Retry;
                let evidence = match (dxgi_hdr.value(), self.legacy_hdr.value()) {
                    (Some(false), Some(true)) => None,
                    (dxgi, legacy) => dxgi.or(legacy),
                };
                match evidence {
                    Some(hdr) => HdrStatus::Known(hdr),
                    None if transient => HdrStatus::Retry,
                    None => HdrStatus::Unavailable,
                }
            }
        }
    }

    fn may_change_output_hdr(&self, adapter: u64) -> bool {
        !matches!(self.source, SourceName::Known(_))
            && (self.source_id.adapter == adapter || luid_to_u64(self.target.adapterId) == adapter)
            && self.active_hdr.ok().flatten().or(self.legacy_hdr.value()) != Some(false)
    }
}

impl DisplayColors {
    pub(super) fn query() -> Self {
        let targets = active_paths().map(|paths| {
            paths
                .into_iter()
                .map(|path| {
                    let target = path.targetInfo;
                    let active_hdr = query_active_hdr(&target);
                    let legacy_hdr = if matches!(active_hdr, Ok(Some(_))) {
                        HdrStatus::Unavailable
                    } else {
                        query_legacy_hdr(&target)
                    };
                    let mut source = DISPLAYCONFIG_SOURCE_DEVICE_NAME {
                        header: header::<DISPLAYCONFIG_SOURCE_DEVICE_NAME>(
                            DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
                            path.sourceInfo.adapterId,
                            path.sourceInfo.id,
                        ),
                        ..Default::default()
                    };
                    let status =
                        WIN32_ERROR(
                            unsafe { DisplayConfigGetDeviceInfo(&mut source.header) } as u32
                        );
                    TargetColor {
                        source: SourceName::from_query(status, &source.viewGdiDeviceName),
                        source_id: DisplaySourceId {
                            adapter: luid_to_u64(path.sourceInfo.adapterId),
                            id: path.sourceInfo.id,
                        },
                        target,
                        active_hdr,
                        legacy_hdr,
                    }
                })
                .collect::<Vec<_>>()
        });
        Self { targets }
    }

    pub(super) fn match_output_sources<'a>(&mut self, names: impl Iterator<Item = &'a str>) {
        let Ok(targets) = &mut self.targets else {
            return;
        };
        if targets
            .iter()
            .all(|target| matches!(target.source, SourceName::Known(_)))
        {
            return;
        }
        // The GDI name can also be resolved from the output side to its exact VidPN source,
        // including every target that shares that source in a clone set.
        let output_sources: Vec<_> = names
            .filter_map(|name| source_id_from_gdi_name(name).map(|id| (id, name)))
            .collect();
        match_unnamed_targets(targets, &output_sources);
    }

    pub(super) fn desktop_hdr<'a>(
        &self,
        outputs: impl Iterator<Item = (&'a str, HdrStatus)> + Clone,
    ) -> HdrStatus {
        let targets = match &self.targets {
            Ok(targets) => targets,
            Err(status) => {
                return any_active_hdr(
                    outputs
                        .map(|(_, hdr)| hdr)
                        .chain([HdrStatus::failed(*status)]),
                );
            }
        };
        // Include active targets that DXGI did not enumerate or that have no GDI name.
        let unmatched = targets
            .iter()
            .filter(|target| !outputs.clone().any(|(name, _)| target.is_source(name)))
            .map(|target| target.hdr(HdrStatus::Unavailable));
        any_active_hdr(outputs.clone().map(|(_, hdr)| hdr).chain(unmatched))
    }

    pub(super) fn for_output(
        &self,
        name: &str,
        adapter: u64,
        color_space: Option<DXGI_COLOR_SPACE_TYPE>,
        retry_dxgi: bool,
    ) -> (HdrStatus, SdrWhiteLevel) {
        self.resolve_output(
            name,
            adapter,
            match color_space.and_then(dxgi_active_hdr) {
                Some(hdr) => HdrStatus::Known(hdr),
                None if retry_dxgi => HdrStatus::Retry,
                None => HdrStatus::Unavailable,
            },
            query_sdr_white,
        )
    }

    fn resolve_output(
        &self,
        name: &str,
        adapter: u64,
        mut dxgi_hdr: HdrStatus,
        sdr_white: impl Fn(&DISPLAYCONFIG_PATH_TARGET_INFO) -> SdrWhiteLevel,
    ) -> (HdrStatus, SdrWhiteLevel) {
        let targets = match &self.targets {
            Ok(targets) => targets,
            Err(status) => {
                // Without active paths, only positive DXGI HDR evidence is conclusive.
                return (
                    match dxgi_hdr {
                        HdrStatus::Known(true) | HdrStatus::Retry => dxgi_hdr,
                        _ => HdrStatus::failed(*status),
                    },
                    SdrWhiteLevel::from_query(*status, 0),
                );
            }
        };
        let mut unresolved = targets
            .iter()
            .filter(|target| target.may_change_output_hdr(adapter));
        let unresolved_hdr = unresolved.clone().next().is_some();
        let matched = targets.iter().filter(|target| target.is_source(name));
        if dxgi_hdr == HdrStatus::Known(false)
            && (unresolved_hdr || matched.clone().nth(1).is_some())
        {
            // GetDesc1 can return default SDR fields for a clone set.
            dxgi_hdr = HdrStatus::Unavailable;
        }
        let target_hdr = |target: &TargetColor| target.hdr(dxgi_hdr);
        let hdr = if matched.clone().next().is_some() {
            any_active_hdr(matched.clone().map(target_hdr))
        } else {
            dxgi_hdr
        };
        let hdr = if unresolved_hdr && hdr != HdrStatus::Known(true) {
            if hdr == HdrStatus::Retry
                || unresolved.clone().any(|target| {
                    matches!(target.source, SourceName::Retry)
                        || target.hdr(dxgi_hdr) == HdrStatus::Retry
                })
            {
                HdrStatus::Retry
            } else {
                HdrStatus::Unavailable
            }
        } else {
            hdr
        };
        if hdr != HdrStatus::Known(true) {
            return (hdr, SdrWhiteLevel::Unavailable);
        }

        // Prefer white level from an explicitly active HDR target in a clone set.
        let mut retry_white = false;
        for target in matched
            .clone()
            .filter(|target| target.active_hdr == Ok(Some(true)))
            .chain(matched.filter(|target| {
                !matches!(target.active_hdr, Ok(Some(_)))
                    && target_hdr(target) == HdrStatus::Known(true)
            }))
        {
            match sdr_white(&target.target) {
                level @ SdrWhiteLevel::Known(_) => return (hdr, level),
                SdrWhiteLevel::Retry => retry_white = true,
                SdrWhiteLevel::Unavailable => (),
            }
        }
        // An unresolved HDR path can supply the white level once its source name is available.
        let white =
            if retry_white || unresolved.any(|target| matches!(target.source, SourceName::Retry)) {
                SdrWhiteLevel::Retry
            } else {
                SdrWhiteLevel::Unavailable
            };
        (hdr, white)
    }
}

fn match_unnamed_targets(targets: &mut [TargetColor], outputs: &[(DisplaySourceId, &str)]) {
    for target in targets
        .iter_mut()
        .filter(|target| !matches!(target.source, SourceName::Known(_)))
    {
        let mut names = outputs
            .iter()
            .filter_map(|&(id, name)| (id == target.source_id).then_some(name));
        if let Some(name) = names.next()
            && names.all(|other| name.eq_ignore_ascii_case(other))
        {
            target.source = SourceName::Known(name.to_owned());
        }
    }
}

fn source_id_from_gdi_name(name: &str) -> Option<DisplaySourceId> {
    let mut request = D3DKMT_OPENADAPTERFROMGDIDISPLAYNAME::default();
    for (index, unit) in name.encode_utf16().enumerate() {
        *request.DeviceName[..31].get_mut(index)? = unit;
    }
    // The repr(C) packet is initialized and its device name is NUL-terminated.
    if unsafe { D3DKMTOpenAdapterFromGdiDisplayName(&mut request) }.is_err() {
        return None;
    }
    let close = D3DKMT_CLOSEADAPTER {
        hAdapter: request.hAdapter,
    };
    // Close only the handle returned by the successful open.
    let _ = unsafe { D3DKMTCloseAdapter(&close) };
    Some(DisplaySourceId {
        adapter: luid_to_u64(request.AdapterLuid),
        id: request.VidPnSourceId,
    })
}

pub(super) fn utf16z_to_string(input: &[u16]) -> String {
    let len = input.iter().position(|&ch| ch == 0).unwrap_or(input.len());
    String::from_utf16_lossy(&input[..len])
}

fn active_paths() -> Result<Vec<DISPLAYCONFIG_PATH_INFO>, WIN32_ERROR> {
    // Topology can change between the size and data calls. Bound retries so capture can proceed.
    for _ in 0..3 {
        let (mut path_count, mut mode_count) = (0, 0);
        let status = unsafe {
            GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &mut path_count, &mut mode_count)
        };
        if status != ERROR_SUCCESS {
            return Err(status);
        }
        if path_count == 0 {
            return Ok(Vec::new());
        }
        let mut paths = vec![DISPLAYCONFIG_PATH_INFO::default(); path_count as usize];
        let mut modes = vec![DISPLAYCONFIG_MODE_INFO::default(); mode_count as usize];
        match unsafe {
            QueryDisplayConfig(
                QDC_ONLY_ACTIVE_PATHS,
                &mut path_count,
                paths.as_mut_ptr(),
                &mut mode_count,
                modes.as_mut_ptr(),
                None,
            )
        } {
            ERROR_SUCCESS => {
                paths.truncate(path_count as usize);
                return Ok(paths);
            }
            ERROR_INSUFFICIENT_BUFFER => continue,
            status => return Err(status),
        }
    }
    Err(ERROR_INSUFFICIENT_BUFFER)
}

fn header<T>(
    kind: DISPLAYCONFIG_DEVICE_INFO_TYPE,
    adapter_id: LUID,
    id: u32,
) -> DISPLAYCONFIG_DEVICE_INFO_HEADER {
    DISPLAYCONFIG_DEVICE_INFO_HEADER {
        r#type: kind,
        size: size_of::<T>() as u32,
        adapterId: adapter_id,
        id,
    }
}

fn query_active_hdr(target: &DISPLAYCONFIG_PATH_TARGET_INFO) -> Result<Option<bool>, WIN32_ERROR> {
    let mut info = AdvancedColorInfo2 {
        header: header::<AdvancedColorInfo2>(
            GET_ADVANCED_COLOR_INFO_2,
            target.adapterId,
            target.id,
        ),
        flags: 0,
        color_encoding: DISPLAYCONFIG_COLOR_ENCODING::default(),
        bits_per_color_channel: 0,
        active_color_mode: -1,
    };
    // SAFETY: The repr(C) packet starts with the header and reports its full size.
    let status = WIN32_ERROR(unsafe { DisplayConfigGetDeviceInfo((&raw mut info).cast()) } as u32);
    if status != ERROR_SUCCESS {
        return Err(status);
    }
    Ok(active_mode_hdr(info.active_color_mode))
}

fn active_mode_hdr(mode: i32) -> Option<bool> {
    match mode {
        ADVANCED_COLOR_MODE_HDR => Some(true),
        ADVANCED_COLOR_MODE_SDR | ADVANCED_COLOR_MODE_WCG => Some(false),
        _ => None,
    }
}

pub(super) fn dxgi_active_hdr(color_space: DXGI_COLOR_SPACE_TYPE) -> Option<bool> {
    use windows::Win32::Graphics::Dxgi::Common::*;

    match color_space {
        DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
        | DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020
        | DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020
        | DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_TOPLEFT_P2020
        | DXGI_COLOR_SPACE_YCBCR_STUDIO_GHLG_TOPLEFT_P2020
        | DXGI_COLOR_SPACE_YCBCR_FULL_GHLG_TOPLEFT_P2020 => Some(true),
        DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709
        | DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020
        | DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709
        | DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P2020
        | DXGI_COLOR_SPACE_YCBCR_FULL_G22_NONE_P709_X601
        | DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601
        | DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709
        | DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020
        | DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601
        | DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709
        | DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020
        | DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_TOPLEFT_P2020
        | DXGI_COLOR_SPACE_RGB_STUDIO_G24_NONE_P709
        | DXGI_COLOR_SPACE_RGB_STUDIO_G24_NONE_P2020
        | DXGI_COLOR_SPACE_YCBCR_STUDIO_G24_LEFT_P709
        | DXGI_COLOR_SPACE_YCBCR_STUDIO_G24_LEFT_P2020
        | DXGI_COLOR_SPACE_YCBCR_STUDIO_G24_TOPLEFT_P2020 => Some(false),
        // scRGB is an intermediate space, and custom or unknown spaces are inconclusive.
        _ => None,
    }
}

fn query_legacy_hdr(target: &DISPLAYCONFIG_PATH_TARGET_INFO) -> HdrStatus {
    let mut info = DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO {
        header: header::<DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO>(
            DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO,
            target.adapterId,
            target.id,
        ),
        ..Default::default()
    };
    let status = WIN32_ERROR(unsafe { DisplayConfigGetDeviceInfo(&mut info.header) } as u32);
    if status == ERROR_SUCCESS {
        HdrStatus::Known(legacy_flags_hdr(unsafe { info.Anonymous.value }))
    } else {
        HdrStatus::failed(status)
    }
}

fn legacy_flags_hdr(flags: u32) -> bool {
    const ADVANCED_COLOR_ENABLED: u32 = 1 << 1;
    const WIDE_COLOR_ENFORCED: u32 = 1 << 2;
    const ADVANCED_COLOR_FORCE_DISABLED: u32 = 1 << 3;

    // Before DisplayConfig exposed explicit modes, these flags were the remaining HDR hint.
    flags & (ADVANCED_COLOR_ENABLED | WIDE_COLOR_ENFORCED | ADVANCED_COLOR_FORCE_DISABLED)
        == ADVANCED_COLOR_ENABLED
}

fn query_sdr_white(target: &DISPLAYCONFIG_PATH_TARGET_INFO) -> SdrWhiteLevel {
    let mut info = DISPLAYCONFIG_SDR_WHITE_LEVEL {
        header: header::<DISPLAYCONFIG_SDR_WHITE_LEVEL>(
            DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL,
            target.adapterId,
            target.id,
        ),
        ..Default::default()
    };
    let status = WIN32_ERROR(unsafe { DisplayConfigGetDeviceInfo(&mut info.header) } as u32);
    SdrWhiteLevel::from_query(status, info.SDRWhiteLevel)
}

fn any_active_hdr(states: impl IntoIterator<Item = HdrStatus>) -> HdrStatus {
    let mut result = None;
    for state in states {
        result = Some(match (result, state) {
            (_, HdrStatus::Known(true)) => return state,
            (Some(HdrStatus::Retry), _) | (_, HdrStatus::Retry) => HdrStatus::Retry,
            (Some(HdrStatus::Unavailable), _) | (_, HdrStatus::Unavailable) => {
                HdrStatus::Unavailable
            }
            _ => HdrStatus::Known(false),
        });
    }
    result.unwrap_or(HdrStatus::Unavailable)
}

#[cfg(test)]
mod tests {
    use super::*;
    use ColorReading::{Known, Unavailable};
    use windows::Win32::Foundation::{ERROR_GEN_FAILURE, ERROR_INVALID_PARAMETER};
    use windows::Win32::Graphics::Dxgi::Common::*;

    fn target(
        source: Option<&str>,
        id: u32,
        active_hdr: Result<Option<bool>, WIN32_ERROR>,
        legacy_hdr: Option<bool>,
    ) -> TargetColor {
        TargetColor {
            source: source.map_or(SourceName::Unavailable, |name| {
                SourceName::Known(name.to_owned())
            }),
            source_id: DisplaySourceId { adapter: 0, id },
            target: DISPLAYCONFIG_PATH_TARGET_INFO {
                id,
                ..Default::default()
            },
            active_hdr,
            legacy_hdr: legacy_hdr.map_or(Unavailable, Known),
        }
    }

    #[test]
    fn native_packets_match_windows_sdk_layout() {
        use std::mem::offset_of;

        assert_eq!(size_of::<AdvancedColorInfo2>(), 36);
        assert_eq!(offset_of!(AdvancedColorInfo2, header), 0);
        assert_eq!(offset_of!(AdvancedColorInfo2, flags), 20);
        assert_eq!(offset_of!(AdvancedColorInfo2, active_color_mode), 32);
    }

    #[test]
    fn sdr_white_query_distinguishes_unavailable_values_from_retryable_failures() {
        assert_eq!(SdrWhiteLevel::from_query(ERROR_SUCCESS, 0), Unavailable);
        assert_eq!(
            SdrWhiteLevel::from_query(ERROR_NOT_SUPPORTED, 0),
            Unavailable
        );
        assert_eq!(
            SdrWhiteLevel::from_query(ERROR_ACCESS_DENIED, 0),
            Unavailable
        );
        assert_eq!(SdrWhiteLevel::from_query(ERROR_SUCCESS, 2500), Known(200.0));
        assert_eq!(
            SdrWhiteLevel::from_query(ERROR_GEN_FAILURE, 0),
            SdrWhiteLevel::Retry
        );
    }

    #[test]
    fn active_mode_is_authoritative_even_when_dxgi_disagrees() {
        for (mode, expected) in [
            (ADVANCED_COLOR_MODE_SDR, false),
            (ADVANCED_COLOR_MODE_WCG, false),
            (ADVANCED_COLOR_MODE_HDR, true),
        ] {
            let colors = DisplayColors {
                targets: Ok(vec![target(
                    Some("DISPLAY1"),
                    1,
                    Ok(active_mode_hdr(mode)),
                    None,
                )]),
            };
            let (hdr, white) =
                colors.resolve_output("display1", 0, Known(!expected), |_| Unavailable);
            assert_eq!((hdr, white), (Known(expected), Unavailable));
            assert_eq!(
                colors.desktop_hdr([("DISPLAY1", hdr)].into_iter()),
                Known(expected)
            );
        }
        assert_eq!(active_mode_hdr(5), None);
    }

    #[test]
    fn dxgi_reports_active_hdr_without_displayconfig() {
        let colors = DisplayColors {
            targets: Err(ERROR_NOT_SUPPORTED),
        };
        for color_space in [
            DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020,
            DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020,
            DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020,
            DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_TOPLEFT_P2020,
            DXGI_COLOR_SPACE_YCBCR_STUDIO_GHLG_TOPLEFT_P2020,
            DXGI_COLOR_SPACE_YCBCR_FULL_GHLG_TOPLEFT_P2020,
        ] {
            let (hdr, white) = colors.for_output("DISPLAY1", 0, Some(color_space), false);
            assert_eq!((hdr, white), (Known(true), Unavailable));
            assert_eq!(
                colors.desktop_hdr([("DISPLAY1", hdr)].into_iter()),
                Known(true)
            );
        }
        for color_space in [
            DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
            DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020,
            DXGI_COLOR_SPACE_YCBCR_STUDIO_G24_LEFT_P2020,
        ] {
            assert_eq!(dxgi_active_hdr(color_space), Some(false));
        }
        assert_eq!(
            dxgi_active_hdr(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709),
            None
        );
    }

    #[test]
    fn failed_path_query_does_not_confirm_dxgi_sdr() {
        let failed = DisplayColors {
            targets: Err(ERROR_NOT_SUPPORTED),
        };
        let empty = DisplayColors {
            targets: Ok(Vec::new()),
        };
        let color_space = Some(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        let (failed_hdr, _) = failed.for_output("DISPLAY1", 0, color_space, false);
        let (empty_hdr, _) = empty.for_output("DISPLAY1", 0, color_space, false);
        assert_eq!(failed_hdr, Unavailable);
        assert_eq!(empty_hdr, Known(false));
        assert_eq!(
            failed.desktop_hdr([("DISPLAY1", failed_hdr)].into_iter()),
            Unavailable
        );
        assert_eq!(
            empty.desktop_hdr([("DISPLAY1", empty_hdr)].into_iter()),
            Known(false)
        );
        assert_eq!(
            failed.desktop_hdr([("DISPLAY1", failed_hdr), ("DISPLAY2", Known(true))].into_iter()),
            Known(true)
        );
    }

    #[test]
    fn legacy_hdr_is_preserved_when_the_modern_query_is_unsupported() {
        assert!(!legacy_flags_hdr(0b0001));
        assert!(legacy_flags_hdr(0b0010));
        assert!(legacy_flags_hdr(0b0011));
        assert!(!legacy_flags_hdr(0b0111));
        assert!(!legacy_flags_hdr(0b1011));
        for unsupported in [
            ERROR_NOT_SUPPORTED,
            ERROR_INVALID_FUNCTION,
            ERROR_CALL_NOT_IMPLEMENTED,
        ] {
            let mut colors = DisplayColors {
                targets: Ok(vec![target(
                    Some("DISPLAY1"),
                    1,
                    Err(unsupported),
                    Some(true),
                )]),
            };
            assert_eq!(
                colors.resolve_output("DISPLAY1", 0, Unavailable, |_| Known(160.0)),
                (Known(true), Known(160.0))
            );
            let (hdr, white) = colors.resolve_output("DISPLAY1", 0, Known(false), |_| Known(160.0));
            assert_eq!((hdr, white), (Known(true), Known(160.0)));
            assert_eq!(
                colors.desktop_hdr([("DISPLAY1", hdr)].into_iter()),
                Known(true)
            );

            let target = &mut colors.targets.as_mut().unwrap()[0];
            target.legacy_hdr = Known(false);
            assert_eq!(
                colors.resolve_output("DISPLAY1", 0, Known(true), |_| Known(160.0)),
                (Known(true), Known(160.0))
            );
        }
    }

    #[test]
    fn failed_active_mode_leaves_conflicting_sdr_and_legacy_hdr_unknown() {
        for response in [
            Err(ERROR_GEN_FAILURE),
            Err(ERROR_ACCESS_DENIED),
            Err(ERROR_INVALID_PARAMETER),
            Ok(None),
        ] {
            let mut colors = DisplayColors {
                targets: Ok(vec![target(Some("DISPLAY1"), 1, response, Some(true))]),
            };
            let dxgi_sdr = Some(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
            let (hdr, white) = colors.for_output("DISPLAY1", 0, dxgi_sdr, false);
            let unknown =
                if response == Err(ERROR_GEN_FAILURE) || response == Err(ERROR_INVALID_PARAMETER) {
                    HdrStatus::Retry
                } else {
                    Unavailable
                };
            assert_eq!((hdr, white), (unknown, Unavailable));
            assert_eq!(colors.desktop_hdr([("DISPLAY1", hdr)].into_iter()), unknown);

            // Positive DXGI HDR evidence still works if the current mode was inconclusive.
            assert_eq!(
                colors.resolve_output("DISPLAY1", 0, Known(true), |_| Known(203.0)),
                (Known(true), Known(203.0))
            );

            let target = &mut colors.targets.as_mut().unwrap()[0];
            target.legacy_hdr = Known(false);
            assert_eq!(
                colors.for_output("DISPLAY1", 0, dxgi_sdr, false),
                (Known(false), Unavailable)
            );

            colors.targets.as_mut().unwrap()[0].legacy_hdr = Known(true);
            for confirmed_hdr in [false, true] {
                colors.targets.as_mut().unwrap()[0].active_hdr = Ok(Some(confirmed_hdr));
                let (hdr, _) = colors.resolve_output("DISPLAY1", 0, Known(false), |_| Unavailable);
                assert_eq!(hdr, Known(confirmed_hdr));
                assert_eq!(
                    colors.desktop_hdr([("DISPLAY1", hdr)].into_iter()),
                    Known(confirmed_hdr)
                );
            }
        }
    }

    #[test]
    fn clone_uses_white_from_an_active_hdr_target() {
        let colors = DisplayColors {
            targets: Ok(vec![
                target(Some("DISPLAY1"), 1, Ok(Some(false)), None),
                target(Some("DISPLAY1"), 2, Err(ERROR_NOT_SUPPORTED), Some(true)),
                target(Some("DISPLAY1"), 3, Ok(Some(true)), None),
            ]),
        };
        let white = |target: &DISPLAYCONFIG_PATH_TARGET_INFO| Known(target.id as f32 * 80.0);
        assert_eq!(
            colors.resolve_output("DISPLAY1", 0, Known(false), white),
            (Known(true), Known(240.0))
        );
        let legacy_clone = DisplayColors {
            targets: colors.targets.map(|mut targets| {
                targets.truncate(2);
                targets
            }),
        };
        assert_eq!(
            legacy_clone.resolve_output("DISPLAY1", 0, Known(false), white),
            (Known(true), Known(160.0))
        );
    }

    #[test]
    fn unnamed_hdr_target_is_matched_by_adapter_and_vidpn_source() {
        let sdr = target(Some("DISPLAY1"), 1, Ok(Some(false)), None);
        let source_id = sdr.source_id;
        let mut hdr = target(None, 2, Ok(Some(true)), None);
        hdr.source_id = source_id;
        let mut colors = DisplayColors {
            targets: Ok(vec![sdr, hdr]),
        };
        let white = |target: &DISPLAYCONFIG_PATH_TARGET_INFO| {
            if target.id == 2 {
                Known(203.0)
            } else {
                Unavailable
            }
        };

        // A missing clone name must not allow DXGI's default SDR value to win.
        assert_eq!(
            colors.resolve_output("DISPLAY1", 0, Known(false), white),
            (Unavailable, Unavailable)
        );
        assert_eq!(
            colors.resolve_output("DISPLAY2", 0, Known(false), white),
            (Unavailable, Unavailable)
        );
        assert_eq!(
            colors.resolve_output("DISPLAY3", 1, Known(false), white),
            (Known(false), Unavailable)
        );
        assert_eq!(
            colors.resolve_output("DISPLAY2", 0, Known(true), white),
            (Known(true), Unavailable)
        );

        let targets = colors.targets.as_mut().unwrap();
        match_unnamed_targets(targets, &[(source_id, "DISPLAY1"), (source_id, "DISPLAY2")]);
        assert!(matches!(targets[1].source, SourceName::Unavailable));
        let other_adapter = DisplaySourceId {
            adapter: 1,
            ..source_id
        };
        match_unnamed_targets(
            targets,
            &[(other_adapter, "DISPLAY3"), (source_id, "display1")],
        );
        assert_eq!(
            colors.resolve_output("DISPLAY1", 0, Known(false), white),
            (Known(true), Known(203.0))
        );
        assert_eq!(
            colors.resolve_output("DISPLAY2", 0, Known(false), white),
            (Known(false), Unavailable)
        );
    }

    #[test]
    fn hdr_white_is_retried_when_source_lookup_can_recover() {
        let mut colors = DisplayColors {
            targets: Ok(vec![target(None, 1, Ok(Some(true)), None)]),
        };
        let white = |target: &DISPLAYCONFIG_PATH_TARGET_INFO| {
            if target.id == 1 {
                Known(203.0)
            } else {
                Unavailable
            }
        };
        for status in [ERROR_NOT_SUPPORTED, ERROR_ACCESS_DENIED, ERROR_SUCCESS] {
            colors.targets.as_mut().unwrap()[0].source = SourceName::from_query(status, &[]);
            assert_eq!(
                colors.resolve_output("DISPLAY1", 0, Known(true), white),
                (Known(true), Unavailable)
            );
        }
        colors.targets.as_mut().unwrap()[0].source = SourceName::from_query(ERROR_GEN_FAILURE, &[]);
        assert_eq!(
            colors.resolve_output("DISPLAY1", 0, Known(true), white),
            (Known(true), SdrWhiteLevel::Retry)
        );
        assert_eq!(
            colors.resolve_output("DISPLAY2", 1, Known(true), white),
            (Known(true), Unavailable)
        );

        let targets = colors.targets.as_mut().unwrap();
        let source_id = targets[0].source_id;
        let mut clone = target(Some("DISPLAY1"), 2, Ok(Some(true)), None);
        clone.source_id = source_id;
        targets.push(clone);
        assert_eq!(
            colors.resolve_output("DISPLAY1", 0, Known(true), white),
            (Known(true), SdrWhiteLevel::Retry)
        );

        match_unnamed_targets(colors.targets.as_mut().unwrap(), &[(source_id, "DISPLAY1")]);
        assert_eq!(
            colors.resolve_output("DISPLAY1", 0, Known(true), white),
            (Known(true), Known(203.0))
        );
    }

    #[test]
    fn desktop_status_includes_unmatched_targets_and_preserves_unknown() {
        let mut colors = DisplayColors {
            targets: Ok(vec![
                target(Some("DISPLAY1"), 1, Err(ERROR_NOT_SUPPORTED), None),
                target(None, 2, Err(ERROR_NOT_SUPPORTED), None),
            ]),
        };
        let outputs = [("display1", Known(false))];
        assert_eq!(colors.desktop_hdr(outputs.into_iter()), Unavailable);
        colors.targets.as_mut().unwrap()[1].legacy_hdr = Known(false);
        assert_eq!(colors.desktop_hdr(outputs.into_iter()), Known(false));
        colors.targets.as_mut().unwrap()[1].legacy_hdr = Known(true);
        assert_eq!(colors.desktop_hdr(outputs.into_iter()), Known(true));
        assert_eq!(
            colors.desktop_hdr([("display1", Unavailable)].into_iter()),
            Known(true)
        );
        assert_eq!(
            DisplayColors {
                targets: Err(ERROR_NOT_SUPPORTED)
            }
            .desktop_hdr(std::iter::empty()),
            Unavailable
        );
    }
}
