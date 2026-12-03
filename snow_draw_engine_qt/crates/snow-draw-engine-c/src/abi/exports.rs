use snow_draw_engine::{Point, Runtime, SnapGuideTargets, ViewportConfig};

use crate::abi::convert::*;
use crate::abi::handles::*;
use crate::abi::types::*;

/// # Safety
/// If `out_runtime` is non-null, it must be valid for writes of one `SnowRuntime` value.
/// The returned handle must later be released with `snow_runtime_destroy`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_create(out_runtime: *mut SnowRuntime) -> SnowError {
    unsafe { snow_runtime_create_with_config(std::ptr::null(), out_runtime) }
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_create_with_config(
    config: *const SnowRuntimeConfig,
    out_runtime: *mut SnowRuntime,
) -> SnowError {
    unsafe { snow_runtime_create_with_config_v2(config, 0, out_runtime) }
}

/// # Safety
/// The pointers and handles follow the same contract as the original constructor.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_create_with_config_v2(
    config: *const SnowRuntimeConfig,
    symbol_type: u32,
    out_runtime: *mut SnowRuntime,
) -> SnowError {
    unsafe { snow_runtime_create_with_config_v3(config, symbol_type, 24.0, out_runtime) }
}

/// # Safety
/// Handles and pointers follow the contract of the preceding entry point.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_create_with_config_v3(
    config: *const SnowRuntimeConfig,
    symbol_type: u32,
    symbol_width: f64,
    out_runtime: *mut SnowRuntime,
) -> SnowError {
    ffi_error(|| {
        if out_runtime.is_null() {
            return SnowError::InvalidArgument;
        }
        let config =
            match runtime_config_with_symbol(unsafe { config.as_ref() }, symbol_type, symbol_width)
            {
                Ok(config) => config,
                Err(error) => return error,
            };
        match Runtime::try_new(config) {
            Ok(runtime) => {
                write_out(
                    out_runtime,
                    Box::into_raw(Box::new(SnowRuntimeImpl { runtime })),
                );
                SnowError::Ok
            }
            Err(error) => SnowError::from(error),
        }
    })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_style_defaults_default(
    out_defaults: *mut SnowStyleDefaults,
) -> SnowError {
    ffi_error(|| {
        if out_defaults.is_null() {
            return SnowError::InvalidArgument;
        }
        write_out(
            out_defaults,
            snow_draw_engine::StyleDefaults::default().into(),
        );
        SnowError::Ok
    })
}

/// # Safety
/// If `source` is non-null, it must be a live handle returned by `snow_runtime_create`.
/// If `out_runtime` is non-null, it must be valid for writes of one `SnowRuntime` value.
/// The returned handle must later be released with `snow_runtime_destroy`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_clone_document_session_with_config(
    source: SnowRuntime,
    config: *const SnowRuntimeConfig,
    out_runtime: *mut SnowRuntime,
) -> SnowError {
    unsafe { snow_runtime_clone_document_session_with_config_v2(source, config, 0, out_runtime) }
}

/// # Safety
/// The pointers and handles follow the same contract as the original constructor.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_clone_document_session_with_config_v2(
    source: SnowRuntime,
    config: *const SnowRuntimeConfig,
    symbol_type: u32,
    out_runtime: *mut SnowRuntime,
) -> SnowError {
    unsafe {
        snow_runtime_clone_document_session_with_config_v3(
            source,
            config,
            symbol_type,
            24.0,
            out_runtime,
        )
    }
}

/// # Safety
/// Handles and pointers follow the contract of the preceding entry point.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_clone_document_session_with_config_v3(
    source: SnowRuntime,
    config: *const SnowRuntimeConfig,
    symbol_type: u32,
    symbol_width: f64,
    out_runtime: *mut SnowRuntime,
) -> SnowError {
    ffi_error(|| {
        if source.is_null() || config.is_null() || out_runtime.is_null() {
            return SnowError::InvalidArgument;
        }
        let config =
            match runtime_config_with_symbol(unsafe { config.as_ref() }, symbol_type, symbol_width)
            {
                Ok(config) => config,
                Err(error) => return error,
            };
        let source = unsafe { &*source };
        match source.runtime.clone_document_session_with_config(config) {
            Ok(runtime) => {
                write_out(
                    out_runtime,
                    Box::into_raw(Box::new(SnowRuntimeImpl { runtime })),
                );
                SnowError::Ok
            }
            Err(error) => SnowError::from(error),
        }
    })
}

/// # Safety
/// Source must be a live runtime and out_runtime writable. The caller owns the new runtime.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_reoriented_document_session(
    source: SnowRuntime,
    turns: u8,
    mirror: u8,
    dx: f64,
    dy: f64,
    out_runtime: *mut SnowRuntime,
) -> SnowError {
    ffi_error(|| {
        if source.is_null() || out_runtime.is_null() {
            return SnowError::InvalidArgument;
        }
        write_out(out_runtime, std::ptr::null_mut());
        let result =
            snow_draw_engine::CanvasOrientation::new(turns, mirror != 0, Point::new(dx, dy))
                .and_then(|orientation| {
                    unsafe { &*source }
                        .runtime
                        .reoriented_document_session(orientation)
                });
        match result {
            Ok(runtime) => {
                write_out(
                    out_runtime,
                    Box::into_raw(Box::new(SnowRuntimeImpl { runtime })),
                );
                SnowError::Ok
            }
            Err(error) => SnowError::from(error),
        }
    })
}

