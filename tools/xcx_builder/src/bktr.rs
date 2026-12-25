//! Parallel in-place BKTR update RomFS merger + 6-level IVFC SHA-256 verifier.
//!
//! Reads directly from the base NSP/XCI and update NSP without copying the 14.5 GB base NCA to disk,
//! decrypts AES-CTR + verifies IVFC levels 0..5 in parallel across CPU cores via rayon, and computes
//! the final romfs.bin SHA-256 on the fly in a single pass.

use crate::romfs::{index_romfs, RomfsFileEntry};
use crate::switch::{
    common_tickets, container_entries, load_keys, nca_ctr_key, nca_inventory, read_exact_at,
    select_program_nca, u32_le, u64_le, verify_fs_header_hash,
};
use aes::cipher::{KeyIvInit, StreamCipher, StreamCipherSeek};
use rayon::prelude::*;
use serde::Serialize;
use sha2::{Digest, Sha256};
use std::fs::{self, File};
use std::fmt;
use std::io::{BufWriter, Write};
use std::path::{Path, PathBuf};
use std::time::Instant;

type Aes128Ctr = ctr::Ctr128BE<aes::Aes128>;

/// The game file a failed check is about. Either: the check cannot tell which.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Input {
    Base,
    Update,
    Either,
}

/// A failed merge. Its text names the game file, "base file: ...", "update file: ..." or "base or update file: ...";
/// tools/extract.py (BUILDER_ERROR) reads it to tell the player which file to copy again.
#[derive(Debug)]
pub struct MergeError {
    pub input: Option<Input>,
    pub detail: String,
}

impl fmt::Display for MergeError {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        match self.input {
            Some(Input::Base) => write!(f, "base file: {}", self.detail),
            Some(Input::Update) => write!(f, "update file: {}", self.detail),
            Some(Input::Either) => write!(f, "base or update file: {}", self.detail),
            None => write!(f, "{}", self.detail),
        }
    }
}

impl From<String> for MergeError {
    fn from(detail: String) -> Self {
        MergeError { input: None, detail }
    }
}

impl From<&str> for MergeError {
    fn from(detail: &str) -> Self {
        detail.to_string().into()
    }
}

/// For map_err: the error is about this game file.
fn of<E: Into<String>>(input: Input) -> impl Fn(E) -> MergeError {
    move |e| MergeError {
        input: Some(input),
        detail: e.into(),
    }
}

/// The folder a merge writes into, removed when the merge ends without renaming it to its final name. The name starts
/// with update-merge- because the installer removes such leftovers of a killed run (installer/steps.py).
struct TempDir(PathBuf);

impl TempDir {
    fn new(parent: &Path) -> Result<Self, String> {
        let dir = parent.join(format!("update-merge-builder-{}", std::process::id()));
        if dir.exists() {
            fs::remove_dir_all(&dir).map_err(|e| format!("remove old temp: {e}"))?;
        }
        fs::create_dir_all(&dir).map_err(|e| format!("mkdir temp: {e}"))?;
        Ok(TempDir(dir))
    }
}

impl Drop for TempDir {
    fn drop(&mut self) {
        let _ = fs::remove_dir_all(&self.0); // gone already after the rename
    }
}

#[derive(Debug, Serialize)]
pub struct MergeSummary {
    pub status: &'static str,
    pub files: usize,
    pub sha256: String,
    pub romfs_size: u64,
}

#[derive(Debug, Serialize)]
struct IndexReport {
    status: &'static str,
    romfs_size: u64,
    romfs_sha256: String,
    files: Vec<RomfsFileEntry>,
    integrity: &'static str,
}

#[derive(Debug, Clone, Copy, Default)]
struct IvfcLevel {
    offset: u64,
    size: u64,
    block_size: usize,
}

/// The hash levels of a RomFS section: each block of a level has its SHA-256 in the level before it, level 0's is
/// `master`. Level 5 is the RomFS image.
struct Ivfc {
    levels: [IvfcLevel; 6],
    master: [u8; 32],
}

