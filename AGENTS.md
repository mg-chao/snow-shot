# Repository Guidelines

## Project Structure & Module Organization
- `snow_shot/` – Snow Shot app (GPL-3.0). Code lives in `src/{app,image,network,platform,presentation,storage}`, tests in `tests/`, assets in `resources/` and `i18n/`.
- `snow_image/`, `ant_design_qt/`, `snow_draw_qt/` – C++ libraries; each has its own `CMakeLists.txt`, `tests/`, and license file.
- `snow-draw-engine/` and `snow_draw_qt/` are sibling Git submodules. The first owns the Rust workspace and C API, the second owns the Qt canvas. Run focused drawing crate tests inside `snow-draw-engine/`.
- `snow-crates/crates/*` – Rust workspace (`snow-capture`, `snow-ocr-process`, …); `snow_rust_ffi/` bundles the C FFI static library consumed by CMake.
- `cmake/` – shared modules, `vcpkg-overlay-ports/`, `vcpkg-overlay-triplets/`, `test-support/`. `scripts/` – PowerShell entry points. `build/<preset>/` and `.tools/vcpkg/` are generated; never commit them.

## Library Compatibility
- Design project-owned libraries, crates, and FFI interfaces for Snow Shot. Do not preserve source or binary compatibility for hypothetical external callers.
- When replacing an API or implementation, find and migrate all in-repo callers, including tests, examples, and benchmarks, in the same change. Remove the superseded API and implementation along with obsolete build options and documentation.
- Add or retain compatibility code (aliases, forwarding overloads, deprecated entry points, or legacy fallback paths) only when an explicit user request or a concrete Snow Shot requirement calls for it. State which requirement it serves.

## Build, Test, and Development Commands
- Toolchain: VS 2026 x64 or ARM64 developer tools, CMake 4.2+, MSVC 14.51, Rust 1.97.1, repository-managed vcpkg/Qt. Windows ARM64 requires the ARM64 compiler/SDK and host-matching Qt tools/libclang; see `docs-windows-arm64-build.md`.
- `scripts/bootstrap.ps1` – installs vcpkg deps and validates Qt/MSVC once per machine.
- `scripts/build.ps1 -Preset windows-msvc-debug [-Target snow_shot] [-Clean]` – configure + build (`snow-all` by default). Presets: `windows-msvc-debug`, `windows-msvc-performance`, `snow-shot-msvc-release`, `snow-shot-msvc-fast`.
- `ctest --preset test-windows-msvc-debug -R <regex>` – run only matching tests after a change. Do not run unfiltered `ctest --preset …` (full suite) unless the user explicitly asks.
- Performance benchmarks: build **Release** with `windows-msvc-performance` (e.g. `cmake --build --preset build-windows-msvc-performance --target <benchmark>`, or an existing `**/scripts/run-*-perf.ps1`). Do not use Debug, `snow-shot-msvc-release`, or `snow-shot-msvc-fast` (`SNOW_APPS_BUILD_BENCHMARKS=OFF`).
- `scripts/run-snow-shot.ps1` – launch Snow Shot from the build tree.
- `scripts/check-cpp-format.ps1 [-Fix]`, `scripts/check-rust.ps1 [-Fix]` – format and lint (also CMake targets `snow-format`, `snow-lint`).
- `scripts/package-snow-shot.ps1` – NSIS installer (`snow-shot-msvc-release`).
- Windows ARM64: use `snow-shot-msvc-arm64-{debug|performance|release|fast}` and `-Architecture arm64` for bootstrap/Qt/package scripts. ARM64 benchmarks require `snow-shot-msvc-arm64-performance`. Cross builds require native ARM64 validation before production publication.
- macOS: see `docs-macos-build.md`. Use `scripts/bootstrap-macos.sh`, `scripts/build.sh`, `scripts/run-snow-shot.sh`, and `scripts/package-snow-shot.sh`; presets are `snow-shot-macos-{arm64|x64}-{debug|performance|release|fast}`. macOS requires 15+, Xcode tools and shared Qt 6.12.0. Use only the `performance` preset for benchmarks.
- macOS script regression checks: `python3 scripts/test-macos-build-support.py`. Native deployment fixture: `SNOW_TEST_MACOS_BUNDLE=1 python3 scripts/test-macos-build-support.py MacOSBundle` after provisioning Qt/FFmpeg and putting the build tools on PATH.

