use super::*;
use snow_core::cancellation::CancellationToken;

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
        timeline: impl FnOnce() -> String,
    ) -> Result<()> {
        publish_unless_canceled(self.path(), &self.destination, cancellation)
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
    fn cleanup_preserves_fallback_recovery_when_the_recovery_directory_is_blocked() {
        let directory = tempfile::tempdir().unwrap();
        let destination = directory.path().join("recording.m4a");
        fs::create_dir(&destination).unwrap();
        let mut output = StagedOutput::create(&destination).unwrap();
        output.retain_on_failure = true;
        let path = output.path().to_owned();
        fs::write(&path, b"recoverable audio").unwrap();
        fs::write(path.with_extension("recovery"), b"occupied").unwrap();
        let error = output.publish(None, String::new).unwrap_err();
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