/// Serializes the document/editor/history session. Call with a null buffer and zero
/// capacity to query the required byte count.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_serialize_document_session(
    runtime: SnowRuntime,
    buffer: *mut u8,
    buffer_capacity: usize,
    out_size: *mut usize,
) -> SnowError {
    ffi_error(|| {
        if runtime.is_null() || out_size.is_null() || (buffer.is_null() && buffer_capacity != 0) {
            return SnowError::InvalidArgument;
        }
        let runtime = unsafe { &*runtime };
        let bytes = match runtime.runtime.serialize_document_session() {
            Ok(bytes) => bytes,
            Err(error) => return SnowError::from(error),
        };
        write_out(out_size, bytes.len());
        if buffer.is_null() {
            return SnowError::Ok;
        }
        if buffer_capacity < bytes.len() {
            return SnowError::BufferTooSmall;
        }
        unsafe {
            std::ptr::copy_nonoverlapping(bytes.as_ptr(), buffer, bytes.len());
        }
        SnowError::Ok
    })
}

/// Serializes once into an immutable snapshot independent of the runtime.
///
/// # Safety
/// `runtime` must be a live runtime and `out_bytes` must be writable. Release the
/// returned handle with `snow_serialized_bytes_destroy`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_serialize_document_session_bytes(
    runtime: SnowRuntime,
    out_bytes: *mut SnowSerializedBytes,
) -> SnowError {
    serialize_runtime_bytes(runtime, out_bytes, Runtime::serialize_document_session)
}

/// Serializes committed document/configuration without undo/redo or input drafts.
/// The result is accepted by `snow_runtime_create_from_document_session_with_config`.
///
/// # Safety
/// `runtime` must be live and `out_bytes` writable. Destroy the returned handle
/// with `snow_serialized_bytes_destroy`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_serialize_document_snapshot_bytes(
    runtime: SnowRuntime,
    out_bytes: *mut SnowSerializedBytes,
) -> SnowError {
    serialize_runtime_bytes(runtime, out_bytes, Runtime::serialize_document_snapshot)
}

/// Serializes the document and its undo/redo history into an owned snapshot.
///
/// # Safety
/// `runtime` must be live and `out_bytes` must be writable. Destroy the returned handle
/// with `snow_serialized_bytes_destroy`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_serialize_document_history_bytes(
    runtime: SnowRuntime,
    out_bytes: *mut SnowSerializedBytes,
) -> SnowError {
    serialize_runtime_bytes(runtime, out_bytes, Runtime::serialize_document_history)
}

/// Canonical current-document JSON bytes for comparison, not a hash or a session.
/// Excludes history, editor defaults, revisions and unused trailing element slots.
///
/// # Safety
/// `runtime` must be live and `out_bytes` writable. Destroy the returned handle
/// with `snow_serialized_bytes_destroy`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_document_checkpoint_bytes(
    runtime: SnowRuntime,
    out_bytes: *mut SnowSerializedBytes,
) -> SnowError {
    serialize_runtime_bytes(runtime, out_bytes, Runtime::document_checkpoint)
}

fn serialize_runtime_bytes(
    runtime: SnowRuntime,
    out_bytes: *mut SnowSerializedBytes,
    serialize: fn(&Runtime) -> Result<Vec<u8>, snow_draw_engine::ErrorCode>,
) -> SnowError {
    ffi_error(|| {
        if out_bytes.is_null() {
            return SnowError::InvalidArgument;
        }
        write_out(out_bytes, std::ptr::null_mut());
        let bytes = match with_runtime_ref(runtime, |runtime| {
            serialize(runtime).map_err(SnowError::from)
        }) {
            Ok(bytes) => bytes,
            Err(error) => return error,
        };
        write_out(
            out_bytes,
            Box::into_raw(Box::new(SnowSerializedBytesImpl { bytes })),
        );
        SnowError::Ok
    })
}

/// # Safety
/// `bytes` must be a live snapshot handle. Output pointers must be writable.
/// The returned data is read-only and remains valid until the handle is destroyed.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_serialized_bytes_data(
    bytes: SnowSerializedBytes,
    out_data: *mut *const u8,
    out_size: *mut usize,
) -> SnowError {
    ffi_error(|| {
        if bytes.is_null() || out_data.is_null() || out_size.is_null() {
            return SnowError::InvalidArgument;
        }
        let bytes = unsafe { &(*bytes).bytes };
        write_out(out_data, bytes.as_ptr());
        write_out(out_size, bytes.len());
        SnowError::Ok
    })
}

/// # Safety
/// A non-null handle must be live and must not have been destroyed previously.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_serialized_bytes_destroy(bytes: SnowSerializedBytes) {
    ffi_void(|| {
        if !bytes.is_null() {
            drop(unsafe { Box::from_raw(bytes) });
        }
    });
}

/// Current draw-template schema version. The engine reads versions 1 through this value.
#[unsafe(no_mangle)]
pub extern "C" fn snow_draw_template_schema_version() -> u32 {
    snow_draw_engine::DRAW_TEMPLATE_SCHEMA_VERSION
}

/// Serializes the selected editable elements as a versioned draw template.
/// A null buffer with zero capacity queries the required byte count.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_serialize_selected_draw_template(
    runtime: SnowRuntime,
    buffer: *mut u8,
    buffer_capacity: usize,
    out_size: *mut usize,
) -> SnowError {
    ffi_error(|| {
        if runtime.is_null() || out_size.is_null() || (buffer.is_null() && buffer_capacity != 0) {
            return SnowError::InvalidArgument;
        }
        let runtime = unsafe { &*runtime };
        let bytes = match runtime.runtime.serialize_selected_draw_template() {
            Ok(bytes) => bytes,
            Err(error) => return SnowError::from(error),
        };
        write_out(out_size, bytes.len());
        if buffer.is_null() {
            return SnowError::Ok;
        }
        if buffer_capacity < bytes.len() {
            return SnowError::BufferTooSmall;
        }
        unsafe { std::ptr::copy_nonoverlapping(bytes.as_ptr(), buffer, bytes.len()) };
        SnowError::Ok
    })
}

