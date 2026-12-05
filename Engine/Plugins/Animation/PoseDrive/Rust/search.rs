// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//! Nearest-pose search over a cooked database: three exact backends and the distance kernels they share.
//!
//! * **Linear** scans every row with an early-out against the current k-th best.
//! * **KD-tree** and **VP-tree** are implicit trees over a permutation of the rows. The permutation (and the split
//!   dimension or radius of each node) is stored in the database image, so the choice made at build time is part of
//!   the file and loading never rebuilds anything.
//!
//! All three return the same answer: the `k` rows with the smallest squared distance to the query, ties broken by the
//! lower row number. A tree only skips rows that cannot be in that answer. Distances are computed by the same kernel
//! whatever the backend, so the answer does not depend on which one ran.
//!
//! Kernels: scalar everywhere, AVX2 + FMA on x86-64 (detected from CPUID at run time) and NEON on AArch64. The
//! f32 kernels run over the padded row (a multiple of 16 values, padding zero), the 8-bit kernels over the real
//! dimensions, and 16-bit rows are decoded into a scratch row first.
//!
//! Index layout (little endian, after the metadata section):
//! ```text
//!   KD-tree   perm: u32 * n, then split_dim: u8 * n        (node of range [lo, hi) is at mid = (lo + hi) / 2)
//!   VP-tree   perm: u32 * n, then radius: f32 * n          (vantage point of [lo, hi) is perm[lo], radius at lo)
//! ```
//! A range of at most `LEAF` rows is a leaf and is scanned whole.

use crate::database::{self, Info, INDEX_KD_TREE, INDEX_NONE, INDEX_VP_TREE, QUANT_F16, QUANT_F32, QUANT_U8, SAMPLE_ENTRY_BYTES};
use crate::extract::MAX_DIMENSIONS;
use crate::math::sqrt_f32;
use crate::quant::f16_bits_to_f32;
use crate::{PD_ERR_BAD_ARG, PD_ERR_CAPACITY, PD_ERR_INVALID_FORMAT, PD_ERR_NON_FINITE};
use core::sync::atomic::{AtomicU8, Ordering};

/// The most neighbours one search returns.
pub const MAX_K: usize = 64;
/// Ranges of at most this many rows are scanned instead of split.
pub const LEAF: usize = 8;

/// Backend request values (`0` takes whatever index the file carries).
pub const BACKEND_AUTO: u32 = 0;
pub const BACKEND_LINEAR: u32 = 1;
pub const BACKEND_KD_TREE: u32 = 2;
pub const BACKEND_VP_TREE: u32 = 3;

/// Kernel request values (`0` takes the best the CPU has).
pub const KERNEL_AUTO: u32 = 0;
pub const KERNEL_SCALAR: u32 = 1;
pub const KERNEL_AVX2: u32 = 2;
pub const KERNEL_NEON: u32 = 3;

type Buf = [f32; MAX_DIMENSIONS];

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Kernel {
    Scalar,
    Avx2,
    Neon,
}

