use crate::error::{Result, UpdateError, require};
use crate::fsutil;
use base64::Engine;
use rsa::sha2::Sha256;
use rsa::{BoxedUint, PublicKey};
use semver::{BuildMetadata, Version};
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::collections::HashSet;
use std::path::Path;
use time::OffsetDateTime;
use time::format_description::well_known::Rfc3339;

pub const MAX_METADATA_BYTES: usize = 8 * 1024 * 1024;
pub const MAX_PAYLOAD_BYTES: u64 = 4 * 1024 * 1024 * 1024;
pub const MAX_FILES: usize = 20_000;

#[derive(Clone, Debug, Deserialize, Serialize, PartialEq, Eq)]
pub struct UpdateFile {
    pub path: String,
    pub size: u64,
    pub sha256: String,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct UpdatePackage {
    pub variant: String,
    pub kind: String,
    pub path: String,
    pub size: u64,
    pub sha256: String,
    #[serde(default)]
    pub files: Vec<UpdateFile>,
}

#[derive(Clone, Debug)]
pub struct UpdateRelease {
    pub platform: String,
    pub version: String,
    pub packages: Vec<UpdatePackage>,
    pub envelope: Vec<u8>,
}

impl UpdateRelease {
    pub fn update_package(&self, variant: &str) -> Result<&UpdatePackage> {
        self.packages
            .iter()
            .find(|package| package.variant == variant && package.kind != "installer")
            .ok_or_else(|| {
                UpdateError::new(
                    "no_matching_package",
                    "No update package matches this installation",
                )
            })
    }
}

#[derive(Deserialize)]
struct TrustedKeys {
    keys: Vec<TrustedKey>,
}

#[derive(Deserialize)]
struct TrustedKey {
    id: String,
    modulus: String,
    exponent: String,
}

fn string<'a>(object: &'a serde_json::Map<String, Value>, name: &str) -> &'a str {
    object.get(name).and_then(Value::as_str).unwrap_or_default()
}

fn positive_size(value: Option<&Value>, allow_zero: bool) -> Result<u64> {
    let size = value.and_then(Value::as_u64).unwrap_or(u64::MAX);
    require(
        size <= MAX_PAYLOAD_BYTES && (allow_zero || size > 0),
        "invalid_update_file_size",
        "Invalid update file size",
    )?;
    Ok(size)
}

fn hash_value(value: Option<&Value>) -> Result<String> {
    let hash = value.and_then(Value::as_str).unwrap_or_default();
    require(
        hash.len() == 64
            && hash
                .bytes()
                .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte)),
        "invalid_update_checksum",
        "Invalid update checksum",
    )?;
    Ok(hash.to_owned())
}

fn decode_base64(value: Option<&Value>) -> Result<Vec<u8>> {
    let encoded = value.and_then(Value::as_str).unwrap_or_default();
    let decoded = base64::engine::general_purpose::STANDARD
        .decode(encoded)
        .map_err(|_| {
            UpdateError::new(
                "invalid_signature_encoding",
                "Invalid update signature encoding",
            )
        })?;
    require(
        !decoded.is_empty(),
        "invalid_signature_encoding",
        "Invalid update signature encoding",
    )?;
    Ok(decoded)
}

pub fn parse_version(value: &str) -> Result<Version> {
    require(
        value.encode_utf16().count() <= 128,
        "invalid_semantic_version",
        "Invalid semantic version",
    )?;
    Version::parse(value)
        .map_err(|_| UpdateError::new("invalid_semantic_version", "Invalid semantic version"))
}

pub fn compare_versions(first: &str, second: &str) -> Result<std::cmp::Ordering> {
    let mut first = parse_version(first)?;
    let mut second = parse_version(second)?;
    first.build = BuildMetadata::EMPTY;
    second.build = BuildMetadata::EMPTY;
    Ok(first.cmp(&second))
}

pub fn safe_relative_path(path: &str) -> bool {
    if path.is_empty()
        || path.encode_utf16().count() > 220
        || path.contains(['\\', ':'])
        || path.starts_with('/')
    {
        return false;
    }
    path.split('/').all(|part| {
        if part.is_empty() || matches!(part, "." | "..") || part.ends_with(['.', ' ']) {
            return false;
        }
        let stem = part.split('.').next().unwrap_or_default().to_uppercase();
        let reserved = matches!(
            stem.as_str(),
            "CON" | "PRN" | "AUX" | "NUL" | "CONIN$" | "CONOUT$" | "CLOCK$"
        ) || stem.strip_prefix("COM").is_some_and(reserved_port_number)
            || stem.strip_prefix("LPT").is_some_and(reserved_port_number);
        !reserved
            && part
                .chars()
                .all(|character| character >= ' ' && !"<>\"|?*".contains(character))
    })
}

