use super::*;
use snow_core::cancellation::CancellationToken;

const UPGRADE_STAGING_PREFIX: &str = ".snow-recording-upgrade-";
const UPGRADE_STAGING_ID_LENGTH: usize = 12;
const UPGRADE_LEASE: &str = ".lease";

pub(crate) struct ClipStaging {
    // Release the lease before TempDir removes the staging files, including on Windows.
    _lease: fs::File,
    directory: tempfile::TempDir,
}

impl ClipStaging {
    pub(crate) fn create(parent: &Path) -> std::io::Result<Self> {
        fs::create_dir_all(parent)?;
        let _ = cleanup_stale_staging_files(parent);
        let mut builder = tempfile::Builder::new();
        builder
            .prefix(UPGRADE_STAGING_PREFIX)
            .rand_bytes(UPGRADE_STAGING_ID_LENGTH);
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            builder.permissions(fs::Permissions::from_mode(0o700));
        }
        let directory = builder.tempdir_in(parent)?;
        let lease = tempfile::NamedTempFile::new_in(directory.path())?;
        lease.as_file().lock()?;
        // Publish the cleanup marker with the lock already held.
        let lease = lease
            .persist_noclobber(directory.path().join(UPGRADE_LEASE))
            .map_err(|failure| failure.error)?;
        Ok(Self {
            _lease: lease,
            directory,
        })
    }

    pub(crate) fn path(&self) -> &Path {
        self.directory.path()
    }
}

pub(super) fn remove_abandoned_clip(entry: &fs::DirEntry, name: &str) -> bool {
    let is_upgrade_stage = name.strip_prefix(UPGRADE_STAGING_PREFIX).is_some_and(|id| {
        id.len() == UPGRADE_STAGING_ID_LENGTH && id.bytes().all(|byte| byte.is_ascii_alphanumeric())
    });
    if !is_upgrade_stage || !entry.file_type().is_ok_and(|kind| kind.is_dir()) {
        return false;
    }
    let path = entry.path();
    let marker = path.join(UPGRADE_LEASE);
    let Ok(metadata) = fs::symlink_metadata(&marker) else {
        return false;
    };
    if !metadata.is_file() {
        return false;
    }
    let Ok(lease) = OpenOptions::new().read(true).write(true).open(marker) else {
        return false;
    };
    if lease.try_lock().is_err() {
        return false;
    }
    // Writers only use newly created directories. Close the handle for deletion.
    drop(lease);
    fs::remove_dir_all(path).is_ok()
}

/// Owns a single output file from allocation through publication or recovery.
/// Dropping an unpublished output discards it, including on cancellation.
pub(super) struct StagedOutput {
    file: tempfile::TempPath,
    destination: PathBuf,
    pub(super) retain_on_failure: bool,
}

impl StagedOutput {
    pub(super) fn create(destination: &Path) -> Result<Self> {
        let parent = destination
            .parent()
            .filter(|p| !p.as_os_str().is_empty())
            .unwrap_or(Path::new("."));
        fs::create_dir_all(parent)?;
        cleanup_stale_staging_files(parent)?;
        Self::in_directory(destination)
    }

    pub(super) fn in_directory(destination: &Path) -> Result<Self> {
        Ok(Self {
            file: tempfile::TempPath::try_from_path(create_staging_path(destination)?)?,
            destination: destination.to_owned(),
            retain_on_failure: false,
        })
    }

    pub(super) fn path(&self) -> &Path {
        &self.file
    }

    // The enclosing recovery directory now owns this segment.
    pub(super) fn into_segment(mut self) -> PathBuf {
        self.file.disable_cleanup(true);
        self.file.to_path_buf()
    }

    pub(super) fn publish(
        self,
        cancellation: Option<&CancellationToken>,
        playback_source: bool,
        timeline: impl FnOnce() -> String,
    ) -> Result<Option<PublishedCapture>> {
        publish_unless_canceled(
            self.path(),
            &self.destination,
            cancellation,
            playback_source,
        )
        .map_err(|error| self.fail(error, cancellation, timeline))
    }