/// The hash levels in an NCA section's FS header.
fn parse_ivfc(fs: &[u8]) -> Result<Ivfc, String> {
    if &fs[8..12] != b"IVFC" || u32_le(fs, 12) != 0x20000 || u32_le(fs, 16) != 32 || u32_le(fs, 20) != 7 {
        return Err("Unsupported IVFC layout".into());
    }
    let mut levels = [IvfcLevel::default(); 6];
    for (j, level) in levels.iter_mut().enumerate() {
        let power = u32_le(fs, 0x28 + j * 24);
        let reserved = u32_le(fs, 0x2c + j * 24);
        if !(12..=24).contains(&power) || reserved != 0 {
            return Err("Invalid IVFC block size".into());
        }
        *level = IvfcLevel {
            offset: u64_le(fs, 0x18 + j * 24),
            size: u64_le(fs, 0x20 + j * 24),
            block_size: 1usize << power,
        };
    }
    Ok(Ivfc {
        levels,
        master: fs[0xc8..0xe8].try_into().unwrap(),
    })
}

/// SHA-256 of a level's block; a level's last block is hashed as if zeros filled it.
fn block_hash(data: &[u8], block_size: usize) -> [u8; 32] {
    let mut h = Sha256::new();
    h.update(data);
    if data.len() < block_size {
        h.update(vec![0u8; block_size - data.len()]);
    }
    h.finalize().into()
}

#[derive(Debug, Clone, Copy)]
struct RelocEntry {
    virt_offset: u64,
    phys_offset: u64,
    is_patch: bool,
}

#[derive(Debug, Clone, Copy)]
struct SubsecEntry {
    offset: u64,
    ctr_val: u32,
}

struct BktrContext {
    base_file: File,
    base_nca_off: u64,
    base_sec_off: u64,
    base_sec_size: u64,
    base_key: [u8; 16],
    base_ctr_upper: [u8; 8], // fs[0x140..0x148] reversed
    base_ivfc: Option<Ivfc>, // the base game's own hashes, to tell which file a failed block is about

    upd_file: File,
    upd_nca_off: u64,
    upd_sec_off: u64,
    upd_sec_size: u64,
    upd_key: [u8; 16],
    upd_ctr_upper: [u8; 8], // fs[0x140..0x148] reversed

    relocs: Vec<RelocEntry>,
    reloc_total_size: u64,
    subsecs: Vec<SubsecEntry>,
}

fn reverse_8(src: &[u8]) -> [u8; 8] {
    let mut out = [0u8; 8];
    for i in 0..8 {
        out[i] = src[7 - i];
    }
    out
}

fn decrypt_ctr_range(
    file: &File,
    nca_off: u64,
    abs_in_nca: u64,
    key: &[u8; 16],
    ctr_upper: &[u8; 8],
    out: &mut [u8],
) -> Result<(), String> {
    read_exact_at(file, nca_off + abs_in_nca, out)?;
    let aligned = abs_in_nca & !15;
    let skip = (abs_in_nca - aligned) as usize;
    let mut iv = [0u8; 16];
    iv[0..8].copy_from_slice(ctr_upper);
    iv[8..16].copy_from_slice(&(aligned >> 4).to_be_bytes());
    let mut cipher = Aes128Ctr::new(key.into(), &iv.into());
    if skip != 0 {
        cipher.seek(skip as u64);
    }
    cipher.apply_keystream(out);
    Ok(())
}

fn parse_reloc_table(data: &[u8]) -> Result<(Vec<RelocEntry>, u64), String> {
    if data.len() < 16 {
        return Err("Truncated BKTR relocation header".into());
    }
    let bucket_count = u32_le(data, 4) as usize;
    let total_size = u64_le(data, 8);
    let mut entries = Vec::new();
    for b in 0..bucket_count {
        let base = 0x4000 * (b + 1);
        if base + 16 > data.len() {
            return Err("Truncated BKTR relocation bucket".into());
        }
        let count = u32_le(data, base + 4) as usize;
        for i in 0..count {
            let e = base + 16 + i * 20;
            if e + 20 > data.len() {
                return Err("Truncated BKTR relocation entry".into());
            }
            entries.push(RelocEntry {
                virt_offset: u64_le(data, e),
                phys_offset: u64_le(data, e + 8),
                is_patch: u32_le(data, e + 16) != 0,
            });
        }
    }
    if entries.is_empty() {
        return Err("Empty BKTR relocation table".into());
    }
    // Two entries at one offset would leave the first of them no bytes
    if entries.windows(2).any(|w| w[0].virt_offset >= w[1].virt_offset) {
        return Err("BKTR relocation table out of order".into());
    }
    Ok((entries, total_size))
}

