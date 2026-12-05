// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//! The plain C interface of PoseDrive's Rust core.
//!
//! Every function returns a status code (`PD_OK` is 0), writes results through out pointers, and refuses a null,
//! misaligned or impossibly large buffer instead of dereferencing it. Structs are `repr(C)` and made of fixed-width
//! integers, floats and pointers; the C++ side asserts their sizes against the `pd_*_size` functions.

use crate::database::{self, BuildInput};
use crate::extract::{self, Block, Clip};
use crate::search::{self, Filter, Query};
use crate::{ABI_VERSION, PD_ERR_BAD_ARG, PD_ERR_LIMIT, PD_ERR_MISALIGNED, PD_ERR_NULL, PD_OK};
use core::mem::{align_of, size_of};

#[repr(C)]
#[derive(Clone, Copy)]
pub struct PdFeatureBlock {
    pub kind: u32,
    pub joint: u32,
    pub offset_samples: i32,
    pub weight: f32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct PdClipView {
    pub sample_count: u32,
    pub joint_count: u32,
    /// 0 or 1.
    pub looping: u32,
    pub reserved: u32,
    pub root_position: *const f32,
    pub root_forward: *const f32,
    pub joint_position: *const f32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct PdBuildInput {
    pub dims: u32,
    pub quantization: u32,
    pub sample_count: u32,
    pub clip_count: u32,
    pub sample_rate: f32,
    /// `PD_BUILD_PRENORMALIZED` or zero.
    pub flags: u32,
    pub layout_hash: u64,
    pub metadata_len: u64,
    pub features: *const f32,
    pub weights: *const f32,
    pub sample_clip: *const u32,
    pub sample_time: *const f32,
    pub sample_tags: *const u32,
    pub metadata: *const u8,
    pub index: *const u8,
    pub index_len: u64,
    pub index_kind: u32,
    pub index_reserved: u32,
    /// With `PD_BUILD_PRENORMALIZED`: `dims` means and `dims` stds kept as they are; otherwise ignored (may be null).
    pub means: *const f32,
    pub stds: *const f32,
}

/// `features` already hold stored values; `means` and `stds` are written to the dimension table unchanged.
pub const PD_BUILD_PRENORMALIZED: u32 = 1;

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct PdDatabaseInfo {
    pub format_version: u32,
    pub sample_count: u32,
    pub dims: u32,
    pub stride: u32,
    pub quantization: u32,
    pub clip_count: u32,
    pub sample_rate: f32,
    pub reserved: u32,
    pub layout_hash: u64,
    pub dim_offset: u64,
    pub sample_offset: u64,
    pub feature_offset: u64,
    pub metadata_offset: u64,
    pub metadata_bytes: u64,
    pub total_bytes: u64,
    pub index_kind: u32,
    pub index_reserved: u32,
    pub index_offset: u64,
    pub index_bytes: u64,
}

/// One search: the query, the filter, which backend and kernel to use, and where the answer goes.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct PdSearchRequest {
    pub query: *const f32,
    pub out_rows: *mut u32,
    pub out_distance: *mut f32,
    pub query_len: u32,
    pub k: u32,
    pub require_all: u32,
    pub require_any: u32,
    pub forbid: u32,
    /// 0 uses the file's index, 1 linear, 2 KD-tree, 3 VP-tree.
    pub backend: u32,
    /// 0 uses the best kernel, 1 scalar, 2 AVX2, 3 NEON.
    pub kernel: u32,
    pub reserved: u32,
}

/// What a search did.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct PdSearchStats {
    pub found: u32,
    pub rows_evaluated: u32,
    pub nodes_visited: u32,
    pub backend_used: u32,
    pub kernel_used: u32,
    pub reserved: u32,
}

impl From<database::Info> for PdDatabaseInfo {
    fn from(info: database::Info) -> Self {
        PdDatabaseInfo {
            format_version: info.format_version,
            sample_count: info.sample_count,
            dims: info.dims,
            stride: info.stride,
            quantization: info.quantization,
            clip_count: info.clip_count,
            sample_rate: info.sample_rate,
            reserved: 0,
            layout_hash: info.layout_hash,
            dim_offset: info.dim_offset,
            sample_offset: info.sample_offset,
            feature_offset: info.feature_offset,
            metadata_offset: info.metadata_offset,
            metadata_bytes: info.metadata_bytes,
            total_bytes: info.total_bytes,
            index_kind: info.index_kind,
            index_reserved: 0,
            index_offset: info.index_offset,
            index_bytes: info.index_bytes,
        }
    }
}

