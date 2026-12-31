//! Kiln Shaper v1. Bound input, header and decoded data before allocating. The original file stays native.
use super::*;
use base64::{Engine, engine::general_purpose::STANDARD};
use std::io::{Cursor, Read};

pub(super) const FILE: usize = 8 << 20;
pub(super) const PNG: usize = 512 << 10;

fn bad() -> Error {
    Error::invalid("Choose a complete Kiln Shaper v1 .kschem file up to 8 MiB.").with_detail(json!({"blueprint": "file"}))
}
fn picture() -> Error {
    Error::invalid("Choose a non-interlaced RGB or RGBA PNG up to 1024 × 1024 and 512 KiB.").with_detail(json!({"blueprint": "picture"}))
}

pub(super) fn extension(path: &Path, expected: &str) -> bool {
    path.is_absolute() && path.extension().is_some_and(|ext| ext.eq_ignore_ascii_case(expected))
}

fn read(path: &Path, ext: &str, max: usize, invalid: fn() -> Error) -> Result<Vec<u8>> {
    if !extension(path, ext) || !path.symlink_metadata()?.is_file() {
        return Err(invalid());
    }
    let mut bytes = Vec::new();
    std::fs::File::open(path)?.take(max as u64 + 1).read_to_end(&mut bytes)?;
    if bytes.len() > max { return Err(invalid()); }
    Ok(bytes)
}

/// Fail before showing the image or charging a share. Crucible performs its own full check and strips metadata.
pub(super) fn check_png(bytes: &[u8]) -> Result<()> {
    if bytes.len() > PNG || !bytes.ends_with(b"\0\0\0\0IEND\xaeB\x60\x82") { return Err(picture()); }
    let mut decoder = png::Decoder::new(Cursor::new(bytes));
    decoder.set_limits(png::Limits { bytes: 8 << 20 });
    decoder.set_ignore_text_chunk(true);
    decoder.set_ignore_iccp_chunk(true);
    let mut reader = decoder.read_info().map_err(|_| picture())?;
    let info = reader.info();
    if info.width > 1024 || info.height > 1024 || info.interlaced || info.animation_control.is_some()
        || info.bit_depth != png::BitDepth::Eight || !matches!(info.color_type, png::ColorType::Rgb | png::ColorType::Rgba)
    {
        return Err(picture());
    }
    let mut pixels = vec![0; reader.output_buffer_size().ok_or_else(picture)?];
    reader.next_frame(&mut pixels).map_err(|_| picture())?;
    reader.finish().map_err(|_| picture())?;
    Ok(())
}

pub fn thumbnail(path: &Path) -> Result<String> {
    let bytes = read(path, "png", PNG, picture)?;
    check_png(&bytes)?;
    Ok(STANDARD.encode(bytes))
}

pub(super) fn check_encoded(png: &str) -> Result<()> {
    if png.len() > PNG.div_ceil(3) * 4 { return Err(picture()); }
    check_png(&STANDARD.decode(png).map_err(|_| picture())?)
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct Header {
    format: String, version: u32, cell_size: f64, cell_order: String, cell_encoding: String,
    size: [u32; 3], #[serde(rename = "anchor")] _anchor: [i32; 3], props: Vec<Prop>,
    #[serde(default)] shaper: Value,
    name: Option<String>, description: Option<String>,
}

#[derive(Deserialize)]
struct Prop {
    template: String, pos: [f64; 3], rot: [f64; 4],
    #[serde(default, rename = "item")] _item: u32,
}

impl Prop {
    fn valid(&self) -> bool {
        self.template.len() == 36 && self.template.bytes().enumerate().all(|(i, b)| {
            if matches!(i, 8 | 13 | 18 | 23) { b == b'-' } else { b.is_ascii_hexdigit() }
        }) && self.pos.iter().all(|p| p.abs() <= f32::MAX as f64) && self.rot.iter().all(|r| r.abs() <= 2.0)
            && self.rot.iter().map(|v| v * v).sum::<f64>() >= 0.1
    }
}

#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct Preview {
    pub name: String, pub description: String, pub tags: Vec<String>,
    pub size: [u32; 3], pub cells: u32, pub prop_count: usize, pub bytes: usize, pub sha256: String,
    pub thumbnail: Option<String>,
}

pub(super) fn check(bytes: &[u8]) -> Result<Preview> {
    if bytes.len() > FILE || bytes.len() < 22 || !bytes.starts_with(b"KSCHEM\r\n\x01\0\0\0") { return Err(bad()); }
    let n = u32::from_le_bytes(bytes[12..16].try_into().unwrap()) as usize;
    if n == 0 || n > 2 << 20 || n + 20 >= bytes.len() { return Err(bad()); }
    let header: Header = serde_json::from_slice(&bytes[16..16+n]).map_err(|_| bad())?;
    let cells = header.size.into_iter().try_fold(1u32, u32::checked_mul).ok_or_else(bad)?;
    if header.format != "kiln.schematic" || header.version != 1 || header.cell_size != 0.5
        || header.cell_order != "x,y,z" || header.cell_encoding != "u16le material|fill<<8, deflate"
        || !(1..=4_194_304).contains(&cells) || header.props.len() > 4096 || !header.props.iter().all(Prop::valid)
    {
        return Err(bad());
    }
    let compressed = &bytes[20+n..];
    if u32::from_le_bytes(bytes[16+n..20+n].try_into().unwrap()) as usize != compressed.len() { return Err(bad()); }
    let mut inflater = flate2::Decompress::new(false);
    let mut output = vec![0; cells as usize * 2 + 1];
    let status = inflater.decompress(compressed, &mut output, flate2::FlushDecompress::Finish).map_err(|_| bad())?;
    if status != flate2::Status::StreamEnd || inflater.total_in() != compressed.len() as u64 || inflater.total_out() != cells as u64 * 2 {
        return Err(bad());
    }
    let thumbnail = header.shaper.get("thumbnailPng").map(|v| {
        let image = v.as_str().ok_or_else(picture)?;
        check_encoded(image)?;
        Ok::<_, Error>(image.to_owned())
    }).transpose()?;
    let mut tags = Vec::new();
    for tag in header.shaper["tags"].as_array().into_iter().flatten().filter_map(Value::as_str) {
        if TAGS.contains(&tag) && !tags.iter().any(|s| s == tag) && tags.len() < 8 { tags.push(tag.to_owned()); }
    }
    Ok(Preview {
        name: header.name.unwrap_or_default(), description: header.description.unwrap_or_default(), tags,
        size: header.size, cells, prop_count: header.props.len(), bytes: bytes.len(), sha256: crate::hash::sha256_hex(bytes), thumbnail,
    })
}

pub fn inspect(path: &Path) -> Result<Preview> {
    let mut preview = check(&read(path, "kschem", FILE, bad)?)?;
    if preview.name.trim().is_empty() {
        preview.name = path.file_stem().unwrap_or_default().to_string_lossy().into_owned();
    }
    Ok(preview)
}

pub(super) fn original(path: &Path, expected: &str) -> Result<String> {
    let bytes = read(path, "kschem", FILE, bad)?;
    if check(&bytes)?.sha256 != expected {
        return Err(Error::new(ErrorCode::Conflict, "The file changed. Choose it again before sharing."));
    }
    Ok(STANDARD.encode(bytes))
}
