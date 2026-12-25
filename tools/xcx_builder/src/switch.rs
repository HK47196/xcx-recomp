//! Switch container (NSP/PFS0, XCI/HFS0), prod.keys, common ticket, and NCA3 header parsing.

use aes::cipher::{BlockDecrypt, BlockEncrypt, KeyInit};
use aes::Aes128;
use sha2::{Digest, Sha256};
use std::collections::{HashMap, HashSet};
use std::fs::File;
use std::path::Path;

pub const XCX_BASE_TITLE_ID: u64 = 0x0100_4530_19AA_8000;
pub const XCX_UPDATE_TITLE_ID: u64 = 0x0100_4530_19AA_8800;

/// Platform-independent positional read (lock-free across threads).
#[cfg(windows)]
pub fn read_exact_at(file: &File, offset: u64, buf: &mut [u8]) -> Result<(), String> {
    use std::os::windows::fs::FileExt;
    let mut done = 0;
    while done < buf.len() {
        let n = file
            .seek_read(&mut buf[done..], offset + done as u64)
            .map_err(|e| format!("read error at {offset:#x}: {e}"))?;
        if n == 0 {
            return Err("Truncated input".into());
        }
        done += n;
    }
    Ok(())
}

#[cfg(unix)]
pub fn read_exact_at(file: &File, offset: u64, buf: &mut [u8]) -> Result<(), String> {
    use std::os::unix::fs::FileExt;
    let mut done = 0;
    while done < buf.len() {
        let n = file
            .read_at(&mut buf[done..], offset + done as u64)
            .map_err(|e| format!("read error at {offset:#x}: {e}"))?;
        if n == 0 {
            return Err("Truncated input".into());
        }
        done += n;
    }
    Ok(())
}

pub fn read_vec_at(file: &File, offset: u64, len: usize) -> Result<Vec<u8>, String> {
    if len > 512 * 1024 * 1024 {
        return Err("Invalid/big read".into());
    }
    let mut buf = vec![0u8; len];
    read_exact_at(file, offset, &mut buf)?;
    Ok(buf)
}

pub fn u32_le(b: &[u8], off: usize) -> u32 {
    u32::from_le_bytes(b[off..off + 4].try_into().unwrap())
}

pub fn u64_le(b: &[u8], off: usize) -> u64 {
    u64::from_le_bytes(b[off..off + 8].try_into().unwrap())
}

#[derive(Debug, Clone)]
pub struct PartitionEntry {
    pub name: String,
    pub offset: u64,
    pub size: u64,
}

fn partition_entries(
    file: &File,
    offset: u64,
    bound: u64,
    magic: &[u8; 4],
    stride: usize,
) -> Result<Vec<PartitionEntry>, String> {
    if bound < 16 {
        return Err("Truncated partition header".into());
    }
    let hdr = read_vec_at(file, offset, 16)?;
    if &hdr[0..4] != magic {
        return Err(format!("Expected {}", String::from_utf8_lossy(magic)));
    }
    let count = u32_le(&hdr, 4) as usize;
    let strings_size = u32_le(&hdr, 8) as usize;
    if count > 4096 || strings_size > 1024 * 1024 {
        return Err("Invalid partition table".into());
    }
    let table_size = 16 + count * stride + strings_size;
    if (table_size as u64) > bound {
        return Err("Partition table out of bounds".into());
    }
    let raw = read_vec_at(file, offset, table_size)?;
    let strings = &raw[16 + count * stride..];
    let mut entries = Vec::with_capacity(count);
    let mut seen = HashSet::new();
    for i in 0..count {
        let base = 16 + i * stride;
        let off = u64_le(&raw, base);
        let size = u64_le(&raw, base + 8);
        let name_off = u32_le(&raw, base + 16) as usize;
        if name_off >= strings.len() {
            return Err("Invalid partition filename offset".into());
        }
        let nul = strings[name_off..]
            .iter()
            .position(|&c| c == 0)
            .ok_or("Unterminated partition filename")?;
        let name = std::str::from_utf8(&strings[name_off..name_off + nul])
            .map_err(|_| "Invalid UTF-8 partition filename")?
            .to_string();
        if name.is_empty()
            || name == "."
            || name == ".."
            || name.contains('/')
            || name.contains('\\')
        {
            return Err("Unsafe partition filename".into());
        }
        if !seen.insert(name.clone()) {
            return Err("Duplicate partition filename".into());
        }
        let end_rel = (table_size as u64)
            .checked_add(off)
            .and_then(|v| v.checked_add(size))
            .ok_or("Partition entry overflow")?;
        if end_rel > bound {
            return Err("Partition entry out of bounds".into());
        }
        entries.push(PartitionEntry {
            name,
            offset: offset + table_size as u64 + off,
            size,
        });
    }
    Ok(entries)
}