fn parse_subsec_table(data: &[u8]) -> Result<Vec<SubsecEntry>, String> {
    if data.len() < 16 {
        return Err("Truncated BKTR subsection header".into());
    }
    let bucket_count = u32_le(data, 4) as usize;
    let mut entries = Vec::new();
    for b in 0..bucket_count {
        let base = 0x4000 * (b + 1);
        if base + 16 > data.len() {
            return Err("Truncated BKTR subsection bucket".into());
        }
        let count = u32_le(data, base + 4) as usize;
        for i in 0..count {
            let e = base + 16 + i * 16;
            if e + 16 > data.len() {
                return Err("Truncated BKTR subsection entry".into());
            }
            entries.push(SubsecEntry {
                offset: u64_le(data, e),
                ctr_val: u32_le(data, e + 12),
            });
        }
    }
    if entries.is_empty() {
        return Err("Empty BKTR subsection table".into());
    }
    if entries.windows(2).any(|w| w[0].offset >= w[1].offset) {
        return Err("BKTR subsection table out of order".into());
    }
    Ok(entries)
}

impl BktrContext {
    /// Read a contiguous range from the virtual merged BKTR section into `out`.
    fn read_virtual(&self, mut virt: u64, mut out: &mut [u8]) -> Result<(), MergeError> {
        let bad_table = of(Input::Update);
        while !out.is_empty() {
            let (entry, avail) = self.span(virt).map_err(&bad_table)?;
            let take = (out.len() as u64).min(avail) as usize;
            let phys = entry.phys_offset.saturating_add(virt - entry.virt_offset);

            if !entry.is_patch {
                if phys.saturating_add(take as u64) > self.base_sec_size {
                    return Err(bad_table("BKTR base read out of bounds".into()));
                }
                self.read_base(phys, &mut out[..take])
                    .map_err(of(Input::Base))?;
            } else {
                self.read_update_patch(phys, &mut out[..take])
                    .map_err(&bad_table)?;
            }

            virt += take as u64;
            out = &mut out[take..];
        }
        Ok(())
    }

    /// The relocation entry that covers `virt`, and how many bytes from there on it holds.
    fn span(&self, virt: u64) -> Result<(RelocEntry, u64), String> {
        let idx = match self.relocs.binary_search_by_key(&virt, |e| e.virt_offset) {
            Ok(i) => i,
            Err(0) => return Err(format!("BKTR virtual offset {virt:#x} out of bounds")),
            Err(i) => i - 1,
        };
        let next_virt = if idx + 1 < self.relocs.len() {
            self.relocs[idx + 1].virt_offset
        } else {
            self.reloc_total_size
        };
        match next_virt.checked_sub(virt) {
            None | Some(0) => Err(format!("BKTR virtual offset {virt:#x} out of bounds")),
            Some(avail) => Ok((self.relocs[idx], avail)),
        }
    }

    /// The game file to blame when `len` bytes of the merged section at `virt` fail their check. The relocation table
    /// has no hash of its own, so a damaged entry can point at sound data of the base file: the base game's own hashes
    /// tell that apart from a damaged base file.
    fn blame(&self, virt: u64, len: u64) -> Input {
        let mut unknown = false;
        let mut at = virt;
        while at < virt + len {
            let Ok((entry, avail)) = self.span(at) else {
                return Input::Update; // the relocation table is the update's
            };
            let take = avail.min(virt + len - at);
            if !entry.is_patch {
                match self.base_is_sound(entry.phys_offset.saturating_add(at - entry.virt_offset), take) {
                    Some(false) => return Input::Base,
                    Some(true) => {}
                    None => unknown = true,
                }
            }
            at += take;
        }
        if unknown {
            Input::Either
        } else {
            Input::Update
        }
    }

    /// Whether the base file's blocks around `len` bytes at `at` of its RomFS section match the base game's own hashes;
    /// None where no hash covers them.
    fn base_is_sound(&self, mut at: u64, len: u64) -> Option<bool> {
        let ivfc = self.base_ivfc.as_ref()?;
        let end = at.checked_add(len)?;
        while at < end {
            let i = ivfc.levels.iter().position(|l| l.offset <= at && at - l.offset < l.size)?;
            let level = ivfc.levels[i];
            let index = (at - level.offset) / level.block_size as u64;
            let start = level.offset + index * level.block_size as u64;
            let mut data = vec![0u8; (level.block_size as u64).min(level.offset + level.size - start) as usize];
            let mut expected = ivfc.master;
            let read = self.read_base(start, &mut data).and_then(|()| match i {
                0 => Ok(()),
                _ => self.read_base(ivfc.levels[i - 1].offset + index * 32, &mut expected),
            });
            if read.is_err() || block_hash(&data, level.block_size) != expected {
                return Some(false);
            }
            at = start + data.len() as u64;
        }
        Some(true)
    }

