// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//! The cooked pose-database image: one self-describing little-endian byte buffer.
//!
//! ```text
//!   header (192 bytes)    magic "PDDB", version, counts, section offsets, index kind, layout hash, checksum
//!   dimension table       per feature dimension: mean, std, weight, q_min, q_step (32 bytes each)
//!   sample table          per sample: clip index, tag mask, time in seconds, flags (16 bytes each)
//!   feature rows          sample_count rows of `stride` values (f32, f16 or u8), padding zeroed
//!   metadata              opaque bytes the C++ side supplies (clip ids, tag names, joint names, schema text)
//!   search index          optional: a KD-tree or VP-tree over the rows (see `search.rs` for the layout)
//! ```
//!
//! Every section starts on a 64-byte boundary and the image is a multiple of 64 bytes long, so a loader that keeps
//! the buffer 64-byte aligned can read rows in place. Stored feature values are `((x - mean) / std) * weight`: the
//! z-score of the raw feature, scaled by the schema's weight, so a plain distance over rows is the weighted distance.
//! The writer is deterministic: the same input always produces the same bytes.

use crate::extract::MAX_DIMENSIONS;
use crate::math::sqrt_f64;
use crate::quant::{dequantize_u8, f16_bits_to_f32, f32_to_f16_bits, quantize_u8};
use crate::{PD_ERR_BAD_ARG, PD_ERR_CAPACITY, PD_ERR_INVALID_FORMAT, PD_ERR_LIMIT, PD_ERR_NON_FINITE};

pub const MAGIC: [u8; 4] = *b"PDDB";
pub const FORMAT_VERSION: u32 = 2;
pub const HEADER_BYTES: usize = 192;
pub const SECTION_ALIGNMENT: usize = 64;
/// Rows are padded to a multiple of this many values.
pub const STRIDE_MULTIPLE: usize = 16;
pub const DIM_ENTRY_BYTES: usize = 32;
pub const SAMPLE_ENTRY_BYTES: usize = 16;

pub const QUANT_F32: u32 = 0;
pub const QUANT_F16: u32 = 1;
pub const QUANT_U8: u32 = 2;

/// Which search index, if any, the image carries.
pub const INDEX_NONE: u32 = 0;
pub const INDEX_KD_TREE: u32 = 1;
pub const INDEX_VP_TREE: u32 = 2;

pub const MAX_SAMPLES: usize = 1 << 26;
pub const MAX_CLIPS: usize = 1 << 16;
pub const MAX_METADATA_BYTES: usize = 64 << 20;
/// A feature with a spread below this is constant: its std is stored as 1 and its normalized values are 0.
pub const MIN_STD: f32 = 1.0e-6;

const OFF_VERSION: usize = 4;
const OFF_HEADER_BYTES: usize = 8;
const OFF_FLAGS: usize = 12;
const OFF_SAMPLE_COUNT: usize = 16;
const OFF_DIMS: usize = 20;
const OFF_STRIDE: usize = 24;
const OFF_QUANT: usize = 28;
const OFF_CLIP_COUNT: usize = 32;
const OFF_SAMPLE_RATE: usize = 36;
const OFF_LAYOUT_HASH: usize = 40;
const OFF_DIM_OFFSET: usize = 48;
const OFF_DIM_BYTES: usize = 56;
const OFF_SAMPLE_OFFSET: usize = 64;
const OFF_SAMPLE_BYTES: usize = 72;
const OFF_FEATURE_OFFSET: usize = 80;
const OFF_FEATURE_BYTES: usize = 88;
const OFF_METADATA_OFFSET: usize = 96;
const OFF_METADATA_BYTES: usize = 104;
const OFF_TOTAL_BYTES: usize = 112;
const OFF_CHECKSUM: usize = 120;
const OFF_INDEX_KIND: usize = 128;
const OFF_INDEX_OFFSET: usize = 136;
const OFF_INDEX_BYTES: usize = 144;

/// What a validated image says about itself.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Info {
    pub format_version: u32,
    pub sample_count: u32,
    pub dims: u32,
    pub stride: u32,
    pub quantization: u32,
    pub clip_count: u32,
    pub sample_rate: f32,
    pub layout_hash: u64,
    pub dim_offset: u64,
    pub sample_offset: u64,
    pub feature_offset: u64,
    pub metadata_offset: u64,
    pub metadata_bytes: u64,
    pub total_bytes: u64,
    pub index_kind: u32,
    pub index_offset: u64,
    pub index_bytes: u64,
}

/// One dimension's normalization and quantization parameters.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct DimEntry {
    pub mean: f32,
    pub std: f32,
    pub weight: f32,
    pub q_min: f32,
    pub q_step: f32,
}

/// One sample's bookkeeping.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SampleEntry {
    pub clip: u32,
    pub tags: u32,
    pub time: f32,
    pub flags: u32,
}

/// Everything the writer reads.
pub struct BuildInput<'a> {
    pub dims: u32,
    pub quantization: u32,
    pub sample_count: u32,
    pub clip_count: u32,
    pub sample_rate: f32,
    pub layout_hash: u64,
    /// `sample_count * dims` raw feature values, row after row.
    pub features: &'a [f32],
    /// `dims` weights (zero or more).
    pub weights: &'a [f32],
    pub sample_clip: &'a [u32],
    pub sample_time: &'a [f32],
    pub sample_tags: &'a [u32],
    pub metadata: &'a [u8],
    /// `INDEX_NONE`, or the kind of the index in `index` (built by `search::build_kd_tree` / `build_vp_tree`).
    pub index_kind: u32,
    pub index: &'a [u8],
    /// `None`: `features` are raw values and the writer works out each dimension's mean and spread. `Some((means,
    /// stds))`: `features` are already stored values (`((x - mean) / std) * weight`) and the writer keeps these
    /// means and stds in the dimension table as they are. Used to extend a database without moving its rows.
    pub fixed: Option<(&'a [f32], &'a [f32])>,
}

