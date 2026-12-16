# snow-memory

`RasterBuffer` owns initialized CPU raster bytes. Buffers of at least 1 MiB use
whole OS regions (`VirtualAlloc`, Mach VM, or Linux anonymous `mmap`), released
with the original allocation capacity when their owner is dropped. Smaller
buffers use `Vec`. Windows preserves privileged large-page allocation when it
is available; failure uses ordinary OS pages.

Keep the owner throughout a raster pipeline. Slice consumers borrow it directly;
`Arc<RasterBuffer>` supports sharing and mapped copy-on-write via `Arc::make_mut`.
`clear`/`truncate` retain capacity for active pools. Dropping the pool releases it.
Transfer ownership as `RasterBuffer` when recycling frames or handing them to
the encoder. Fallible constructors return allocation errors if mapping fails.

`RasterArray<T>` applies the same ownership policy to fixed-size numeric raster
workspaces such as blur intermediates and pixel-index grids. Its element trait
is sealed to numeric primitives, keeping alignment and bit-validity guarantees
inside the storage implementation.