pub fn container_entries(file: &File, size: u64) -> Result<(&'static str, Vec<PartitionEntry>), String> {
    let magic = read_vec_at(file, 0, 4)?;
    if &magic == b"PFS0" {
        return Ok(("nsp", partition_entries(file, 0, size, b"PFS0", 24)?));
    }
    if size < 0x138 || &read_vec_at(file, 0x100, 4)? != b"HEAD" {
        return Err("Expected an XCI or NSP (PFS0) game file".into());
    }
    let root = u64_le(&read_vec_at(file, 0x130, 8)?, 0);
    if root >= size {
        return Err("Invalid XCI root offset".into());
    }
    let parts = partition_entries(file, root, size - root, b"HFS0", 64)?;
    let secure: Vec<_> = parts.into_iter().filter(|e| e.name == "secure").collect();
    if secure.len() != 1 {
        return Err("Expected one XCI secure partition".into());
    }
    let sec = &secure[0];
    Ok(("xci", partition_entries(file, sec.offset, sec.size, b"HFS0", 64)?))
}

pub fn load_keys(path: &Path) -> Result<HashMap<String, Vec<u8>>, String> {
    let text = std::fs::read_to_string(path).map_err(|e| format!("read keys: {e}"))?;
    let mut keys = HashMap::new();
    for (idx, raw_line) in text.lines().enumerate() {
        let line = raw_line.split('#').next().unwrap_or("").trim();
        if let Some((k, v)) = line.split_once('=') {
            let name = k.trim().to_ascii_lowercase();
            let hex_str = v.trim();
            let bytes = decode_hex(hex_str)
                .map_err(|_| format!("Invalid key encoding at line {}", idx + 1))?;
            keys.insert(name, bytes);
        }
    }
    Ok(keys)
}

fn decode_hex(s: &str) -> Result<Vec<u8>, ()> {
    if s.len() % 2 != 0 {
        return Err(());
    }
    let b = s.as_bytes();
    let mut out = Vec::with_capacity(s.len() / 2);
    for i in (0..b.len()).step_by(2) {
        let hi = hex_nibble(b[i])?;
        let lo = hex_nibble(b[i + 1])?;
        out.push((hi << 4) | lo);
    }
    Ok(out)
}

fn hex_nibble(c: u8) -> Result<u8, ()> {
    match c {
        b'0'..=b'9' => Ok(c - b'0'),
        b'a'..=b'f' => Ok(c - b'a' + 10),
        b'A'..=b'F' => Ok(c - b'A' + 10),
        _ => Err(()),
    }
}

