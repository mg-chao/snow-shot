# SnowShot WebDAV configuration sync

`scripts/snow-shot-webdav-sync.py` is a standalone Python 3.9+ command-line tool
(Python standard library only) that backs up SnowShot's local `config.json` to a
WebDAV server and restores it on another machine. The default server is
Jianguoyun (坚果云), and any standards-compliant WebDAV server that supports
`GET`, `PUT`, and `MKCOL` works as well.

The archives it uploads are byte-compatible with SnowShot's built-in
**Export Configuration** / **Import Configuration** ZIP format: a
`manifest.json` plus a `config.json` holding flat `group/key` settings,
`format = "snow-shot-configuration"`, and `format_version = 1`. Files written
by one tool can be imported by the other.

## Requirements

- Python 3.9 or newer (no third-party packages).
- A WebDAV account and an app password.

## Jianguoyun setup

1. WebDAV URL: `https://dav.jianguoyun.com/dav/` (the default).
2. Account: your Jianguoyun email address.
3. App password: sign in to Jianguoyun, open
   **账户信息 → 安全选项 → 第三方应用管理**
   (Account Info → Security Options → Third-party App Management), add an
   application, and generate an app password. Use this app password, not your
   Jianguoyun login password, for SnowShot sync.

The script creates the remote parent folders with `MKCOL` on first upload.

## Configuration path

By default the tool reads the same file SnowShot uses:

| Platform | Default path |
| --- | --- |
| Windows | `%APPDATA%/SnowShot/snow_shot/config.json` |
| macOS | `~/Library/Application Support/SnowShot/snow_shot/config.json` |
| Linux | `$XDG_CONFIG_HOME/SnowShot/snow_shot/config.json` (or `~/.config/...`) |

Pass `--config PATH` to override it.

## Commands

Common options and environment variables:

| Option | Environment variable | Default |
| --- | --- | --- |
| `--config PATH` | — | Platform-specific path above |
| `--url URL` | `SNOW_SHOT_WEBDAV_URL` | `https://dav.jianguoyun.com/dav/` |
| `--account ACCOUNT` | `SNOW_SHOT_WEBDAV_ACCOUNT` | required |
| `--password PASSWORD` | `SNOW_SHOT_WEBDAV_PASSWORD` | prompted if interactive |
| `--password-stdin` | — | read password from first stdin line |
| `--remote PATH` | `SNOW_SHOT_WEBDAV_REMOTE` | `SnowShot/snow-shot-configuration.zip` |
| `--timeout SECONDS` | — | `30` |

Prefer the environment variable, `--password-stdin`, or the interactive
prompt; the password is only sent in the HTTP Basic Authorization header and is
never printed or written to disk.

### Check status

```sh
export SNOW_SHOT_WEBDAV_ACCOUNT="you@example.com"
export SNOW_SHOT_WEBDAV_PASSWORD="your-app-password"

python3 scripts/snow-shot-webdav-sync.py status
```

Prints the remote manifest (`created`, `app_version`, `schema_version`, size,
setting count) and compares the remote settings with the local configuration
prepared the same way `backup` prepares it: `In sync` or `Different`. If no
remote archive exists yet it prints `Remote backup not found (not uploaded yet)`.

### Back up

Quit SnowShot first so the in-memory configuration has been flushed to disk.

```sh
python3 scripts/snow-shot-webdav-sync.py backup
```

- Excludes `storage/schema_version`, the three local directory settings
  (`screenshot/image_save_directory`, `screen_recording/video_save_directory`,
  `screenshot/last_manual_save_directory`), and top-level metadata keys starting
  with `_`.
- Redacts credentials by default: cloud storage credentials and API keys are
  cleared, and `redacted_credentials` lists them. Use `--include-credentials`
  to upload them unredacted instead.
- If the remote settings already match, prints `Already up to date` and does
  not upload.
- Otherwise uploads `<remote>.bak` with the previous remote bytes (when a
  remote file exists), replaces the remote archive, and downloads it again to
  verify the SHA-256 hash and exact bytes.

### Restore

On the new machine, install SnowShot, launch it once, and quit it so the
configuration folder and current schema exist.

```sh
python3 scripts/snow-shot-webdav-sync.py restore --yes
```

Without `--yes` the tool asks `Overwrite ...? [y/N]`; in a non-interactive
session it refuses to continue and requires `--yes`. After restoring, restart
SnowShot before changing settings, otherwise the old in-memory configuration
may be written back over the restored file.

What restore does:

- Validates the remote archive strictly (ZIP entries, manifest fields, JSON
  object, size limits). HTML error pages, corrupt ZIPs, extra or duplicate
  entries, and wrong format versions are rejected without touching local data.
- Requires the archive's `schema_version` to equal the local
  `storage.schema_version`. A newer archive is refused with
  `created by a newer version of Snow Shot`; an older archive is refused and
  points to Snow Shot's built-in **Import Configuration** UI for migration.
- Overlays the archive's `group/key` settings onto a deep copy of the local
  configuration: keys missing from the archive (local directory settings,
  `_`-prefixed metadata such as `_cloud_settings_sync`, local-only settings)
  stay as they are.
- Restores redacted credentials from the local configuration only when the
  entry still matches: `custom_models` by `id` + `base_url`,
  `text_translation` by `id` + `endpoint` + `provider` +
  `application_id`, and cloud profiles by `id` + `protocol` + `endpoint`
  + `region` + `bucket` + `addressing_style` (and only when listed in
  `redacted_credentials`). Non-matching redacted fields stay empty.
- If the local file exists, copies its old bytes to
  `config.json.pre-webdav-<UTC YYYYMMDD-HHMMSS>.bak` in the same folder (never
  overwriting an existing backup), then writes a temporary file, fsyncs it,
  and atomically replaces the configuration. If local configuration does not
  exist, creates it from the archive.

## Recommended migration flow

1. On the old machine, quit SnowShot completely.
2. Run `status` (optional), then `backup`.
3. On the new machine, install SnowShot, launch it once, and quit it.
4. Run `restore` (with `--yes` if non-interactive).
5. Start SnowShot again before changing any settings.

## Security notes

- The URL must be `https://`. Plain `http://` is accepted only for
  `127.0.0.1` / `localhost` for local testing.
- The account and password must not contain CR/LF, and the URL must not contain
  embedded credentials or a query/fragment.
- GET redirects are followed only up to 3 times and only within the same
  origin; cross-origin redirects are rejected. PUT and MKCOL never follow
  redirects.
- Response bodies are capped at 16 MiB; archive entries follow SnowShot's
  limits (manifest ≤ 64 KiB, config ≤ 8 MiB, at most 16 entries).
- `--include-credentials` stores API keys and cloud credentials in the remote
  archive; only use it on a trusted WebDAV account.

## Limitations

- `schema_version` must match the local configuration; this tool does not run
  SnowShot's schema migrations. Use SnowShot's **Import Configuration** for
  archives from other schema versions.
- Restore is an overlay onto the current configuration, not a factory reset:
  keys missing from the archive keep their local values rather than reverting
  to defaults.
- The tool cannot flush a running SnowShot process; quit SnowShot before
  `backup`, and restart it after `restore`.
- `backup` keeps a single previous remote generation in `<remote>.bak`;
  `restore` keeps timestamped local rollback files.

## Exit codes

- `0`: success (including `status` reporting `In sync` / `Different`, or
  no remote backup yet).
- `1`: runtime, validation, authentication, network, or local file error.
- `2`: command-line usage error.