/// Serializes only selected element identifiers, without document or image payloads.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_serialize_selected_element_ids(
    runtime: SnowRuntime,
    buffer: *mut u8,
    buffer_capacity: usize,
    out_size: *mut usize,
) -> SnowError {
    ffi_error(|| {
        if runtime.is_null() || out_size.is_null() || (buffer.is_null() && buffer_capacity != 0) {
            return SnowError::InvalidArgument;
        }
        let runtime = unsafe { &*runtime };
        let Ok(bytes) = runtime.runtime.serialize_selected_element_ids() else {
            return SnowError::InvalidArgument;
        };
        write_out(out_size, bytes.len());
        if buffer.is_null() {
            return SnowError::Ok;
        }
        if buffer_capacity < bytes.len() {
            return SnowError::BufferTooSmall;
        }
        unsafe { std::ptr::copy_nonoverlapping(bytes.as_ptr(), buffer, bytes.len()) };
        SnowError::Ok
    })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_create_from_document_session_with_config(
    bytes: *const u8,
    size: usize,
    config: *const SnowRuntimeConfig,
    out_runtime: *mut SnowRuntime,
) -> SnowError {
    unsafe { snow_runtime_create_from_drawing(bytes, size, config, 0, None, out_runtime) }
}

/// Serializes only the document elements and undo/redo history. Call with a
/// null buffer and zero capacity to query the required byte count.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_serialize_document_history(
    runtime: SnowRuntime,
    buffer: *mut u8,
    buffer_capacity: usize,
    out_size: *mut usize,
) -> SnowError {
    ffi_error(|| {
        if runtime.is_null() || out_size.is_null() || (buffer.is_null() && buffer_capacity != 0) {
            return SnowError::InvalidArgument;
        }
        let runtime = unsafe { &*runtime };
        let bytes = match runtime.runtime.serialize_document_history() {
            Ok(bytes) => bytes,
            Err(error) => return SnowError::from(error),
        };
        write_out(out_size, bytes.len());
        if buffer.is_null() {
            return SnowError::Ok;
        }
        if buffer_capacity < bytes.len() {
            return SnowError::BufferTooSmall;
        }
        unsafe {
            std::ptr::copy_nonoverlapping(bytes.as_ptr(), buffer, bytes.len());
        }
        SnowError::Ok
    })
}

#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_create_from_document_history_with_config(
    bytes: *const u8,
    size: usize,
    config: *const SnowRuntimeConfig,
    out_runtime: *mut SnowRuntime,
) -> SnowError {
    unsafe { snow_runtime_create_from_drawing(bytes, size, config, 1, None, out_runtime) }
}

/// # Safety
/// `bytes` and `config` must be readable, `out_runtime` writable, and the optional
/// callback must consume the borrowed text and write the measurement synchronously.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_create_from_drawing(
    bytes: *const u8,
    size: usize,
    config: *const SnowRuntimeConfig,
    history_only: u8,
    measure: Option<SnowTextLayoutMeasurer>,
    out_runtime: *mut SnowRuntime,
) -> SnowError {
    unsafe {
        snow_runtime_create_from_drawing_v2(
            bytes,
            size,
            config,
            history_only,
            measure,
            0,
            out_runtime,
        )
    }
}

/// # Safety
/// The pointers and handles follow the same contract as the original constructor.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_create_from_drawing_v2(
    bytes: *const u8,
    size: usize,
    config: *const SnowRuntimeConfig,
    history_only: u8,
    measure: Option<SnowTextLayoutMeasurer>,
    symbol_type: u32,
    out_runtime: *mut SnowRuntime,
) -> SnowError {
    unsafe {
        snow_runtime_create_from_drawing_v3(
            bytes,
            size,
            config,
            history_only,
            measure,
            symbol_type,
            24.0,
            out_runtime,
        )
    }
}

/// # Safety
/// Handles and pointers follow the contract of the preceding entry point.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_create_from_drawing_v3(
    bytes: *const u8,
    size: usize,
    config: *const SnowRuntimeConfig,
    history_only: u8,
    measure: Option<SnowTextLayoutMeasurer>,
    symbol_type: u32,
    symbol_width: f64,
    out_runtime: *mut SnowRuntime,
) -> SnowError {
    ffi_error(|| {
        if bytes.is_null() || size == 0 || config.is_null() || out_runtime.is_null() {
            return SnowError::InvalidArgument;
        }
        let config =
            match runtime_config_with_symbol(unsafe { config.as_ref() }, symbol_type, symbol_width)
            {
                Ok(config) => config,
                Err(error) => return error,
            };
        let bytes = unsafe { std::slice::from_raw_parts(bytes, size) };
        let mut measure = measure.map(|callback| {
            move |text: &snow_draw_engine::TextData| measure_restored_text(callback, text)
        });
        let measure = measure.as_mut().map(|callback| callback as &mut _);
        let result = match history_only {
            0 => Runtime::restore_session_with_text_layouts(bytes, config, measure),
            1 => Runtime::restore_history_with_text_layouts(bytes, config, measure),
            _ => return SnowError::InvalidArgument,
        };
        match result {
            Ok(runtime) => {
                write_out(
                    out_runtime,
                    Box::into_raw(Box::new(SnowRuntimeImpl { runtime })),
                );
                SnowError::Ok
            }
            Err(error) => SnowError::from(error),
        }
    })
}

/// # Safety
/// If `runtime` is non-null, it must be a live handle returned by `snow_runtime_create`.
/// The handle must not be used again after this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_destroy(runtime: SnowRuntime) {
    ffi_void(|| {
        if runtime.is_null() {
            return;
        }
        unsafe {
            drop(Box::from_raw(runtime));
        }
    })
}

/// # Safety
/// `runtime` must be a live runtime handle. Balance every successful begin
/// with an end, including when a mutation or measurement fails.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_begin_presentation_update(runtime: SnowRuntime) -> SnowError {
    ffi_error(|| {
        ffi_status(with_runtime_impl_mut(runtime, |state| {
            state
                .runtime
                .begin_presentation_update()
                .map_err(SnowError::from)
        }))
    })
}