fn reserved_port_number(value: &str) -> bool {
    matches!(
        value,
        "0" | "1" | "2" | "3" | "4" | "5" | "6" | "7" | "8" | "9" | "¹" | "²" | "³"
    )
}

pub fn parse_file_inventory(value: Option<&Value>) -> Result<Vec<UpdateFile>> {
    let array = value.and_then(Value::as_array).ok_or_else(|| {
        UpdateError::new("invalid_update_inventory", "Invalid update file inventory")
    })?;
    require(
        !array.is_empty() && array.len() <= MAX_FILES,
        "invalid_update_inventory",
        "Invalid update file inventory",
    )?;
    let mut files = Vec::with_capacity(array.len());
    let mut seen = HashSet::with_capacity(array.len());
    let mut total = 0_u64;
    for value in array {
        let object = value.as_object().ok_or_else(|| {
            UpdateError::new("unsafe_update_inventory", "Unsafe update file inventory")
        })?;
        let path = string(object, "path").to_owned();
        let size = positive_size(object.get("size"), true)?;
        let sha256 = hash_value(object.get("sha256"))?;
        let lower = path.to_lowercase();
        require(
            safe_relative_path(&path)
                && seen.insert(lower.clone())
                && (path.starts_with("bin/")
                    || path.starts_with(crate::edition::SHARE_PREFIX)
                    || path == crate::edition::INSTALLATION_RECORD)
                && !lower.starts_with("bin/portable/"),
            "unsafe_update_inventory",
            "Unsafe update file inventory",
        )?;
        total = total.checked_add(size).ok_or_else(|| {
            UpdateError::new("update_payload_too_large", "Update payload is too large")
        })?;
        require(
            total <= MAX_PAYLOAD_BYTES,
            "update_payload_too_large",
            "Update payload is too large",
        )?;
        files.push(UpdateFile { path, size, sha256 });
    }
    for file in &files {
        let mut parent = file.path.to_lowercase();
        while let Some(index) = parent.rfind('/') {
            parent.truncate(index);
            require(
                !seen.contains(&parent),
                "conflicting_update_paths",
                "Conflicting update file paths",
            )?;
        }
    }
    Ok(files)
}

pub fn compiled_trusted_keys() -> &'static [u8] {
    include_bytes!(concat!(env!("OUT_DIR"), "/update-trusted-keys.json"))
}

pub fn verify_release(envelope: &[u8], trusted_keys: Option<&[u8]>) -> Result<UpdateRelease> {
    verify_release_for_platform(envelope, trusted_keys, crate::edition::PLATFORM)
}