pub fn common_tickets(
    file: &File,
    entries: &[PartitionEntry],
) -> Result<HashMap<[u8; 16], [u8; 16]>, String> {
    let mut tickets: HashMap<[u8; 16], [u8; 16]> = HashMap::new();
    for e in entries {
        if !e.name.to_ascii_lowercase().ends_with(".tik") {
            continue;
        }
        if e.size < 4 {
            return Err("Truncated NSP ticket".into());
        }
        let sig = u32_le(&read_vec_at(file, e.offset, 4)?, 0);
        let body: u64 = match sig {
            0x10000 | 0x10003 => 0x240,
            0x10001 | 0x10004 => 0x140,
            0x10002 | 0x10005 => 0x80,
            _ => return Err("Unsupported NSP ticket signature type".into()),
        };
        if e.size < body + 0x180 {
            return Err("Truncated NSP ticket body".into());
        }
        let data = read_vec_at(file, e.offset + body, 0x180)?;
        if data[0x141] != 0 {
            return Err("Personalized NSP tickets are unsupported; a common ticket is required".into());
        }
        let mut rights = [0u8; 16];
        let mut key = [0u8; 16];
        rights.copy_from_slice(&data[0x160..0x170]);
        key.copy_from_slice(&data[0x40..0x50]);
        if let Some(prev) = tickets.get(&rights) {
            if prev != &key {
                return Err("Conflicting NSP tickets".into());
            }
        }
        tickets.insert(rights, key);
    }
    Ok(tickets)
}

/// Nintendo Switch NCA header AES-128-XTS decryption (512-byte sectors, big-endian sector tweak).
fn nca_xts_decrypt_sector(key1: &Aes128, key2: &Aes128, sector_idx: u128, src: &[u8], dst: &mut [u8]) {
    let mut tweak = aes::Block::from(sector_idx.to_be_bytes());
    key2.encrypt_block(&mut tweak);
    for (s_chunk, d_chunk) in src.chunks_exact(16).zip(dst.chunks_exact_mut(16)) {
        let mut block = aes::Block::default();
        for i in 0..16 {
            block[i] = s_chunk[i] ^ tweak[i];
        }
        key1.decrypt_block(&mut block);
        for i in 0..16 {
            d_chunk[i] = block[i] ^ tweak[i];
        }
        // GF(2^128) multiply by x (IEEE P1619 little-endian polynomial x^128 + x^7 + x^2 + x + 1)
        let mut carry = 0u8;
        for byte in tweak.iter_mut() {
            let next_carry = *byte >> 7;
            *byte = (*byte << 1) | carry;
            carry = next_carry;
        }
        if carry != 0 {
            tweak[0] ^= 0x87;
        }
    }
}

pub fn read_nca_header(
    file: &File,
    offset: u64,
    size: u64,
    keys: &HashMap<String, Vec<u8>>,
) -> Result<[u8; 0xc00], String> {
    if size < 0xc00 {
        return Err("Truncated NCA header".into());
    }
    let hk = keys
        .get("header_key")
        .ok_or("Missing header_key in prod.keys")?;
    if hk.len() != 32 {
        return Err("header_key must be 32 bytes".into());
    }
    let key1 = Aes128::new_from_slice(&hk[0..16]).unwrap();
    let key2 = Aes128::new_from_slice(&hk[16..32]).unwrap();
    let raw = read_vec_at(file, offset, 0xc00)?;
    let mut hdr = [0u8; 0xc00];
    for s in 0..6 {
        nca_xts_decrypt_sector(
            &key1,
            &key2,
            s as u128,
            &raw[s * 512..(s + 1) * 512],
            &mut hdr[s * 512..(s + 1) * 512],
        );
    }
    if &hdr[0x200..0x204] != b"NCA3" {
        return Err("Expected NCA3 (check prod.keys and the game file)".into());
    }
    if u64_le(&hdr, 0x208) != size {
        return Err("NCA size does not match container entry".into());
    }
    for i in 0..4 {
        let start = u32_le(&hdr, 0x240 + i * 16) as u64;
        let end = u32_le(&hdr, 0x244 + i * 16) as u64;
        if !(start == 0 && end == 0) {
            if !(0xc00 <= start * 512 && start < end && end * 512 <= size) {
                return Err("NCA section out of bounds".into());
            }
        }
    }
    Ok(hdr)
}

