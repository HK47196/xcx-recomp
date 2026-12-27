//! Fast parallel Switch NSP/XCI/BKTR RomFS merger, IVFC verifier, and SHA-256 hasher.
//!
//! Subcommands:
//!   xcx-builder sha256 <file> [--progress]
//!   xcx-builder merge-romfs --base <path> --update <path> --keys <prod.keys> --output <romfs_dir> [--progress]

mod bktr;
mod romfs;
mod switch;

use sha2::{Digest, Sha256};
use std::env;
use std::fs::File;
use std::io::{BufReader, Read};
use std::path::PathBuf;
use std::process;
use std::time::Instant;

fn usage() -> ! {
    eprintln!(
        "usage:\n  xcx-builder sha256 <file> [--progress]\n  \
         xcx-builder merge-romfs --base <nsp|xci> --update <nsp> --keys <prod.keys> --output <dir> [--progress]"
    );
    process::exit(2);
}

fn cmd_sha256(args: &[String]) -> Result<(), String> {
    let mut path: Option<PathBuf> = None;
    let mut progress = false;
    for a in args {
        if a == "--progress" {
            progress = true;
        } else if a.starts_with('-') {
            return Err(format!("unknown flag: {a}"));
        } else if path.is_none() {
            path = Some(PathBuf::from(a));
        } else {
            return Err(format!("unexpected argument: {a}"));
        }
    }
    let path = path.ok_or("missing file path")?;
    let f = File::open(&path).map_err(|e| format!("open {}: {e}", path.display()))?;
    let total = f
        .metadata()
        .map_err(|e| format!("stat {}: {e}", path.display()))?
        .len();
    let mut reader = BufReader::with_capacity(8 * 1024 * 1024, f);
    let mut buf = vec![0u8; 4 * 1024 * 1024];
    let mut hasher = Sha256::new();
    let mut done: u64 = 0;
    let mut last_emit = Instant::now();
    if progress {
        eprintln!("{{\"event\":\"progress\",\"done\":0,\"total\":{total}}}");
    }
    loop {
        let n = reader.read(&mut buf).map_err(|e| format!("read error: {e}"))?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
        done += n as u64;
        if progress && last_emit.elapsed().as_millis() >= 200 {
            eprintln!("{{\"event\":\"progress\",\"done\":{done},\"total\":{total}}}");
            last_emit = Instant::now();
        }
    }
    if progress {
        eprintln!("{{\"event\":\"progress\",\"done\":{done},\"total\":{total}}}");
    }
    let digest = hasher.finalize();
    let hex: String = digest.iter().map(|b| format!("{b:02x}")).collect();
    println!("{hex}");
    Ok(())
}

fn cmd_merge_romfs(args: &[String]) -> Result<(), String> {
    let mut base: Option<PathBuf> = None;
    let mut update: Option<PathBuf> = None;
    let mut keys: Option<PathBuf> = None;
    let mut output: Option<PathBuf> = None;
    let mut progress = false;

    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--base" => {
                i += 1;
                base = Some(PathBuf::from(args.get(i).ok_or("--base needs a value")?));
            }
            "--update" => {
                i += 1;
                update = Some(PathBuf::from(args.get(i).ok_or("--update needs a value")?));
            }
            "--keys" => {
                i += 1;
                keys = Some(PathBuf::from(args.get(i).ok_or("--keys needs a value")?));
            }
            "--output" => {
                i += 1;
                output = Some(PathBuf::from(args.get(i).ok_or("--output needs a value")?));
            }
            "--progress" => progress = true,
            other => return Err(format!("unknown argument: {other}")),
        }
        i += 1;
    }

    let base = base.ok_or("missing --base")?;
    let update = update.ok_or("missing --update")?;
    let keys = keys.ok_or("missing --keys")?;
    let output = output.ok_or("missing --output")?;

    let summary = bktr::merge_update_romfs(&base, &update, &keys, &output, progress)
        .map_err(|e| e.to_string())?;
    println!("{}", serde_json::to_string(&summary).unwrap());
    Ok(())
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    if args.is_empty() {
        usage();
    }
    let res = match args[0].as_str() {
        "sha256" => cmd_sha256(&args[1..]),
        "merge-romfs" => cmd_merge_romfs(&args[1..]),
        _ => usage(),
    };
    if let Err(e) = res {
        eprintln!("xcx-builder error: {e}");
        process::exit(1);
    }
}
