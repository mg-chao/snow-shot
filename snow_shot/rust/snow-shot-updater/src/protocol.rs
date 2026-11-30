use crate::error::UpdateError;
use crate::progress::{ProgressAppearance, ProgressTexts};
use serde::{Deserialize, Serialize};

pub const PROTOCOL_VERSION: u32 = 2;
pub const MAX_FRAME_BYTES: usize = 64 * 1024;
// Shared with update/relaunchintent.h. Includes UTF-8 JSON escaping and array delimiters.
pub const MAX_RELAUNCH_ARGUMENTS_BYTES: usize = 24 * 1024;

pub fn validate_relaunch_commandline(arguments: &[String], executable: &str) -> crate::Result<()> {
    // Conservatively quote every operand, counting UTF-16 units and the trailing NUL.
    let mut units = executable.encode_utf16().count() + 3;
    for argument in arguments {
        units = units.saturating_add(argument.encode_utf16().count() + 3);
        let mut backslashes = 0;
        for character in argument.chars() {
            if character == '\\' {
                backslashes += 1;
            } else {
                if character == '"' {
                    units = units.saturating_add(backslashes + 1);
                }
                backslashes = 0;
            }
        }
        units = units.saturating_add(backslashes);
    }
    crate::error::require(
        units <= 32767,
        "protocol_frame_too_large",
        "The update service sent an oversized protocol message",
    )
}

#[derive(Default)]
pub struct FrameDecoder {
    buffer: Vec<u8>,
}

impl FrameDecoder {
    pub fn push(&mut self, bytes: &[u8]) -> crate::Result<Vec<Command>> {
        let mut commands = Vec::new();
        for &byte in bytes {
            if byte == b'\n' {
                if self.buffer.ends_with(b"\r") {
                    self.buffer.pop();
                }
                commands.push(parse_frame(&self.buffer)?);
                self.buffer.clear();
            } else {
                crate::error::require(
                    self.buffer.len() < MAX_FRAME_BYTES,
                    "protocol_frame_too_large",
                    "The update service sent an oversized protocol message",
                )?;
                self.buffer.push(byte);
            }
        }
        Ok(commands)
    }

    pub fn finish(&self) -> crate::Result<()> {
        crate::error::require(
            self.buffer.is_empty(),
            "protocol_message_invalid",
            "The update service protocol message is invalid",
        )
    }
}

#[derive(Clone, Debug, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Command {
    pub protocol: u32,
    pub id: u64,
    pub command: String,
    #[serde(default)]
    pub operation: Option<String>,
    #[serde(default)]
    pub trigger: Option<String>,
    #[serde(default)]
    pub mode: Option<String>,
    #[serde(default)]
    pub system_proxy: Option<bool>,
    #[serde(default)]
    pub http_proxy: Option<String>,
    #[serde(default)]
    pub proceed: Option<bool>,
    #[serde(default)]
    pub reason: Option<String>,
    #[serde(default)]
    pub progress_texts: Option<ProgressTexts>,
    #[serde(default, deserialize_with = "deserialize_progress_appearance")]
    pub progress_appearance: Option<ProgressAppearance>,
    #[serde(default)]
    pub relaunch_arguments: Option<Vec<String>>,
}

pub(crate) fn deserialize_progress_appearance<'de, D>(
    deserializer: D,
) -> Result<Option<ProgressAppearance>, D::Error>
where
    D: serde::Deserializer<'de>,
{
    // Appearance is cosmetic. A malformed optional theme must never prevent an update.
    let value = serde_json::Value::deserialize(deserializer)?;
    if !value.is_object() {
        return Ok(None);
    }
    Ok(serde_json::from_value::<ProgressAppearance>(value)
        .ok()
        .map(ProgressAppearance::normalized))
}

pub(crate) const EXPLORER_FILE_PREFIX: &str = "--explorer-file=";
pub(crate) const SHELL_ACTION_IDS: [&str; 6] = [
    "pin_to_screen",
    "pin_to_screen_and_annotate",
    "stitch_images",
    "split_images",
    "edit_images",
    "compress_images",
];