## Coding Style & Naming Conventions
- C++: `.clang-format` (LLVM base, 4 spaces, 100 columns, attached braces, `T* ptr`, includes unsorted). Strict warnings are on; `.clang-tidy` is enforced when `SNOW_APPS_ENABLE_CLANG_TIDY=ON`.
- Headers are lowercase without separators (`screenshothistoryservice.h`), namespaces `snow_shot::presentation`, classes `PascalCase`, functions `camelCase`. (ant_design_qt uses snake_case filenames; match the file you edit.)
- Rust: edition 2024, `rustfmt.toml` (100 columns), `cargo clippy -D warnings` must pass. Crates are kebab-case `snow-*`.
- `.editorconfig`: UTF-8, LF, final newline; JSON/TOML/YAML use 2 spaces.

## Internationalization
- Source language is `en_US`. User-visible copy (labels, titles, tooltips, accessible names/descriptions, errors, settings text) must be English wrapped in Qt translation APIs (`tr()`, `QCoreApplication::translate()`, `QT_TRANSLATE_NOOP`, or helpers such as `settingsText` / `TranslatableText`). Do not hardcode zh-CN or zh-TW in C++.
- Keep IDs, config keys, object names, and protocol values as `QStringLiteral`. Do not wrap those, and do not use translated text as a stable identifier.
- After adding or changing translatable strings, extract with `snow_shot_update_translations` or `ant_design_qt_update_translations`, then fill **every** catalog for that target. Leave no `type="unfinished"` (`snow_shot` `lrelease` uses `-fail-on-unfinished`). Catalogs: `snow_shot/i18n/<feature>/snow_shot_<feature>_{en_US,zh_CN,zh_TW,ru}.ts` (`en_US` is identity, apart from language-name metadata and plural forms; context ownership is in `snow_shot/i18n/modules.json`); `ant_design_qt/.../i18n/ant_design_qt_{zh_CN,zh_TW,ru}.ts` (English is source; no `en_US.ts`). Use Simplified in `zh_CN` and Traditional in `zh_TW`; preserve `%1` / `%n` placeholders. Widgets that cache strings must retranslate on `QEvent::LanguageChange`.

- Snow Shot catalogs are split by feature and merged only under `build/`. Use the application-wide `snow_shot_update_translations` target; do not run `lupdate` directly on all fragments or extract from test source subsets. Assign new contexts in `snow_shot/i18n/modules.json`. Keep catalogs sorted without source locations; see `snow_shot/i18n/README.md`.

## Testing Guidelines
- After any code change, run **only** the tests that cover those changes. Running the full suite is **strictly prohibited** unless the user explicitly asks.
- Tests are plain executables using a `require(condition, message)` helper (no external framework). snow_shot registers them as `add_test(NAME snow-shot-<feature>-tests …)` in `snow_shot/CMakeLists.txt`; other projects use their own prefixes (`adqt-*`, `snow-canvas-*`, `snow_image_*`).
- Name files `<feature>_tests.cpp`; benchmarks `<feature>_performance_benchmark.cpp` or `<feature>_benchmark.cpp`; UI Automation runs `<feature>_uia_e2e_test.cpp`.
- CTest labels: `unit` (default), `interactive`/`e2e`, `benchmark`, `windows`. Default presets exclude interactive, e2e, and benchmark labels.
- When running performance benchmarks, compile with **Release** via `windows-msvc-performance`. Debug and packaging presets do not build benchmark targets. Still run only the related benchmark, not the full performance suite.
- Rust tests are mostly inline `#[cfg(test)]` modules (a few crates also have `tests/` integration tests). After a crate change, run `cargo test -p <crate>` (optionally `-- <test_name>`) inside `snow-crates/`. Do not run `cargo test --workspace` unless the user explicitly asks.
- Cover every behavioral change with a deterministic, offscreen-capable test.

## Commit & Pull Request Guidelines
- Conventional Commits, lowercase imperative: `fix(screenshot): stop cursor flicker during smart frame selection`. Types in use: `feat`, `fix`, `refactor`, `perf`, `test`, `style`, `build`. Scopes mirror features (`recording`, `pinned`, `dpi`, `ocr`, `toolbar`).
- PRs: state motivation, list affected presets/targets, link issues, and confirm format, lint, and related tests pass. Do not run the full suite for a PR unless the user explicitly asks.

## Licensing & Configuration
- Multi-license repo: keep Apache-2.0 code in `ant_design_qt/`, `snow-draw-engine/`, `snow_draw_qt/`, and `snow_memory/`; keep GPL-3.0-or-later code in `snow_shot/`, `snow_image/`, `snow-crates/`, and `snow_rust_ffi/`. The independent `snow-crates/crates/simd-paddle-ocr-rs/` submodule retains Apache-2.0. After adding a dependency, run `scripts/collect-third-party-licenses.ps1` and update the project's `THIRD_PARTY_NOTICES.md` (`snow_shot/`, `ant_design_qt/`).
- `SNOW_APPS_API_BASE_URL` is set per preset; never hard-code endpoints or secrets.