pub fn nca_ctr_key(
    hdr: &[u8; 0xc00],
    keys: &HashMap<String, Vec<u8>>,
    tickets: &HashMap<[u8; 16], [u8; 16]>,
) -> Result<[u8; 16], String> {
    let raw_gen = hdr[0x206].max(hdr[0x220]);
    let generation = raw_gen.saturating_sub(1);
    let rights: [u8; 16] = hdr[0x230..0x240].try_into().unwrap();
    if rights != [0u8; 16] {
        let enc_tk = tickets
            .get(&rights)
            .ok_or("Missing common ticket for rights-managed NCA in the NSP")?;
        let keyname = format!("titlekek_{generation:02x}");
        let tkek = keys
            .get(&keyname)
            .ok_or_else(|| format!("Missing {keyname} in prod.keys"))?;
        let cipher = Aes128::new_from_slice(tkek).map_err(|_| format!("Invalid {keyname}"))?;
        let mut block = aes::Block::from(*enc_tk);
        cipher.decrypt_block(&mut block);
        return Ok(block.into());
    }
    let area = match hdr[0x207] {
        0 => "application",
        1 => "ocean",
        2 => "system",
        _ => return Err("Unsupported NCA key area".into()),
    };
    let keyname = format!("key_area_key_{area}_{generation:02x}");
    let kak = keys
        .get(&keyname)
        .ok_or_else(|| format!("Missing {keyname} in prod.keys"))?;
    let cipher = Aes128::new_from_slice(kak).map_err(|_| format!("Invalid {keyname}"))?;
    let mut block = aes::Block::from(<[u8; 16]>::try_from(&hdr[0x320..0x330]).unwrap());
    cipher.decrypt_block(&mut block);
    Ok(block.into())
}

#[allow(dead_code)]
pub struct NcaInfo {
    pub name: String,
    pub offset: u64,
    pub size: u64,
    pub content_type: u8,
    pub title_id: u64,
    pub hdr: [u8; 0xc00],
}

pub fn nca_inventory(
    file: &File,
    entries: &[PartitionEntry],
    keys: &HashMap<String, Vec<u8>>,
) -> Result<Vec<NcaInfo>, String> {
    let mut out = Vec::new();
    for e in entries {
        if !e.name.to_ascii_lowercase().ends_with(".nca") {
            continue;
        }
        let hdr = read_nca_header(file, e.offset, e.size, keys)?;
        out.push(NcaInfo {
            name: e.name.clone(),
            offset: e.offset,
            size: e.size,
            content_type: hdr[0x205],
            title_id: u64_le(&hdr, 0x210),
            hdr,
        });
    }
    Ok(out)
}

fn is_bktr(hdr: &[u8; 0xc00]) -> bool {
    (0..4).any(|i| hdr[0x400 + i * 512 + 4] == 4)
}

/// records without the update a combined XCI bundles (tools/package_select.py base_records): Meta NCAs of another
/// title and BKTR Program NCAs. A package with no base Meta NCA is left as it is, so an update or another game still
/// fails the checks of select_program_nca.
fn base_records(records: Vec<NcaInfo>) -> Vec<NcaInfo> {
    let has_base_meta = records
        .iter()
        .any(|r| r.content_type == 1 && r.title_id == XCX_BASE_TITLE_ID);
    if !has_base_meta {
        return records;
    }
    records
        .into_iter()
        .filter(|r| {
            !(r.content_type == 1 && r.title_id != XCX_BASE_TITLE_ID)
                && !(r.content_type == 0 && is_bktr(&r.hdr))
        })
        .collect()
}

