//! A record's files: from the index's `file` address on the file host compiled in, checked against the record's size
//! and SHA-256, resumable. The fetching itself is the mod updates' ([`crate::updates::apply`]), into the same
//! `<data>/updates/download`.

use super::record::Record;
use super::{Client, user_agent};
use crate::fetch::PinnedFile;
use crate::net::{self, Policy, policy};
use crate::task::Progress;
use crate::updates::apply::{alone, drop_old, pinned_file};
use crate::{Error, ErrorCode, Result};
use std::path::PathBuf;

impl Client<'_> {
    /// Downloads file `n` of a checked record (0: the primary one) and returns where it is. A file already there with
    /// the right bytes is used; a broken-off one is continued. One download at a time over the whole data folder.
    pub fn download(&self, record: &Record, n: usize, progress: &mut dyn Progress) -> Result<PathBuf> {
        let _alone = alone(self.dirs, progress)?;
        drop_old(self.dirs);
        self.download_locked(record, n, progress)
    }

    /// [`Client::download`] for a caller that holds the download lock already (`updates::apply`'s fetch): taking it
    /// again from the same process would wait for itself.
    pub(crate) fn download_locked(&self, record: &Record, n: usize, progress: &mut dyn Progress) -> Result<PathBuf> {
        if progress.canceled() { return Err(Error::new(ErrorCode::Canceled, "Canceled.")); }
        // its name becomes a path and its hash an address: a record that did not come from `Client::record` stops here
        let file = record.files.get(n).filter(|_| record.well_formed()).ok_or_else(|| Error::invalid("that version has no such file"))?;
        let (_, index) = self.index_with("mods")?;
        let url = index.file.replace("{id}", &record.id).replace("{n}", &n.to_string()).replace("{key}", &file.key);
        if policy::parse_url(&url)?.host != self.cdn_host() {
            return Err(Error::new(ErrorCode::Refused, "The file's address is not on kiln.nexus's file host. Nothing was downloaded."));
        }
        let client = net::Client::new(Policy::new("kiln.nexus files").plain_host(self.cdn_host()), self.files, &user_agent(&self.version));
        let pinned = PinnedFile { name: &file.name, label: &file.name, url: &url, size: file.size, sha256: &file.sha256, redirects: &[] };
        pinned_file(self.dirs, &client, &pinned, "kiln.nexus", "kiln.nexus lists", progress)
    }
}