pub fn verify_release_for_platform(
    envelope: &[u8],
    trusted_keys: Option<&[u8]>,
    platform: &str,
) -> Result<UpdateRelease> {
    crate::edition::validate_platform(platform)?;
    require(
        envelope.len() <= MAX_METADATA_BYTES,
        "metadata_too_large",
        "Update metadata is too large",
    )?;
    let outer: Value = serde_json::from_slice(envelope).map_err(|_| {
        UpdateError::new(
            "unsupported_signature_schema",
            "Unsupported update signature schema",
        )
    })?;
    let outer = outer.as_object().ok_or_else(|| {
        UpdateError::new(
            "unsupported_signature_schema",
            "Unsupported update signature schema",
        )
    })?;
    require(
        outer.get("schema").and_then(Value::as_u64) == Some(1),
        "unsupported_signature_schema",
        "Unsupported update signature schema",
    )?;
    let payload = decode_base64(outer.get("payload"))?;
    let signature = decode_base64(outer.get("signature"))?;
    let key_id = string(outer, "keyId");
    let trusted_keys = match trusted_keys {
        Some(keys) => keys,
        None => compiled_trusted_keys(),
    };
    let keys: TrustedKeys = serde_json::from_slice(trusted_keys).map_err(|_| {
        UpdateError::new("invalid_release_public_key", "Invalid release public key")
    })?;
    let key = keys
        .keys
        .iter()
        .find(|key| key.id == key_id)
        .ok_or_else(|| {
            UpdateError::new(
                "release_signature_invalid",
                "Release signature is invalid or its signing key is not trusted",
            )
        })?;
    let modulus = base64::engine::general_purpose::STANDARD
        .decode(&key.modulus)
        .map_err(|_| {
            UpdateError::new("invalid_release_public_key", "Invalid release public key")
        })?;
    let exponent = base64::engine::general_purpose::STANDARD
        .decode(&key.exponent)
        .map_err(|_| {
            UpdateError::new("invalid_release_public_key", "Invalid release public key")
        })?;
    require(
        modulus.len() == 384 && (1..=8).contains(&exponent.len()),
        "invalid_release_public_key",
        "Invalid release public key",
    )?;
    let public_key = PublicKey::new(
        BoxedUint::from_be_slice_vartime(&modulus),
        BoxedUint::from_be_slice_vartime(&exponent),
    )
    .map_err(|_| UpdateError::new("invalid_release_public_key", "Invalid release public key"))?;
    // pss_verify requires a salt of the hash output length (32 bytes for SHA-256).
    public_key
        .pss_verify::<Sha256>(&payload, &signature)
        .map_err(|_| {
            UpdateError::new(
                "release_signature_invalid",
                "Release signature is invalid or its signing key is not trusted",
            )
        })?;

    let signed: Value = serde_json::from_slice(&payload).map_err(|_| {
        UpdateError::new("unsupported_update_release", "Unsupported update release")
    })?;
    let object = signed.as_object().ok_or_else(|| {
        UpdateError::new("unsupported_update_release", "Unsupported update release")
    })?;
    require(
        crate::edition::product_matches(object.get("product")),
        "update_product_mismatch",
        "The update belongs to a different product",
    )?;
    let published_at = string(object, "publishedAt");
    require(
        object.get("schema").and_then(Value::as_u64) == Some(1)
            && string(object, "platform") == platform
            && OffsetDateTime::parse(published_at, &Rfc3339).is_ok(),
        "unsupported_update_release",
        "Unsupported update release",
    )?;
    let version = string(object, "version").to_owned();
    parse_version(&version)?;
    let packages = object
        .get("packages")
        .and_then(Value::as_array)
        .ok_or_else(|| {
            UpdateError::new(
                "incomplete_windows_release",
                "The release does not contain all required Windows packages",
            )
        })?;
    require(
        packages.len() == if crate::edition::MINI { 3 } else { 5 },
        "incomplete_windows_release",
        "The release does not contain all required Windows packages",
    )?;
    let mut parsed = Vec::with_capacity(packages.len());
    let mut paths = HashSet::new();
    let mut identities = HashSet::new();
    for value in packages {
        let package = value.as_object().ok_or_else(|| {
            UpdateError::new("unknown_package_variant", "Unknown update package variant")
        })?;
        let variant = string(package, "variant").to_owned();
        let kind = string(package, "kind").to_owned();
        let path = string(package, "path").to_owned();
        let size = positive_size(package.get("size"), false)?;
        let sha256 = hash_value(package.get("sha256"))?;
        let portable = variant == "portable" && kind == "portable";
        require(
            portable
                || ((variant == "online" || (!crate::edition::MINI && variant == "offline"))
                    && matches!(kind.as_str(), "installer" | "update")),
            "unknown_package_variant",
            "Unknown update package variant",
        )?;
        let expected = if portable {
            format!("{}{variant}.zip", crate::edition::package_prefix(platform))
        } else if kind == "installer" {
            format!("{}{variant}.exe", crate::edition::package_prefix(platform))
        } else {
            format!(
                "{}{variant}-update.zip",
                crate::edition::package_prefix(platform)
            )
        };
        let identity = format!("{variant}/{kind}");
        require(
            path == expected && paths.insert(path.clone()) && identities.insert(identity),
            "unexpected_package_url",
            "Unexpected update package URL",
        )?;
        let files = if kind == "installer" {
            Vec::new()
        } else {
            parse_file_inventory(package.get("files"))?
        };
        if kind != "installer" {
            for required in [
                crate::edition::APP_PATH,
                crate::edition::UPDATER_PATH,
                crate::edition::INSTALLATION_RECORD,
            ] {
                require(
                    files.iter().any(|file| file.path == required),
                    "incomplete_update_archive",
                    "Incomplete update archive",
                )?;
            }
        }
        parsed.push(UpdatePackage {
            variant,
            kind,
            path,
            size,
            sha256,
            files,
        });
    }
    Ok(UpdateRelease {
        platform: platform.to_owned(),
        version,
        packages: parsed,
        envelope: envelope.to_vec(),
    })
}

