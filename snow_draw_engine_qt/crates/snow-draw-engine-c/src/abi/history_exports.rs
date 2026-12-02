use crate::abi::handles::*;
use crate::abi::types::*;
use snow_draw_engine_core::DrawRect;
use snow_draw_engine_document::{ImageStripAxis, ImageStripEdit};

/// # Safety
/// `runtime` must be a live runtime; `out_state` must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_host_history_state(
    runtime: SnowRuntime,
    direction: i32,
    out_state: *mut u64,
) -> SnowError {
    ffi_error(|| {
        if out_state.is_null() || !(-1..=1).contains(&direction) {
            return SnowError::InvalidArgument;
        }
        ffi_status(with_runtime_ref(runtime, |runtime| {
            write_out(out_state, runtime.host_history_state(direction));
            Ok(())
        }))
    })
}

/// # Safety
/// `runtime` must be live; `out_changed_viewports` must be writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_commit_host_history_state(
    runtime: SnowRuntime,
    state: u64,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }
        ffi_status(with_runtime_impl_mut(runtime, |runtime| {
            let result = runtime
                .runtime
                .commit_host_history_state(state)
                .map_err(SnowError::from)?;
            write_changed_viewports(out_changed_viewports, result.changed_viewports);
            Ok(())
        }))
    })
}

/// # Safety
/// `runtime` must be live, `edit` readable and `out_changed_viewports` writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_commit_host_strip_edit(
    runtime: SnowRuntime,
    state: u64,
    edit: *const SnowImageStripEdit,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if edit.is_null() || out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }
        let edit = unsafe { *edit };
        let axis = match edit.axis {
            0 => ImageStripAxis::Rows,
            1 => ImageStripAxis::Columns,
            _ => return SnowError::InvalidArgument,
        };
        let edit = ImageStripEdit {
            axis,
            dividing_line: edit.dividing_line,
            offset: edit.offset,
            image_bounds_after: DrawRect::new(edit.left, edit.top, edit.right, edit.bottom),
        };
        ffi_status(with_runtime_impl_mut(runtime, |runtime| {
            let result = runtime
                .runtime
                .commit_host_strip_edit(state, edit)
                .map_err(SnowError::from)?;
            write_changed_viewports(out_changed_viewports, result.changed_viewports);
            Ok(())
        }))
    })
}

/// # Safety
/// `runtime` must be live and `out_changed_viewports` writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_travel_host_strip_history(
    runtime: SnowRuntime,
    direction: i32,
    destination: u64,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if !matches!(direction, -1 | 1) || out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }
        ffi_status(with_runtime_impl_mut(runtime, |runtime| {
            let result = runtime
                .runtime
                .travel_host_strip_history(direction == 1, destination)
                .map_err(SnowError::from)?;
            write_changed_viewports(out_changed_viewports, result.changed_viewports);
            Ok(())
        }))
    })
}

/// # Safety
/// If `runtime` is non-null, it must be a live handle returned by `snow_runtime_create`.
/// `out_state` must be valid for writes of one `SnowHistoryState` value.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_get_history_state(
    runtime: SnowRuntime,
    out_state: *mut SnowHistoryState,
) -> SnowError {
    ffi_error(|| {
        if out_state.is_null() {
            return SnowError::InvalidArgument;
        }

        ffi_status(with_runtime_ref(runtime, |runtime| {
            write_out(out_state, runtime.history_state().into());
            Ok(())
        }))
    })
}

/// # Safety
/// If `runtime` is non-null, it must be a live handle returned by `snow_runtime_create`.
/// `out_changed_viewports` must be valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_clear_document_preserving_viewports(
    runtime: SnowRuntime,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }

        ffi_status(with_runtime_impl_mut(runtime, |state| {
            let result = state
                .runtime
                .clear_document_preserving_viewports()
                .map_err(SnowError::from)?;
            write_changed_viewports(out_changed_viewports, result.changed_viewports);
            Ok(())
        }))
    })
}

/// # Safety
/// If `runtime` is non-null, it must be a live handle returned by `snow_runtime_create`.
/// `bytes` must point to `size` readable bytes containing a serialized document history.
/// `out_changed_viewports` must be valid for writes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_restore_document_history_preserving_editor_styles(
    runtime: SnowRuntime,
    bytes: *const u8,
    size: usize,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    unsafe {
        snow_runtime_replace_history_with_text_layouts(
            runtime,
            bytes,
            size,
            None,
            out_changed_viewports,
        )
    }
}

