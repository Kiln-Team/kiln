//! The site's link to one mod: `kiln://crucible/mod/<slug>[/<mv_ id>]`, which its own page at
//! `https://kiln.nexus/install/?project=<slug>[&version=<mv_ id>]` carries. Anybody can make one, so it is only ever a
//! request to show a window: nothing here reads or writes anything.

use super::envelope::{is_slug, is_version_id};

/// What a link names. A crafted one can pair one project's address word with another's version: whoever reads that
/// version checks that it is this project's.
#[derive(Debug, Clone, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct ModLink {
    pub slug: String,
    /// A version the link names (`mv_…`); None: the newest.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub version: Option<String>,
}

impl ModLink {
    fn new(slug: &str, version: Option<&str>) -> Option<Self> {
        let good = is_slug(slug) && version.is_none_or(is_version_id);
        good.then(|| Self { slug: slug.to_string(), version: version.map(str::to_string) })
    }

    /// A `kiln:` link to a mod.
    pub fn parse(link: &str) -> Option<Self> {
        let rest = link.strip_prefix("kiln://crucible/").or_else(|| link.strip_prefix("kiln:crucible/"))?;
        // (what follows is ignored, as for the other kiln:// links)
        let rest = rest.split(['?', '#']).next().unwrap_or("").trim_end_matches('/');
        match rest.split('/').collect::<Vec<_>>().as_slice() {
            ["mod", slug] => Self::new(slug, None),
            ["mod", slug, version] => Self::new(slug, Some(version)),
            _ => None,
        }
    }

    /// The query of the site's page: `project` and maybe `version`, each once, in either order, written plainly, and
    /// nothing else.
    pub fn from_query(query: &str) -> Option<Self> {
        let (mut slug, mut version) = (None, None);
        for pair in query.split('&') {
            let (key, value) = pair.split_once('=')?;
            let place = match key {
                "project" => &mut slug,
                "version" => &mut version,
                _ => return None,
            };
            if place.replace(value).is_some() {
                return None;
            }
        }
        Self::new(slug?, version)
    }

    pub fn url(&self) -> String {
        match &self.version {
            Some(v) => format!("kiln://crucible/mod/{}/{v}", self.slug),
            None => format!("kiln://crucible/mod/{}", self.slug),
        }
    }
}