/// # Safety
/// `runtime` must be a live runtime handle and `out_changed_viewports` writable.
/// Release the returned list with `snow_changed_viewports_destroy`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_end_presentation_update_ex(
    runtime: SnowRuntime,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }
        write_out(out_changed_viewports, std::ptr::null_mut());
        ffi_status(with_runtime_impl_mut(runtime, |state| {
            let result = state
                .runtime
                .end_presentation_update()
                .map_err(SnowError::from)?;
            write_changed_viewports(out_changed_viewports, result.changed_viewports);
            Ok(())
        }))
    })
}

/// # Safety
/// The runtime and viewport handles must be live.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_begin_style_preview_frame(
    runtime: SnowRuntime,
    viewport: SnowViewport,
) -> SnowError {
    ffi_error(|| {
        ffi_status(with_runtime_impl_mut(runtime, |state| {
            state
                .runtime
                .begin_style_preview_frame(viewport_id(viewport)?)
                .map_err(SnowError::from)
        }))
    })
}

/// # Safety
/// The runtime handle must be live.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_end_style_preview_frame(runtime: SnowRuntime) -> SnowError {
    ffi_error(|| {
        ffi_status(with_runtime_impl_mut(runtime, |state| {
            state
                .runtime
                .end_style_preview_frame()
                .map_err(SnowError::from)
        }))
    })
}

/// # Safety
/// Handles must be live and the output pointers writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_clear_style_preview_ex(
    runtime: SnowRuntime,
    viewport: SnowViewport,
    out_target_current: *mut u8,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if out_target_current.is_null() || out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }
        write_out(out_changed_viewports, std::ptr::null_mut());
        ffi_status(with_runtime_impl_mut(runtime, |state| {
            let (current, result) = state
                .runtime
                .clear_style_preview(viewport_id(viewport)?)
                .map_err(SnowError::from)?;
            write_out(out_target_current, u8::from(current));
            write_changed_viewports(out_changed_viewports, result.changed_viewports);
            Ok(())
        }))
    })
}

/// # Safety
/// If `runtime` is non-null, it must be a live handle returned by `snow_runtime_create`.
/// `out_changed_viewports` must be valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_set_automatically_select_newly_created_elements_ex(
    runtime: SnowRuntime,
    enabled: u8,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if out_changed_viewports.is_null() || enabled > 1 {
            return SnowError::InvalidArgument;
        }

        ffi_status(with_runtime_impl_mut(runtime, |state| {
            let result = state
                .runtime
                .set_automatically_select_newly_created_elements(enabled != 0)
                .map_err(SnowError::from)?;
            write_changed_viewports(out_changed_viewports, result.changed_viewports);
            Ok(())
        }))
    })
}

/// # Safety
/// If `runtime` is non-null, it must be a live handle returned by `snow_runtime_create`.
/// `out_changed_viewports` must be valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_set_automatic_selection_excluded_tools_ex(
    runtime: SnowRuntime,
    tools: u64,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }

        ffi_status(with_runtime_impl_mut(runtime, |state| {
            let result = state
                .runtime
                .set_automatic_selection_excluded_tools(snow_active_tool_mask_to_rust(tools))
                .map_err(SnowError::from)?;
            write_changed_viewports(out_changed_viewports, result.changed_viewports);
            Ok(())
        }))
    })
}

/// # Safety
/// If `runtime` is non-null, it must be a live handle returned by `snow_runtime_create`.
/// `out_changed_viewports` must be valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_set_quick_selection_disabled_tools_ex(
    runtime: SnowRuntime,
    tools: u64,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }

        ffi_status(with_runtime_impl_mut(runtime, |state| {
            let result = state
                .runtime
                .set_quick_selection_disabled_tools(snow_active_tool_mask_to_rust(tools))
                .map_err(SnowError::from)?;
            write_changed_viewports(out_changed_viewports, result.changed_viewports);
            Ok(())
        }))
    })
}

/// # Safety
/// If `runtime` is non-null, it must be a live `SnowRuntime` handle.
/// `config` must point to a readable `SnowEngineConfig` and `out_viewport` must be writable.
/// The returned viewport handle must later be released with `snow_viewport_destroy`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_create(
    runtime: SnowRuntime,
    config: *const SnowEngineConfig,
    out_viewport: *mut SnowViewport,
) -> SnowError {
    ffi_error(|| {
        if config.is_null() || out_viewport.is_null() {
            return SnowError::InvalidArgument;
        }

        let engine = snow_engine_config_to_rust(unsafe { &*config });

        match with_runtime_impl_mut(runtime, |state| {
            let id = state
                .runtime
                .create_viewport(ViewportConfig { engine })
                .map_err(SnowError::from)?;
            write_out(
                out_viewport,
                Box::into_raw(Box::new(SnowViewportImpl { id })),
            );
            Ok(())
        }) {
            Ok(()) => SnowError::Ok,
            Err(error) => error,
        }
    })
}

/// # Safety
/// If `runtime` is non-null, it must be a live `SnowRuntime` handle.
/// If `viewport` is non-null, it must be a live handle created by `snow_viewport_create`.
/// The viewport handle must not be used again after this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_destroy(runtime: SnowRuntime, viewport: SnowViewport) {
    ffi_void(|| {
        if viewport.is_null() {
            return;
        }

        let id = unsafe { (*viewport).id };
        if !runtime.is_null() {
            let _ = with_runtime_impl_mut(runtime, |state| {
                state
                    .runtime
                    .destroy_viewport(id)
                    .map_err(SnowError::from)?;
                Ok(())
            });
        }

        unsafe {
            drop(Box::from_raw(viewport));
        }
    })
}