/// # Safety
/// As for `snow_runtime_restore_document_history_preserving_editor_styles`. The
/// optional callback must consume the borrowed text and write the measurement synchronously.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn snow_runtime_replace_history_with_text_layouts(
    runtime: SnowRuntime,
    bytes: *const u8,
    size: usize,
    measure: Option<SnowTextLayoutMeasurer>,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if bytes.is_null() || size == 0 || out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }
        let bytes = unsafe { std::slice::from_raw_parts(bytes, size) };

        ffi_status(with_runtime_impl_mut(runtime, |state| {
            let mut measure = measure.map(|callback| {
                move |text: &snow_draw_engine::TextData| {
                    crate::abi::convert::measure_restored_text(callback, text)
                }
            });
            let result = state
                .runtime
                .replace_history_with_text_layouts(
                    bytes,
                    measure.as_mut().map(|callback| callback as &mut _),
                )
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
pub unsafe extern "C" fn snow_runtime_undo_ex(
    runtime: SnowRuntime,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }

        ffi_status(with_runtime_impl_mut(runtime, |state| {
            let result = state
                .runtime
                .undo_with_viewport_changes()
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
pub unsafe extern "C" fn snow_runtime_redo_ex(
    runtime: SnowRuntime,
    out_changed_viewports: *mut SnowChangedViewportList,
) -> SnowError {
    ffi_error(|| {
        if out_changed_viewports.is_null() {
            return SnowError::InvalidArgument;
        }

        ffi_status(with_runtime_impl_mut(runtime, |state| {
            let result = state
                .runtime
                .redo_with_viewport_changes()
                .map_err(SnowError::from)?;
            write_changed_viewports(out_changed_viewports, result.changed_viewports);
            Ok(())
        }))
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::*;

    #[test]
    fn host_history_ffi_is_ordered_and_rejects_invalid_arguments() {
        unsafe {
            let mut runtime = std::ptr::null_mut();
            assert_eq!(snow_runtime_create(&mut runtime), SnowError::Ok);
            let mut state = 99;
            let mut changed = std::ptr::null_mut();
            assert_eq!(
                snow_runtime_host_history_state(runtime, 0, &mut state),
                SnowError::Ok
            );
            assert_eq!(state, 0);
            assert_eq!(
                snow_runtime_host_history_state(runtime, 2, &mut state),
                SnowError::InvalidArgument
            );
            assert_eq!(
                snow_runtime_host_history_state(runtime, 0, std::ptr::null_mut()),
                SnowError::InvalidArgument
            );
            assert_eq!(
                snow_runtime_commit_host_history_state(runtime, 1, std::ptr::null_mut()),
                SnowError::InvalidArgument
            );
            assert_eq!(
                snow_runtime_commit_host_history_state(runtime, 1, &mut changed),
                SnowError::Ok
            );
            snow_changed_viewports_destroy(changed);
            assert_eq!(
                snow_runtime_host_history_state(runtime, 0, &mut state),
                SnowError::Ok
            );
            assert_eq!(state, 1);
            assert_eq!(
                snow_runtime_commit_host_history_state(runtime, 1, &mut changed),
                SnowError::InvalidArgument
            );
            assert_eq!(snow_runtime_undo_ex(runtime, &mut changed), SnowError::Ok);
            snow_changed_viewports_destroy(changed);
            assert_eq!(
                snow_runtime_host_history_state(runtime, 0, &mut state),
                SnowError::Ok
            );
            assert_eq!(state, 0);
            assert_eq!(
                snow_runtime_host_history_state(runtime, 1, &mut state),
                SnowError::Ok
            );
            assert_eq!(state, 1);
            assert_eq!(snow_runtime_redo_ex(runtime, &mut changed), SnowError::Ok);
            snow_changed_viewports_destroy(changed);
            assert_eq!(
                snow_runtime_host_history_state(runtime, 0, &mut state),
                SnowError::Ok
            );
            assert_eq!(state, 1);
            snow_runtime_destroy(runtime);
        }
    }

    #[test]
    fn host_strip_ffi_requires_a_prepared_raster_transition() {
        unsafe {
            let mut runtime = std::ptr::null_mut();
            assert_eq!(snow_runtime_create(&mut runtime), SnowError::Ok);
            let mut changed = std::ptr::null_mut();
            let mut strip = SnowImageStripEdit {
                axis: 2,
                dividing_line: 12.0,
                offset: 4.0,
                left: 0.0,
                top: 0.0,
                right: 50.0,
                bottom: 54.0,
            };
            assert_eq!(
                snow_runtime_commit_host_strip_edit(runtime, 1, &strip, &mut changed),
                SnowError::InvalidArgument
            );
            for axis in [0, 1] {
                strip.axis = axis;
                for (line, offset) in [(-1.0, 4.0), (500.0, 4.0), (55.0, -4.0)] {
                    strip.dividing_line = line;
                    strip.offset = offset;
                    assert_eq!(
                        snow_runtime_commit_host_strip_edit(runtime, 1, &strip, &mut changed),
                        SnowError::InvalidArgument
                    );
                    assert!(changed.is_null());
                }
            }
            strip.dividing_line = 12.0;
            strip.offset = 4.0;
            strip.axis = 0;
            assert_eq!(
                snow_runtime_commit_host_strip_edit(runtime, 1, &strip, &mut changed),
                SnowError::Ok
            );
            snow_changed_viewports_destroy(changed);
            changed = std::ptr::null_mut();
            assert_eq!(
                snow_runtime_undo_ex(runtime, &mut changed),
                SnowError::InvalidState
            );
            assert_eq!(
                snow_runtime_travel_host_strip_history(runtime, 0, 0, &mut changed),
                SnowError::InvalidArgument
            );
            assert_eq!(
                snow_runtime_travel_host_strip_history(runtime, -1, 9, &mut changed),
                SnowError::InvalidState
            );
            assert!(changed.is_null());
            assert_eq!(
                snow_runtime_travel_host_strip_history(runtime, -1, 0, &mut changed),
                SnowError::Ok
            );
            snow_changed_viewports_destroy(changed);
            assert_eq!(
                snow_runtime_travel_host_strip_history(runtime, 1, 1, &mut changed),
                SnowError::Ok
            );
            snow_changed_viewports_destroy(changed);
            snow_runtime_destroy(runtime);
        }
    }
}