/// Borrows `len` values at `ptr`. An empty slice needs no pointer.
///
/// # Safety
/// When `len` is above zero, `ptr` must point at `len` readable values that stay valid and unchanged for `'a`.
unsafe fn borrow<'a, T>(ptr: *const T, len: usize) -> Result<&'a [T], i32> {
    if len == 0 {
        return Ok(&[]);
    }
    if ptr.is_null() {
        return Err(PD_ERR_NULL);
    }
    if (ptr as usize) % align_of::<T>() != 0 {
        return Err(PD_ERR_MISALIGNED);
    }
    if len.checked_mul(size_of::<T>()).map_or(true, |bytes| bytes > isize::MAX as usize) {
        return Err(PD_ERR_LIMIT);
    }
    // SAFETY: checked above; validity of the memory is the caller's contract.
    Ok(unsafe { core::slice::from_raw_parts(ptr, len) })
}

/// Borrows `len` writable values at `ptr`.
///
/// # Safety
/// When `len` is above zero, `ptr` must point at `len` writable values, not aliased for `'a`.
unsafe fn borrow_mut<'a, T>(ptr: *mut T, len: usize) -> Result<&'a mut [T], i32> {
    if len == 0 {
        return Ok(&mut []);
    }
    if ptr.is_null() {
        return Err(PD_ERR_NULL);
    }
    if (ptr as usize) % align_of::<T>() != 0 {
        return Err(PD_ERR_MISALIGNED);
    }
    if len.checked_mul(size_of::<T>()).map_or(true, |bytes| bytes > isize::MAX as usize) {
        return Err(PD_ERR_LIMIT);
    }
    // SAFETY: checked above; validity of the memory is the caller's contract.
    Ok(unsafe { core::slice::from_raw_parts_mut(ptr, len) })
}

fn status(result: Result<(), i32>) -> i32 {
    match result {
        Ok(()) => PD_OK,
        Err(code) => code,
    }
}

/// Converts the caller's block list into the crate's own type.
unsafe fn blocks_from(ptr: *const PdFeatureBlock, count: usize) -> Result<[Block; extract::MAX_BLOCKS], i32> {
    if count == 0 || count > extract::MAX_BLOCKS {
        return Err(PD_ERR_BAD_ARG);
    }
    // SAFETY: forwarded from the caller's contract.
    let source = unsafe { borrow(ptr, count) }?;
    let mut blocks = [Block { kind: 0, joint: 0, offset_samples: 0, weight: 0.0 }; extract::MAX_BLOCKS];
    for (slot, block) in blocks.iter_mut().zip(source) {
        *slot = Block { kind: block.kind, joint: block.joint, offset_samples: block.offset_samples, weight: block.weight };
    }
    Ok(blocks)
}

/// The version of this C interface.
#[no_mangle]
pub extern "C" fn pd_abi_version() -> u32 {
    ABI_VERSION
}

/// `sizeof` of the interface structs, so the C++ side can assert it declared them the same way.
#[no_mangle]
pub extern "C" fn pd_struct_sizes(out_sizes: *mut u64, capacity: usize) -> i32 {
    // SAFETY: `out_sizes` is the caller's buffer of `capacity` values.
    let out = match unsafe { borrow_mut(out_sizes, capacity) } {
        Ok(out) => out,
        Err(code) => return code,
    };
    let sizes = [size_of::<PdFeatureBlock>(), size_of::<PdClipView>(), size_of::<PdBuildInput>(), size_of::<PdDatabaseInfo>(), size_of::<PdSearchRequest>(), size_of::<PdSearchStats>()];
    if out.len() < sizes.len() {
        return crate::PD_ERR_CAPACITY;
    }
    for (slot, size) in out.iter_mut().zip(sizes) {
        *slot = size as u64;
    }
    PD_OK
}

