//! Remove only the published intermediate, even when its public name is reused.
use super::{CaptureFile, Error, Result};
use std::{fs, path::Path};

#[cfg(windows)]
impl CaptureFile {
    pub fn discard(&self, path: &Path) -> Result<()> {
        use std::os::windows::{fs::OpenOptionsExt, io::AsRawHandle};
        use windows::Win32::Foundation::HANDLE;
        use windows::Win32::Storage::FileSystem::{
            DELETE, FILE_DISPOSITION_INFO, FILE_FLAG_OPEN_REPARSE_POINT, FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ, FileDispositionInfo, SetFileInformationByHandle,
        };

        // Deny concurrent writes and renames, and never follow a substituted link.
        let file = fs::OpenOptions::new()
            .access_mode(DELETE.0 | FILE_READ_ATTRIBUTES.0)
            .share_mode(FILE_SHARE_READ.0)
            .custom_flags(FILE_FLAG_OPEN_REPARSE_POINT.0)
            .open(path)?;
        if Self::from_file(&file)? != *self {
            return Err(Error::SourceChanged);
        }
        let disposition = FILE_DISPOSITION_INFO { DeleteFile: true };
        // SAFETY: the verified handle and the matching disposition buffer remain live
        // throughout this call. Closing the handle completes deletion.
        unsafe {
            SetFileInformationByHandle(
                HANDLE(file.as_raw_handle()),
                FileDispositionInfo,
                (&raw const disposition).cast(),
                std::mem::size_of_val(&disposition) as u32,
            )
        }
        .map_err(std::io::Error::other)?;
        Ok(())
    }
}

#[cfg(unix)]
impl CaptureFile {
    fn verify_entry(&self, path: &Path) -> Result<()> {
        let metadata = match fs::symlink_metadata(path) {
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
                return Err(Error::SourceChanged);
            }
            result => result?,
        };
        if !metadata.is_file() || Self::from_metadata(&metadata)? != *self {
            return Err(Error::SourceChanged);
        }
        Ok(())
    }

    pub fn discard(&self, path: &Path) -> Result<()> {
        // Avoid moving an already changed entry. Only the check after rename
        // decides whether the file can actually be removed.
        self.verify_entry(path)?;
        self.discard_candidate(path)
    }

    fn discard_candidate(&self, path: &Path) -> Result<()> {
        use std::os::unix::fs::PermissionsExt;

        let directory = tempfile::Builder::new()
            .prefix(".snow-recording-discard-")
            .permissions(fs::Permissions::from_mode(0o700))
            .tempdir_in(path.parent().unwrap_or(Path::new(".")))?
            .keep();
        let staged = directory.join("source.mp4");
        let result = fs::rename(path, &staged)
            .map_err(Error::Io)
            .and_then(|()| self.discard_staged(&staged, path));
        // Never recursively delete the directory. It may contain a file we couldn't restore.
        let _ = fs::remove_dir(directory);
        result
    }

    fn discard_staged(&self, staged: &Path, path: &Path) -> Result<()> {
        let result = self.verify_entry(staged).and_then(|()| {
            fs::remove_file(staged)?;
            Ok(())
        });
        if result.is_err() {
            // If the public name was reused again, preserve both files.
            let mut candidate = tempfile::TempPath::try_from_path(staged.to_owned())?;
            candidate.disable_cleanup(true);
            candidate.persist_noclobber(path).map_err(|failure| {
                Error::Io(std::io::Error::new(
                    failure.error.kind(),
                    format!(
                        "could not restore recording from {}: {}",
                        failure.path.display(),
                        failure.error
                    ),
                ))
            })?;
        }
        result
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn discard_preserves_a_replacement_and_only_removes_the_original() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("source.mp4");
        let moved = directory.path().join("original.mp4");
        fs::write(&path, b"capture").unwrap();
        let original = CaptureFile::read(&path).unwrap();
        fs::rename(&path, &moved).unwrap();
        fs::copy(&moved, &path).unwrap();
        let replacement = CaptureFile::read(&path).unwrap();
        assert!(matches!(original.discard(&path), Err(Error::SourceChanged)));
        #[cfg(unix)]
        {
            // Simulate a swap between the preflight check and the atomic rename.
            assert!(matches!(
                original.discard_candidate(&path),
                Err(Error::SourceChanged)
            ));
        }
        assert_eq!(CaptureFile::read(&path).unwrap(), replacement);
        fs::remove_file(&path).unwrap();
        fs::rename(&moved, &path).unwrap();
        original.discard(&path).unwrap();
        assert_eq!(fs::read_dir(directory.path()).unwrap().count(), 0);
    }

    #[cfg(unix)]
    #[test]
    fn discard_preserves_both_replacements_when_rollback_cannot_reuse_the_name() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("source.mp4");
        let staged = directory.path().join("staged.mp4");
        fs::write(&path, b"capture").unwrap();
        let original = CaptureFile::read(&path).unwrap();
        fs::rename(&path, directory.path().join("moved.mp4")).unwrap();
        fs::write(&staged, b"first replacement").unwrap();
        fs::write(&path, b"second replacement").unwrap();
        let error = original.discard_staged(&staged, &path).unwrap_err();
        assert!(error.to_string().contains(staged.to_str().unwrap()));
        assert_eq!(fs::read(&staged).unwrap(), b"first replacement");
        assert_eq!(fs::read(&path).unwrap(), b"second replacement");
    }

    #[cfg(unix)]
    #[test]
    fn discard_never_follows_a_link_to_the_original() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("source.mp4");
        let moved = directory.path().join("original.mp4");
        fs::write(&path, b"capture").unwrap();
        let original = CaptureFile::read(&path).unwrap();
        fs::rename(&path, &moved).unwrap();
        std::os::unix::fs::symlink(&moved, &path).unwrap();
        assert!(matches!(original.discard(&path), Err(Error::SourceChanged)));
        assert_eq!(fs::read_link(&path).unwrap(), moved);
        assert_eq!(CaptureFile::read(&moved).unwrap(), original);
    }
}
