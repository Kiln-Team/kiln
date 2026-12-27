//! The direct launcher's mod source, alongside the shared pack client.

pub(crate) use kiln_manage::crucible::*;
#[cfg(feature = "catalog")]
pub mod catalog;
pub use catalog as site;