/// The number of feature values one row of these blocks holds.
///
/// # Safety
/// `blocks` must point at `count` readable blocks; `out_dims` at one writable `u32`.
#[no_mangle]
pub unsafe extern "C" fn pd_feature_dimensions(blocks: *const PdFeatureBlock, count: usize, out_dims: *mut u32) -> i32 {
    if out_dims.is_null() {
        return PD_ERR_NULL;
    }
    // SAFETY: forwarded from the caller's contract.
    let list = match unsafe { blocks_from(blocks, count) } {
        Ok(list) => list,
        Err(code) => return code,
    };
    match extract::dimensions(&list[..count]) {
        Ok(dims) => {
            // SAFETY: `out_dims` is non-null and the caller's.
            unsafe { *out_dims = dims as u32 };
            PD_OK
        }
        Err(code) => code,
    }
}

/// Extracts one feature row per clip sample (see `extract::extract`).
///
/// # Safety
/// Every pointer must be valid for the length given with it (see `PdClipView` for the clip's arrays).
#[no_mangle]
pub unsafe extern "C" fn pd_extract_clip(
    blocks: *const PdFeatureBlock,
    block_count: usize,
    clip: *const PdClipView,
    sample_rate: f32,
    out_features: *mut f32,
    feature_capacity: usize,
    out_valid: *mut u8,
    valid_capacity: usize,
) -> i32 {
    if clip.is_null() {
        return PD_ERR_NULL;
    }
    // SAFETY: `clip` is non-null and the caller's.
    let view = unsafe { *clip };
    // SAFETY: forwarded from the caller's contract.
    let list = match unsafe { blocks_from(blocks, block_count) } {
        Ok(list) => list,
        Err(code) => return code,
    };
    let count = view.sample_count as usize;
    let joints = view.joint_count as usize;
    let (Some(position_len), Some(forward_len), Some(joint_len)) =
        (count.checked_mul(3), count.checked_mul(2), count.checked_mul(joints).and_then(|n| n.checked_mul(3)))
    else {
        return PD_ERR_LIMIT;
    };
    // SAFETY: each array is as long as its view field says (the caller's contract).
    let (root_position, root_forward, joint_position) = unsafe {
        match (borrow(view.root_position, position_len), borrow(view.root_forward, forward_len), borrow(view.joint_position, joint_len)) {
            (Ok(a), Ok(b), Ok(c)) => (a, b, c),
            (Err(code), _, _) | (_, Err(code), _) | (_, _, Err(code)) => return code,
        }
    };
    // SAFETY: the output buffers are the caller's, with the capacities given.
    let (features, valid) = unsafe {
        match (borrow_mut(out_features, feature_capacity), borrow_mut(out_valid, valid_capacity)) {
            (Ok(a), Ok(b)) => (a, b),
            (Err(code), _) | (_, Err(code)) => return code,
        }
    };
    let clip = Clip { sample_count: count, joint_count: joints, looping: view.looping != 0, root_position, root_forward, joint_position };
    status(extract::extract(&list[..block_count], &clip, sample_rate, features, valid))
}

/// The exact size of the database image for these counts.
///
/// # Safety
/// `out_size` must point at one writable `u64`.
#[no_mangle]
pub unsafe extern "C" fn pd_database_image_size(dims: u32, quantization: u32, sample_count: u32, metadata_len: u64, index_kind: u32, out_size: *mut u64) -> i32 {
    if out_size.is_null() {
        return PD_ERR_NULL;
    }
    let Ok(metadata) = usize::try_from(metadata_len) else {
        return PD_ERR_LIMIT;
    };
    match database::image_size(dims, quantization, sample_count, metadata, index_kind) {
        Ok(size) => {
            // SAFETY: `out_size` is non-null and the caller's.
            unsafe { *out_size = size as u64 };
            PD_OK
        }
        Err(code) => code,
    }
}