/// # Safety
/// If `runtime` and `viewport` are non-null, they must be live handles created by this library.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_set_surface_size(
    runtime: SnowRuntime,
    viewport: SnowViewport,
    width: u32,
    height: u32,
) -> SnowError {
    ffi_error(|| {
        ffi_status(with_runtime_viewport_mut(
            runtime,
            viewport,
            |runtime, id| {
                runtime
                    .set_viewport_surface_size(id, width, height)
                    .map(|_| ())
                    .map_err(SnowError::from)
            },
        ))
    })
}

/// # Safety
/// If `runtime` and `viewport` are non-null, they must be live handles created by this library.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_set_camera(
    runtime: SnowRuntime,
    viewport: SnowViewport,
    center_x: f64,
    center_y: f64,
    zoom: f64,
) -> SnowError {
    ffi_error(|| {
        ffi_status(with_runtime_viewport_mut(
            runtime,
            viewport,
            |runtime, id| {
                runtime
                    .set_viewport_camera(
                        id,
                        snow_draw_engine::Camera {
                            center: Point {
                                x: center_x,
                                y: center_y,
                            },
                            zoom,
                        },
                    )
                    .map(|_| ())
                    .map_err(SnowError::from)
            },
        ))
    })
}

/// # Safety
/// If `viewport` is non-null, it must be a live handle created by this library.
/// `out_id` must be valid for writes of one `uint64_t` value.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_get_id(
    viewport: SnowViewport,
    out_id: *mut u64,
) -> SnowError {
    ffi_error(|| {
        if out_id.is_null() {
            return SnowError::InvalidArgument;
        }
        match viewport_id(viewport) {
            Ok(id) => {
                write_out(out_id, id.0);
                SnowError::Ok
            }
            Err(error) => error,
        }
    })
}

/// # Safety
/// If `runtime` and `viewport` are non-null, they must be live handles created by this library.
/// `out_changed_viewports` must be valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_set_active_tool_ex(
    runtime: SnowRuntime,
    viewport: SnowViewport,
    tool: SnowActiveTool,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }

        ffi_status(with_runtime_viewport_mut(
            runtime,
            viewport,
            |runtime, id| {
                let result = runtime
                    .set_viewport_active_tool(id, snow_active_tool_to_rust(tool))
                    .map_err(SnowError::from)?;
                write_changed_viewports(out_changed_viewports, result.changed_viewports);
                Ok(())
            },
        ))
    })
}

/// # Safety
/// If `runtime` and `viewport` are non-null, they must be live handles created by this library.
/// `out_tool` must be valid for writes of one `SnowActiveTool` value.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_get_active_tool(
    runtime: SnowRuntime,
    viewport: SnowViewport,
    out_tool: *mut SnowActiveTool,
) -> SnowError {
    ffi_error(|| {
        if out_tool.is_null() {
            return SnowError::InvalidArgument;
        }

        ffi_status(with_runtime_viewport_ref(
            runtime,
            viewport,
            |runtime, id| {
                let tool = runtime.viewport_active_tool(id).map_err(SnowError::from)?;
                write_out(out_tool, snow_active_tool_from_rust(tool));
                Ok(())
            },
        ))
    })
}

/// # Safety
/// If `runtime` and `viewport` are non-null, they must be live handles created by this library.
/// `out_config` must be valid for writes of one `SnowSnapConfig` value.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_get_snap_config(
    runtime: SnowRuntime,
    viewport: SnowViewport,
    out_config: *mut SnowSnapConfig,
) -> SnowError {
    ffi_error(|| {
        if out_config.is_null() {
            return SnowError::InvalidArgument;
        }

        ffi_status(with_runtime_viewport_ref(
            runtime,
            viewport,
            |runtime, id| {
                write_out(
                    out_config,
                    runtime
                        .viewport_snap_config(id)
                        .map_err(SnowError::from)?
                        .into(),
                );
                Ok(())
            },
        ))
    })
}

/// # Safety
/// If `runtime` and `viewport` are non-null, they must be live handles created by this library.
/// `config` must point to a readable `SnowSnapConfig` value.
/// `out_changed_viewports` must be valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_set_snap_config_ex(
    runtime: SnowRuntime,
    viewport: SnowViewport,
    config: *const SnowSnapConfig,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if config.is_null() || out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }

        ffi_status(with_runtime_viewport_mut(
            runtime,
            viewport,
            |runtime, id| {
                let result = runtime
                    .set_viewport_snap_config(id, unsafe { (*config).into() })
                    .map_err(SnowError::from)?;
                write_changed_viewports(out_changed_viewports, result.changed_viewports);
                Ok(())
            },
        ))
    })
}

/// # Safety
/// Non-null arrays must be readable for their supplied lengths; the output must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_set_snap_guide_targets_ex(
    runtime: SnowRuntime,
    viewport: SnowViewport,
    vertical_xs: *const f64,
    vertical_count: usize,
    horizontal_ys: *const f64,
    horizontal_count: usize,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if out_changed_viewports.is_null()
            || vertical_count > 2
            || horizontal_count > 2
            || (vertical_count > 0 && vertical_xs.is_null())
            || (horizontal_count > 0 && horizontal_ys.is_null())
        {
            return SnowError::InvalidArgument;
        }
        let mut targets = SnapGuideTargets::default();
        for index in 0..vertical_count {
            targets.vertical_xs[index] = Some(unsafe { *vertical_xs.add(index) });
        }
        for index in 0..horizontal_count {
            targets.horizontal_ys[index] = Some(unsafe { *horizontal_ys.add(index) });
        }
        ffi_status(with_runtime_viewport_mut(
            runtime,
            viewport,
            |runtime, id| {
                let result = runtime
                    .set_viewport_snap_guide_targets(id, targets)
                    .map_err(SnowError::from)?;
                write_changed_viewports(out_changed_viewports, result.changed_viewports);
                Ok(())
            },
        ))
    })
}