impl Kernel {
    pub fn code(self) -> u32 {
        match self {
            Kernel::Scalar => KERNEL_SCALAR,
            Kernel::Avx2 => KERNEL_AVX2,
            Kernel::Neon => KERNEL_NEON,
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// CPU detection
// ---------------------------------------------------------------------------------------------------------------

#[cfg(target_arch = "x86_64")]
fn x86_has_avx2_fma() -> bool {
    use core::arch::x86_64::{__cpuid, __cpuid_count};
    // CPUID exists on every x86-64 CPU.
    let (max_leaf, leaf1) = (__cpuid(0).eax, __cpuid(1));
    let osxsave = leaf1.ecx & (1 << 27) != 0;
    let avx = leaf1.ecx & (1 << 28) != 0;
    let fma = leaf1.ecx & (1 << 12) != 0;
    if max_leaf < 7 || !(osxsave && avx && fma) {
        return false;
    }
    let low: u32;
    // SAFETY: OSXSAVE is set, so XGETBV is available; register 0 holds the enabled state components.
    unsafe {
        core::arch::asm!("xgetbv", in("ecx") 0u32, out("eax") low, out("edx") _, options(nomem, nostack, preserves_flags));
    }
    // The OS saves the XMM and YMM registers.
    if low & 0b110 != 0b110 {
        return false;
    }
    // Leaf 7 is within the maximum leaf checked above.
    let leaf7 = __cpuid_count(7, 0);
    leaf7.ebx & (1 << 5) != 0
}

/// F16C converts half floats in hardware; CPUID leaf 1, ECX bit 29. Only asked once AVX2 is known to be usable.
#[cfg(target_arch = "x86_64")]
fn x86_has_f16c() -> bool {
    core::arch::x86_64::__cpuid(1).ecx & (1 << 29) != 0
}

/// Whether the best kernel can read half-float rows directly (otherwise they are decoded into a scratch row first).
pub fn f16_in_kernel() -> bool {
    #[cfg(target_arch = "x86_64")]
    {
        return best_kernel() == Kernel::Avx2 && x86_has_f16c();
    }
    #[allow(unreachable_code)]
    false
}

static KERNEL_CACHE: AtomicU8 = AtomicU8::new(0);

/// The best kernel this CPU runs.
pub fn best_kernel() -> Kernel {
    match KERNEL_CACHE.load(Ordering::Relaxed) {
        1 => return Kernel::Scalar,
        2 => return Kernel::Avx2,
        3 => return Kernel::Neon,
        _ => {}
    }
    #[allow(unused_mut, unused_assignments)]
    let mut best = Kernel::Scalar;
    #[cfg(target_arch = "x86_64")]
    {
        if x86_has_avx2_fma() {
            best = Kernel::Avx2;
        }
    }
    #[cfg(target_arch = "aarch64")]
    {
        best = Kernel::Neon;
    }
    KERNEL_CACHE.store(best.code() as u8, Ordering::Relaxed);
    best
}

/// Bit `code - 1` is set for every kernel code this CPU can run.
pub fn available_kernels() -> u32 {
    let mut mask = 1u32; // scalar
    match best_kernel() {
        Kernel::Avx2 => mask |= 1 << (KERNEL_AVX2 - 1),
        Kernel::Neon => mask |= 1 << (KERNEL_NEON - 1),
        Kernel::Scalar => {}
    }
    mask
}

fn resolve_kernel(request: u32) -> Result<Kernel, i32> {
    match request {
        KERNEL_AUTO => Ok(best_kernel()),
        KERNEL_SCALAR => Ok(Kernel::Scalar),
        KERNEL_AVX2 | KERNEL_NEON => {
            let kernel = if request == KERNEL_AVX2 { Kernel::Avx2 } else { Kernel::Neon };
            if best_kernel() == kernel {
                Ok(kernel)
            } else {
                Err(PD_ERR_BAD_ARG)
            }
        }
        _ => Err(PD_ERR_BAD_ARG),
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Distance kernels. `bound` lets a kernel stop early: once the running sum passes it the row cannot be a candidate,
// and the partial sum returned is above `bound`. Pass infinity for the full distance.
// ---------------------------------------------------------------------------------------------------------------

/// # Safety
/// `query` and `row` must be readable for `n` f32 values.
unsafe fn f32_scalar(query: *const f32, row: *const u8, n: usize, bound: f32) -> f32 {
    let mut lanes = [0.0f32; 8];
    let mut i = 0;
    while i < n {
        let mut lane = 0;
        while lane < 8 && i + lane < n {
            // SAFETY: in range by the loop condition; rows may be unaligned.
            let (a, b) = unsafe { (query.add(i + lane).read(), (row as *const f32).add(i + lane).read_unaligned()) };
            let d = a - b;
            lanes[lane] += d * d;
            lane += 1;
        }
        i += 8;
        if i % 32 == 0 && i < n {
            let sum: f32 = lanes.iter().sum();
            if sum > bound {
                return sum;
            }
        }
    }
    lanes.iter().sum()
}

/// # Safety
/// `query` is readable for `n` f32 values and `row` for `n` bytes; `qmin` and `qstep` for `n` values.
unsafe fn u8_scalar(query: *const f32, row: *const u8, n: usize, qmin: *const f32, qstep: *const f32, bound: f32) -> f32 {
    let mut sum = 0.0f32;
    let mut i = 0;
    while i < n {
        // SAFETY: in range by the loop condition.
        let (q, byte, lo, step) = unsafe { (query.add(i).read(), row.add(i).read(), qmin.add(i).read(), qstep.add(i).read()) };
        let d = q - (lo + byte as f32 * step);
        sum += d * d;
        i += 1;
        if i % 32 == 0 && i < n && sum > bound {
            return sum;
        }
    }
    sum
}

#[cfg(target_arch = "x86_64")]
mod avx2 {
    // The functions here are `unsafe fn` with the whole contract in their docs; their bodies are pointer arithmetic and
    // intrinsics all under that contract, so a block around every line would add noise and no information.
    #![allow(unsafe_op_in_unsafe_fn)]
    use core::arch::x86_64::*;

    #[inline]
    #[target_feature(enable = "avx2,fma")]
    unsafe fn hsum(v: __m256) -> f32 {
        let high = _mm256_extractf128_ps::<1>(v);
        let low = _mm256_castps256_ps128(v);
        let sum = _mm_add_ps(low, high);
        let shuffled = _mm_movehl_ps(sum, sum);
        let sum = _mm_add_ps(sum, shuffled);
        let shuffled = _mm_shuffle_ps::<0b01>(sum, sum);
        _mm_cvtss_f32(_mm_add_ss(sum, shuffled))
    }

    /// # Safety
    /// AVX2 and FMA must be available; `n` is a multiple of 16; the pointers are readable for `n` f32 values.
    #[target_feature(enable = "avx2,fma")]
    pub unsafe fn f32_distance(query: *const f32, row: *const u8, n: usize, bound: f32) -> f32 {
        let row = row as *const f32;
        let mut a0 = _mm256_setzero_ps();
        let mut a1 = _mm256_setzero_ps();
        let mut i = 0;
        while i < n {
            let d0 = _mm256_sub_ps(_mm256_loadu_ps(query.add(i)), _mm256_loadu_ps(row.add(i)));
            let d1 = _mm256_sub_ps(_mm256_loadu_ps(query.add(i + 8)), _mm256_loadu_ps(row.add(i + 8)));
            a0 = _mm256_fmadd_ps(d0, d0, a0);
            a1 = _mm256_fmadd_ps(d1, d1, a1);
            i += 16;
            if i % 32 == 0 && i < n {
                let sum = hsum(_mm256_add_ps(a0, a1));
                if sum > bound {
                    return sum;
                }
            }
        }
        hsum(_mm256_add_ps(a0, a1))
    }

    /// # Safety
    /// AVX2, FMA and F16C must be available; `n` is a multiple of 16; `query` is readable for `n` f32 values and `row`
    /// for `n` half floats (rows may be unaligned).
    #[target_feature(enable = "avx2,fma,f16c")]
    pub unsafe fn f16_distance(query: *const f32, row: *const u8, n: usize, bound: f32) -> f32 {
        let mut a0 = _mm256_setzero_ps();
        let mut a1 = _mm256_setzero_ps();
        let mut i = 0;
        while i < n {
            let h0 = _mm_loadu_si128(row.add(i * 2) as *const __m128i);
            let h1 = _mm_loadu_si128(row.add(i * 2 + 16) as *const __m128i);
            let d0 = _mm256_sub_ps(_mm256_loadu_ps(query.add(i)), _mm256_cvtph_ps(h0));
            let d1 = _mm256_sub_ps(_mm256_loadu_ps(query.add(i + 8)), _mm256_cvtph_ps(h1));
            a0 = _mm256_fmadd_ps(d0, d0, a0);
            a1 = _mm256_fmadd_ps(d1, d1, a1);
            i += 16;
            if i % 32 == 0 && i < n {
                let sum = hsum(_mm256_add_ps(a0, a1));
                if sum > bound {
                    return sum;
                }
            }
        }
        hsum(_mm256_add_ps(a0, a1))
    }

    /// # Safety
    /// AVX2 and FMA must be available; `query`, `qmin`, `qstep` are readable for `n` f32 values, `row` for `n` bytes.
    #[target_feature(enable = "avx2,fma")]
    pub unsafe fn u8_distance(query: *const f32, row: *const u8, n: usize, qmin: *const f32, qstep: *const f32, bound: f32) -> f32 {
        let mut acc = _mm256_setzero_ps();
        let mut i = 0;
        while i + 8 <= n {
            let bytes = _mm_loadl_epi64(row.add(i) as *const __m128i);
            let values = _mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(bytes));
            let decoded = _mm256_fmadd_ps(values, _mm256_loadu_ps(qstep.add(i)), _mm256_loadu_ps(qmin.add(i)));
            let d = _mm256_sub_ps(_mm256_loadu_ps(query.add(i)), decoded);
            acc = _mm256_fmadd_ps(d, d, acc);
            i += 8;
            if i % 32 == 0 && i < n {
                let sum = hsum(acc);
                if sum > bound {
                    return sum;
                }
            }
        }
        let mut sum = hsum(acc);
        while i < n {
            let d = query.add(i).read() - (qmin.add(i).read() + row.add(i).read() as f32 * qstep.add(i).read());
            sum += d * d;
            i += 1;
        }
        sum
    }
}

#[cfg(target_arch = "aarch64")]
mod neon {
    // See the note on the `avx2` module.
    #![allow(unsafe_op_in_unsafe_fn)]
    use core::arch::aarch64::*;

    /// # Safety
    /// `n` is a multiple of 16; the pointers are readable for `n` f32 values.
    pub unsafe fn f32_distance(query: *const f32, row: *const u8, n: usize, bound: f32) -> f32 {
        let row = row as *const f32;
        let mut a0 = vdupq_n_f32(0.0);
        let mut a1 = vdupq_n_f32(0.0);
        let mut a2 = vdupq_n_f32(0.0);
        let mut a3 = vdupq_n_f32(0.0);
        let mut i = 0;
        while i < n {
            let d0 = vsubq_f32(vld1q_f32(query.add(i)), vld1q_f32(row.add(i)));
            let d1 = vsubq_f32(vld1q_f32(query.add(i + 4)), vld1q_f32(row.add(i + 4)));
            let d2 = vsubq_f32(vld1q_f32(query.add(i + 8)), vld1q_f32(row.add(i + 8)));
            let d3 = vsubq_f32(vld1q_f32(query.add(i + 12)), vld1q_f32(row.add(i + 12)));
            a0 = vfmaq_f32(a0, d0, d0);
            a1 = vfmaq_f32(a1, d1, d1);
            a2 = vfmaq_f32(a2, d2, d2);
            a3 = vfmaq_f32(a3, d3, d3);
            i += 16;
            if i % 32 == 0 && i < n {
                let sum = vaddvq_f32(vaddq_f32(vaddq_f32(a0, a1), vaddq_f32(a2, a3)));
                if sum > bound {
                    return sum;
                }
            }
        }
        vaddvq_f32(vaddq_f32(vaddq_f32(a0, a1), vaddq_f32(a2, a3)))
    }

    /// # Safety
    /// `query`, `qmin`, `qstep` are readable for `n` f32 values, `row` for `n` bytes.
    pub unsafe fn u8_distance(query: *const f32, row: *const u8, n: usize, qmin: *const f32, qstep: *const f32, bound: f32) -> f32 {
        let mut acc0 = vdupq_n_f32(0.0);
        let mut acc1 = vdupq_n_f32(0.0);
        let mut i = 0;
        while i + 8 <= n {
            let widened = vmovl_u8(vld1_u8(row.add(i)));
            let low = vcvtq_f32_u32(vmovl_u16(vget_low_u16(widened)));
            let high = vcvtq_f32_u32(vmovl_u16(vget_high_u16(widened)));
            let decoded0 = vfmaq_f32(vld1q_f32(qmin.add(i)), low, vld1q_f32(qstep.add(i)));
            let decoded1 = vfmaq_f32(vld1q_f32(qmin.add(i + 4)), high, vld1q_f32(qstep.add(i + 4)));
            let d0 = vsubq_f32(vld1q_f32(query.add(i)), decoded0);
            let d1 = vsubq_f32(vld1q_f32(query.add(i + 4)), decoded1);
            acc0 = vfmaq_f32(acc0, d0, d0);
            acc1 = vfmaq_f32(acc1, d1, d1);
            i += 8;
            if i % 32 == 0 && i < n {
                let sum = vaddvq_f32(vaddq_f32(acc0, acc1));
                if sum > bound {
                    return sum;
                }
            }
        }
        let mut sum = vaddvq_f32(vaddq_f32(acc0, acc1));
        while i < n {
            let d = query.add(i).read() - (qmin.add(i).read() + row.add(i).read() as f32 * qstep.add(i).read());
            sum += d * d;
            i += 1;
        }
        sum
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Row access
// ---------------------------------------------------------------------------------------------------------------

fn get_u32(data: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([data[at], data[at + 1], data[at + 2], data[at + 3]])
}

/// The rows of one image, with the pieces a distance needs resolved once.
struct Source<'a> {
    data: &'a [u8],
    info: Info,
    dims: usize,
    stride: usize,
    kernel: Kernel,
    f16c: bool,
    qmin: Buf,
    qstep: Buf,
}

impl<'a> Source<'a> {
    /// Fails unless the whole feature section lies inside `data`, which is what makes the raw reads below sound.
    fn new(data: &'a [u8], info: Info, kernel: Kernel) -> Result<Self, i32> {
        let element = match info.quantization {
            QUANT_F32 => 4usize,
            QUANT_F16 => 2,
            QUANT_U8 => 1,
            _ => return Err(PD_ERR_INVALID_FORMAT),
        };
        let dims = info.dims as usize;
        let stride = info.stride as usize;
        let end = (info.feature_offset as usize)
            .checked_add((info.sample_count as usize).checked_mul(stride).and_then(|v| v.checked_mul(element)).ok_or(PD_ERR_INVALID_FORMAT)?)
            .ok_or(PD_ERR_INVALID_FORMAT)?;
        if dims == 0 || dims > MAX_DIMENSIONS || stride < dims || stride > MAX_DIMENSIONS || end > data.len() {
            return Err(PD_ERR_INVALID_FORMAT);
        }
        let mut qmin = [0.0f32; MAX_DIMENSIONS];
        let mut qstep = [0.0f32; MAX_DIMENSIONS];
        if info.quantization == QUANT_U8 {
            for d in 0..dims {
                let entry = database::dim_entry(data, &info, d)?;
                qmin[d] = entry.q_min;
                qstep[d] = entry.q_step;
            }
        }
        Ok(Source { data, info, dims, stride, kernel, f16c: kernel == Kernel::Avx2 && f16_in_kernel(), qmin, qstep })
    }

    fn element(&self) -> usize {
        match self.info.quantization {
            QUANT_F32 => 4,
            QUANT_F16 => 2,
            _ => 1,
        }
    }

    fn row_offset(&self, row: u32) -> usize {
        self.info.feature_offset as usize + row as usize * self.stride * self.element()
    }

    /// One feature value of one row, decoded.
    fn value(&self, row: u32, dim: usize) -> f32 {
        let at = self.row_offset(row) + dim * self.element();
        match self.info.quantization {
            QUANT_F32 => f32::from_bits(get_u32(self.data, at)),
            QUANT_F16 => f16_bits_to_f32(u16::from_le_bytes([self.data[at], self.data[at + 1]])),
            _ => self.qmin[dim] + self.data[at] as f32 * self.qstep[dim],
        }
    }

    /// The row decoded into `out` (`dims` values, the rest up to `stride` zero).
    fn decode(&self, row: u32, out: &mut Buf) {
        for d in 0..self.dims {
            out[d] = self.value(row, d);
        }
        for slot in out[self.dims..self.stride].iter_mut() {
            *slot = 0.0;
        }
    }

    /// Squared distance from `query` (padded with zeros to `stride`) to `row`; may stop early past `bound`.
    #[inline(always)]
    fn distance(&self, query: &Buf, row: u32, bound: f32, scratch: &mut Buf) -> f32 {
        let at = self.row_offset(row);
        match self.info.quantization {
            QUANT_F32 => {
                // SAFETY: `new` checked that every row lies inside `data`; `row` is below the sample count at the
                // call sites; `query` holds `stride` values.
                let pointer = unsafe { self.data.as_ptr().add(at) };
                match self.kernel {
                    #[cfg(target_arch = "x86_64")]
                    Kernel::Avx2 => unsafe { avx2::f32_distance(query.as_ptr(), pointer, self.stride, bound) },
                    #[cfg(target_arch = "aarch64")]
                    Kernel::Neon => unsafe { neon::f32_distance(query.as_ptr(), pointer, self.stride, bound) },
                    _ => unsafe { f32_scalar(query.as_ptr(), pointer, self.stride, bound) },
                }
            }
            QUANT_U8 => {
                // SAFETY: as above; `qmin` and `qstep` hold `MAX_DIMENSIONS` values.
                let pointer = unsafe { self.data.as_ptr().add(at) };
                match self.kernel {
                    #[cfg(target_arch = "x86_64")]
                    Kernel::Avx2 => unsafe { avx2::u8_distance(query.as_ptr(), pointer, self.dims, self.qmin.as_ptr(), self.qstep.as_ptr(), bound) },
                    #[cfg(target_arch = "aarch64")]
                    Kernel::Neon => unsafe { neon::u8_distance(query.as_ptr(), pointer, self.dims, self.qmin.as_ptr(), self.qstep.as_ptr(), bound) },
                    _ => unsafe { u8_scalar(query.as_ptr(), pointer, self.dims, self.qmin.as_ptr(), self.qstep.as_ptr(), bound) },
                }
            }
            _ if self.f16c => {
                #[cfg(target_arch = "x86_64")]
                {
                    // SAFETY: `new` checked the row lies inside `data`; `f16c` is only set when the CPU has F16C
                    // with AVX2 and FMA; `stride` is a multiple of 16 and `query` holds `stride` values.
                    let pointer = unsafe { self.data.as_ptr().add(at) };
                    return unsafe { avx2::f16_distance(query.as_ptr(), pointer, self.stride, bound) };
                }
                #[allow(unreachable_code)]
                {
                    unreachable!("f16c is only set on x86-64")
                }
            }
            _ => {
                self.decode(row, scratch);
                // SAFETY: `scratch` holds `stride` values.
                let pointer = scratch.as_ptr() as *const u8;
                match self.kernel {
                    #[cfg(target_arch = "x86_64")]
                    Kernel::Avx2 => unsafe { avx2::f32_distance(query.as_ptr(), pointer, self.stride, bound) },
                    #[cfg(target_arch = "aarch64")]
                    Kernel::Neon => unsafe { neon::f32_distance(query.as_ptr(), pointer, self.stride, bound) },
                    _ => unsafe { f32_scalar(query.as_ptr(), pointer, self.stride, bound) },
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Result set
// ---------------------------------------------------------------------------------------------------------------

struct TopK {
    k: usize,
    count: usize,
    rows: [u32; MAX_K],
    distance: [f32; MAX_K],
}

impl TopK {
    fn new(k: usize) -> Self {
        TopK { k, count: 0, rows: [0; MAX_K], distance: [0.0; MAX_K] }
    }

    /// The distance a candidate must not exceed to still be able to enter the set.
    fn worst(&self) -> f32 {
        if self.count == self.k {
            self.distance[self.k - 1]
        } else {
            f32::INFINITY
        }
    }

    fn offer(&mut self, row: u32, distance: f32) {
        if self.count == self.k {
            let last = self.k - 1;
            if !(distance < self.distance[last] || (distance == self.distance[last] && row < self.rows[last])) {
                return;
            }
        } else {
            self.count += 1;
        }
        let mut at = self.count - 1;
        while at > 0 && (self.distance[at - 1] > distance || (self.distance[at - 1] == distance && self.rows[at - 1] > row)) {
            self.rows[at] = self.rows[at - 1];
            self.distance[at] = self.distance[at - 1];
            at -= 1;
        }
        self.rows[at] = row;
        self.distance[at] = distance;
    }
}

/// What a search did, for benchmarks and explanations.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Stats {
    pub found: u32,
    pub rows_evaluated: u32,
    pub nodes_visited: u32,
    pub backend_used: u32,
    pub kernel_used: u32,
}

/// Which rows a search may return, by tag mask: all of `require_all`, at least one of `require_any` (when non-zero),
/// none of `forbid`.
#[derive(Clone, Copy, Debug, Default)]
pub struct Filter {
    pub require_all: u32,
    pub require_any: u32,
    pub forbid: u32,
}

impl Filter {
    fn accepts(&self, tags: u32) -> bool {
        tags & self.require_all == self.require_all && (self.require_any == 0 || tags & self.require_any != 0) && tags & self.forbid == 0
    }
}

struct Search<'a, 'b> {
    source: &'b Source<'a>,
    query: &'b Buf,
    filter: Filter,
    top: TopK,
    scratch: Buf,
    evaluated: u32,
    nodes: u32,
}

impl<'a, 'b> Search<'a, 'b> {
    fn tags_of(&self, row: u32) -> u32 {
        get_u32(self.source.data, self.source.info.sample_offset as usize + row as usize * SAMPLE_ENTRY_BYTES + 4)
    }

    fn consider(&mut self, row: u32) {
        if row >= self.source.info.sample_count || !self.filter.accepts(self.tags_of(row)) {
            return;
        }
        let bound = self.top.worst();
        let distance = self.source.distance(self.query, row, bound, &mut self.scratch);
        self.evaluated += 1;
        self.top.offer(row, distance);
    }

    fn linear(&mut self) {
        let trivial = self.filter.require_all == 0 && self.filter.require_any == 0 && self.filter.forbid == 0;
        let tags_at = self.source.info.sample_offset as usize + 4;
        let mut bound = f32::INFINITY;
        for row in 0..self.source.info.sample_count {
            if !trivial && !self.filter.accepts(get_u32(self.source.data, tags_at + row as usize * SAMPLE_ENTRY_BYTES)) {
                continue;
            }
            let distance = self.source.distance(self.query, row, bound, &mut self.scratch);
            self.evaluated += 1;
            if distance <= bound {
                self.top.offer(row, distance);
                bound = self.top.worst();
            }
        }
    }

    fn perm(&self, i: usize) -> u32 {
        get_u32(self.source.data, self.source.info.index_offset as usize + i * 4)
    }

    fn kd(&mut self, lo: usize, hi: usize) {
        if hi - lo <= LEAF {
            for i in lo..hi {
                self.consider(self.perm(i));
            }
            return;
        }
        let n = self.source.info.sample_count as usize;
        let mid = (lo + hi) / 2;
        let row = self.perm(mid);
        self.nodes += 1;
        self.consider(row);
        let dim = self.source.data[self.source.info.index_offset as usize + 4 * n + mid] as usize;
        if dim >= self.source.dims || row >= self.source.info.sample_count {
            return;
        }
        let diff = self.query[dim] - self.source.value(row, dim);
        if diff <= 0.0 {
            self.kd(lo, mid);
            if diff * diff <= self.top.worst() {
                self.kd(mid + 1, hi);
            }
        } else {
            self.kd(mid + 1, hi);
            if diff * diff <= self.top.worst() {
                self.kd(lo, mid);
            }
        }
    }

    /// The distance (not squared) a candidate must be within to still enter the set; infinite until the set is full.
    fn tau(&self) -> f32 {
        let worst = self.top.worst();
        if worst.is_finite() {
            sqrt_f32(worst)
        } else {
            f32::INFINITY
        }
    }

    fn vp(&mut self, lo: usize, hi: usize) {
        if hi - lo <= LEAF {
            for i in lo..hi {
                self.consider(self.perm(i));
            }
            return;
        }
        let n = self.source.info.sample_count as usize;
        let vantage = self.perm(lo);
        if vantage >= self.source.info.sample_count {
            return;
        }
        self.nodes += 1;
        // The vantage point is a candidate like any other, and its true distance steers the descent.
        let squared = self.source.distance(self.query, vantage, f32::INFINITY, &mut self.scratch);
        if self.filter.accepts(self.tags_of(vantage)) {
            self.evaluated += 1;
            self.top.offer(vantage, squared);
        }
        let to_vantage = sqrt_f32(squared);
        let radius = f32::from_bits(get_u32(self.source.data, self.source.info.index_offset as usize + 4 * n + 4 * lo));
        let split = (lo + 1 + hi) / 2;
        // Rounding in the distances is far below this slack, so a row that belongs in the answer is never skipped.
        let slack = |tau: f32| tau * (1.0 + 1.0e-4) + 1.0e-6;
        if to_vantage < radius {
            self.vp(lo + 1, split);
            if radius - to_vantage <= slack(self.tau()) {
                self.vp(split, hi);
            }
        } else {
            self.vp(split, hi);
            if to_vantage - radius <= slack(self.tau()) {
                self.vp(lo + 1, split);
            }
        }
    }
}

/// A search request in the crate's own types.
pub struct Query<'a> {
    /// `dims` values in the database's normalized, weighted space.
    pub values: &'a [f32],
    pub k: usize,
    pub filter: Filter,
}

/// Runs a search over a structurally valid image. `out_rows` and `out_distance` receive up to `k` results, best first;
/// the squared distances are in the database's normalized space.
pub fn search(
    data: &[u8],
    info: &Info,
    query: &Query,
    backend: u32,
    kernel: u32,
    out_rows: &mut [u32],
    out_distance: &mut [f32],
) -> Result<Stats, i32> {
    let dims = info.dims as usize;
    if query.values.len() != dims || query.k == 0 || query.k > MAX_K || out_rows.len() < query.k || out_distance.len() < query.k {
        return Err(PD_ERR_BAD_ARG);
    }
    if query.values.iter().any(|v| !v.is_finite()) {
        return Err(PD_ERR_NON_FINITE);
    }
    let kernel = resolve_kernel(kernel)?;
    let chosen = match backend {
        BACKEND_AUTO => match info.index_kind {
            INDEX_KD_TREE => BACKEND_KD_TREE,
            INDEX_VP_TREE => BACKEND_VP_TREE,
            _ => BACKEND_LINEAR,
        },
        BACKEND_LINEAR => BACKEND_LINEAR,
        BACKEND_KD_TREE if info.index_kind == INDEX_KD_TREE => BACKEND_KD_TREE,
        BACKEND_VP_TREE if info.index_kind == INDEX_VP_TREE => BACKEND_VP_TREE,
        _ => return Err(PD_ERR_BAD_ARG),
    };
    let source = Source::new(data, *info, kernel)?;
    if chosen != BACKEND_LINEAR && (info.index_offset as usize + info.index_bytes as usize > data.len() || info.index_bytes == 0) {
        return Err(PD_ERR_INVALID_FORMAT);
    }
    let mut padded: Buf = [0.0; MAX_DIMENSIONS];
    padded[..dims].copy_from_slice(query.values);
    let mut run = Search { source: &source, query: &padded, filter: query.filter, top: TopK::new(query.k), scratch: [0.0; MAX_DIMENSIONS], evaluated: 0, nodes: 0 };
    let n = info.sample_count as usize;
    match chosen {
        BACKEND_KD_TREE => run.kd(0, n),
        BACKEND_VP_TREE => run.vp(0, n),
        _ => run.linear(),
    }
    let found = run.top.count;
    out_rows[..found].copy_from_slice(&run.top.rows[..found]);
    out_distance[..found].copy_from_slice(&run.top.distance[..found]);
    Ok(Stats { found: found as u32, rows_evaluated: run.evaluated, nodes_visited: run.nodes, backend_used: chosen, kernel_used: source.kernel.code() })
}

// ---------------------------------------------------------------------------------------------------------------
// Index construction
// ---------------------------------------------------------------------------------------------------------------

/// Rearranges `perm[lo..hi]` so that `perm[nth]` holds the element that would be there if the range were sorted by
/// `(key, row)`, with smaller elements before it and larger after. The pair makes the order total, so it terminates.
fn select(perm: &mut [u32], mut lo: usize, mut hi: usize, nth: usize, key: &dyn Fn(u32) -> f32) {
    let less = |a: u32, b: u32| {
        let (ka, kb) = (key(a), key(b));
        ka < kb || (ka == kb && a < b)
    };
    while hi - lo > 1 {
        let mid = lo + (hi - lo) / 2;
        let (a, b, c) = (perm[lo], perm[mid], perm[hi - 1]);
        let pivot = if less(a, b) {
            if less(b, c) { b } else if less(a, c) { c } else { a }
        } else if less(a, c) {
            a
        } else if less(b, c) {
            c
        } else {
            b
        };
        let mut i = lo as isize;
        let mut j = hi as isize - 1;
        while i <= j {
            while less(perm[i as usize], pivot) {
                i += 1;
            }
            while less(pivot, perm[j as usize]) {
                j -= 1;
            }
            if i <= j {
                perm.swap(i as usize, j as usize);
                i += 1;
                j -= 1;
            }
        }
        if (nth as isize) <= j {
            hi = (j + 1) as usize;
        } else if (nth as isize) >= i {
            lo = i as usize;
        } else {
            return;
        }
    }
}

fn put_u32(out: &mut [u8], at: usize, value: u32) {
    out[at..at + 4].copy_from_slice(&value.to_le_bytes());
}

/// Builds a KD-tree or VP-tree over the rows of `data` into `out` (exactly `index_size(kind, n)` bytes, 4-byte
/// aligned). `scratch` needs `n` values. Deterministic: the same rows always give the same bytes.
pub fn build_index(data: &[u8], info: &Info, kind: u32, out: &mut [u8], scratch: &mut [f32]) -> Result<(), i32> {
    let n = info.sample_count as usize;
    let size = database::index_size(kind, n).ok_or(PD_ERR_BAD_ARG)?;
    if kind == INDEX_NONE || out.len() != size || scratch.len() < n {
        return Err(PD_ERR_BAD_ARG);
    }
    let source = Source::new(data, *info, resolve_kernel(KERNEL_AUTO)?)?;
    for byte in out.iter_mut() {
        *byte = 0;
    }
    let (perm_bytes, node_bytes) = out.split_at_mut(4 * n);
    // SAFETY: every bit pattern is a valid u32.
    let (prefix, perm, _) = unsafe { perm_bytes.align_to_mut::<u32>() };
    if !prefix.is_empty() || perm.len() != n {
        return Err(crate::PD_ERR_MISALIGNED);
    }
    for (i, slot) in perm.iter_mut().enumerate() {
        *slot = i as u32;
    }
    // Ranges still to split; the depth is logarithmic, so a small fixed stack is enough.
    let mut stack = [(0usize, 0usize); 128];
    let mut top = 1;
    stack[0] = (0, n);
    let mut padded: Buf = [0.0; MAX_DIMENSIONS];
    let mut decoded: Buf = [0.0; MAX_DIMENSIONS];
    while top > 0 {
        top -= 1;
        let (lo, hi) = stack[top];
        if hi - lo <= LEAF {
            continue;
        }
        if top + 2 > stack.len() {
            return Err(PD_ERR_CAPACITY);
        }
        if kind == INDEX_KD_TREE {
            let mid = (lo + hi) / 2;
            // Split along the dimension with the widest spread in this range.
            let mut best_dim = 0usize;
            let mut best_spread = -1.0f32;
            for d in 0..source.dims {
                let (mut low, mut high) = (f32::INFINITY, f32::NEG_INFINITY);
                for &row in &perm[lo..hi] {
                    let value = source.value(row, d);
                    low = low.min(value);
                    high = high.max(value);
                }
                if high - low > best_spread {
                    best_spread = high - low;
                    best_dim = d;
                }
            }
            select(perm, lo, hi, mid, &|row| source.value(row, best_dim));
            node_bytes[mid] = best_dim as u8;
            stack[top] = (lo, mid);
            stack[top + 1] = (mid + 1, hi);
        } else {
            // Vantage point: a deterministic pseudo-random row of the range, moved to the front.
            let hash = (lo as u64).wrapping_mul(0x9E37_79B9_7F4A_7C15) ^ (hi as u64).wrapping_mul(0xC2B2_AE3D_27D4_EB4F);
            let pick = lo + ((hash >> 17) as usize) % (hi - lo);
            perm.swap(lo, pick);
            source.decode(perm[lo], &mut padded);
            for &row in &perm[lo + 1..hi] {
                let squared = source.distance(&padded, row, f32::INFINITY, &mut decoded);
                scratch[row as usize] = sqrt_f32(squared);
            }
            let split = (lo + 1 + hi) / 2;
            select(perm, lo + 1, hi, split, &|row| scratch[row as usize]);
            put_u32(node_bytes, 4 * lo, scratch[perm[split] as usize].to_bits());
            stack[top] = (lo + 1, split);
            stack[top + 1] = (split, hi);
        }
        top += 2;
    }
    Ok(())
}

/// Checks the index section of a structurally valid image: every row number and split dimension is in range and every
/// radius is finite. (That the row numbers are all different is checked by the C++ loader, which has the memory for
/// it; a repeated number can only make a search return the wrong rows, never read out of range.)
pub fn validate_index(data: &[u8], info: &Info) -> Result<(), i32> {
    if info.index_kind == INDEX_NONE {
        return Ok(());
    }
    let n = info.sample_count as usize;
    let base = info.index_offset as usize;
    if base + 4 * n > data.len() {
        return Err(PD_ERR_INVALID_FORMAT);
    }
    for i in 0..n {
        if get_u32(data, base + 4 * i) as usize >= n {
            return Err(PD_ERR_INVALID_FORMAT);
        }
    }
    for i in 0..n {
        let ok = if info.index_kind == INDEX_KD_TREE {
            (data[base + 4 * n + i] as usize) < info.dims as usize
        } else {
            let radius = f32::from_bits(get_u32(data, base + 4 * n + 4 * i));
            radius.is_finite() && radius >= 0.0
        };
        if !ok {
            return Err(PD_ERR_INVALID_FORMAT);
        }
    }
    // The padding after the arrays is zero.
    let used = if info.index_kind == INDEX_KD_TREE { 5 * n } else { 8 * n };
    if data[base + used..base + info.index_bytes as usize].iter().any(|b| *b != 0) {
        return Err(PD_ERR_INVALID_FORMAT);
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::database::{build, image_size, read_row, validate, BuildInput};
    use std::vec;
    use std::vec::Vec;

    struct Rng(u64);
    impl Rng {
        fn next(&mut self) -> u64 {
            self.0 ^= self.0 << 13;
            self.0 ^= self.0 >> 7;
            self.0 ^= self.0 << 17;
            self.0
        }
        fn unit(&mut self) -> f32 {
            (self.next() >> 40) as f32 / (1u64 << 24) as f32
        }
    }

    #[derive(Clone, Copy, PartialEq, Debug)]
    enum Shape {
        Uniform,
        /// Many exact duplicates, so ties are everywhere.
        Duplicates,
        /// Tight clusters far apart.
        Clusters,
    }

    fn features(rows: usize, dims: usize, shape: Shape, seed: u64) -> Vec<f32> {
        let mut rng = Rng(seed | 1);
        let mut out = Vec::with_capacity(rows * dims);
        for row in 0..rows {
            for d in 0..dims {
                out.push(match shape {
                    Shape::Uniform => rng.unit() * 4.0 - 2.0 + if d == 0 { 0.0 } else { 0.0 },
                    Shape::Duplicates => ((row % 5) as f32) * 0.5 + (d % 3) as f32,
                    Shape::Clusters => (row % 4) as f32 * 10.0 + rng.unit() * 0.1 + d as f32 * 0.01,
                });
            }
        }
        out
    }

    fn make_image(rows: usize, dims: usize, quantization: u32, shape: Shape, seed: u64, kind: u32) -> Vec<u8> {
        let data = features(rows, dims, shape, seed);
        let weights = vec![1.0f32; dims];
        let clip = vec![0u32; rows];
        let time: Vec<f32> = (0..rows).map(|i| i as f32).collect();
        let mut rng = Rng(seed ^ 0xABCD);
        let tags: Vec<u32> = (0..rows).map(|_| (rng.next() % 8) as u32).collect();
        macro_rules! base {
            ($index_kind:expr, $index:expr) => {
                BuildInput {
            dims: dims as u32,
            quantization,
            sample_count: rows as u32,
            clip_count: 1,
            sample_rate: 30.0,
            layout_hash: 7,
            features: &data,
            weights: &weights,
            sample_clip: &clip,
            sample_time: &time,
            sample_tags: &tags,
            metadata: &[],
            index_kind: $index_kind,
            index: $index,
            fixed: None,
                }
            };
        }
        let size = image_size(dims as u32, quantization, rows as u32, 0, 0).unwrap();
        let mut plain = vec![0u8; size];
        build(&base!(INDEX_NONE, &[]), &mut plain).unwrap();
        if kind == INDEX_NONE {
            return plain;
        }
        let info = validate(&plain).unwrap();
        let index_bytes = database::index_size(kind, rows).unwrap();
        // A u32-aligned buffer for the index.
        let mut aligned = vec![0u32; index_bytes.div_ceil(4)];
        let bytes = unsafe { core::slice::from_raw_parts_mut(aligned.as_mut_ptr() as *mut u8, index_bytes) };
        let mut scratch = vec![0.0f32; rows];
        build_index(&plain, &info, kind, bytes, &mut scratch).unwrap();
        let with = image_size(dims as u32, quantization, rows as u32, 0, kind).unwrap();
        let mut image = vec![0u8; with];
        build(&base!(kind, bytes), &mut image).unwrap();
        image
    }

    /// Row `row` decoded from the image, as the reference sees it.
    fn decoded(image: &[u8], info: &Info, row: usize) -> Vec<f32> {
        let mut out = vec![0.0f32; info.dims as usize];
        read_row(image, info, row, &mut out).unwrap();
        out
    }

    fn reference(image: &[u8], info: &Info, query: &[f32], k: usize, filter: Filter) -> Vec<(u32, f64)> {
        let mut all = Vec::new();
        for row in 0..info.sample_count as usize {
            let tags = database::sample_entry(image, info, row).unwrap().tags;
            if !filter.accepts(tags) {
                continue;
            }
            let values = decoded(image, info, row);
            let distance: f64 = values.iter().zip(query).map(|(a, b)| ((*a - *b) as f64).powi(2)).sum();
            all.push((row as u32, distance));
        }
        all.sort_by(|a, b| a.1.partial_cmp(&b.1).unwrap().then(a.0.cmp(&b.0)));
        all.truncate(k);
        all
    }

    fn kernels() -> Vec<u32> {
        let mut list = vec![KERNEL_SCALAR];
        let mask = available_kernels();
        if mask & (1 << (KERNEL_AVX2 - 1)) != 0 {
            list.push(KERNEL_AVX2);
        }
        if mask & (1 << (KERNEL_NEON - 1)) != 0 {
            list.push(KERNEL_NEON);
        }
        list
    }

    /// The search result matches the reference: the same distances, and the same rows wherever the distances differ
    /// by more than rounding (rows tied to within rounding may legitimately swap).
    fn check(result_rows: &[u32], result_dist: &[f32], expected: &[(u32, f64)], context: &str) {
        assert_eq!(result_rows.len(), expected.len(), "{context}: count");
        for (i, (row, distance)) in expected.iter().enumerate() {
            let got = result_dist[i] as f64;
            let tolerance = 1.0e-3 * (1.0 + distance.abs());
            assert!((got - distance).abs() <= tolerance, "{context}: distance {i}: {got} vs {distance}");
            let clear = (i == 0 || (distance - expected[i - 1].1).abs() > tolerance) && (i + 1 == expected.len() || (expected[i + 1].1 - distance).abs() > tolerance);
            if clear {
                assert_eq!(result_rows[i], *row, "{context}: row {i}");
            }
        }
    }

    fn run_matrix(rows: usize, dims: usize, quantization: u32, shape: Shape) {
        let plain = make_image(rows, dims, quantization, shape, 11 + rows as u64, INDEX_NONE);
        let info = validate(&plain).unwrap();
        let mut rng = Rng(99 + dims as u64);
        for kind in [INDEX_NONE, INDEX_KD_TREE, INDEX_VP_TREE] {
            let image = if kind == INDEX_NONE { plain.clone() } else { make_image(rows, dims, quantization, shape, 11 + rows as u64, kind) };
            let info_k = validate(&image).unwrap();
            assert_eq!(info_k.index_kind, kind);
            for q in 0..6 {
                // Queries near stored rows and far from all of them.
                let mut query = decoded(&image, &info, (rng.next() as usize) % rows);
                for value in query.iter_mut() {
                    *value += if q % 2 == 0 { (rng.unit() - 0.5) * 0.3 } else { (rng.unit() - 0.5) * 8.0 };
                }
                for &k in &[1usize, 7, 64] {
                    for filter in [Filter::default(), Filter { require_all: 1, require_any: 0, forbid: 0 }, Filter { require_all: 0, require_any: 0b110, forbid: 0b1 }] {
                        let expected = reference(&plain, &info, &query, k.min(MAX_K), filter);
                        for kernel in kernels() {
                            let mut out_rows = [0u32; MAX_K];
                            let mut out_dist = [0f32; MAX_K];
                            let backend = match kind {
                                INDEX_KD_TREE => BACKEND_KD_TREE,
                                INDEX_VP_TREE => BACKEND_VP_TREE,
                                _ => BACKEND_LINEAR,
                            };
                            let stats = search(&image, &info_k, &Query { values: &query, k, filter }, backend, kernel, &mut out_rows, &mut out_dist).unwrap();
                            let context = format!("rows={rows} dims={dims} quant={quantization} shape={shape:?} kind={kind} kernel={kernel} k={k} q={q}");
                            assert_eq!(stats.found as usize, expected.len(), "{context}");
                            check(&out_rows[..expected.len()], &out_dist[..expected.len()], &expected, &context);
                            assert_eq!(stats.backend_used, backend);
                        }
                    }
                }
            }
        }
    }

    #[test]
    fn every_backend_and_kernel_agrees_with_brute_force_on_f32() {
        for &(rows, dims) in &[(1usize, 3usize), (5, 16), (9, 3), (100, 37), (777, 64), (3000, 5)] {
            run_matrix(rows, dims, QUANT_F32, Shape::Uniform);
        }
    }

    #[test]
    fn quantized_databases_agree_with_their_own_decoded_rows() {
        for &(rows, dims) in &[(60usize, 16usize), (500, 40)] {
            run_matrix(rows, dims, QUANT_F16, Shape::Uniform);
            run_matrix(rows, dims, QUANT_U8, Shape::Uniform);
        }
    }

    #[test]
    fn ties_and_clusters_are_answered_exactly() {
        for shape in [Shape::Duplicates, Shape::Clusters] {
            run_matrix(400, 24, QUANT_F32, shape);
            run_matrix(400, 24, QUANT_U8, shape);
        }
    }

    #[test]
    fn ties_resolve_to_the_lower_row_number_in_every_backend() {
        // Every row is identical, so every distance ties and the answer is simply the first rows.
        let rows = 200;
        let dims = 16;
        for kind in [INDEX_NONE, INDEX_KD_TREE, INDEX_VP_TREE] {
            let data = vec![1.0f32; rows * dims];
            let weights = vec![1.0f32; dims];
            let clip = vec![0u32; rows];
            let time = vec![0.0f32; rows];
            let tags = vec![0u32; rows];
            let size = image_size(dims as u32, QUANT_F32, rows as u32, 0, 0).unwrap();
            let mut plain = vec![0u8; size];
            let input = |kind: u32, index: &'static [u8]| BuildInput {
                dims: dims as u32, quantization: QUANT_F32, sample_count: rows as u32, clip_count: 1, sample_rate: 30.0, layout_hash: 1,
                features: &data, weights: &weights, sample_clip: &clip, sample_time: &time, sample_tags: &tags, metadata: &[], index_kind: kind, index, fixed: None,
            };
            build(&input(INDEX_NONE, &[]), &mut plain).unwrap();
            let info = validate(&plain).unwrap();
            let image = if kind == INDEX_NONE {
                plain
            } else {
                let bytes_len = database::index_size(kind, rows).unwrap();
                let mut aligned = vec![0u32; bytes_len.div_ceil(4)];
                let bytes = unsafe { core::slice::from_raw_parts_mut(aligned.as_mut_ptr() as *mut u8, bytes_len) };
                let mut scratch = vec![0.0f32; rows];
                build_index(&plain, &info, kind, bytes, &mut scratch).unwrap();
                let leaked: &'static [u8] = std::boxed::Box::leak(bytes.to_vec().into_boxed_slice());
                let mut image = vec![0u8; image_size(dims as u32, QUANT_F32, rows as u32, 0, kind).unwrap()];
                build(&input(kind, leaked), &mut image).unwrap();
                image
            };
            let info = validate(&image).unwrap();
            let query = vec![0.0f32; dims];
            let mut out_rows = [0u32; MAX_K];
            let mut out_dist = [0f32; MAX_K];
            let backend = BACKEND_AUTO;
            let stats = search(&image, &info, &Query { values: &query, k: 10, filter: Filter::default() }, backend, KERNEL_AUTO, &mut out_rows, &mut out_dist).unwrap();
            assert_eq!(stats.found, 10);
            assert_eq!(&out_rows[..10], &[0, 1, 2, 3, 4, 5, 6, 7, 8, 9], "kind {kind}");
        }
    }

    #[test]
    fn trees_visit_fewer_rows_than_a_scan_when_the_data_has_structure() {
        let rows = 4000;
        let dims = 6;
        let plain = make_image(rows, dims, QUANT_F32, Shape::Clusters, 5, INDEX_NONE);
        let info = validate(&plain).unwrap();
        let query = decoded(&plain, &info, 1234);
        for kind in [INDEX_KD_TREE, INDEX_VP_TREE] {
            let image = make_image(rows, dims, QUANT_F32, Shape::Clusters, 5, kind);
            let info = validate(&image).unwrap();
            let mut out_rows = [0u32; MAX_K];
            let mut out_dist = [0f32; MAX_K];
            let stats = search(&image, &info, &Query { values: &query, k: 4, filter: Filter::default() }, BACKEND_AUTO, KERNEL_AUTO, &mut out_rows, &mut out_dist).unwrap();
            assert!((stats.rows_evaluated as usize) < rows / 2, "kind {kind} evaluated {}", stats.rows_evaluated);
        }
    }

    #[test]
    fn index_building_is_deterministic_and_validated() {
        let a = make_image(500, 20, QUANT_F32, Shape::Uniform, 3, INDEX_VP_TREE);
        let b = make_image(500, 20, QUANT_F32, Shape::Uniform, 3, INDEX_VP_TREE);
        assert_eq!(a, b);
        let info = validate(&a).unwrap();
        assert_eq!(info.index_kind, INDEX_VP_TREE);

        // An out-of-range row number in the index is refused even when the checksum is recomputed.
        let mut bad = a.clone();
        let at = info.index_offset as usize;
        bad[at..at + 4].copy_from_slice(&9999u32.to_le_bytes());
        reseal(&mut bad);
        assert_eq!(validate(&bad), Err(PD_ERR_INVALID_FORMAT));

        let kd = make_image(500, 20, QUANT_F32, Shape::Uniform, 3, INDEX_KD_TREE);
        let kd_info = validate(&kd).unwrap();
        let mut bad_dim = kd.clone();
        bad_dim[kd_info.index_offset as usize + 4 * 500] = 200;
        reseal(&mut bad_dim);
        assert_eq!(validate(&bad_dim), Err(PD_ERR_INVALID_FORMAT));
    }

    fn reseal(image: &mut [u8]) {
        image[120..128].fill(0);
        let hash = database::fnv1a64(image);
        image[120..128].copy_from_slice(&hash.to_le_bytes());
    }

    #[test]
    fn refuses_a_request_it_cannot_serve() {
        let image = make_image(50, 8, QUANT_F32, Shape::Uniform, 1, INDEX_NONE);
        let info = validate(&image).unwrap();
        let query = vec![0.0f32; 8];
        let mut rows = [0u32; MAX_K];
        let mut dist = [0f32; MAX_K];
        let ask = |values: &[f32], k: usize, backend: u32, kernel: u32, rows: &mut [u32], dist: &mut [f32]| {
            search(&image, &info, &Query { values, k, filter: Filter::default() }, backend, kernel, rows, dist)
        };
        assert_eq!(ask(&query[..7], 3, 0, 0, &mut rows, &mut dist), Err(PD_ERR_BAD_ARG));
        assert_eq!(ask(&query, 0, 0, 0, &mut rows, &mut dist), Err(PD_ERR_BAD_ARG));
        assert_eq!(ask(&query, MAX_K + 1, 0, 0, &mut rows, &mut dist), Err(PD_ERR_BAD_ARG));
        assert_eq!(ask(&query, 3, BACKEND_KD_TREE, 0, &mut rows, &mut dist), Err(PD_ERR_BAD_ARG), "the file has no KD-tree");
        assert_eq!(ask(&query, 3, 9, 0, &mut rows, &mut dist), Err(PD_ERR_BAD_ARG));
        assert_eq!(ask(&query, 3, 0, 9, &mut rows, &mut dist), Err(PD_ERR_BAD_ARG));
        assert_eq!(ask(&query, 5, 0, 0, &mut rows[..2], &mut dist), Err(PD_ERR_BAD_ARG));
        let mut nan = query.clone();
        nan[3] = f32::NAN;
        assert_eq!(ask(&nan, 3, 0, 0, &mut rows, &mut dist), Err(PD_ERR_NON_FINITE));
        // A truncated image never reads out of range.
        assert!(search(&image[..image.len() - 64], &info, &Query { values: &query, k: 3, filter: Filter::default() }, 0, 0, &mut rows, &mut dist).is_err());
    }

    #[test]
    fn a_filter_that_accepts_nothing_returns_nothing() {
        let image = make_image(80, 8, QUANT_F32, Shape::Uniform, 2, INDEX_KD_TREE);
        let info = validate(&image).unwrap();
        let query = vec![0.0f32; 8];
        let mut rows = [0u32; MAX_K];
        let mut dist = [0f32; MAX_K];
        let stats = search(&image, &info, &Query { values: &query, k: 5, filter: Filter { require_all: 0x100, require_any: 0, forbid: 0 } }, 0, 0, &mut rows, &mut dist).unwrap();
        assert_eq!(stats.found, 0);
    }

    #[test]
    fn half_float_rows_are_read_in_the_kernel_only_where_the_cpu_can() {
        // The scalar and NEON kernels decode to a scratch row; only AVX2 with F16C reads the halves directly.
        if best_kernel() != Kernel::Avx2 {
            assert!(!f16_in_kernel());
        }
    }
}