pub fn validate_relaunch_arguments(arguments: &[String]) -> crate::Result<()> {
    let bytes = serde_json::to_vec(arguments).map_err(|error| {
        UpdateError::new(
            "invalid_updater_argument",
            "Invalid updater command argument",
        )
        .detail(error)
    })?;
    crate::error::require(
        bytes.len() <= MAX_RELAUNCH_ARGUMENTS_BYTES,
        "protocol_frame_too_large",
        "The update service sent an oversized protocol message",
    )?;
    let mut seen = std::collections::HashSet::new();
    let mut arguments = arguments.iter();
    while let Some(argument) = arguments.next() {
        let valid = if argument == "--explorer-selection" {
            arguments.next().is_some_and(|token| {
                let bytes = token.as_bytes();
                bytes.len() == 38
                    && bytes[0] == b'{'
                    && bytes[37] == b'}'
                    && bytes[1..37].iter().enumerate().all(|(i, byte)| {
                        if matches!(i, 8 | 13 | 18 | 23) {
                            *byte == b'-'
                        } else {
                            byte.is_ascii_hexdigit()
                        }
                    })
            })
        } else if argument == "--edit-with-snow-shot"
            || argument
                .strip_prefix(EXPLORER_FILE_PREFIX)
                .is_some_and(|action| SHELL_ACTION_IDS.contains(&action))
        {
            arguments.next().is_some_and(|path| {
                std::path::Path::new(path).is_absolute()
                    && !path.contains(['\0', '"'])
                    && !path.chars().any(char::is_control)
            })
        } else {
            matches!(
                argument.as_str(),
                "--autostart" | "--show-main-window" | "--skip-startup-update"
            ) && seen.insert(argument.as_str())
        };
        crate::error::require(
            valid,
            "invalid_updater_argument",
            "Invalid updater command argument",
        )?;
    }
    crate::error::require(
        !(seen.contains("--autostart") && seen.contains("--show-main-window")),
        "invalid_updater_argument",
        "Invalid updater command argument",
    )
}

#[derive(Clone, Debug, Default, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Status {
    pub state: String,
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub version: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub error: Option<UpdateError>,
    #[serde(default)]
    pub received: u64,
    #[serde(default)]
    pub total: u64,
}

#[derive(Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Event<'a> {
    pub protocol: u32,
    #[serde(rename = "type")]
    pub event_type: &'a str,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub id: Option<u64>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub status: Option<&'a Status>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub error: Option<&'a UpdateError>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub updater_version: Option<&'a str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub platform: Option<&'a str>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub capabilities: Option<&'a [&'a str]>,
}

