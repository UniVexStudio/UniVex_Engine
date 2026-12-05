// Copyright (c) 2026 Westward Studio. All Rights Reserved.
//! Pose feature extraction: turns a clip's sampled motion into one feature row per sample.
//!
//! The caller (C++) samples the clip at a fixed rate and hands over, per sample, the character root's position and
//! planar facing and the positions of the joints the schema names, all in one common space. A [`Block`] says which
//! quantity to read and at which sample offset; a row is the blocks laid end to end. Everything is expressed in the
//! character's own frame at the row's sample (origin at the root, +Z along its facing), so a pose looks the same
//! wherever and however it faces in the clip.

use crate::{PD_ERR_BAD_ARG, PD_ERR_CAPACITY, PD_ERR_LIMIT, PD_ERR_NON_FINITE};

/// A joint's position relative to the root (3 values).
pub const KIND_JOINT_POSITION: u32 = 0;
/// A joint's velocity in metres per second (3 values).
pub const KIND_JOINT_VELOCITY: u32 = 1;
/// The root's velocity in metres per second (3 values).
pub const KIND_ROOT_VELOCITY: u32 = 2;
/// The root's ground position (x, z) at the offset sample, relative to the row's root (2 values).
pub const KIND_TRAJECTORY_POSITION: u32 = 3;
/// The root's facing (x, z) at the offset sample, relative to the row's facing (2 values).
pub const KIND_TRAJECTORY_FACING: u32 = 4;

/// The most feature values one row may hold.
pub const MAX_DIMENSIONS: usize = 256;
/// The most blocks one schema may expand to.
pub const MAX_BLOCKS: usize = 256;
/// The most samples one clip may have.
pub const MAX_CLIP_SAMPLES: usize = 1 << 22;
/// How far a facing vector's length may be from 1.
const FACING_TOLERANCE: f32 = 1.0e-3;

/// One quantity read at one sample offset.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Block {
    pub kind: u32,
    /// Index into the clip's joint list; must be 0 for kinds that name no joint.
    pub joint: u32,
    /// Samples from the row's own sample (negative is the past).
    pub offset_samples: i32,
    /// Applied to this block's values after normalization (see the database image); carried here so a schema's
    /// blocks are one list.
    pub weight: f32,
}

/// A clip's sampled motion, borrowed.
pub struct Clip<'a> {
    pub sample_count: usize,
    pub joint_count: usize,
    /// Whether sample `sample_count - 1` is followed by sample 0.
    pub looping: bool,
    /// `sample_count * 3`: the root's position.
    pub root_position: &'a [f32],
    /// `sample_count * 2`: the root's facing on the ground plane as a unit vector (x, z).
    pub root_forward: &'a [f32],
    /// `sample_count * joint_count * 3`: the named joints' positions, in the same space as the root.
    pub joint_position: &'a [f32],
}

/// The number of values a block of `kind` produces, or `None` for an unknown kind.
pub fn kind_dimensions(kind: u32) -> Option<usize> {
    match kind {
        KIND_JOINT_POSITION | KIND_JOINT_VELOCITY | KIND_ROOT_VELOCITY => Some(3),
        KIND_TRAJECTORY_POSITION | KIND_TRAJECTORY_FACING => Some(2),
        _ => None,
    }
}

/// The values one row holds for `blocks`, or the status code that says why the list is not acceptable.
pub fn dimensions(blocks: &[Block]) -> Result<usize, i32> {
    if blocks.is_empty() || blocks.len() > MAX_BLOCKS {
        return Err(PD_ERR_BAD_ARG);
    }
    let mut total = 0usize;
    for block in blocks {
        let Some(count) = kind_dimensions(block.kind) else {
            return Err(PD_ERR_BAD_ARG);
        };
        if !block.weight.is_finite() || block.weight < 0.0 {
            return Err(PD_ERR_BAD_ARG);
        }
        let names_joint = block.kind == KIND_JOINT_POSITION || block.kind == KIND_JOINT_VELOCITY;
        if !names_joint && block.joint != 0 {
            return Err(PD_ERR_BAD_ARG);
        }
        total += count;
    }
    if total > MAX_DIMENSIONS {
        return Err(PD_ERR_LIMIT);
    }
    Ok(total)
}

fn all_finite(values: &[f32]) -> bool {
    values.iter().all(|value| value.is_finite())
}