    pub(super) fn fail(
        self,
        error: RecordingExportError,
        cancellation: Option<&CancellationToken>,
        timeline: impl FnOnce() -> String,
    ) -> RecordingExportError {
        if !self.retain_on_failure || matches!(error, RecordingExportError::ExportCanceled) {
            return error;
        }
        let retain = || self.retain(&error.to_string(), &timeline());
        match cancellation {
            Some(token) => token
                .commit(retain)
                .unwrap_or(RecordingExportError::ExportCanceled),
            None => retain(),
        }
    }

    pub(super) fn retain(mut self, cause: &str, timeline: &str) -> RecordingExportError {
        let directory = self.file.with_extension("recovery");
        let media = directory.join(
            self.destination
                .file_name()
                .expect("validated output filename"),
        );
        if fs::create_dir(&directory)
            .and_then(|()| fs::rename(&self.file, &media))
            .is_err()
        {
            // Recovery may fail on the same filesystem that rejected publication.
            // Stale staging cleanup preserves files containing media, so this path
            // remains recoverable even if the filesystem will not let us rename it.
            self.file.disable_cleanup(true);
            return RecordingExportError::Encode(format!(
                "{cause}; recoverable media is retained in {}",
                self.file.display()
            ));
        }
        let _ = fs::write(
            directory.join("timeline.txt"),
            format!("{timeline}media={}\nerror={cause}\n", media.display()),
        );
        RecordingExportError::Encode(format!(
            "{cause}; recoverable media is retained in {}",
            directory.display()
        ))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn staging_cleanup_reclaims_only_abandoned_clips() {
        let parent = tempfile::tempdir().unwrap();
        let active = ClipStaging::create(parent.path()).unwrap();
        let abandoned = ClipStaging::create(parent.path()).unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            assert_eq!(
                fs::metadata(active.path()).unwrap().permissions().mode() & 0o077,
                0
            );
        }
        let ordinary = parent.path().join(".snow-recording-upgrade-ordinarydata");
        fs::create_dir(&ordinary).unwrap();
        for stage in [&active, &abandoned] {
            fs::write(stage.path().join("video.mp4"), b"partial encode").unwrap();
        }
        let retain = |stage: ClipStaging| {
            let ClipStaging {
                _lease: lease,
                directory,
            } = stage;
            drop(lease);
            directory.keep()
        };
        let abandoned = retain(abandoned);
        let _next = ClipStaging::create(parent.path()).unwrap();

        assert!(!abandoned.exists());
        assert!(active.path().join("video.mp4").is_file());
        assert!(ordinary.is_dir());
    }

    #[test]
    fn cleanup_preserves_fallback_recovery_when_the_recovery_directory_is_blocked() {
        let directory = tempfile::tempdir().unwrap();
        let destination = directory.path().join("recording.m4a");
        fs::create_dir(&destination).unwrap();
        let mut output = StagedOutput::create(&destination).unwrap();
        output.retain_on_failure = true;
        let path = output.path().to_owned();
        fs::write(&path, b"recoverable audio").unwrap();
        fs::write(path.with_extension("recovery"), b"occupied").unwrap();
        let error = output.publish(None, false, String::new).unwrap_err();
        assert!(error.to_string().ends_with(path.to_str().unwrap()));

        let abandoned = create_staging_path(&destination).unwrap();
        let old = SystemTime::now() - STALE_STAGING_AGE - Duration::from_secs(60);
        for file in [&path, &abandoned] {
            OpenOptions::new()
                .write(true)
                .open(file)
                .unwrap()
                .set_modified(old)
                .unwrap();
        }
        assert_eq!(cleanup_stale_staging_files(directory.path()).unwrap(), 1);
        assert!(!abandoned.exists());
        assert_eq!(fs::read(path).unwrap(), b"recoverable audio");
    }
}