pub fn parse_frame(line: &[u8]) -> crate::Result<Command> {
    crate::error::require(
        line.len() <= MAX_FRAME_BYTES,
        "protocol_frame_too_large",
        "The update service sent an oversized protocol message",
    )?;
    let command: Command = serde_json::from_slice(line).map_err(|error| {
        UpdateError::new(
            "protocol_message_invalid",
            "The update service protocol message is invalid",
        )
        .detail(error)
    })?;
    crate::error::require(
        command.protocol == PROTOCOL_VERSION,
        "protocol_version_unsupported",
        "The update service protocol version is unsupported",
    )?;
    Ok(command)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn optional_appearance_keeps_protocol_compatible_and_cosmetic_errors_nonfatal() {
        let absent = parse_frame(br#"{"protocol":2,"id":1,"command":"execute"}"#).unwrap();
        assert!(absent.progress_appearance.is_none());
        let configured = parse_frame(
            br#"{"protocol":2,"id":2,"command":"configure","progressAppearance":{"background":1315860,"fontSize":14}}"#,
        )
        .unwrap();
        let appearance = configured.progress_appearance.unwrap();
        assert_eq!(appearance.background, 0x141414);
        assert_eq!(appearance.font_size, 14);
        for invalid in ["null", "[]", "\"bad\"", r#"{"fontSize":"bad"}"#] {
            let frame = format!(
                r#"{{"protocol":2,"id":3,"command":"execute","progressAppearance":{invalid}}}"#
            );
            assert!(
                parse_frame(frame.as_bytes())
                    .unwrap()
                    .progress_appearance
                    .is_none()
            );
        }
        let bounded = parse_frame(
            br#"{"protocol":2,"id":4,"command":"configure","progressAppearance":{"fontSize":4294967295,"borderRadius":4294967295}}"#,
        )
        .unwrap()
        .progress_appearance
        .unwrap();
        assert_eq!(bounded.font_size, 24);
        assert_eq!(bounded.border_radius, 16);
    }

    #[test]
    fn rejects_oversized_and_wrong_version_frames() {
        assert!(parse_frame(&vec![b'x'; MAX_FRAME_BYTES + 1]).is_err());
        assert!(parse_frame(br#"{"protocol":1,"id":1,"command":"execute"}"#).is_err());
    }

    #[test]
    fn decoder_accepts_partial_and_multiple_frames() {
        let mut decoder = FrameDecoder::default();
        assert!(
            decoder
                .push(br#"{"protocol":2,"id":1,"comm"#)
                .unwrap()
                .is_empty()
        );
        let commands = decoder
            .push(b"and\":\"execute\"}\r\n{\"protocol\":2,\"id\":2,\"command\":\"shutdown\"}\n")
            .unwrap();
        assert_eq!(commands.len(), 2);
        assert_eq!(commands[0].id, 1);
        assert_eq!(commands[1].command, "shutdown");
        decoder.finish().unwrap();
    }

    #[test]
    fn decoder_rejects_malformed_oversized_and_truncated_frames() {
        let mut malformed = FrameDecoder::default();
        assert!(malformed.push(b"not-json\n").is_err());

        let mut oversized = FrameDecoder::default();
        assert!(oversized.push(&vec![b'x'; MAX_FRAME_BYTES + 1]).is_err());

        let mut truncated = FrameDecoder::default();
        truncated
            .push(br#"{"protocol":2,"id":1,"command":"execute"}"#)
            .unwrap();
        assert!(truncated.finish().is_err());
    }

    #[test]
    fn explorer_selection_survives_relaunch() {
        let flag = "--explorer-selection".to_owned();
        assert!(
            validate_relaunch_arguments(&[
                flag.clone(),
                "{00000001-0000-0000-0000-000000000000}".to_owned()
            ])
            .is_ok()
        );
        assert!(validate_relaunch_arguments(&[flag, "../selection".to_owned()]).is_err());
    }

    #[test]
    fn classic_explorer_actions_survive_relaunch() {
        let directory = tempfile::tempdir().unwrap();
        let image = directory.path().join("first image 安.png");
        let path = image.to_str().unwrap().to_owned();
        let mut arguments = vec!["--skip-startup-update".to_owned()];
        for action in SHELL_ACTION_IDS {
            arguments.extend([format!("{EXPLORER_FILE_PREFIX}{action}"), path.clone()]);
        }
        arguments.extend([format!("{EXPLORER_FILE_PREFIX}stitch_images"), path.clone()]);
        validate_relaunch_arguments(&arguments).unwrap();

        let flag = format!("{EXPLORER_FILE_PREFIX}stitch_images");
        for invalid in [
            vec![format!("{EXPLORER_FILE_PREFIX}unknown"), path],
            vec![flag.clone()],
            vec![flag.clone(), "relative.png".to_owned()],
            vec![flag, "--autostart".to_owned()],
        ] {
            assert!(validate_relaunch_arguments(&invalid).is_err());
        }
    }

    #[test]
    fn relaunch_arguments_preserve_only_normal_launch_intent() {
        for arguments in [
            vec![],
            vec!["--show-main-window"],
            vec!["--autostart", "--skip-startup-update"],
            vec!["--skip-startup-update"],
        ] {
            assert!(
                validate_relaunch_arguments(
                    &arguments.into_iter().map(str::to_owned).collect::<Vec<_>>()
                )
                .is_ok()
            );
        }
        for arguments in [
            vec!["--update-probe"],
            vec!["--show-main-window", "--autostart"],
            vec!["--autostart", "--autostart"],
            vec!["--restart-helper", "some-pipe"],
        ] {
            assert!(
                validate_relaunch_arguments(
                    &arguments.into_iter().map(str::to_owned).collect::<Vec<_>>()
                )
                .is_err()
            );
        }
    }

    #[test]
    fn relaunch_arguments_preserve_repeated_absolute_image_requests() {
        let directory = tempfile::tempdir().unwrap();
        let first = directory
            .path()
            .join("first image 安.png")
            .display()
            .to_string();
        let second = directory
            .path()
            .join("second image.png")
            .display()
            .to_string();
        let arguments = vec![
            "--skip-startup-update".to_owned(),
            "--edit-with-snow-shot".to_owned(),
            first,
            "--edit-with-snow-shot".to_owned(),
            second,
        ];
        validate_relaunch_arguments(&arguments).unwrap();
        for invalid in [
            vec!["--edit-with-snow-shot".to_owned()],
            vec![
                "--edit-with-snow-shot".to_owned(),
                "relative.png".to_owned(),
            ],
            vec![
                "--edit-with-snow-shot".to_owned(),
                "--update-probe".to_owned(),
            ],
            vec![
                "--edit-with-snow-shot".to_owned(),
                directory.path().join("bad\0.png").display().to_string(),
            ],
            vec![
                "--edit-with-snow-shot".to_owned(),
                directory.path().join("bad\".png").display().to_string(),
            ],
        ] {
            assert!(validate_relaunch_arguments(&invalid).is_err());
        }
    }

    #[test]
    fn relaunch_capacity_counts_serialized_utf8_and_native_commandline() {
        let directory = tempfile::tempdir().unwrap();
        let prefix = directory.path().display().to_string();
        let mut arguments = vec![
            "--edit-with-snow-shot".to_owned(),
            format!("{prefix}/雪\\image"),
        ];
        let bytes = serde_json::to_vec(&arguments).unwrap().len();
        let remaining = MAX_RELAUNCH_ARGUMENTS_BYTES - bytes;
        arguments[1].push_str(&"\u{1f642}".repeat(remaining / 4));
        arguments[1].push_str(&"x".repeat(remaining % 4));
        assert_eq!(
            serde_json::to_vec(&arguments).unwrap().len(),
            MAX_RELAUNCH_ARGUMENTS_BYTES
        );
        validate_relaunch_arguments(&arguments).unwrap();
        validate_relaunch_commandline(&arguments, "C:\\Snow Shot\\snow-shot.exe").unwrap();
        arguments[1].push('x');
        assert!(validate_relaunch_arguments(&arguments).is_err());
        assert!(
            validate_relaunch_commandline(&["--autostart".to_owned()], &"x".repeat(32751)).is_err()
        );
    }
}