/// # Safety
/// If `runtime` and `viewport` are non-null, they must be live handles created by this library.
/// `out_config` must be valid for writes of one `SnowGridConfig` value.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_get_grid_config(
    runtime: SnowRuntime,
    viewport: SnowViewport,
    out_config: *mut SnowGridConfig,
) -> SnowError {
    ffi_error(|| {
        if out_config.is_null() {
            return SnowError::InvalidArgument;
        }

        ffi_status(with_runtime_viewport_ref(
            runtime,
            viewport,
            |runtime, id| {
                write_out(
                    out_config,
                    runtime
                        .viewport_grid_config(id)
                        .map_err(SnowError::from)?
                        .into(),
                );
                Ok(())
            },
        ))
    })
}

/// # Safety
/// If `runtime` and `viewport` are non-null, they must be live handles created by this library.
/// `config` must point to a readable `SnowGridConfig` value.
/// `out_changed_viewports` must be valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_viewport_set_grid_config_ex(
    runtime: SnowRuntime,
    viewport: SnowViewport,
    config: *const SnowGridConfig,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if config.is_null() || out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }

        ffi_status(with_runtime_viewport_mut(
            runtime,
            viewport,
            |runtime, id| {
                let result = runtime
                    .set_viewport_grid_config(id, unsafe { (*config).into() })
                    .map_err(SnowError::from)?;
                write_changed_viewports(out_changed_viewports, result.changed_viewports);
                Ok(())
            },
        ))
    })
}

/// # Safety
/// If `changed_viewports` is non-null, it must be a live handle returned by this library.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_changed_viewports_destroy(
    changed_viewports: SnowChangedViewportList,
) {
    ffi_void(|| {
        if !changed_viewports.is_null() {
            drop(unsafe { Box::from_raw(changed_viewports) });
        }
    })
}

/// # Safety
/// If `changed_viewports` is non-null, it must be a live handle returned by this library.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_changed_viewports_count(
    changed_viewports: SnowChangedViewportList,
) -> u32 {
    ffi_value(0, || {
        if changed_viewports.is_null() {
            return 0;
        }
        let changed_viewports = unsafe { &*changed_viewports };
        changed_viewports.viewport_ids.len().min(u32::MAX as usize) as u32
    })
}

/// # Safety
/// If `changed_viewports` is non-null, it must be a live handle returned by this library.
/// `out_viewport_id` must be valid for writes of one `uint64_t` value.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_changed_viewports_get(
    changed_viewports: SnowChangedViewportList,
    index: u32,
    out_viewport_id: *mut u64,
) -> SnowError {
    ffi_error(|| {
        if changed_viewports.is_null() || out_viewport_id.is_null() {
            return SnowError::InvalidArgument;
        }
        let changed_viewports = unsafe { &*changed_viewports };
        let Some(viewport_id) = changed_viewports.viewport_ids.get(index as usize) else {
            return SnowError::NotFound;
        };
        write_out(out_viewport_id, *viewport_id);
        SnowError::Ok
    })
}

#[cfg(test)]
mod session_tests {
    use super::*;

    #[test]
    fn automatic_selection_policy_rejects_invalid_ffi_arguments() {
        unsafe {
            let mut runtime = std::ptr::null_mut();
            assert_eq!(snow_runtime_create(&mut runtime), SnowError::Ok);
            let mut changed = std::ptr::null_mut();
            assert_eq!(
                snow_runtime_set_automatically_select_newly_created_elements_ex(
                    runtime,
                    1,
                    &mut changed
                ),
                SnowError::Ok
            );
            snow_changed_viewports_destroy(changed);
            assert_eq!(
                snow_runtime_set_automatically_select_newly_created_elements_ex(
                    runtime,
                    2,
                    &mut changed
                ),
                SnowError::InvalidArgument
            );
            assert_eq!(
                snow_runtime_set_automatically_select_newly_created_elements_ex(
                    runtime,
                    0,
                    std::ptr::null_mut()
                ),
                SnowError::InvalidArgument
            );
            assert_eq!(
                snow_runtime_set_automatically_select_newly_created_elements_ex(
                    std::ptr::null_mut(),
                    0,
                    &mut changed
                ),
                SnowError::InvalidArgument
            );
            assert_eq!(
                snow_runtime_set_automatic_selection_excluded_tools_ex(
                    runtime,
                    (1_u64 << SnowActiveTool::FreeDraw as u32)
                        | (1_u64 << SnowActiveTool::PenFilter as u32),
                    &mut changed
                ),
                SnowError::Ok
            );
            snow_changed_viewports_destroy(changed);
            assert_eq!(
                snow_runtime_set_automatic_selection_excluded_tools_ex(
                    runtime,
                    0,
                    std::ptr::null_mut()
                ),
                SnowError::InvalidArgument
            );
            assert_eq!(
                snow_runtime_set_automatic_selection_excluded_tools_ex(
                    std::ptr::null_mut(),
                    0,
                    &mut changed
                ),
                SnowError::InvalidArgument
            );
            snow_runtime_destroy(runtime);
        }
    }