pub fn select_program_nca(records: Vec<NcaInfo>, update: bool) -> Result<NcaInfo, String> {
    if update {
        if !records
            .iter()
            .all(|r| r.title_id == XCX_BASE_TITLE_ID || r.title_id == XCX_UPDATE_TITLE_ID)
        {
            return Err("Mixed-title update package".into());
        }
        let mut progs: Vec<_> = records.into_iter().filter(|r| r.content_type == 0).collect();
        if progs.len() != 1 {
            return Err("Expected one update Program NCA; combined packages are unsupported".into());
        }
        let p = progs.pop().unwrap();
        if p.title_id != XCX_BASE_TITLE_ID {
            return Err("Update belongs to another game".into());
        }
        if !is_bktr(&p.hdr) {
            return Err("Expected a BKTR update, not a base game".into());
        }
        return Ok(p);
    }
    let records = base_records(records);
    let meta_bad = records
        .iter()
        .filter(|r| r.content_type == 1)
        .any(|r| r.title_id != XCX_BASE_TITLE_ID);
    if meta_bad || records.iter().filter(|r| r.content_type == 1).count() > 1 {
        return Err("Expected base game metadata; updates, DLC and combined packages are unsupported".into());
    }
    let mut progs: Vec<_> = records.into_iter().filter(|r| r.content_type == 0).collect();
    if progs.len() != 1 {
        return Err("Expected one base Program NCA; updates, DLC and combined packages are unsupported".into());
    }
    let p = progs.pop().unwrap();
    if p.title_id != XCX_BASE_TITLE_ID {
        return Err("Expected Xenoblade Chronicles X: Definitive Edition base game".into());
    }
    Ok(p)
}

pub fn verify_fs_header_hash(hdr: &[u8; 0xc00], section: usize) -> Result<(), String> {
    let fs = &hdr[0x400 + section * 512..0x600 + section * 512];
    let expected = &hdr[0x280 + section * 32..0x2a0 + section * 32];
    let actual = Sha256::digest(fs);
    if actual.as_slice() != expected {
        return Err(format!("FS header hash mismatch on section {section}"));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn unhex(s: &str) -> Vec<u8> {
        decode_hex(s).unwrap()
    }

    /// IEEE P1619 AES-128-XTS vectors 1 and 2. The standard writes the sector number little-endian and an NCA header
    /// big-endian, so vector 2's is passed byte-swapped.
    #[test]
    fn xts_matches_the_ieee_vectors() {
        let cases = [
            (
                [0u8; 16],
                [0u8; 16],
                0u128,
                "917cf69ebd68b2ec9b9fe9a3eadda692cd43d2f59598ed858c02c2652fbf922e",
                [0u8; 32],
            ),
            (
                [0x11; 16],
                [0x22; 16],
                0x3333333333u128 << 88,
                "c454185e6a16936e39334038acef838bfb186fff7480adc4289382ecd6d394f0",
                [0x44; 32],
            ),
        ];
        for (k1, k2, sector, cipher, plain) in cases {
            let mut out = [0u8; 32];
            nca_xts_decrypt_sector(
                &Aes128::new(&k1.into()),
                &Aes128::new(&k2.into()),
                sector,
                &unhex(cipher),
                &mut out,
            );
            assert_eq!(out, plain);
        }
    }

    fn nca(name: &str, content_type: u8, title_id: u64, bktr: bool) -> NcaInfo {
        let mut hdr = [0u8; 0xc00];
        if bktr {
            hdr[0x400 + 512 + 4] = 4;
        }
        NcaInfo {
            name: name.into(),
            offset: 0,
            size: 0,
            content_type,
            title_id,
            hdr,
        }
    }

    #[test]
    fn a_combined_xci_gives_its_base_program() {
        let picked = select_program_nca(
            vec![
                nca("update meta", 1, XCX_UPDATE_TITLE_ID, false),
                nca("update program", 0, XCX_BASE_TITLE_ID, true),
                nca("base meta", 1, XCX_BASE_TITLE_ID, false),
                nca("base program", 0, XCX_BASE_TITLE_ID, false),
            ],
            false,
        );
        assert_eq!(picked.unwrap().name, "base program");
    }

    #[test]
    fn an_update_or_another_game_is_no_base() {
        let update = || {
            vec![
                nca("meta", 1, XCX_UPDATE_TITLE_ID, false),
                nca("program", 0, XCX_BASE_TITLE_ID, true),
            ]
        };
        assert!(select_program_nca(update(), false).is_err());
        assert_eq!(select_program_nca(update(), true).unwrap().name, "program");
        let other = vec![nca("meta", 1, 1, false), nca("program", 0, 1, false)];
        assert!(select_program_nca(other, false).is_err());
    }
}
