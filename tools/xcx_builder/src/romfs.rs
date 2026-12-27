//! RomFS directory & file table indexer (matches tools/vendor/macnativegames/extract_romfs.py).

use crate::switch::{read_vec_at, u32_le, u64_le};
use serde::Serialize;
use std::collections::HashSet;
use std::fs::File;
use std::path::Path;

#[derive(Debug, Serialize)]
pub struct RomfsFileEntry {
    pub path: String,
    pub offset: u64,
    pub size: u64,
}

pub fn index_romfs(path: &Path) -> Result<Vec<RomfsFileEntry>, String> {
    let f = File::open(path).map_err(|e| format!("open romfs.bin: {e}"))?;
    let length = f
        .metadata()
        .map_err(|e| format!("stat romfs.bin: {e}"))?
        .len();
    let hdr_bytes = read_vec_at(&f, 0, 80)?;
    let mut h = [0u64; 10];
    for i in 0..10 {
        h[i] = u64_le(&hdr_bytes, i * 8);
    }
    if h[0] != 80 {
        return Err("Invalid RomFS header".into());
    }
    for &(off, size) in &[(h[1], h[2]), (h[3], h[4]), (h[5], h[6]), (h[7], h[8])] {
        if off.checked_add(size).map_or(true, |end| end > length) {
            return Err("RomFS table bounds".into());
        }
    }
    let dirs = read_vec_at(&f, h[3], h[4] as usize)?;
    let entries = read_vec_at(&f, h[7], h[8] as usize)?;
    let data_base = h[9];

    let read_name = |table: &[u8], off: usize, n: usize| -> Result<String, String> {
        if off + n > table.len() {
            return Err("Name bounds".into());
        }
        let s = std::str::from_utf8(&table[off..off + n]).map_err(|_| "Invalid UTF-8 in RomFS")?;
        if s == "." || s == ".." || s.contains('/') || s.contains('\\') || s.contains('\0') {
            return Err("Unsafe path in RomFS".into());
        }
        Ok(s.to_string())
    };

    let mut files = Vec::new();
    let mut seen_dirs = HashSet::new();
    let mut seen_files = HashSet::new();
    let mut paths = HashSet::new();
    let mut todo: Vec<(u32, String)> = vec![(0, String::new())];

    while let Some((off, parent)) = todo.pop() {
        let off_us = off as usize;
        if !seen_dirs.insert(off) || off_us + 24 > dirs.len() {
            return Err("Invalid/cyclic directory".into());
        }
        let sibling = u32_le(&dirs, off_us + 4);
        let child = u32_le(&dirs, off_us + 8);
        let mut file_off = u32_le(&dirs, off_us + 12);
        let name_len = u32_le(&dirs, off_us + 20) as usize;
        let part = read_name(&dirs, off_us + 24, name_len)?;
        let prefix = if part.is_empty() {
            parent.clone()
        } else {
            format!("{parent}{part}/")
        };
        if sibling != 0xffff_ffff {
            todo.push((sibling, parent));
        }
        if child != 0xffff_ffff {
            todo.push((child, prefix.clone()));
        }
        while file_off != 0xffff_ffff {
            let fo = file_off as usize;
            if !seen_files.insert(file_off) || fo + 32 > entries.len() {
                return Err("Invalid/cyclic file".into());
            }
            let next_file = u32_le(&entries, fo + 4);
            let data = u64_le(&entries, fo + 8);
            let size = u64_le(&entries, fo + 16);
            let fn_len = u32_le(&entries, fo + 28) as usize;
            let fname = read_name(&entries, fo + 32, fn_len)?;
            if fname.is_empty() {
                return Err("Empty file name".into());
            }
            let full = format!("{prefix}{fname}");
            let abs_off = data_base
                .checked_add(data)
                .ok_or("RomFS file offset overflow")?;
            if !paths.insert(full.clone())
                || abs_off.checked_add(size).map_or(true, |end| end > length)
            {
                return Err("Duplicate/out-of-bounds file".into());
            }
            files.push(RomfsFileEntry {
                path: full,
                offset: abs_off,
                size,
            });
            file_off = next_file;
        }
    }
    files.sort_by(|a, b| a.path.cmp(&b.path));
    Ok(files)
}