/// The sample an offset from `index` lands on, or `None` when it falls off a clip that does not loop.
fn resolve(index: usize, offset: i64, count: usize, looping: bool) -> Option<usize> {
    let target = index as i64 + offset;
    if looping {
        Some(target.rem_euclid(count as i64) as usize)
    } else if target >= 0 && (target as usize) < count {
        Some(target as usize)
    } else {
        None
    }
}

/// A point or direction `(dx, dy, dz)` turned into the frame whose forward is `(fx, fz)`: x across, z ahead.
fn to_frame(dx: f32, dy: f32, dz: f32, forward: (f32, f32)) -> [f32; 3] {
    let (fx, fz) = forward;
    [dx * fz - dz * fx, dy, dx * fx + dz * fz]
}

/// The velocity of a position track at sample `at`, in the units of `value` per second.
fn velocity(
    at: usize,
    count: usize,
    looping: bool,
    seconds_per_sample: f32,
    value: &dyn Fn(usize) -> [f32; 3],
) -> Option<[f32; 3]> {
    let previous = resolve(at, -1, count, looping);
    let next = resolve(at, 1, count, looping);
    let (from, to, span) = match (previous, next) {
        (Some(p), Some(n)) => (p, n, 2.0 * seconds_per_sample),
        (None, Some(n)) => (at, n, seconds_per_sample),
        (Some(p), None) => (p, at, seconds_per_sample),
        (None, None) => return None,
    };
    let (a, b) = (value(from), value(to));
    Some([(b[0] - a[0]) / span, (b[1] - a[1]) / span, (b[2] - a[2]) / span])
}