    /// Read from the base NCA's RomFS section.
    fn read_base(&self, at: u64, out: &mut [u8]) -> Result<(), String> {
        decrypt_ctr_range(
            &self.base_file,
            self.base_nca_off,
            self.base_sec_off + at,
            &self.base_key,
            &self.base_ctr_upper,
            out,
        )
    }

    /// Check one block of IVFC level `level` that was read from `virt` against its hash in the level above, which has
    /// passed its own check.
    fn verify_block(
        &self,
        level: usize,
        index: usize,
        virt: u64,
        data: &[u8],
        block_size: usize,
        expected: &[u8],
    ) -> Result<(), MergeError> {
        if block_hash(data, block_size) == expected {
            return Ok(());
        }
        Err(MergeError {
            input: Some(self.blame(virt, data.len() as u64)),
            detail: format!("IVFC level {level} block {index} failed"),
        })
    }

    /// Read from the update NCA's BKTR section using subsection CTR values.
    fn read_update_patch(&self, mut phys: u64, mut out: &mut [u8]) -> Result<(), String> {
        while !out.is_empty() {
            let idx = match self.subsecs.binary_search_by_key(&phys, |e| e.offset) {
                Ok(i) => i,
                Err(0) => return Err(format!("BKTR subsection offset {phys:#x} out of bounds")),
                Err(i) => i - 1,
            };
            let sub = self.subsecs[idx];
            let next_off = if idx + 1 < self.subsecs.len() {
                self.subsecs[idx + 1].offset
            } else {
                self.upd_sec_size
            };
            let avail = next_off
                .checked_sub(phys)
                .filter(|&n| n != 0) // the end of the section: nothing to read there, now or in another round
                .ok_or("BKTR patch read out of bounds")?;
            let take = (out.len() as u64).min(avail) as usize;
            if phys.saturating_add(take as u64) > self.upd_sec_size {
                return Err("BKTR patch read out of bounds".into());
            }
            let mut ctr_upper = self.upd_ctr_upper;
            ctr_upper[4..8].copy_from_slice(&sub.ctr_val.to_be_bytes());
            decrypt_ctr_range(
                &self.upd_file,
                self.upd_nca_off,
                self.upd_sec_off + phys,
                &self.upd_key,
                &ctr_upper,
                &mut out[..take],
            )?;
            phys += take as u64;
            out = &mut out[take..];
        }
        Ok(())
    }
}

