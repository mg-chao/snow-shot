use std::fmt;

pub type Result<T> = std::result::Result<T, InvalidImage>;

#[derive(Debug)]
pub struct InvalidImage(pub(crate) String);

impl fmt::Display for InvalidImage {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "invalid image: {}", self.0)
    }
}

impl std::error::Error for InvalidImage {}