/// Extracts one row per sample into `features` (`sample_count * dims` values, row after row) and sets
/// `valid[i]` to 1 when every block of row `i` could be read, else 0 (the row is then all zeros). A row is invalid
/// when an offset lands outside a clip that does not loop.
pub fn extract(
    blocks: &[Block],
    clip: &Clip,
    sample_rate: f32,
    features: &mut [f32],
    valid: &mut [u8],
) -> Result<(), i32> {
    let dims = dimensions(blocks)?;
    let count = clip.sample_count;
    if count == 0 || count > MAX_CLIP_SAMPLES || !(sample_rate.is_finite() && sample_rate > 0.0) {
        return Err(PD_ERR_BAD_ARG);
    }
    for block in blocks {
        let names_joint = block.kind == KIND_JOINT_POSITION || block.kind == KIND_JOINT_VELOCITY;
        if names_joint && (block.joint as usize) >= clip.joint_count {
            return Err(PD_ERR_BAD_ARG);
        }
    }
    let joint_values = count.checked_mul(clip.joint_count).and_then(|n| n.checked_mul(3)).ok_or(PD_ERR_LIMIT)?;
    if clip.root_position.len() != count * 3 || clip.root_forward.len() != count * 2 || clip.joint_position.len() != joint_values {
        return Err(PD_ERR_BAD_ARG);
    }
    if features.len() < count * dims || valid.len() < count {
        return Err(PD_ERR_CAPACITY);
    }
    if !(all_finite(clip.root_position) && all_finite(clip.root_forward) && all_finite(clip.joint_position)) {
        return Err(PD_ERR_NON_FINITE);
    }
    for sample in 0..count {
        let (fx, fz) = (clip.root_forward[sample * 2], clip.root_forward[sample * 2 + 1]);
        if ((fx * fx + fz * fz) - 1.0).abs() > FACING_TOLERANCE {
            return Err(PD_ERR_BAD_ARG);
        }
    }

    let seconds_per_sample = 1.0 / sample_rate;
    let root = |i: usize| [clip.root_position[i * 3], clip.root_position[i * 3 + 1], clip.root_position[i * 3 + 2]];
    let forward = |i: usize| (clip.root_forward[i * 2], clip.root_forward[i * 2 + 1]);
    let joint = |i: usize, j: usize| {
        let base = (i * clip.joint_count + j) * 3;
        [clip.joint_position[base], clip.joint_position[base + 1], clip.joint_position[base + 2]]
    };

    for sample in 0..count {
        let row = &mut features[sample * dims..(sample + 1) * dims];
        let frame = forward(sample);
        let origin = root(sample);
        let mut cursor = 0usize;
        let mut readable = true;
        for block in blocks {
            let Some(at) = resolve(sample, block.offset_samples as i64, count, clip.looping) else {
                readable = false;
                break;
            };
            match block.kind {
                KIND_JOINT_POSITION => {
                    let p = joint(at, block.joint as usize);
                    let v = to_frame(p[0] - origin[0], p[1] - origin[1], p[2] - origin[2], frame);
                    row[cursor..cursor + 3].copy_from_slice(&v);
                    cursor += 3;
                }
                KIND_JOINT_VELOCITY | KIND_ROOT_VELOCITY => {
                    let j = block.joint as usize;
                    let read = |i: usize| if block.kind == KIND_JOINT_VELOCITY { joint(i, j) } else { root(i) };
                    let Some(v) = velocity(at, count, clip.looping, seconds_per_sample, &read) else {
                        readable = false;
                        break;
                    };
                    let local = to_frame(v[0], v[1], v[2], frame);
                    row[cursor..cursor + 3].copy_from_slice(&local);
                    cursor += 3;
                }
                KIND_TRAJECTORY_POSITION => {
                    let p = root(at);
                    let v = to_frame(p[0] - origin[0], 0.0, p[2] - origin[2], frame);
                    row[cursor] = v[0];
                    row[cursor + 1] = v[2];
                    cursor += 2;
                }
                _ => {
                    // KIND_TRAJECTORY_FACING: dims() has refused every other kind.
                    let (gx, gz) = forward(at);
                    let v = to_frame(gx, 0.0, gz, frame);
                    row[cursor] = v[0];
                    row[cursor + 1] = v[2];
                    cursor += 2;
                }
            }
        }
        if readable {
            valid[sample] = 1;
        } else {
            valid[sample] = 0;
            for value in row.iter_mut() {
                *value = 0.0;
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    const RATE: f32 = 10.0;

    /// A character walking along +Z at 1 m/s facing +Z, with one joint 1 m up and 0.5 m ahead of the root.
    fn walking(count: usize) -> (Vec<f32>, Vec<f32>, Vec<f32>) {
        let mut root = Vec::new();
        let mut forward = Vec::new();
        let mut joint = Vec::new();
        for i in 0..count {
            let z = i as f32 / RATE;
            root.extend_from_slice(&[0.0, 0.9, z]);
            forward.extend_from_slice(&[0.0, 1.0]);
            joint.extend_from_slice(&[0.2, 1.9, z + 0.5]);
        }
        (root, forward, joint)
    }

    fn run(blocks: &[Block], clip: &Clip) -> (Vec<f32>, Vec<u8>, usize) {
        let dims = dimensions(blocks).unwrap();
        let mut features = vec![7.0f32; clip.sample_count * dims];
        let mut valid = vec![9u8; clip.sample_count];
        extract(blocks, clip, RATE, &mut features, &mut valid).unwrap();
        (features, valid, dims)
    }

    fn block(kind: u32, joint: u32, offset: i32) -> Block {
        Block { kind, joint, offset_samples: offset, weight: 1.0 }
    }

    fn assert_close(actual: &[f32], expected: &[f32]) {
        assert_eq!(actual.len(), expected.len());
        for (a, e) in actual.iter().zip(expected) {
            assert!((a - e).abs() < 1.0e-4, "{actual:?} vs {expected:?}");
        }
    }

    #[test]
    fn walking_straight_reads_as_a_constant_pose_and_velocity() {
        let (root, forward, joint) = walking(20);
        let clip = Clip { sample_count: 20, joint_count: 1, looping: false, root_position: &root, root_forward: &forward, joint_position: &joint };
        let blocks = [
            block(KIND_JOINT_POSITION, 0, 0),
            block(KIND_JOINT_VELOCITY, 0, 0),
            block(KIND_ROOT_VELOCITY, 0, 0),
            block(KIND_TRAJECTORY_POSITION, 0, 5),
            block(KIND_TRAJECTORY_FACING, 0, 5),
        ];
        let (features, valid, dims) = run(&blocks, &clip);
        assert_eq!(dims, 13);
        for sample in 0..15 {
            assert_eq!(valid[sample], 1, "{sample}");
            let row = &features[sample * dims..(sample + 1) * dims];
            // Joint: 0.2 across, 1.0 up, 0.5 ahead. Velocities: 1 m/s ahead. In 5 samples: 0.5 m ahead, facing ahead.
            assert_close(row, &[0.2, 1.0, 0.5, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 0.5, 0.0, 1.0]);
        }
        for sample in 15..20 {
            assert_eq!(valid[sample], 0, "{sample}");
            assert!(features[sample * dims..(sample + 1) * dims].iter().all(|v| *v == 0.0));
        }
    }

    #[test]
    fn a_rotated_character_sees_the_same_pose() {
        // The same walk turned a quarter turn: facing +X. The features must not change.
        let count = 12;
        let (root, forward, joint) = walking(count);
        let rotate = |x: f32, z: f32| (z, -x); // quarter turn about Y taking +Z to +X
        let mut root2 = Vec::new();
        let mut forward2 = Vec::new();
        let mut joint2 = Vec::new();
        for i in 0..count {
            let (x, z) = rotate(root[i * 3], root[i * 3 + 2]);
            root2.extend_from_slice(&[x + 10.0, root[i * 3 + 1], z - 4.0]);
            let (fx, fz) = rotate(forward[i * 2], forward[i * 2 + 1]);
            forward2.extend_from_slice(&[fx, fz]);
            let (jx, jz) = rotate(joint[i * 3], joint[i * 3 + 2]);
            joint2.extend_from_slice(&[jx + 10.0, joint[i * 3 + 1], jz - 4.0]);
        }
        let blocks = [block(KIND_JOINT_POSITION, 0, 0), block(KIND_JOINT_VELOCITY, 0, 0), block(KIND_TRAJECTORY_POSITION, 0, 3)];
        let a = Clip { sample_count: count, joint_count: 1, looping: false, root_position: &root, root_forward: &forward, joint_position: &joint };
        let b = Clip { sample_count: count, joint_count: 1, looping: false, root_position: &root2, root_forward: &forward2, joint_position: &joint2 };
        let (fa, va, _) = run(&blocks, &a);
        let (fb, vb, _) = run(&blocks, &b);
        assert_eq!(va, vb);
        assert_close(&fa, &fb);
    }

    #[test]
    fn a_turn_shows_in_the_trajectory_facing_and_position() {
        // Root stays put and turns 90 degrees over 4 samples: facing +Z, then +X after 4 samples.
        let mut root = Vec::new();
        let mut forward = Vec::new();
        for i in 0..5 {
            root.extend_from_slice(&[0.0, 0.0, 0.0]);
            let angle = (i as f32) * core::f32::consts::FRAC_PI_2 / 4.0;
            forward.extend_from_slice(&[angle.sin(), angle.cos()]);
        }
        let clip = Clip { sample_count: 5, joint_count: 0, looping: false, root_position: &root, root_forward: &forward, joint_position: &[] };
        let (features, valid, dims) = run(&[block(KIND_TRAJECTORY_FACING, 0, 4)], &clip);
        assert_eq!((dims, valid[0], valid[1]), (2, 1, 0));
        // Seen from sample 0 (facing +Z), the character at sample 4 faces +X: x = 1, z = 0.
        assert_close(&features[0..2], &[1.0, 0.0]);
    }

    #[test]
    fn past_offsets_and_looping() {
        let (root, forward, joint) = walking(8);
        let blocks = [block(KIND_TRAJECTORY_POSITION, 0, -2)];
        let open = Clip { sample_count: 8, joint_count: 1, looping: false, root_position: &root, root_forward: &forward, joint_position: &joint };
        let (features, valid, _) = run(&blocks, &open);
        assert_eq!(valid, vec![0, 0, 1, 1, 1, 1, 1, 1]);
        assert_close(&features[2 * 2..3 * 2], &[0.0, -0.2]);

        // Looping wraps: every row is valid, and a velocity at the seam reads across it.
        let looped = Clip { looping: true, ..open };
        let (features, valid, _) = run(&[block(KIND_ROOT_VELOCITY, 0, 0)], &looped);
        assert!(valid.iter().all(|v| *v == 1));
        assert_close(&features[3..6], &[0.0, 0.0, 1.0]); // an interior row is still 1 m/s ahead
    }

    #[test]
    fn velocity_uses_one_sided_differences_at_the_ends() {
        let (root, forward, joint) = walking(6);
        let clip = Clip { sample_count: 6, joint_count: 1, looping: false, root_position: &root, root_forward: &forward, joint_position: &joint };
        let (features, valid, _) = run(&[block(KIND_ROOT_VELOCITY, 0, 0)], &clip);
        assert!(valid.iter().all(|v| *v == 1));
        assert_close(&features[0..3], &[0.0, 0.0, 1.0]);
        assert_close(&features[15..18], &[0.0, 0.0, 1.0]);

        let one = Clip { sample_count: 1, joint_count: 0, looping: false, root_position: &root[0..3], root_forward: &forward[0..2], joint_position: &[] };
        let (_, valid, _) = run(&[block(KIND_ROOT_VELOCITY, 0, 0)], &one);
        assert_eq!(valid, vec![0]);
    }

    #[test]
    fn bad_input_is_refused_with_a_status() {
        let (root, forward, joint) = walking(4);
        let clip = Clip { sample_count: 4, joint_count: 1, looping: false, root_position: &root, root_forward: &forward, joint_position: &joint };
        let mut features = vec![0.0f32; 4 * 3];
        let mut valid = vec![0u8; 4];
        let position = [block(KIND_JOINT_POSITION, 0, 0)];

        assert_eq!(extract(&[], &clip, RATE, &mut features, &mut valid), Err(PD_ERR_BAD_ARG));
        assert_eq!(extract(&[block(99, 0, 0)], &clip, RATE, &mut features, &mut valid), Err(PD_ERR_BAD_ARG));
        assert_eq!(extract(&[block(KIND_JOINT_POSITION, 1, 0)], &clip, RATE, &mut features, &mut valid), Err(PD_ERR_BAD_ARG));
        assert_eq!(extract(&[block(KIND_ROOT_VELOCITY, 1, 0)], &clip, RATE, &mut features, &mut valid), Err(PD_ERR_BAD_ARG));
        assert_eq!(extract(&[Block { weight: -1.0, ..position[0] }], &clip, RATE, &mut features, &mut valid), Err(PD_ERR_BAD_ARG));
        assert_eq!(extract(&[Block { weight: f32::NAN, ..position[0] }], &clip, RATE, &mut features, &mut valid), Err(PD_ERR_BAD_ARG));
        assert_eq!(extract(&position, &clip, 0.0, &mut features, &mut valid), Err(PD_ERR_BAD_ARG));
        assert_eq!(extract(&position, &clip, f32::NAN, &mut features, &mut valid), Err(PD_ERR_BAD_ARG));
        assert_eq!(extract(&position, &clip, RATE, &mut features[..11], &mut valid), Err(PD_ERR_CAPACITY));
        assert_eq!(extract(&position, &clip, RATE, &mut features, &mut valid[..3]), Err(PD_ERR_CAPACITY));

        let short = Clip { root_position: &root[..9], ..Clip { sample_count: 4, joint_count: 1, looping: false, root_position: &root, root_forward: &forward, joint_position: &joint } };
        assert_eq!(extract(&position, &short, RATE, &mut features, &mut valid), Err(PD_ERR_BAD_ARG));
        let empty = Clip { sample_count: 0, joint_count: 0, looping: false, root_position: &[], root_forward: &[], joint_position: &[] };
        assert_eq!(extract(&position, &empty, RATE, &mut features, &mut valid), Err(PD_ERR_BAD_ARG));

        let mut bad_root = root.clone();
        bad_root[4] = f32::INFINITY;
        let infinite = Clip { sample_count: 4, joint_count: 1, looping: false, root_position: &bad_root, root_forward: &forward, joint_position: &joint };
        assert_eq!(extract(&position, &infinite, RATE, &mut features, &mut valid), Err(PD_ERR_NON_FINITE));

        let mut bad_forward = forward.clone();
        bad_forward[2] = 0.5;
        bad_forward[3] = 0.5; // length 0.707
        let not_unit = Clip { sample_count: 4, joint_count: 1, looping: false, root_position: &root, root_forward: &bad_forward, joint_position: &joint };
        assert_eq!(extract(&position, &not_unit, RATE, &mut features, &mut valid), Err(PD_ERR_BAD_ARG));
    }

    #[test]
    fn dimension_totals_are_bounded() {
        let blocks = [block(KIND_JOINT_POSITION, 0, 0); 86]; // 258 values
        assert_eq!(dimensions(&blocks), Err(PD_ERR_LIMIT));
        assert_eq!(dimensions(&blocks[..85]), Ok(255));
        assert_eq!(dimensions(&vec![block(KIND_TRAJECTORY_FACING, 0, 0); MAX_BLOCKS + 1]), Err(PD_ERR_BAD_ARG));
        assert_eq!(kind_dimensions(KIND_TRAJECTORY_POSITION), Some(2));
        assert_eq!(kind_dimensions(5), None);
    }
}