pub fn verify_release_file(path: &Path) -> Result<UpdateRelease> {
    verify_release_file_for_platform(path, crate::edition::PLATFORM)
}

pub fn verify_release_file_for_platform(path: &Path, platform: &str) -> Result<UpdateRelease> {
    verify_release_for_platform(
        &fsutil::read_limited(path, MAX_METADATA_BYTES as u64)?,
        None,
        platform,
    )
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use proptest::prelude::*;
    use rand::{SeedableRng, rngs::ChaCha8Rng};
    use rsa::sha2::Digest;
    use rsa::traits::PublicKeyParts;
    use rsa::{PrivateKey, Pss};
    use serde_json::json;
    use std::sync::OnceLock;

    fn file(path: &str) -> Value {
        json!({"path": path, "size": 0, "sha256": "0".repeat(64)})
    }

    fn inventory() -> Vec<Value> {
        vec![
            file(crate::edition::APP_PATH),
            file(crate::edition::UPDATER_PATH),
            file(crate::edition::INSTALLATION_RECORD),
        ]
    }

    pub(crate) fn valid_payload() -> Value {
        let files = inventory();
        let mut payload = json!({
            "schema": 1,
            "platform": "windows-x64",
            "publishedAt": "2026-09-19T00:00:00Z",
            "version": "2.0.0",
            "futureField": {"is": "ignored"},
            "packages": [
                {"variant":"online", "kind":"installer", "path":"setup/snow-shot_windows-x64-online.exe", "size":1, "sha256":"1".repeat(64)},
                {"variant":"online", "kind":"update", "path":"setup/snow-shot_windows-x64-online-update.zip", "size":1, "sha256":"2".repeat(64), "files":files, "future":true},
                {"variant":"offline", "kind":"installer", "path":"setup/snow-shot_windows-x64-offline.exe", "size":1, "sha256":"3".repeat(64)},
                {"variant":"offline", "kind":"update", "path":"setup/snow-shot_windows-x64-offline-update.zip", "size":1, "sha256":"4".repeat(64), "files":inventory()},
                {"variant":"portable", "kind":"portable", "path":"setup/snow-shot_windows-x64-portable.zip", "size":1, "sha256":"5".repeat(64), "files":inventory()}
            ]
        });
        if crate::edition::MINI {
            payload["product"] = json!(crate::edition::PRODUCT);
            payload["packages"]
                .as_array_mut()
                .unwrap()
                .retain(|p| p["variant"] != "offline");
            for package in payload["packages"].as_array_mut().unwrap() {
                package["path"] = json!(
                    package["path"]
                        .as_str()
                        .unwrap()
                        .replace("setup/snow-shot_", "setup/snow-shot-mini_")
                );
            }
        }
        payload["platform"] = json!(crate::edition::PLATFORM);
        for package in payload["packages"].as_array_mut().unwrap() {
            package["path"] = json!(
                package["path"]
                    .as_str()
                    .unwrap()
                    .replace("windows-x64", crate::edition::PLATFORM)
            );
        }
        payload
    }

    #[test]
    fn offline_verification_is_explicit_and_operational_verification_is_architecture_bound() {
        let private = test_signing_key();
        let trusted = trusted_key(private, None);
        for platform in ["windows-x64", "windows-arm64"] {
            let mut payload = valid_payload();
            payload["platform"] = json!(platform);
            for package in payload["packages"].as_array_mut().unwrap() {
                package["path"] = json!(
                    package["path"]
                        .as_str()
                        .unwrap()
                        .replace(crate::edition::PLATFORM, platform)
                );
            }
            let signed = sign_payload(&payload, private, 32);
            assert!(verify_release_for_platform(&signed, Some(&trusted), platform).is_ok());
            assert_eq!(
                verify_release(&signed, Some(&trusted)).is_ok(),
                platform == crate::edition::PLATFORM
            );
            let other = if platform == "windows-x64" {
                "windows-arm64"
            } else {
                "windows-x64"
            };
            assert!(verify_release_for_platform(&signed, Some(&trusted), other).is_err());
        }
        assert!(verify_release_for_platform(b"{}", Some(&trusted), "macos-arm64").is_err());
    }

    pub(crate) fn test_signing_key() -> &'static PrivateKey {
        static KEY: OnceLock<PrivateKey> = OnceLock::new();
        // Reproducible test-only key, never part of the updater's trust store.
        KEY.get_or_init(|| PrivateKey::new(&mut ChaCha8Rng::seed_from_u64(0), 3072).unwrap())
    }

    pub(crate) fn trusted_key(private: &PrivateKey, exponent: Option<&[u8]>) -> Vec<u8> {
        let public = private.to_public_key();
        let public_exponent = public.e_bytes();
        serde_json::to_vec(&json!({"keys":[{
            "id":"test",
            "modulus":base64::engine::general_purpose::STANDARD.encode(public.n_bytes()),
            "exponent":base64::engine::general_purpose::STANDARD.encode(exponent.unwrap_or(&public_exponent))
        }]}))
        .unwrap()
    }

    pub(crate) fn sign_payload(
        payload: &Value,
        private: &PrivateKey,
        salt_length: usize,
    ) -> Vec<u8> {
        let payload = serde_json::to_vec(payload).unwrap();
        let signature = private
            .sign_with_rng(
                &mut ChaCha8Rng::seed_from_u64(1),
                Pss::<Sha256>::new_with_salt(salt_length),
                &Sha256::digest(&payload),
            )
            .unwrap();
        serde_json::to_vec(&json!({
            "schema":1,
            "keyId":"test",
            "payload":base64::engine::general_purpose::STANDARD.encode(payload),
            "signature":base64::engine::general_purpose::STANDARD.encode(signature),
            "unknownEnvelopeField":"ignored"
        }))
        .unwrap()
    }

    #[test]
    fn semantic_versions_follow_precedence_and_ignore_build_metadata() {
        let ordered = [
            "1.0.0-alpha",
            "1.0.0-alpha.1",
            "1.0.0-alpha.beta",
            "1.0.0-beta",
            "1.0.0-beta.2",
            "1.0.0-beta.11",
            "1.0.0-rc.1",
            "1.0.0",
        ];
        for pair in ordered.windows(2) {
            assert_eq!(
                compare_versions(pair[0], pair[1]).unwrap(),
                std::cmp::Ordering::Less
            );
        }
        assert_eq!(
            compare_versions("1.0.0+build.1", "1.0.0+build.2").unwrap(),
            std::cmp::Ordering::Equal
        );
        for invalid in ["", "1", "01.0.0", "1.0.0-", "v1.0.0", &"1".repeat(129)] {
            assert!(parse_version(invalid).is_err(), "accepted {invalid}");
        }
    }

    #[test]
    fn path_validation_matches_windows_contract() {
        for path in [
            "",
            "/bin/a",
            "bin\\a",
            "bin/../a",
            "bin/CON.txt",
            "bin/COM¹",
            "bin/a. ",
            "bin/a:b",
        ] {
            assert!(!safe_relative_path(path), "accepted {path}");
        }
        assert!(safe_relative_path("share/snow-shot/licenses/license.txt"));
    }

    #[test]
    fn inventory_rejects_collisions_overlaps_and_limits() {
        let duplicate_case = json!([file("bin/Name.dll"), file("bin/name.dll")]);
        assert!(parse_file_inventory(Some(&duplicate_case)).is_err());

        let overlap = json!([file("bin/component"), file("bin/component/file.dll")]);
        assert!(parse_file_inventory(Some(&overlap)).is_err());

        let unsigned_root = json!([file("outside/file.dll")]);
        assert!(parse_file_inventory(Some(&unsigned_root)).is_err());

        let portable_data = json!([file("bin/portable/settings.json")]);
        assert!(parse_file_inventory(Some(&portable_data)).is_err());

        let too_large = json!([
            {"path":"bin/one", "size":MAX_PAYLOAD_BYTES, "sha256":"0".repeat(64)},
            {"path":"bin/two", "size":1, "sha256":"0".repeat(64)}
        ]);
        assert!(parse_file_inventory(Some(&too_large)).is_err());
    }

    #[test]
    fn rsa_pss_envelope_enforces_key_payload_and_exact_salt() {
        let private = test_signing_key();
        let trusted = trusted_key(private, None);
        let payload = valid_payload();
        let envelope = sign_payload(&payload, private, 32);
        let release = verify_release(&envelope, Some(&trusted)).unwrap();
        assert_eq!(release.version, "2.0.0");
        assert_eq!(
            release.packages.len(),
            if crate::edition::MINI { 3 } else { 5 }
        );

        let mut other_product = payload.clone();
        other_product["product"] = json!(if crate::edition::MINI {
            "snow-shot"
        } else {
            "snow-shot-mini"
        });
        assert_eq!(
            verify_release(&sign_payload(&other_product, private, 32), Some(&trusted))
                .unwrap_err()
                .code,
            "update_product_mismatch"
        );
        if crate::edition::MINI {
            let mut unbound = payload.clone();
            unbound.as_object_mut().unwrap().remove("product");
            assert_eq!(
                verify_release(&sign_payload(&unbound, private, 32), Some(&trusted))
                    .unwrap_err()
                    .code,
                "update_product_mismatch"
            );
        }

        let wrong_salt = sign_payload(&payload, private, 20);
        assert_eq!(
            verify_release(&wrong_salt, Some(&trusted))
                .unwrap_err()
                .code,
            "release_signature_invalid"
        );

        let wrong_key = trusted_key(private, Some(&[3]));
        assert_eq!(
            verify_release(&envelope, Some(&wrong_key))
                .unwrap_err()
                .code,
            "release_signature_invalid"
        );

        let mut changed: Value = serde_json::from_slice(&envelope).unwrap();
        changed["payload"] = Value::String(
            base64::engine::general_purpose::STANDARD.encode(b"changed signed payload"),
        );
        assert_eq!(
            verify_release(&serde_json::to_vec(&changed).unwrap(), Some(&trusted))
                .unwrap_err()
                .code,
            "release_signature_invalid"
        );

        let mut changed: Value = serde_json::from_slice(&envelope).unwrap();
        let signature = decode_base64(changed.get("signature")).unwrap();
        let with_extra_byte = [&[0][..], signature.as_slice()].concat();
        for invalid in [&signature[1..], &with_extra_byte] {
            changed["signature"] = json!(base64::engine::general_purpose::STANDARD.encode(invalid));
            assert_eq!(
                verify_release(&serde_json::to_vec(&changed).unwrap(), Some(&trusted))
                    .unwrap_err()
                    .code,
                "release_signature_invalid"
            );
        }

        let malformed = br#"{"schema":1,"keyId":"test","payload":"%%%","signature":"%%%"}"#;
        assert_eq!(
            verify_release(malformed, Some(&trusted)).unwrap_err().code,
            "invalid_signature_encoding"
        );

        let bad_keys = br#"{"keys":[{"id":"test","modulus":"%%%","exponent":"AQAB"}]}"#;
        assert_eq!(
            verify_release(&envelope, Some(bad_keys)).unwrap_err().code,
            "invalid_release_public_key"
        );
    }

    #[test]
    fn signed_release_rejects_schema_platform_and_package_mutations() {
        let private = test_signing_key();
        let trusted = trusted_key(private, None);

        let mut payload = valid_payload();
        payload["platform"] = Value::String("macos-arm64".to_owned());
        let error =
            verify_release(&sign_payload(&payload, private, 32), Some(&trusted)).unwrap_err();
        assert_eq!(error.code, "unsupported_update_release");

        let mut payload = valid_payload();
        payload["schema"] = Value::from(2);
        assert_eq!(
            verify_release(&sign_payload(&payload, private, 32), Some(&trusted))
                .unwrap_err()
                .code,
            "unsupported_update_release"
        );

        let mut payload = valid_payload();
        payload["packages"].as_array_mut().unwrap().pop();
        assert_eq!(
            verify_release(&sign_payload(&payload, private, 32), Some(&trusted))
                .unwrap_err()
                .code,
            "incomplete_windows_release"
        );

        let mut payload = valid_payload();
        payload["packages"][if crate::edition::MINI { 2 } else { 4 }]["variant"] =
            Value::String("online".to_owned());
        assert!(verify_release(&sign_payload(&payload, private, 32), Some(&trusted)).is_err());
    }

    proptest! {
        #[test]
        fn accepted_paths_always_obey_component_invariants(path in ".{0,300}") {
            if safe_relative_path(&path) {
                prop_assert!(!path.starts_with('/'));
                prop_assert!(!path.contains(['\\', ':']));
                prop_assert!(path.encode_utf16().count() <= 220);
                for component in path.split('/') {
                    prop_assert!(!component.is_empty());
                    prop_assert!(!matches!(component, "." | ".."));
                    prop_assert!(!component.ends_with(['.', ' ']));
                }
            }
        }
    }
}