/// The padded row length for `dims` values.
pub fn stride_for(dims: usize) -> usize {
    dims.div_ceil(STRIDE_MULTIPLE) * STRIDE_MULTIPLE
}

fn element_bytes(quantization: u32) -> Option<usize> {
    match quantization {
        QUANT_F32 => Some(4),
        QUANT_F16 => Some(2),
        QUANT_U8 => Some(1),
        _ => None,
    }
}

fn align_up(value: usize) -> Option<usize> {
    value.checked_add(SECTION_ALIGNMENT - 1).map(|v| v & !(SECTION_ALIGNMENT - 1))
}

struct Layout {
    stride: usize,
    dim_offset: usize,
    dim_bytes: usize,
    sample_offset: usize,
    sample_bytes: usize,
    feature_offset: usize,
    feature_bytes: usize,
    metadata_offset: usize,
    index_offset: usize,
    index_bytes: usize,
    total: usize,
}

/// The bytes a search index of `kind` takes for `sample_count` rows, or `None` for an unknown kind.
pub fn index_size(kind: u32, sample_count: usize) -> Option<usize> {
    match kind {
        INDEX_NONE => Some(0),
        INDEX_KD_TREE => align_up(sample_count.checked_mul(5)?),
        INDEX_VP_TREE => align_up(sample_count.checked_mul(8)?),
        _ => None,
    }
}

fn layout(dims: usize, quantization: u32, sample_count: usize, metadata_len: usize, index_kind: u32) -> Result<Layout, i32> {
    let element = element_bytes(quantization).ok_or(PD_ERR_BAD_ARG)?;
    if dims == 0 || dims > MAX_DIMENSIONS || sample_count == 0 || sample_count > MAX_SAMPLES || metadata_len > MAX_METADATA_BYTES {
        return Err(PD_ERR_BAD_ARG);
    }
    let stride = stride_for(dims);
    let dim_offset = HEADER_BYTES;
    let dim_bytes = dims * DIM_ENTRY_BYTES;
    let sample_offset = align_up(dim_offset + dim_bytes).ok_or(PD_ERR_LIMIT)?;
    let sample_bytes = sample_count * SAMPLE_ENTRY_BYTES;
    let feature_offset = align_up(sample_offset + sample_bytes).ok_or(PD_ERR_LIMIT)?;
    let feature_bytes = sample_count.checked_mul(stride).and_then(|n| n.checked_mul(element)).ok_or(PD_ERR_LIMIT)?;
    let metadata_offset = align_up(feature_offset.checked_add(feature_bytes).ok_or(PD_ERR_LIMIT)?).ok_or(PD_ERR_LIMIT)?;
    let index_offset = align_up(metadata_offset.checked_add(metadata_len).ok_or(PD_ERR_LIMIT)?).ok_or(PD_ERR_LIMIT)?;
    let index_bytes = index_size(index_kind, sample_count).ok_or(PD_ERR_BAD_ARG)?;
    let total = align_up(index_offset.checked_add(index_bytes).ok_or(PD_ERR_LIMIT)?).ok_or(PD_ERR_LIMIT)?;
    Ok(Layout { stride, dim_offset, dim_bytes, sample_offset, sample_bytes, feature_offset, feature_bytes, metadata_offset, index_offset, index_bytes, total })
}

/// The exact size in bytes of the image `build` writes for these counts.
pub fn image_size(dims: u32, quantization: u32, sample_count: u32, metadata_len: usize, index_kind: u32) -> Result<usize, i32> {
    layout(dims as usize, quantization, sample_count as usize, metadata_len, index_kind).map(|l| l.total)
}

/// FNV-1a, 64 bit.
pub fn fnv1a64(bytes: &[u8]) -> u64 {
    let mut hash = 0xCBF2_9CE4_8422_2325u64;
    for byte in bytes {
        hash ^= *byte as u64;
        hash = hash.wrapping_mul(0x0000_0100_0000_01B3);
    }
    hash
}