    #[test]
    fn document_bytes_are_owned_and_reject_bad_input() {
        type Serialize = unsafe extern "C" fn(SnowRuntime, *mut SnowSerializedBytes) -> SnowError;
        unsafe {
            for (serialize, current_bytes) in [
                (
                    snow_runtime_serialize_document_snapshot_bytes as Serialize,
                    Runtime::serialize_document_snapshot
                        as fn(&Runtime) -> Result<Vec<u8>, snow_draw_engine::ErrorCode>,
                ),
                (
                    snow_runtime_document_checkpoint_bytes as Serialize,
                    Runtime::document_checkpoint,
                ),
                (
                    snow_runtime_serialize_document_history_bytes as Serialize,
                    Runtime::serialize_document_history,
                ),
            ] {
                let mut runtime = std::ptr::null_mut();
                assert_eq!(snow_runtime_create(&mut runtime), SnowError::Ok);
                (*runtime).runtime.commit_host_history_state(1).unwrap();
                let expected = current_bytes(&(*runtime).runtime).unwrap();
                let mut bytes = std::ptr::null_mut();
                assert_eq!(serialize(runtime, &mut bytes), SnowError::Ok);
                assert!(!bytes.is_null());
                assert_eq!(
                    serialize(runtime, std::ptr::null_mut()),
                    SnowError::InvalidArgument
                );
                (*runtime).runtime.commit_host_history_state(2).unwrap();
                snow_runtime_destroy(runtime);
                let mut data = std::ptr::null();
                let mut size = 0;
                assert_eq!(
                    snow_serialized_bytes_data(bytes, &mut data, &mut size),
                    SnowError::Ok
                );
                assert_eq!(std::slice::from_raw_parts(data, size), expected);
                snow_serialized_bytes_destroy(bytes);
                assert_eq!(
                    serialize(std::ptr::null_mut(), &mut bytes),
                    SnowError::InvalidArgument
                );
                assert!(bytes.is_null());
            }
        }
    }

    #[test]
    fn session_bytes_snapshot_outlives_runtime_and_rejects_bad_input() {
        unsafe {
            let mut runtime = std::ptr::null_mut();
            assert_eq!(snow_runtime_create(&mut runtime), SnowError::Ok);
            let expected = (*runtime).runtime.serialize_document_session().unwrap();
            let mut snapshot = std::ptr::null_mut();
            assert_eq!(
                snow_runtime_serialize_document_session_bytes(runtime, &mut snapshot),
                SnowError::Ok
            );
            assert!(!snapshot.is_null());
            assert_eq!(
                snow_runtime_serialize_document_session_bytes(runtime, std::ptr::null_mut()),
                SnowError::InvalidArgument
            );
            snow_runtime_destroy(runtime);
            let mut data = std::ptr::null();
            let mut size = 0;
            assert_eq!(
                snow_serialized_bytes_data(snapshot, &mut data, &mut size),
                SnowError::Ok
            );
            assert_eq!(std::slice::from_raw_parts(data, size), expected);
            assert_eq!(
                snow_serialized_bytes_data(snapshot, std::ptr::null_mut(), &mut size),
                SnowError::InvalidArgument
            );
            assert_eq!(
                snow_serialized_bytes_data(snapshot, &mut data, std::ptr::null_mut()),
                SnowError::InvalidArgument
            );
            assert_eq!(
                snow_serialized_bytes_data(std::ptr::null_mut(), &mut data, &mut size),
                SnowError::InvalidArgument
            );
            snow_serialized_bytes_destroy(snapshot);
            // Failure must clear an output slot rather than leave a stale handle.
            assert_eq!(
                snow_runtime_serialize_document_session_bytes(std::ptr::null_mut(), &mut snapshot),
                SnowError::InvalidArgument
            );
            assert!(snapshot.is_null());
            snow_serialized_bytes_destroy(std::ptr::null_mut());
        }
    }
    use snow_draw_engine::ActiveTool;

    #[test]
    fn selected_element_ids_abi_is_bounded_and_handles_empty_selection() {
        unsafe {
            let mut runtime = std::ptr::null_mut();
            assert_eq!(snow_runtime_create(&mut runtime), SnowError::Ok);
            let mut required = 0;
            assert_eq!(
                snow_runtime_serialize_selected_element_ids(
                    runtime,
                    std::ptr::null_mut(),
                    0,
                    &mut required
                ),
                SnowError::Ok
            );
            assert_eq!(required, 2);
            let mut bytes = [0u8; 2];
            assert_eq!(
                snow_runtime_serialize_selected_element_ids(
                    runtime,
                    bytes.as_mut_ptr(),
                    1,
                    &mut required
                ),
                SnowError::BufferTooSmall
            );
            assert_eq!(
                snow_runtime_serialize_selected_element_ids(
                    runtime,
                    bytes.as_mut_ptr(),
                    bytes.len(),
                    &mut required
                ),
                SnowError::Ok
            );
            assert_eq!(&bytes, b"[]");
            assert_eq!(
                snow_runtime_serialize_selected_element_ids(
                    std::ptr::null_mut(),
                    std::ptr::null_mut(),
                    0,
                    &mut required
                ),
                SnowError::InvalidArgument
            );
            snow_runtime_destroy(runtime);
        }
    }