/// Writes the database image into the caller's buffer.
///
/// # Safety
/// `input` must point at a `PdBuildInput` whose arrays are valid for the counts it states; `out_image` at `capacity`
/// writable bytes; `out_written` at one writable `u64`.
#[no_mangle]
pub unsafe extern "C" fn pd_database_build(input: *const PdBuildInput, out_image: *mut u8, capacity: usize, out_written: *mut u64) -> i32 {
    if input.is_null() || out_written.is_null() {
        return PD_ERR_NULL;
    }
    // SAFETY: `input` is non-null and the caller's.
    let raw = unsafe { *input };
    let (Some(values), Ok(metadata_len), Ok(index_len)) =
        ((raw.sample_count as usize).checked_mul(raw.dims as usize), usize::try_from(raw.metadata_len), usize::try_from(raw.index_len))
    else {
        return PD_ERR_LIMIT;
    };
    let count = raw.sample_count as usize;
    // SAFETY: each array is as long as the counts say (the caller's contract).
    let parts = unsafe {
        (
            borrow(raw.features, values),
            borrow(raw.weights, raw.dims as usize),
            borrow(raw.sample_clip, count),
            borrow(raw.sample_time, count),
            borrow(raw.sample_tags, count),
            borrow(raw.metadata, metadata_len),
            borrow(raw.index, index_len),
        )
    };
    let (Ok(features), Ok(weights), Ok(sample_clip), Ok(sample_time), Ok(sample_tags), Ok(metadata), Ok(index)) = parts else {
        return match parts {
            (Err(code), ..) | (_, Err(code), ..) | (_, _, Err(code), ..) | (_, _, _, Err(code), ..) | (_, _, _, _, Err(code), ..) | (_, _, _, _, _, Err(code), _) | (_, _, _, _, _, _, Err(code)) => code,
            _ => PD_ERR_BAD_ARG,
        };
    };
    // SAFETY: the output buffer is the caller's, `capacity` bytes long.
    let out = match unsafe { borrow_mut(out_image, capacity) } {
        Ok(out) => out,
        Err(code) => return code,
    };
    if raw.flags & !PD_BUILD_PRENORMALIZED != 0 {
        return PD_ERR_BAD_ARG;
    }
    let fixed = if raw.flags & PD_BUILD_PRENORMALIZED != 0 {
        // SAFETY: `means` and `stds` hold `dims` values when the flag is set (the caller's contract).
        match unsafe { (borrow(raw.means, raw.dims as usize), borrow(raw.stds, raw.dims as usize)) } {
            (Ok(means), Ok(stds)) => Some((means, stds)),
            (Err(code), _) | (_, Err(code)) => return code,
        }
    } else {
        None
    };
    let input = BuildInput {
        dims: raw.dims,
        quantization: raw.quantization,
        sample_count: raw.sample_count,
        clip_count: raw.clip_count,
        sample_rate: raw.sample_rate,
        layout_hash: raw.layout_hash,
        features,
        weights,
        sample_clip,
        sample_time,
        sample_tags,
        metadata,
        index_kind: raw.index_kind,
        index,
        fixed,
    };
    match database::build(&input, out) {
        Ok(written) => {
            // SAFETY: `out_written` is non-null and the caller's.
            unsafe { *out_written = written as u64 };
            PD_OK
        }
        Err(code) => code,
    }
}

/// Fully validates a database image and reports what it says.
///
/// # Safety
/// `data` must point at `len` readable bytes; `out_info` at one writable `PdDatabaseInfo`.
#[no_mangle]
pub unsafe extern "C" fn pd_database_validate(data: *const u8, len: usize, out_info: *mut PdDatabaseInfo) -> i32 {
    if out_info.is_null() {
        return PD_ERR_NULL;
    }
    // SAFETY: forwarded from the caller's contract.
    let bytes = match unsafe { borrow(data, len) } {
        Ok(bytes) => bytes,
        Err(code) => return code,
    };
    match database::validate(bytes) {
        Ok(info) => {
            // SAFETY: `out_info` is non-null and the caller's.
            unsafe { *out_info = info.into() };
            PD_OK
        }
        Err(code) => code,
    }
}