pub fn merge_update_romfs(
    base_path: &Path,
    update_path: &Path,
    keys_path: &Path,
    output_dir: &Path,
    progress: bool,
) -> Result<MergeSummary, MergeError> {
    let (base_err, upd_err) = (of::<String>(Input::Base), of::<String>(Input::Update));
    if output_dir.exists() {
        fs::remove_dir_all(output_dir).map_err(|e| format!("remove old output: {e}"))?;
    }
    let keys = load_keys(keys_path)?;

    let base_file = File::open(base_path).map_err(|e| format!("open base: {e}"))?;
    let base_size = base_file.metadata().map_err(|e| e.to_string())?.len();
    let (_, base_entries) = container_entries(&base_file, base_size).map_err(&base_err)?;
    let mut tickets = common_tickets(&base_file, &base_entries).map_err(&base_err)?;
    let base_nca = nca_inventory(&base_file, &base_entries, &keys)
        .and_then(|found| select_program_nca(found, false))
        .map_err(&base_err)?;

    let upd_file = File::open(update_path).map_err(|e| format!("open update: {e}"))?;
    let upd_size = upd_file.metadata().map_err(|e| e.to_string())?.len();
    let (upd_kind, upd_entries) = container_entries(&upd_file, upd_size).map_err(&upd_err)?;
    if upd_kind != "nsp" {
        return Err("Update must be an NSP".into());
    }
    for (r, k) in common_tickets(&upd_file, &upd_entries).map_err(&upd_err)? {
        if let Some(prev) = tickets.get(&r) {
            if prev != &k {
                return Err("Conflicting common tickets".into());
            }
        }
        tickets.insert(r, k);
    }
    let upd_nca = nca_inventory(&upd_file, &upd_entries, &keys)
        .and_then(|found| select_program_nca(found, true))
        .map_err(&upd_err)?;

    let base_key = nca_ctr_key(&base_nca.hdr, &keys, &tickets)?;
    let upd_key = nca_ctr_key(&upd_nca.hdr, &keys, &tickets)?;

    // Locate base RomFS section (crypto_type == 3, fs_type == 0, hash_type == 3)
    let base_sec_idx = (0..4)
        .find(|&i| {
            let start = u32_le(&base_nca.hdr, 0x240 + i * 16);
            start != 0 && &base_nca.hdr[0x400 + i * 512 + 2..0x400 + i * 512 + 5] == &[0, 3, 3]
        })
        .ok_or("No RomFS section in base Program NCA")?;
    verify_fs_header_hash(&base_nca.hdr, base_sec_idx).map_err(&base_err)?;
    let base_sec_start = u32_le(&base_nca.hdr, 0x240 + base_sec_idx * 16) as u64 * 512;
    let base_sec_end = u32_le(&base_nca.hdr, 0x244 + base_sec_idx * 16) as u64 * 512;
    let base_fs = &base_nca.hdr[0x400 + base_sec_idx * 512..0x600 + base_sec_idx * 512];

    // Locate update BKTR section (crypto_type == 4)
    let upd_sec_idx = (0..4)
        .find(|&i| upd_nca.hdr[0x400 + i * 512 + 4] == 4)
        .ok_or("Expected one BKTR section in update Program NCA")?;
    verify_fs_header_hash(&upd_nca.hdr, upd_sec_idx).map_err(&upd_err)?;
    let upd_sec_start = u32_le(&upd_nca.hdr, 0x240 + upd_sec_idx * 16) as u64 * 512;
    let upd_sec_end = u32_le(&upd_nca.hdr, 0x244 + upd_sec_idx * 16) as u64 * 512;
    let upd_fs = &upd_nca.hdr[0x400 + upd_sec_idx * 512..0x600 + upd_sec_idx * 512];

    let Ivfc { levels, master } = parse_ivfc(upd_fs)?;

    // Parse BKTR relocation & subsection headers (at upd_fs[0x100..] and upd_fs[0x120..])
    if &upd_fs[0x110..0x114] != b"BKTR" || &upd_fs[0x130..0x134] != b"BKTR" {
        return Err("Missing BKTR magic in update FS header".into());
    }
    let reloc_off = u64_le(upd_fs, 0x100);
    let reloc_size = u64_le(upd_fs, 0x108) as usize;
    let subsec_off = u64_le(upd_fs, 0x120);
    let subsec_size = u64_le(upd_fs, 0x128) as usize;
    let upd_ctr_upper = reverse_8(&upd_fs[0x140..0x148]);

    let mut reloc_raw = vec![0u8; reloc_size];
    decrypt_ctr_range(
        &upd_file,
        upd_nca.offset,
        upd_sec_start + reloc_off,
        &upd_key,
        &upd_ctr_upper,
        &mut reloc_raw,
    )
    .map_err(&upd_err)?;
    let (relocs, reloc_total_size) = parse_reloc_table(&reloc_raw).map_err(&upd_err)?;

    let mut subsec_raw = vec![0u8; subsec_size];
    decrypt_ctr_range(
        &upd_file,
        upd_nca.offset,
        upd_sec_start + subsec_off,
        &upd_key,
        &upd_ctr_upper,
        &mut subsec_raw,
    )
    .map_err(&upd_err)?;
    let subsecs = parse_subsec_table(&subsec_raw).map_err(&upd_err)?;

    let ctx = BktrContext {
        base_file,
        base_nca_off: base_nca.offset,
        base_sec_off: base_sec_start,
        base_sec_size: base_sec_end - base_sec_start,
        base_key,
        base_ctr_upper: reverse_8(&base_fs[0x140..0x148]),
        base_ivfc: parse_ivfc(base_fs).ok(),
        upd_file,
        upd_nca_off: upd_nca.offset,
        upd_sec_off: upd_sec_start,
        upd_sec_size: upd_sec_end - upd_sec_start,
        upd_key,
        upd_ctr_upper,
        relocs,
        reloc_total_size,
        subsecs,
    };

    // Verify IVFC levels 0..4 in memory (parallel SHA-256 verification via rayon)
    let mut parent = master.to_vec();
    for lvl_idx in 0..5 {
        let lvl = levels[lvl_idx];
        let num_blocks = ((lvl.size as usize) + lvl.block_size - 1) / lvl.block_size;
        if parent.len() < num_blocks * 32 {
            return Err(format!("IVFC parent too small for level {lvl_idx}").into());
        }
        let mut buf = vec![0u8; lvl.size as usize];
        // Parallel read for large level 4 (~28 MiB)
        let stripe = (lvl.block_size * 64).max(1 << 20);
        buf.par_chunks_mut(stripe)
            .enumerate()
            .try_for_each(|(si, chunk)| {
                let off = lvl.offset + (si * stripe) as u64;
                ctx.read_virtual(off, chunk)
            })?;
        // Parallel SHA-256 verification
        (0..num_blocks).into_par_iter().try_for_each(|bi| {
            let start = bi * lvl.block_size;
            let end = (start + lvl.block_size).min(buf.len());
            ctx.verify_block(
                lvl_idx,
                bi,
                lvl.offset + start as u64,
                &buf[start..end],
                lvl.block_size,
                &parent[bi * 32..(bi + 1) * 32],
            )
        })?;
        parent = buf;
    }

    // Stream Level 5 (romfs.bin) in parallel batches, verifying against Level 4 + hashing on the fly
    let lvl5 = levels[5];
    let romfs_size = lvl5.size;
    let block_size = lvl5.block_size;
    let total_blocks = ((romfs_size + block_size as u64 - 1) / block_size as u64) as usize;
    if parent.len() < total_blocks * 32 {
        return Err("IVFC level 4 too small for level 5".into());
    }

    let parent_dir = output_dir.parent().ok_or("Invalid output directory")?;
    fs::create_dir_all(parent_dir).map_err(|e| format!("mkdir parent: {e}"))?;
    // Declared before the image's writer, so on an error the file is closed first: Windows deletes no open file
    let temp = TempDir::new(parent_dir)?;
    let tmp_dir = &temp.0;

    let image_path = tmp_dir.join("romfs.bin");
    let out_file = File::create(&image_path).map_err(|e| format!("create romfs.bin: {e}"))?;
    let mut writer = BufWriter::with_capacity(16 * 1024 * 1024, out_file);
    let mut romfs_hasher = Sha256::new();

    // Batch = 32 MiB (multiple of block_size), processed across rayon workers in 2 MiB stripes
    let batch_size: usize = ((32 * 1024 * 1024) / block_size).max(1) * block_size;
    let stripe_size: usize = ((2 * 1024 * 1024) / block_size).max(1) * block_size;
    let mut batch_buf = vec![0u8; batch_size];
    let mut written: u64 = 0;
    let mut last_emit = Instant::now();

    if progress {
        eprintln!("{{\"event\":\"progress\",\"done\":0,\"total\":{romfs_size}}}");
    }

    while written < romfs_size {
        let take = ((romfs_size - written) as usize).min(batch_size);
        let active = &mut batch_buf[..take];
        let base_block_idx = (written / block_size as u64) as usize;
        let base_virt = lvl5.offset + written;

        active
            .par_chunks_mut(stripe_size)
            .enumerate()
            .try_for_each(|(si, stripe)| {
                let s_off = (si * stripe_size) as u64;
                ctx.read_virtual(base_virt + s_off, stripe)?;
                let first_blk = base_block_idx + (si * stripe_size) / block_size;
                let n_blks = (stripe.len() + block_size - 1) / block_size;
                for b in 0..n_blks {
                    let b_start = b * block_size;
                    let b_end = (b_start + block_size).min(stripe.len());
                    let blk_idx = first_blk + b;
                    ctx.verify_block(
                        5,
                        blk_idx,
                        base_virt + s_off + b_start as u64,
                        &stripe[b_start..b_end],
                        block_size,
                        &parent[blk_idx * 32..(blk_idx + 1) * 32],
                    )?;
                }
                Ok::<(), MergeError>(())
            })?;

        writer
            .write_all(active)
            .map_err(|e| format!("write romfs.bin: {e}"))?;
        romfs_hasher.update(active);
        written += take as u64;

        if progress && last_emit.elapsed().as_millis() >= 250 {
            eprintln!("{{\"event\":\"progress\",\"done\":{written},\"total\":{romfs_size}}}");
            last_emit = Instant::now();
        }
    }
    writer.flush().map_err(|e| format!("flush romfs.bin: {e}"))?;
    drop(writer);

    if progress {
        eprintln!("{{\"event\":\"progress\",\"done\":{romfs_size},\"total\":{romfs_size}}}");
    }

    let digest_hex: String = romfs_hasher
        .finalize()
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect();

    let files = index_romfs(&image_path)?;
    let file_count = files.len();
    let report = IndexReport {
        status: "pass",
        romfs_size,
        romfs_sha256: digest_hex.clone(),
        files,
        integrity: "BKTR merge; all six IVFC levels verified",
    };
    let report_json =
        serde_json::to_string_pretty(&report).map_err(|e| format!("serialize index.json: {e}"))?;
    fs::write(tmp_dir.join("index.json"), format!("{report_json}\n"))
        .map_err(|e| format!("write index.json: {e}"))?;

    fs::rename(tmp_dir, output_dir).map_err(|e| format!("rename romfs dir: {e}"))?;

    Ok(MergeSummary {
        status: "pass",
        files: file_count,
        sha256: digest_hex,
        romfs_size,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    const BASE_KEY: [u8; 16] = [1; 16];
    const UPD_KEY: [u8; 16] = [2; 16];
    const BLOCK: usize = 64;

    fn scratch(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("xcx-builder-test-{name}-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    fn encrypt(data: &mut [u8], at: u64, key: &[u8; 16], upper: [u8; 8]) {
        let mut iv = [0u8; 16];
        iv[..8].copy_from_slice(&upper);
        iv[8..].copy_from_slice(&(at >> 4).to_be_bytes());
        Aes128Ctr::new(key.into(), &iv.into()).apply_keystream(data);
    }

    /// A merged section of 256 bytes: 0..80 from the base file at 32, 80..256 from the update at 16, whose bytes from
    /// 64 on have another subsection counter. Block 1 (64..128) holds data of both files. The base file's own level 5 is
    /// its bytes 32..96, with their hash in front.
    fn context(dir: &Path) -> (BktrContext, Vec<u8>) {
        let mut base: Vec<u8> = (0..128).collect();
        let hash = Sha256::digest(&base[32..96]);
        base[..32].copy_from_slice(&hash);
        let mut levels = [IvfcLevel::default(); 6];
        levels[4] = IvfcLevel { offset: 0, size: 32, block_size: BLOCK };
        levels[5] = IvfcLevel { offset: 32, size: 64, block_size: BLOCK };
        let mut upd: Vec<u8> = (0..192).map(|i| 255 - i as u8).collect();
        let mut merged = base[32..112].to_vec();
        merged.extend(&upd[16..192]);
        encrypt(&mut base, 0, &BASE_KEY, [3; 8]);
        encrypt(&mut upd[..64], 0, &UPD_KEY, [4, 4, 4, 4, 0, 0, 0, 7]);
        encrypt(&mut upd[64..], 64, &UPD_KEY, [4, 4, 4, 4, 0, 0, 0, 9]);
        fs::write(dir.join("base"), &base).unwrap();
        fs::write(dir.join("update"), &upd).unwrap();
        let reloc = |virt_offset, phys_offset, is_patch| RelocEntry {
            virt_offset,
            phys_offset,
            is_patch,
        };
        let ctx = BktrContext {
            base_file: File::open(dir.join("base")).unwrap(),
            base_nca_off: 0,
            base_sec_off: 0,
            base_sec_size: 128,
            base_key: BASE_KEY,
            base_ctr_upper: [3; 8],
            base_ivfc: Some(Ivfc { levels, master: [0; 32] }),
            upd_file: File::open(dir.join("update")).unwrap(),
            upd_nca_off: 0,
            upd_sec_off: 0,
            upd_sec_size: 192,
            upd_key: UPD_KEY,
            upd_ctr_upper: [4; 8],
            relocs: vec![reloc(0, 32, false), reloc(80, 16, true)],
            reloc_total_size: 256,
            subsecs: vec![
                SubsecEntry { offset: 0, ctr_val: 7 },
                SubsecEntry { offset: 64, ctr_val: 9 },
            ],
        };
        (ctx, merged)
    }

    #[test]
    fn reads_across_relocations_and_subsections() {
        let dir = scratch("read");
        let (ctx, merged) = context(&dir);
        for (from, to) in [(0, 256), (5, 21), (70, 90), (120, 200)] {
            let mut out = vec![0u8; to - from];
            ctx.read_virtual(from as u64, &mut out).unwrap();
            assert_eq!(out, merged[from..to], "{from}..{to}");
        }
        for at in [192, u64::MAX - 8] {
            // the end of the update's section and past it: an error, not a read of nothing for ever
            assert!(ctx.read_update_patch(at, &mut [0u8; 16]).is_err());
        }
        let past = ctx.read_virtual(250, &mut [0u8; 16]).unwrap_err();
        assert_eq!(past.input, Some(Input::Update));
        drop(ctx);
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_failed_block_names_the_file_it_came_from() {
        let dir = scratch("blame");
        let (ctx, merged) = context(&dir);
        for (block, text) in [
            // the base file's block is sound: the update's table sent the merge to the wrong place
            (0, "update file: IVFC level 5 block 0 failed"),
            (1, "base or update file: IVFC level 5 block 1 failed"),
            (2, "update file: IVFC level 5 block 2 failed"),
        ] {
            let at = block * BLOCK;
            let mut data = merged[at..at + BLOCK].to_vec();
            let hash = Sha256::digest(&data);
            let check = |data: &[u8]| ctx.verify_block(5, block, at as u64, data, BLOCK, &hash);
            check(&data).unwrap();
            data[3] ^= 1;
            assert_eq!(check(&data).unwrap_err().to_string(), text);
        }
        let mut base = fs::read(dir.join("base")).unwrap();
        base[40] ^= 1;
        fs::write(dir.join("base"), base).unwrap();
        for block in [0, 1] {
            let blamed = ctx.blame((block * BLOCK) as u64, BLOCK as u64);
            assert_eq!(blamed, if block == 0 { Input::Base } else { Input::Either });
        }
        // the last block of a level is hashed as if zeros filled it
        let mut padded = merged[..10].to_vec();
        padded.resize(BLOCK, 0);
        ctx.verify_block(5, 0, 0, &merged[..10], BLOCK, &Sha256::digest(&padded))
            .unwrap();
        drop(ctx);
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_file_that_ends_early_is_named() {
        let dir = scratch("short");
        let (mut ctx, _) = context(&dir);
        fs::write(dir.join("short"), [0u8; 40]).unwrap();
        ctx.base_file = File::open(dir.join("short")).unwrap();
        let e = ctx.read_virtual(0, &mut [0u8; 64]).unwrap_err();
        assert_eq!(e.to_string(), "base file: Truncated input");
        drop(ctx);
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn a_table_out_of_order_is_refused() {
        let table = |stride: usize, offsets: [u64; 2]| {
            let mut t = vec![0u8; 0x8000];
            t[4..8].copy_from_slice(&1u32.to_le_bytes());
            t[0x4004..0x4008].copy_from_slice(&2u32.to_le_bytes());
            for (i, o) in offsets.iter().enumerate() {
                let e = 0x4010 + i * stride;
                t[e..e + 8].copy_from_slice(&o.to_le_bytes());
            }
            t
        };
        assert_eq!(parse_reloc_table(&table(20, [0, 80])).unwrap().0.len(), 2);
        assert!(parse_reloc_table(&table(20, [80, 0])).is_err());
        assert!(parse_reloc_table(&table(20, [80, 80])).is_err());
        assert_eq!(parse_subsec_table(&table(16, [0, 80])).unwrap().len(), 2);
        assert!(parse_subsec_table(&table(16, [80, 0])).is_err());
        assert!(parse_subsec_table(&table(16, [80, 80])).is_err());
    }

    #[test]
    fn the_temp_folder_goes_with_a_failed_merge() {
        let dir = scratch("temp");
        let temp = TempDir::new(&dir).unwrap();
        let path = temp.0.clone();
        let name = path.file_name().unwrap().to_str().unwrap();
        assert!(name.starts_with("update-merge-"));
        fs::write(path.join("romfs.bin"), b"part").unwrap();
        drop(temp);
        assert!(!path.exists());
        fs::remove_dir_all(dir).unwrap();
    }
}