    #[test]
    fn session_abi_is_two_pass_and_rejects_bad_input() {
        unsafe {
            let mut defaults = snow_draw_engine::StyleDefaults::default().into();
            assert_eq!(
                snow_runtime_style_defaults_default(&mut defaults),
                SnowError::Ok
            );
            let config = SnowRuntimeConfig {
                style_defaults: &defaults,
            };

            let mut runtime = std::ptr::null_mut();
            assert_eq!(snow_runtime_create(&mut runtime), SnowError::Ok);

            let mut required = 0usize;
            assert_eq!(
                snow_runtime_serialize_document_session(
                    runtime,
                    std::ptr::null_mut(),
                    0,
                    &mut required,
                ),
                SnowError::Ok
            );
            assert!(required > 0);

            let mut too_small = vec![0u8; required - 1];
            let mut reported = 0usize;
            assert_eq!(
                snow_runtime_serialize_document_session(
                    runtime,
                    too_small.as_mut_ptr(),
                    too_small.len(),
                    &mut reported,
                ),
                SnowError::BufferTooSmall
            );
            assert_eq!(reported, required);

            let mut payload = vec![0u8; required];
            assert_eq!(
                snow_runtime_serialize_document_session(
                    runtime,
                    payload.as_mut_ptr(),
                    payload.len(),
                    &mut reported,
                ),
                SnowError::Ok
            );
            let mut restored = std::ptr::null_mut();
            assert_eq!(
                snow_runtime_create_from_document_session_with_config(
                    payload.as_ptr(),
                    payload.len(),
                    &config,
                    &mut restored,
                ),
                SnowError::Ok
            );
            assert!(!restored.is_null());

            let mut history_required = 0usize;
            assert_eq!(
                snow_runtime_serialize_document_history(
                    runtime,
                    std::ptr::null_mut(),
                    0,
                    &mut history_required,
                ),
                SnowError::Ok
            );
            assert!(history_required > 0);
            let mut history_payload = vec![0u8; history_required];
            assert_eq!(
                snow_runtime_serialize_document_history(
                    runtime,
                    history_payload.as_mut_ptr(),
                    history_payload.len(),
                    &mut history_required,
                ),
                SnowError::Ok
            );
            let mut history_restored = std::ptr::null_mut();
            assert_eq!(
                snow_runtime_create_from_document_history_with_config(
                    history_payload.as_ptr(),
                    history_payload.len(),
                    &config,
                    &mut history_restored,
                ),
                SnowError::Ok
            );
            assert!(!history_restored.is_null());

            let malformed = br#"{"schemaVersion":999}"#;
            let mut rejected = std::ptr::null_mut();
            assert_ne!(
                snow_runtime_create_from_document_session_with_config(
                    malformed.as_ptr(),
                    malformed.len(),
                    &config,
                    &mut rejected,
                ),
                SnowError::Ok
            );
            assert!(rejected.is_null());

            snow_runtime_destroy(restored);
            snow_runtime_destroy(history_restored);
            snow_runtime_destroy(runtime);
        }
    }

    #[test]
    fn configured_runtime_creation_is_atomic() {
        unsafe {
            let mut defaults: SnowStyleDefaults = snow_draw_engine::StyleDefaults::default().into();
            assert_eq!(
                snow_runtime_style_defaults_default(&mut defaults),
                SnowError::Ok
            );
            defaults.text.font_size = 37.0;
            defaults.rectangle_filter.stroke_width = 0.0;
            defaults.pen_filter.stroke_width = 31.0;
            let config = SnowRuntimeConfig {
                style_defaults: &defaults,
            };
            let mut runtime = std::ptr::null_mut();
            assert_eq!(
                snow_runtime_create_with_config(&config, &mut runtime),
                SnowError::Ok
            );
            assert!(!runtime.is_null());
            snow_runtime_destroy(runtime);

            defaults.spotlight.opacity = 1.5;
            let invalid_config = SnowRuntimeConfig {
                style_defaults: &defaults,
            };
            let mut rejected = std::ptr::null_mut();
            assert_eq!(
                snow_runtime_create_with_config(&invalid_config, &mut rejected),
                SnowError::InvalidArgument
            );
            assert!(rejected.is_null());
        }
    }

    #[test]
    fn configured_runtime_creation_accepts_smart_erase_filter_defaults() {
        unsafe {
            let mut defaults: SnowStyleDefaults = snow_draw_engine::StyleDefaults::default().into();
            defaults.rectangle_filter.filter_type = SnowFilterType::SmartErase;
            defaults.pen_filter.filter_type = SnowFilterType::SmartErase;
            let config = SnowRuntimeConfig {
                style_defaults: &defaults,
            };
            let mut runtime = std::ptr::null_mut();
            assert_eq!(
                snow_runtime_create_with_config(&config, &mut runtime),
                SnowError::Ok
            );
            assert!(!runtime.is_null());
            snow_runtime_destroy(runtime);
        }
    }

    #[test]
    fn configured_runtime_creation_rejects_invalid_raw_enum() {
        unsafe {
            let mut defaults = Box::<SnowStyleDefaults>::new_uninit();
            let defaults_ptr = defaults.as_mut_ptr();
            defaults_ptr.write(snow_draw_engine::StyleDefaults::default().into());
            std::ptr::addr_of_mut!((*defaults_ptr).arrow.start_arrowhead)
                .cast::<i32>()
                .write_unaligned(99);

            let config = SnowRuntimeConfig {
                style_defaults: defaults_ptr,
            };
            let mut runtime = std::ptr::null_mut();
            assert_eq!(
                snow_runtime_create_with_config(&config, &mut runtime),
                SnowError::InvalidArgument
            );
            assert!(runtime.is_null());

            let mut serial_defaults = Box::<SnowStyleDefaults>::new_uninit();
            let serial_defaults_ptr = serial_defaults.as_mut_ptr();
            serial_defaults_ptr.write(snow_draw_engine::StyleDefaults::default().into());
            std::ptr::addr_of_mut!((*serial_defaults_ptr).serial_number.serial_number_type)
                .cast::<i32>()
                .write_unaligned(99);
            let serial_config = SnowRuntimeConfig {
                style_defaults: serial_defaults_ptr,
            };
            assert_eq!(
                snow_runtime_create_with_config(&serial_config, &mut runtime),
                SnowError::InvalidArgument
            );
            assert!(runtime.is_null());
        }
    }

    #[test]
    fn quick_selection_tool_mask_uses_the_stable_c_enum_layout() {
        let c_mask = (1_u64 << SnowActiveTool::FreeDraw as u32)
            | (1_u64 << SnowActiveTool::PenFilter as u32);
        let rust_mask = snow_active_tool_mask_to_rust(c_mask);

        assert_eq!(
            rust_mask,
            ActiveTool::FreeDraw.policy_bit() | ActiveTool::PenFilter.policy_bit()
        );
        assert_eq!(rust_mask & ActiveTool::Text.policy_bit(), 0);
        assert_eq!(rust_mask & ActiveTool::Spotlight.policy_bit(), 0);
    }
}