/// Decodes one feature row of a validated image into `out` (`capacity` values, at least `dims`).
///
/// # Safety
/// `data` must point at `len` readable bytes; `out` at `capacity` writable values.
#[no_mangle]
pub unsafe extern "C" fn pd_database_read_row(data: *const u8, len: usize, row_index: u32, out: *mut f32, capacity: usize) -> i32 {
    // SAFETY: forwarded from the caller's contract.
    let (bytes, row) = unsafe {
        match (borrow(data, len), borrow_mut(out, capacity)) {
            (Ok(a), Ok(b)) => (a, b),
            (Err(code), _) | (_, Err(code)) => return code,
        }
    };
    let info = match database::parse_structure(bytes) {
        Ok(info) => info,
        Err(code) => return code,
    };
    status(database::read_row(bytes, &info, row_index as usize, row))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::extract::{KIND_JOINT_POSITION, KIND_TRAJECTORY_POSITION};
    use crate::{PD_ERR_CAPACITY, PD_ERR_INVALID_FORMAT};
    use core::ptr::{null, null_mut};

    #[test]
    fn struct_sizes_match_what_the_cpp_side_declares() {
        let mut sizes = [0u64; 6];
        assert_eq!(pd_struct_sizes(sizes.as_mut_ptr(), 6), PD_OK);
        assert_eq!(sizes, [16, 40, 128, 112, 56, 24]);
        assert_eq!(pd_struct_sizes(sizes.as_mut_ptr(), 5), PD_ERR_CAPACITY);
        assert_eq!(pd_struct_sizes(null_mut(), 6), PD_ERR_NULL);
        assert_eq!(pd_abi_version(), ABI_VERSION);
    }

    #[test]
    fn extract_then_build_then_validate_through_the_c_interface() {
        let blocks = [
            PdFeatureBlock { kind: KIND_JOINT_POSITION, joint: 0, offset_samples: 0, weight: 1.0 },
            PdFeatureBlock { kind: KIND_TRAJECTORY_POSITION, joint: 0, offset_samples: 2, weight: 2.0 },
        ];
        let mut dims = 0u32;
        assert_eq!(unsafe { pd_feature_dimensions(blocks.as_ptr(), 2, &mut dims) }, PD_OK);
        assert_eq!(dims, 5);

        let count = 12usize;
        let mut root = Vec::new();
        let mut forward = Vec::new();
        let mut joint = Vec::new();
        for i in 0..count {
            let z = i as f32 * 0.1;
            root.extend_from_slice(&[0.0, 0.0, z]);
            forward.extend_from_slice(&[0.0, 1.0]);
            joint.extend_from_slice(&[0.1 * (i % 3) as f32, 1.0, z + 0.4]);
        }
        let view = PdClipView { sample_count: count as u32, joint_count: 1, looping: 0, reserved: 0, root_position: root.as_ptr(), root_forward: forward.as_ptr(), joint_position: joint.as_ptr() };
        let mut features = vec![0.0f32; count * dims as usize];
        let mut valid = vec![0u8; count];
        let status = unsafe { pd_extract_clip(blocks.as_ptr(), 2, &view, 10.0, features.as_mut_ptr(), features.len(), valid.as_mut_ptr(), valid.len()) };
        assert_eq!(status, PD_OK);
        assert_eq!(valid.iter().filter(|v| **v == 1).count(), 10);

        // Keep only the valid rows, as the C++ builder does.
        let mut kept = Vec::new();
        let mut times = Vec::new();
        for i in 0..count {
            if valid[i] == 1 {
                kept.extend_from_slice(&features[i * 5..(i + 1) * 5]);
                times.push(i as f32 / 10.0);
            }
        }
        let rows = times.len() as u32;
        let weights = [1.0f32, 1.0, 1.0, 2.0, 2.0];
        let clips = vec![0u32; rows as usize];
        let tags = vec![1u32; rows as usize];
        let metadata = b"meta";
        let input = PdBuildInput {
            dims,
            quantization: database::QUANT_F16,
            sample_count: rows,
            clip_count: 1,
            sample_rate: 10.0,
            flags: 0,
            layout_hash: 42,
            metadata_len: metadata.len() as u64,
            features: kept.as_ptr(),
            weights: weights.as_ptr(),
            sample_clip: clips.as_ptr(),
            sample_time: times.as_ptr(),
            sample_tags: tags.as_ptr(),
            metadata: metadata.as_ptr(),
            index: core::ptr::null(),
            index_len: 0,
            index_kind: 0,
            index_reserved: 0,
            means: core::ptr::null(),
            stds: core::ptr::null(),
        };
        let mut size = 0u64;
        assert_eq!(unsafe { pd_database_image_size(dims, database::QUANT_F16, rows, 4, 0, &mut size) }, PD_OK);
        let mut image = vec![0u8; size as usize];
        let mut written = 0u64;
        assert_eq!(unsafe { pd_database_build(&input, image.as_mut_ptr(), image.len(), &mut written) }, PD_OK);
        assert_eq!(written, size);

        let mut info = PdDatabaseInfo::default();
        assert_eq!(unsafe { pd_database_validate(image.as_ptr(), image.len(), &mut info) }, PD_OK);
        assert_eq!((info.sample_count, info.dims, info.layout_hash, info.quantization), (10, 5, 42, database::QUANT_F16));
        let mut row = [0.0f32; 5];
        assert_eq!(unsafe { pd_database_read_row(image.as_ptr(), image.len(), 3, row.as_mut_ptr(), 5) }, PD_OK);
        assert!(row.iter().all(|v| v.is_finite()));
        assert_eq!(unsafe { pd_database_read_row(image.as_ptr(), image.len(), 10, row.as_mut_ptr(), 5) }, PD_ERR_BAD_ARG);

        image[200] ^= 1;
        assert_eq!(unsafe { pd_database_validate(image.as_ptr(), image.len(), &mut info) }, PD_ERR_INVALID_FORMAT);
    }

    #[test]
    fn null_misaligned_and_oversized_arguments_are_refused() {
        let block = PdFeatureBlock { kind: KIND_JOINT_POSITION, joint: 0, offset_samples: 0, weight: 1.0 };
        let mut dims = 0u32;
        unsafe {
            assert_eq!(pd_feature_dimensions(null(), 1, &mut dims), PD_ERR_NULL);
            assert_eq!(pd_feature_dimensions(&block, 1, null_mut()), PD_ERR_NULL);
            assert_eq!(pd_feature_dimensions(&block, 0, &mut dims), PD_ERR_BAD_ARG);
            assert_eq!(pd_feature_dimensions(&block, extract::MAX_BLOCKS + 1, &mut dims), PD_ERR_BAD_ARG);
            let misaligned = (&block as *const PdFeatureBlock as *const u8).add(1) as *const PdFeatureBlock;
            assert_eq!(pd_feature_dimensions(misaligned, 1, &mut dims), PD_ERR_MISALIGNED);

            assert_eq!(pd_extract_clip(&block, 1, null(), 10.0, null_mut(), 0, null_mut(), 0), PD_ERR_NULL);
            let empty = PdClipView { sample_count: 3, joint_count: 1, looping: 0, reserved: 0, root_position: null(), root_forward: null(), joint_position: null() };
            assert_eq!(pd_extract_clip(&block, 1, &empty, 10.0, null_mut(), 0, null_mut(), 0), PD_ERR_NULL);
            let huge = PdClipView { sample_count: u32::MAX, joint_count: u32::MAX, ..empty };
            let status = pd_extract_clip(&block, 1, &huge, 10.0, null_mut(), 0, null_mut(), 0);
            assert!(status == PD_ERR_LIMIT || status == PD_ERR_NULL, "{status}");

            let mut size = 0u64;
            assert_eq!(pd_database_image_size(5, 9, 10, 0, 0, &mut size), PD_ERR_BAD_ARG);
            assert_eq!(pd_database_image_size(5, 0, 10, 0, 0, null_mut()), PD_ERR_NULL);
            assert_eq!(pd_database_image_size(5, 0, 10, u64::MAX, 0, &mut size), PD_ERR_BAD_ARG);
            assert_eq!(pd_database_build(null(), null_mut(), 0, null_mut()), PD_ERR_NULL);
            let mut info = PdDatabaseInfo::default();
            assert_eq!(pd_database_validate(null(), 10, &mut info), PD_ERR_NULL);
            assert_eq!(pd_database_validate(null(), 0, &mut info), PD_ERR_INVALID_FORMAT);
            assert_eq!(pd_database_validate([0u8; 8].as_ptr(), 8, null_mut()), PD_ERR_NULL);
            assert_eq!(pd_database_read_row(null(), 0, 0, null_mut(), 0), PD_ERR_INVALID_FORMAT);
        }
    }
}