fn put_u32(out: &mut [u8], offset: usize, value: u32) {
    out[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
}
fn put_u64(out: &mut [u8], offset: usize, value: u64) {
    out[offset..offset + 8].copy_from_slice(&value.to_le_bytes());
}
fn put_f32(out: &mut [u8], offset: usize, value: f32) {
    out[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
}
fn get_u32(data: &[u8], offset: usize) -> u32 {
    u32::from_le_bytes([data[offset], data[offset + 1], data[offset + 2], data[offset + 3]])
}
fn get_u64(data: &[u8], offset: usize) -> u64 {
    let mut bytes = [0u8; 8];
    bytes.copy_from_slice(&data[offset..offset + 8]);
    u64::from_le_bytes(bytes)
}
fn get_f32(data: &[u8], offset: usize) -> f32 {
    f32::from_bits(get_u32(data, offset))
}

fn all_finite(values: &[f32]) -> bool {
    values.iter().all(|value| value.is_finite())
}

/// Writes the image into `out` (which may be larger) and returns its length.
pub fn build(input: &BuildInput, out: &mut [u8]) -> Result<usize, i32> {
    let dims = input.dims as usize;
    let count = input.sample_count as usize;
    let plan = layout(dims, input.quantization, count, input.metadata.len(), input.index_kind)?;
    if input.index.len() != plan.index_bytes {
        return Err(PD_ERR_BAD_ARG);
    }
    if input.clip_count == 0 || input.clip_count as usize > MAX_CLIPS || !(input.sample_rate.is_finite() && input.sample_rate > 0.0) {
        return Err(PD_ERR_BAD_ARG);
    }
    let values = count * dims;
    if input.features.len() != values || input.weights.len() != dims || input.sample_clip.len() != count
        || input.sample_time.len() != count || input.sample_tags.len() != count {
        return Err(PD_ERR_BAD_ARG);
    }
    if !(all_finite(input.features) && all_finite(input.weights) && all_finite(input.sample_time)) {
        return Err(PD_ERR_NON_FINITE);
    }
    if let Some((means, stds)) = input.fixed {
        if means.len() != dims || stds.len() != dims {
            return Err(PD_ERR_BAD_ARG);
        }
        if !all_finite(means) || !all_finite(stds) {
            return Err(PD_ERR_NON_FINITE);
        }
        if stds.iter().any(|s| *s <= 0.0) {
            return Err(PD_ERR_BAD_ARG);
        }
    }
    if input.weights.iter().any(|w| *w < 0.0) || input.sample_time.iter().any(|t| *t < 0.0) {
        return Err(PD_ERR_BAD_ARG);
    }
    if input.sample_clip.iter().any(|clip| *clip >= input.clip_count) {
        return Err(PD_ERR_BAD_ARG);
    }
    if out.len() < plan.total {
        return Err(PD_ERR_CAPACITY);
    }
    let image = &mut out[..plan.total];
    for byte in image.iter_mut() {
        *byte = 0;
    }

    let mut mean = [0.0f32; MAX_DIMENSIONS];
    let mut std = [1.0f32; MAX_DIMENSIONS];
    if let Some((means, stds)) = input.fixed {
        mean[..dims].copy_from_slice(means);
        std[..dims].copy_from_slice(stds);
    } else {
        // Normalization parameters: mean and population standard deviation of each dimension, in f64.
        let mut sum = [0.0f64; MAX_DIMENSIONS];
        for row in input.features.chunks_exact(dims) {
            for (d, value) in row.iter().enumerate() {
                sum[d] += *value as f64;
            }
        }
        for d in 0..dims {
            mean[d] = (sum[d] / count as f64) as f32;
        }
        let mut squares = [0.0f64; MAX_DIMENSIONS];
        for row in input.features.chunks_exact(dims) {
            for (d, value) in row.iter().enumerate() {
                let delta = *value as f64 - mean[d] as f64;
                squares[d] += delta * delta;
            }
        }
        for d in 0..dims {
            let spread = sqrt_f64(squares[d] / count as f64) as f32;
            std[d] = if spread >= MIN_STD { spread } else { 1.0 };
        }
    }
    let fixed = input.fixed.is_some();
    let normalized = |row: usize, d: usize| {
        let value = input.features[row * dims + d];
        if fixed { value } else { ((value - mean[d]) / std[d]) * input.weights[d] }
    };

    // The 8-bit range of each dimension.
    let mut q_min = [0.0f32; MAX_DIMENSIONS];
    let mut q_step = [0.0f32; MAX_DIMENSIONS];
    if input.quantization == QUANT_U8 {
        let mut high = [f32::MIN; MAX_DIMENSIONS];
        q_min[..dims].fill(f32::MAX);
        for row in 0..count {
            for d in 0..dims {
                let value = normalized(row, d);
                if value < q_min[d] {
                    q_min[d] = value;
                }
                if value > high[d] {
                    high[d] = value;
                }
            }
        }
        for d in 0..dims {
            q_step[d] = (high[d] - q_min[d]) / 255.0;
        }
    }

    // Header.
    image[0..4].copy_from_slice(&MAGIC);
    put_u32(image, OFF_VERSION, FORMAT_VERSION);
    put_u32(image, OFF_HEADER_BYTES, HEADER_BYTES as u32);
    put_u32(image, OFF_SAMPLE_COUNT, input.sample_count);
    put_u32(image, OFF_DIMS, input.dims);
    put_u32(image, OFF_STRIDE, plan.stride as u32);
    put_u32(image, OFF_QUANT, input.quantization);
    put_u32(image, OFF_CLIP_COUNT, input.clip_count);
    put_f32(image, OFF_SAMPLE_RATE, input.sample_rate);
    put_u64(image, OFF_LAYOUT_HASH, input.layout_hash);
    put_u64(image, OFF_DIM_OFFSET, plan.dim_offset as u64);
    put_u64(image, OFF_DIM_BYTES, plan.dim_bytes as u64);
    put_u64(image, OFF_SAMPLE_OFFSET, plan.sample_offset as u64);
    put_u64(image, OFF_SAMPLE_BYTES, plan.sample_bytes as u64);
    put_u64(image, OFF_FEATURE_OFFSET, plan.feature_offset as u64);
    put_u64(image, OFF_FEATURE_BYTES, plan.feature_bytes as u64);
    put_u64(image, OFF_METADATA_OFFSET, plan.metadata_offset as u64);
    put_u64(image, OFF_METADATA_BYTES, input.metadata.len() as u64);
    put_u64(image, OFF_TOTAL_BYTES, plan.total as u64);
    put_u32(image, OFF_INDEX_KIND, input.index_kind);
    put_u64(image, OFF_INDEX_OFFSET, plan.index_offset as u64);
    put_u64(image, OFF_INDEX_BYTES, plan.index_bytes as u64);

    for d in 0..dims {
        let at = plan.dim_offset + d * DIM_ENTRY_BYTES;
        put_f32(image, at, mean[d]);
        put_f32(image, at + 4, std[d]);
        put_f32(image, at + 8, input.weights[d]);
        put_f32(image, at + 12, q_min[d]);
        put_f32(image, at + 16, q_step[d]);
    }
    for row in 0..count {
        let at = plan.sample_offset + row * SAMPLE_ENTRY_BYTES;
        put_u32(image, at, input.sample_clip[row]);
        put_u32(image, at + 4, input.sample_tags[row]);
        put_f32(image, at + 8, input.sample_time[row]);
    }
    let element = element_bytes(input.quantization).unwrap_or(4);
    for row in 0..count {
        let base = plan.feature_offset + row * plan.stride * element;
        for d in 0..dims {
            let value = normalized(row, d);
            let at = base + d * element;
            match input.quantization {
                QUANT_F32 => image[at..at + 4].copy_from_slice(&value.to_le_bytes()),
                QUANT_F16 => image[at..at + 2].copy_from_slice(&f32_to_f16_bits(value).to_le_bytes()),
                _ => image[at] = quantize_u8(value, q_min[d], q_step[d]),
            }
        }
    }
    image[plan.metadata_offset..plan.metadata_offset + input.metadata.len()].copy_from_slice(input.metadata);
    image[plan.index_offset..plan.index_offset + plan.index_bytes].copy_from_slice(input.index);

    let checksum = fnv1a64(image);
    put_u64(image, OFF_CHECKSUM, checksum);
    Ok(plan.total)
}

/// Checks the image's shape (header, counts, section offsets) and returns what it says. Cheap: it reads no rows.
pub fn parse_structure(data: &[u8]) -> Result<Info, i32> {
    if data.len() < HEADER_BYTES || data.len() % SECTION_ALIGNMENT != 0 || data[0..4] != MAGIC {
        return Err(PD_ERR_INVALID_FORMAT);
    }
    if get_u32(data, OFF_VERSION) != FORMAT_VERSION || get_u32(data, OFF_HEADER_BYTES) as usize != HEADER_BYTES || get_u32(data, OFF_FLAGS) != 0 {
        return Err(PD_ERR_INVALID_FORMAT);
    }
    let info = Info {
        format_version: FORMAT_VERSION,
        sample_count: get_u32(data, OFF_SAMPLE_COUNT),
        dims: get_u32(data, OFF_DIMS),
        stride: get_u32(data, OFF_STRIDE),
        quantization: get_u32(data, OFF_QUANT),
        clip_count: get_u32(data, OFF_CLIP_COUNT),
        sample_rate: get_f32(data, OFF_SAMPLE_RATE),
        layout_hash: get_u64(data, OFF_LAYOUT_HASH),
        dim_offset: get_u64(data, OFF_DIM_OFFSET),
        sample_offset: get_u64(data, OFF_SAMPLE_OFFSET),
        feature_offset: get_u64(data, OFF_FEATURE_OFFSET),
        metadata_offset: get_u64(data, OFF_METADATA_OFFSET),
        metadata_bytes: get_u64(data, OFF_METADATA_BYTES),
        total_bytes: get_u64(data, OFF_TOTAL_BYTES),
        index_kind: get_u32(data, OFF_INDEX_KIND),
        index_offset: get_u64(data, OFF_INDEX_OFFSET),
        index_bytes: get_u64(data, OFF_INDEX_BYTES),
    };
    if info.clip_count == 0 || info.clip_count as usize > MAX_CLIPS || !(info.sample_rate.is_finite() && info.sample_rate > 0.0) {
        return Err(PD_ERR_INVALID_FORMAT);
    }
    if info.metadata_bytes > MAX_METADATA_BYTES as u64 {
        return Err(PD_ERR_INVALID_FORMAT);
    }
    // The image must be exactly the canonical layout its own counts imply; anything else is not ours.
    let plan = layout(info.dims as usize, info.quantization, info.sample_count as usize, info.metadata_bytes as usize, info.index_kind)
        .map_err(|_| PD_ERR_INVALID_FORMAT)?;
    let matches = info.stride as usize == plan.stride
        && info.dim_offset == plan.dim_offset as u64
        && get_u64(data, OFF_DIM_BYTES) == plan.dim_bytes as u64
        && info.sample_offset == plan.sample_offset as u64
        && get_u64(data, OFF_SAMPLE_BYTES) == plan.sample_bytes as u64
        && info.feature_offset == plan.feature_offset as u64
        && get_u64(data, OFF_FEATURE_BYTES) == plan.feature_bytes as u64
        && info.metadata_offset == plan.metadata_offset as u64
        && info.index_offset == plan.index_offset as u64
        && info.index_bytes == plan.index_bytes as u64
        && info.total_bytes == plan.total as u64
        && data.len() == plan.total;
    if !matches {
        return Err(PD_ERR_INVALID_FORMAT);
    }
    // Header bytes this version does not use are zero.
    if data[OFF_CHECKSUM + 8..OFF_INDEX_KIND].iter().any(|b| *b != 0) || data[OFF_INDEX_BYTES + 8..HEADER_BYTES].iter().any(|b| *b != 0) {
        return Err(PD_ERR_INVALID_FORMAT);
    }
    Ok(info)
}

/// The `dim`-th dimension entry of an image `parse_structure` accepted.
pub fn dim_entry(data: &[u8], info: &Info, dim: usize) -> Result<DimEntry, i32> {
    if dim >= info.dims as usize {
        return Err(PD_ERR_BAD_ARG);
    }
    let at = info.dim_offset as usize + dim * DIM_ENTRY_BYTES;
    Ok(DimEntry {
        mean: get_f32(data, at),
        std: get_f32(data, at + 4),
        weight: get_f32(data, at + 8),
        q_min: get_f32(data, at + 12),
        q_step: get_f32(data, at + 16),
    })
}

/// The `index`-th sample entry of an image `parse_structure` accepted.
pub fn sample_entry(data: &[u8], info: &Info, index: usize) -> Result<SampleEntry, i32> {
    if index >= info.sample_count as usize {
        return Err(PD_ERR_BAD_ARG);
    }
    let at = info.sample_offset as usize + index * SAMPLE_ENTRY_BYTES;
    Ok(SampleEntry { clip: get_u32(data, at), tags: get_u32(data, at + 4), time: get_f32(data, at + 8), flags: get_u32(data, at + 12) })
}

/// Decodes row `index` into `out` (`dims` values): the normalized, weighted feature values.
pub fn read_row(data: &[u8], info: &Info, index: usize, out: &mut [f32]) -> Result<(), i32> {
    let dims = info.dims as usize;
    if index >= info.sample_count as usize {
        return Err(PD_ERR_BAD_ARG);
    }
    if out.len() < dims {
        return Err(PD_ERR_CAPACITY);
    }
    let element = element_bytes(info.quantization).ok_or(PD_ERR_INVALID_FORMAT)?;
    let base = info.feature_offset as usize + index * info.stride as usize * element;
    for d in 0..dims {
        let at = base + d * element;
        out[d] = match info.quantization {
            QUANT_F32 => get_f32(data, at),
            QUANT_F16 => f16_bits_to_f32(u16::from_le_bytes([data[at], data[at + 1]])),
            _ => {
                let entry = dim_entry(data, info, d)?;
                dequantize_u8(data[at], entry.q_min, entry.q_step)
            }
        };
    }
    Ok(())
}

/// Full validation: structure, checksum, dimension table, sample table and every row.
pub fn validate(data: &[u8]) -> Result<Info, i32> {
    let info = parse_structure(data)?;
    // The checksum covers the whole image with its own field read as zero.
    let stored = get_u64(data, OFF_CHECKSUM);
    let mut hash = 0xCBF2_9CE4_8422_2325u64;
    for (at, byte) in data.iter().enumerate() {
        let byte = if (OFF_CHECKSUM..OFF_CHECKSUM + 8).contains(&at) { 0 } else { *byte };
        hash ^= byte as u64;
        hash = hash.wrapping_mul(0x0000_0100_0000_01B3);
    }
    if hash != stored {
        return Err(PD_ERR_INVALID_FORMAT);
    }
    let dims = info.dims as usize;
    for d in 0..dims {
        let entry = dim_entry(data, &info, d)?;
        let at = info.dim_offset as usize + d * DIM_ENTRY_BYTES;
        let reserved_zero = data[at + 20..at + DIM_ENTRY_BYTES].iter().all(|b| *b == 0);
        let sane = entry.mean.is_finite() && entry.std.is_finite() && entry.std > 0.0 && entry.weight.is_finite() && entry.weight >= 0.0
            && entry.q_min.is_finite() && entry.q_step.is_finite() && entry.q_step >= 0.0;
        if !sane || !reserved_zero {
            return Err(PD_ERR_INVALID_FORMAT);
        }
    }
    for index in 0..info.sample_count as usize {
        let sample = sample_entry(data, &info, index)?;
        if sample.clip >= info.clip_count || !sample.time.is_finite() || sample.time < 0.0 || sample.flags != 0 {
            return Err(PD_ERR_INVALID_FORMAT);
        }
    }
    crate::search::validate_index(data, &info)?;
    let element = element_bytes(info.quantization).ok_or(PD_ERR_INVALID_FORMAT)?;
    let row_bytes = info.stride as usize * element;
    for index in 0..info.sample_count as usize {
        let base = info.feature_offset as usize + index * row_bytes;
        let row = &data[base..base + row_bytes];
        if row[dims * element..].iter().any(|b| *b != 0) {
            return Err(PD_ERR_INVALID_FORMAT);
        }
        match info.quantization {
            QUANT_F32 => {
                if row[..dims * 4].chunks_exact(4).any(|c| !f32::from_le_bytes([c[0], c[1], c[2], c[3]]).is_finite()) {
                    return Err(PD_ERR_INVALID_FORMAT);
                }
            }
            QUANT_F16 => {
                if row[..dims * 2].chunks_exact(2).any(|c| (u16::from_le_bytes([c[0], c[1]]) >> 10) & 0x1F == 0x1F) {
                    return Err(PD_ERR_INVALID_FORMAT);
                }
            }
            _ => {}
        }
    }
    Ok(info)
}

#[cfg(test)]
mod tests {
    use super::*;

    const DIMS: usize = 5;
    const SAMPLES: usize = 40;

    struct Data {
        features: Vec<f32>,
        weights: Vec<f32>,
        clip: Vec<u32>,
        time: Vec<f32>,
        tags: Vec<u32>,
        metadata: Vec<u8>,
    }

    fn data() -> Data {
        let mut features = Vec::new();
        for s in 0..SAMPLES {
            let t = s as f32;
            features.extend_from_slice(&[t * 0.5 - 3.0, (t * 0.3).sin() * 2.0, 100.0 + t * 10.0, 7.5 /* constant */, if s % 2 == 0 { -1.0 } else { 1.0 }]);
        }
        Data {
            features,
            weights: vec![1.0, 2.0, 0.5, 3.0, 0.0],
            clip: (0..SAMPLES).map(|s| (s / 20) as u32).collect(),
            time: (0..SAMPLES).map(|s| (s % 20) as f32 / 30.0).collect(),
            tags: (0..SAMPLES).map(|s| 1u32 << (s % 3)).collect(),
            metadata: b"{\"clips\":[\"a\",\"b\"]}".to_vec(),
        }
    }

    fn input<'a>(d: &'a Data, quantization: u32) -> BuildInput<'a> {
        BuildInput {
            dims: DIMS as u32,
            quantization,
            sample_count: SAMPLES as u32,
            clip_count: 2,
            sample_rate: 30.0,
            layout_hash: 0xDEAD_BEEF_0123_4567,
            features: &d.features,
            weights: &d.weights,
            sample_clip: &d.clip,
            sample_time: &d.time,
            sample_tags: &d.tags,
            metadata: &d.metadata,
            index_kind: INDEX_NONE,
            index: &[],
            fixed: None,
        }
    }

    fn built(d: &Data, quantization: u32) -> Vec<u8> {
        let size = image_size(DIMS as u32, quantization, SAMPLES as u32, d.metadata.len(), INDEX_NONE).unwrap();
        let mut image = vec![0xAAu8; size + 17];
        let written = build(&input(d, quantization), &mut image).unwrap();
        assert_eq!(written, size);
        image.truncate(size);
        image
    }

    /// The row the writer is meant to store, computed independently.
    fn expected_row(d: &Data, row: usize) -> [f32; DIMS] {
        let mut out = [0.0f32; DIMS];
        for dim in 0..DIMS {
            let column: Vec<f64> = (0..SAMPLES).map(|s| d.features[s * DIMS + dim] as f64).collect();
            let mean = column.iter().sum::<f64>() / SAMPLES as f64;
            let variance = column.iter().map(|v| (v - mean) * (v - mean)).sum::<f64>() / SAMPLES as f64;
            let std = if variance.sqrt() >= 1.0e-6 { variance.sqrt() } else { 1.0 };
            out[dim] = (((d.features[row * DIMS + dim] as f64 - mean) / std) * d.weights[dim] as f64) as f32;
        }
        out
    }

    #[test]
    fn layout_is_aligned_and_sizes_agree() {
        let d = data();
        for quantization in [QUANT_F32, QUANT_F16, QUANT_U8] {
            let image = built(&d, quantization);
            assert_eq!(image.len() % SECTION_ALIGNMENT, 0);
            let info = validate(&image).unwrap();
            assert_eq!((info.dims, info.stride, info.sample_count, info.clip_count), (5, 16, 40, 2));
            assert_eq!(info.quantization, quantization);
            assert_eq!(info.layout_hash, 0xDEAD_BEEF_0123_4567);
            assert_eq!(info.sample_rate, 30.0);
            for offset in [info.dim_offset, info.sample_offset, info.feature_offset, info.metadata_offset] {
                assert_eq!(offset % SECTION_ALIGNMENT as u64, 0);
            }
            assert_eq!(info.total_bytes as usize, image.len());
            let start = info.metadata_offset as usize;
            assert_eq!(&image[start..start + d.metadata.len()], &d.metadata[..]);
        }
        assert_eq!(stride_for(1), 16);
        assert_eq!(stride_for(16), 16);
        assert_eq!(stride_for(17), 32);
        assert_eq!(stride_for(256), 256);
    }

    #[test]
    fn f32_rows_are_the_weighted_z_scores() {
        let d = data();
        let image = built(&d, QUANT_F32);
        let info = validate(&image).unwrap();
        let mut row = [0.0f32; DIMS];
        for index in 0..SAMPLES {
            read_row(&image, &info, index, &mut row).unwrap();
            let expected = expected_row(&d, index);
            for dim in 0..DIMS {
                assert!((row[dim] - expected[dim]).abs() < 1.0e-5, "row {index} dim {dim}: {} vs {}", row[dim], expected[dim]);
            }
            assert_eq!(row[3], 0.0, "a constant feature normalizes to zero");
            assert_eq!(row[4], 0.0, "a zero-weight feature carries nothing");
        }
        let constant = dim_entry(&image, &info, 3).unwrap();
        assert_eq!((constant.std, constant.mean), (1.0, 7.5));
        assert_eq!(dim_entry(&image, &info, 1).unwrap().weight, 2.0);
        assert_eq!(dim_entry(&image, &info, 0).unwrap().q_step, 0.0);
    }

    #[test]
    fn normalized_columns_have_zero_mean_and_weighted_unit_spread() {
        let d = data();
        let image = built(&d, QUANT_F32);
        let info = validate(&image).unwrap();
        let mut rows = vec![[0.0f32; DIMS]; SAMPLES];
        for (index, row) in rows.iter_mut().enumerate() {
            read_row(&image, &info, index, row).unwrap();
        }
        for dim in [0usize, 1, 2] {
            let mean = rows.iter().map(|r| r[dim] as f64).sum::<f64>() / SAMPLES as f64;
            let variance = rows.iter().map(|r| (r[dim] as f64 - mean).powi(2)).sum::<f64>() / SAMPLES as f64;
            assert!(mean.abs() < 1.0e-5, "{dim}: {mean}");
            assert!((variance.sqrt() - d.weights[dim] as f64).abs() < 1.0e-4, "{dim}: {}", variance.sqrt());
        }
    }

    #[test]
    fn sample_table_round_trips() {
        let d = data();
        let image = built(&d, QUANT_F32);
        let info = validate(&image).unwrap();
        for index in 0..SAMPLES {
            let entry = sample_entry(&image, &info, index).unwrap();
            assert_eq!(entry, SampleEntry { clip: d.clip[index], tags: d.tags[index], time: d.time[index], flags: 0 });
        }
        assert_eq!(sample_entry(&image, &info, SAMPLES), Err(PD_ERR_BAD_ARG));
    }

    #[test]
    fn quantized_images_stay_within_their_error_bounds() {
        let d = data();
        let exact = built(&d, QUANT_F32);
        let exact_info = validate(&exact).unwrap();
        for quantization in [QUANT_F16, QUANT_U8] {
            let image = built(&d, quantization);
            let info = validate(&image).unwrap();
            let (mut want, mut got) = ([0.0f32; DIMS], [0.0f32; DIMS]);
            for index in 0..SAMPLES {
                read_row(&exact, &exact_info, index, &mut want).unwrap();
                read_row(&image, &info, index, &mut got).unwrap();
                for dim in 0..DIMS {
                    let bound = if quantization == QUANT_F16 {
                        want[dim].abs() * 2.0f32.powi(-10) + 1.0e-7
                    } else {
                        dim_entry(&image, &info, dim).unwrap().q_step * 0.5 + 1.0e-5
                    };
                    assert!((got[dim] - want[dim]).abs() <= bound, "q{quantization} row {index} dim {dim}: {} vs {}", got[dim], want[dim]);
                }
            }
            // The smaller images really are smaller per row.
            let element = if quantization == QUANT_F16 { 2 } else { 1 };
            assert_eq!(info.feature_offset + (SAMPLES * 16 * element) as u64 <= info.metadata_offset, true);
            assert!(image.len() < exact.len());
        }
    }

    #[test]
    fn the_writer_is_deterministic() {
        let d = data();
        for quantization in [QUANT_F32, QUANT_F16, QUANT_U8] {
            assert_eq!(built(&d, quantization), built(&d, quantization));
        }
    }

    #[test]
    fn corruption_is_always_caught() {
        let d = data();
        let image = built(&d, QUANT_F32);
        assert!(validate(&image).is_ok());

        // Every single flipped byte anywhere in the image is refused.
        for at in 0..image.len() {
            let mut bad = image.clone();
            bad[at] ^= 0x01;
            assert_eq!(validate(&bad), Err(PD_ERR_INVALID_FORMAT), "byte {at}");
        }
        assert_eq!(validate(&image[..image.len() - 64]), Err(PD_ERR_INVALID_FORMAT));
        assert_eq!(validate(&image[..HEADER_BYTES - 1]), Err(PD_ERR_INVALID_FORMAT));
        assert_eq!(validate(&[]), Err(PD_ERR_INVALID_FORMAT));
        let mut grown = image.clone();
        grown.extend_from_slice(&[0u8; 64]);
        assert_eq!(validate(&grown), Err(PD_ERR_INVALID_FORMAT));
    }

    #[test]
    fn a_corrupt_image_with_a_recomputed_checksum_is_still_refused() {
        let d = data();
        let reseal = |image: &mut Vec<u8>| {
            image[OFF_CHECKSUM..OFF_CHECKSUM + 8].fill(0);
            let sum = fnv1a64(image);
            image[OFF_CHECKSUM..OFF_CHECKSUM + 8].copy_from_slice(&sum.to_le_bytes());
        };
        let image = built(&d, QUANT_F32);
        let info = validate(&image).unwrap();

        let mut nan_feature = image.clone();
        let at = info.feature_offset as usize;
        nan_feature[at..at + 4].copy_from_slice(&f32::NAN.to_le_bytes());
        reseal(&mut nan_feature);
        assert_eq!(validate(&nan_feature), Err(PD_ERR_INVALID_FORMAT));

        let mut bad_clip = image.clone();
        let at = info.sample_offset as usize;
        bad_clip[at..at + 4].copy_from_slice(&9u32.to_le_bytes());
        reseal(&mut bad_clip);
        assert_eq!(validate(&bad_clip), Err(PD_ERR_INVALID_FORMAT));

        let mut zero_std = image.clone();
        let at = info.dim_offset as usize + 4;
        zero_std[at..at + 4].copy_from_slice(&0.0f32.to_le_bytes());
        reseal(&mut zero_std);
        assert_eq!(validate(&zero_std), Err(PD_ERR_INVALID_FORMAT));

        let mut dirty_padding = image.clone();
        let at = info.feature_offset as usize + DIMS * 4;
        dirty_padding[at] = 1;
        reseal(&mut dirty_padding);
        assert_eq!(validate(&dirty_padding), Err(PD_ERR_INVALID_FORMAT));

        let mut moved_section = image.clone();
        moved_section[OFF_FEATURE_OFFSET..OFF_FEATURE_OFFSET + 8].copy_from_slice(&(info.feature_offset + 64).to_le_bytes());
        reseal(&mut moved_section);
        assert_eq!(validate(&moved_section), Err(PD_ERR_INVALID_FORMAT));

        let mut future_version = image.clone();
        future_version[OFF_VERSION] = 3;
        reseal(&mut future_version);
        assert_eq!(validate(&future_version), Err(PD_ERR_INVALID_FORMAT));

        let mut inf_half = built(&d, QUANT_F16);
        let half_info = validate(&inf_half).unwrap();
        let at = half_info.feature_offset as usize;
        inf_half[at..at + 2].copy_from_slice(&0x7C00u16.to_le_bytes());
        reseal(&mut inf_half);
        assert_eq!(validate(&inf_half), Err(PD_ERR_INVALID_FORMAT));
    }

    #[test]
    fn the_writer_refuses_bad_input() {
        let d = data();
        let size = image_size(DIMS as u32, QUANT_F32, SAMPLES as u32, d.metadata.len(), INDEX_NONE).unwrap();
        let mut out = vec![0u8; size];
        fn base(d: &Data) -> BuildInput<'_> {
            input(d, QUANT_F32)
        }

        assert_eq!(build(&base(&d), &mut out[..size - 1]), Err(PD_ERR_CAPACITY));
        assert_eq!(build(&BuildInput { quantization: 3, ..base(&d) }, &mut out), Err(PD_ERR_BAD_ARG));
        assert_eq!(build(&BuildInput { dims: 0, ..base(&d) }, &mut out), Err(PD_ERR_BAD_ARG));
        assert_eq!(build(&BuildInput { dims: 257, ..base(&d) }, &mut out), Err(PD_ERR_BAD_ARG));
        assert_eq!(build(&BuildInput { sample_count: 0, ..base(&d) }, &mut out), Err(PD_ERR_BAD_ARG));
        assert_eq!(build(&BuildInput { clip_count: 0, ..base(&d) }, &mut out), Err(PD_ERR_BAD_ARG));
        assert_eq!(build(&BuildInput { sample_rate: 0.0, ..base(&d) }, &mut out), Err(PD_ERR_BAD_ARG));
        assert_eq!(build(&BuildInput { sample_count: 41, ..base(&d) }, &mut out), Err(PD_ERR_BAD_ARG));

        let mut nan = data();
        nan.features[7] = f32::NAN;
        assert_eq!(build(&base(&nan), &mut out), Err(PD_ERR_NON_FINITE));
        let mut negative_weight = data();
        negative_weight.weights[1] = -1.0;
        assert_eq!(build(&base(&negative_weight), &mut out), Err(PD_ERR_BAD_ARG));
        let mut bad_clip = data();
        bad_clip.clip[3] = 2;
        assert_eq!(build(&base(&bad_clip), &mut out), Err(PD_ERR_BAD_ARG));
        let mut bad_time = data();
        bad_time.time[3] = -0.5;
        assert_eq!(build(&base(&bad_time), &mut out), Err(PD_ERR_BAD_ARG));
        let mut short = data();
        short.tags.pop();
        assert_eq!(build(&base(&short), &mut out), Err(PD_ERR_BAD_ARG));
    }

    #[test]
    fn read_row_checks_its_arguments() {
        let d = data();
        let image = built(&d, QUANT_F32);
        let info = validate(&image).unwrap();
        let mut row = [0.0f32; DIMS];
        assert_eq!(read_row(&image, &info, SAMPLES, &mut row), Err(PD_ERR_BAD_ARG));
        assert_eq!(read_row(&image, &info, 0, &mut row[..DIMS - 1]), Err(PD_ERR_CAPACITY));
        assert_eq!(dim_entry(&image, &info, DIMS), Err(PD_ERR_BAD_ARG));
    }

    #[test]
    fn a_single_sample_database_is_valid() {
        let features = vec![1.0f32, 2.0];
        let image_len = image_size(2, QUANT_U8, 1, 0, INDEX_NONE).unwrap();
        let mut image = vec![0u8; image_len];
        let one = BuildInput {
            dims: 2,
            quantization: QUANT_U8,
            sample_count: 1,
            clip_count: 1,
            sample_rate: 60.0,
            layout_hash: 1,
            features: &features,
            weights: &[1.0, 1.0],
            sample_clip: &[0],
            sample_time: &[0.0],
            sample_tags: &[0],
            metadata: &[],
            index_kind: INDEX_NONE,
            index: &[],
            fixed: None,
        };
        assert_eq!(build(&one, &mut image), Ok(image_len));
        let info = validate(&image).unwrap();
        let mut row = [9.0f32; 2];
        read_row(&image, &info, 0, &mut row).unwrap();
        assert_eq!(row, [0.0, 0.0]); // one sample: every dimension is constant
    }

    #[test]
    fn fixed_normalization_rewrites_an_image_unchanged() {
        let d = data();
        for quantization in [QUANT_F32, QUANT_F16] {
            let original = built(&d, quantization);
            let info = parse_structure(&original).unwrap();
            let mut rows = Vec::new();
            let mut row = [0.0f32; DIMS];
            for index in 0..SAMPLES {
                read_row(&original, &info, index, &mut row).unwrap();
                rows.extend_from_slice(&row);
            }
            let means: Vec<f32> = (0..DIMS).map(|dim| dim_entry(&original, &info, dim).unwrap().mean).collect();
            let stds: Vec<f32> = (0..DIMS).map(|dim| dim_entry(&original, &info, dim).unwrap().std).collect();
            let rewritten_input = BuildInput { features: &rows, fixed: Some((&means, &stds)), ..input(&d, quantization) };
            let mut again = vec![0u8; original.len()];
            assert_eq!(build(&rewritten_input, &mut again), Ok(original.len()));
            assert_eq!(again, original, "quantization {quantization}");
        }
    }

    #[test]
    fn fixed_normalization_checks_its_arguments() {
        let d = data();
        let means = [0.0f32; DIMS];
        let stds = [1.0f32; DIMS];
        let mut out = vec![0u8; 1 << 16];
        let base = input(&d, QUANT_F32);
        assert_eq!(build(&BuildInput { fixed: Some((&means[..DIMS - 1], &stds)), ..input(&d, QUANT_F32) }, &mut out), Err(PD_ERR_BAD_ARG));
        let zero = [0.0f32; DIMS];
        assert_eq!(build(&BuildInput { fixed: Some((&means, &zero)), ..input(&d, QUANT_F32) }, &mut out), Err(PD_ERR_BAD_ARG));
        let mut bad = means;
        bad[1] = f32::NAN;
        assert_eq!(build(&BuildInput { fixed: Some((&bad, &stds)), ..input(&d, QUANT_F32) }, &mut out), Err(PD_ERR_NON_FINITE));
        assert!(build(&BuildInput { fixed: Some((&means, &stds)), ..base }, &mut out).is_ok());
    }
}