/// Which kernels this CPU can run: bit `code - 1` is set for each (1 scalar, 2 AVX2, 3 NEON).
///
/// # Safety
/// `out_mask` must point at one writable `u32`.
#[no_mangle]
pub unsafe extern "C" fn pd_available_kernels(out_mask: *mut u32) -> i32 {
    if out_mask.is_null() {
        return PD_ERR_NULL;
    }
    // SAFETY: non-null and the caller's.
    unsafe { *out_mask = search::available_kernels() };
    PD_OK
}

/// Builds a search index (`kind` 1 KD-tree, 2 VP-tree) over the rows of a database image into `out_index`, which must
/// be exactly `pd_index_size(kind, rows)` bytes and 4-byte aligned. `scratch` needs one value per row.
///
/// # Safety
/// `data` is `len` readable bytes, `out_index` is `out_len` writable bytes, `scratch` is `scratch_len` writable values.
#[no_mangle]
pub unsafe extern "C" fn pd_index_build(
    data: *const u8,
    len: usize,
    kind: u32,
    out_index: *mut u8,
    out_len: usize,
    scratch: *mut f32,
    scratch_len: usize,
) -> i32 {
    // SAFETY: forwarded from the caller's contract.
    let (image, out, scratch) = unsafe {
        match (borrow(data, len), borrow_mut(out_index, out_len), borrow_mut(scratch, scratch_len)) {
            (Ok(a), Ok(b), Ok(c)) => (a, b, c),
            (Err(code), _, _) | (_, Err(code), _) | (_, _, Err(code)) => return code,
        }
    };
    let info = match database::parse_structure(image) {
        Ok(info) => info,
        Err(code) => return code,
    };
    status(search::build_index(image, &info, kind, out, scratch))
}

/// The bytes an index of `kind` takes for `rows` rows.
///
/// # Safety
/// `out_size` must point at one writable `u64`.
#[no_mangle]
pub unsafe extern "C" fn pd_index_size(kind: u32, rows: u32, out_size: *mut u64) -> i32 {
    if out_size.is_null() {
        return PD_ERR_NULL;
    }
    match database::index_size(kind, rows as usize) {
        Some(size) => {
            // SAFETY: non-null and the caller's.
            unsafe { *out_size = size as u64 };
            PD_OK
        }
        None => PD_ERR_BAD_ARG,
    }
}

/// Finds the `k` rows nearest to the query among those the filter accepts. The image must already have been
/// validated by `pd_database_validate` (searching checks only the header and that the rows lie inside the buffer).
///
/// # Safety
/// `data` is `len` readable bytes. `request` points at a `PdSearchRequest` whose `query` is `query_len` readable
/// values and whose `out_rows` / `out_distance` are `k` writable values each. `out_stats` is one writable struct.
#[no_mangle]
pub unsafe extern "C" fn pd_database_search(data: *const u8, len: usize, request: *const PdSearchRequest, out_stats: *mut PdSearchStats) -> i32 {
    if request.is_null() || out_stats.is_null() {
        return PD_ERR_NULL;
    }
    // SAFETY: `request` is non-null and the caller's.
    let raw = unsafe { *request };
    // SAFETY: forwarded from the caller's contract.
    let (image, query, rows, distance) = unsafe {
        match (
            borrow(data, len),
            borrow(raw.query, raw.query_len as usize),
            borrow_mut(raw.out_rows, raw.k as usize),
            borrow_mut(raw.out_distance, raw.k as usize),
        ) {
            (Ok(a), Ok(b), Ok(c), Ok(d)) => (a, b, c, d),
            (Err(code), ..) | (_, Err(code), ..) | (_, _, Err(code), _) | (_, _, _, Err(code)) => return code,
        }
    };
    let info = match database::parse_structure(image) {
        Ok(info) => info,
        Err(code) => return code,
    };
    let wanted = Query { values: query, k: raw.k as usize, filter: Filter { require_all: raw.require_all, require_any: raw.require_any, forbid: raw.forbid } };
    match search::search(image, &info, &wanted, raw.backend, raw.kernel, rows, distance) {
        Ok(stats) => {
            // SAFETY: `out_stats` is non-null and the caller's.
            unsafe {
                *out_stats = PdSearchStats {
                    found: stats.found,
                    rows_evaluated: stats.rows_evaluated,
                    nodes_visited: stats.nodes_visited,
                    backend_used: stats.backend_used,
                    kernel_used: stats.kernel_used,
                    reserved: 0,
                }
            };
            PD_OK
        }
        Err(code) => code,
    }
}
