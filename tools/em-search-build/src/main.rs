//! em-search-build: reflectmaps search pack (Tantivy index directory) ->
//! espmaps search index (.emsx), laid out for small, fast reads from an SD
//! card. See docs/FORMATS.md.
//!
//! Usage:
//!   em-search-build INDEX_DIR OUTPUT.emsx            convert a pack
//!   em-search-build --dump INDEX_DIR > records.jsonl  print the records
//!   em-search-build --jsonl records.jsonl OUTPUT.emsx build from records

use anyhow::{bail, Context, Result};
use std::collections::HashMap;
use std::ffi::{CStr, CString};
use std::io::{BufRead, BufWriter, Write};
use std::os::raw::{c_char, c_int};
use std::path::Path;
use tantivy::schema::Value;
use tantivy::{Index, TantivyDocument};

extern "C" {
    fn em_normalize(input: *const c_char, out: *mut c_char, outlen: c_int) -> c_int;
}

fn normalize(s: &str) -> String {
    if s.is_empty() {
        return String::new();
    }
    let c = CString::new(s.replace('\0', " ")).unwrap();
    let mut buf = vec![0 as c_char; 4096];
    unsafe {
        em_normalize(c.as_ptr(), buf.as_mut_ptr(), buf.len() as c_int);
        CStr::from_ptr(buf.as_ptr()).to_string_lossy().into_owned()
    }
}

#[derive(Debug, Clone, Default)]
struct Rec {
    kind: String,
    name: String,
    label: String,
    category: String,
    norm: String,
    number: String,
    zip: String,
    lat: f64,
    lon: f64,
    importance: f64,
    phone: String,
    website: String,
    addrs: Vec<(String, f64, f64)>,
}

fn kind_code(k: &str) -> u8 {
    match k {
        "place" => 0,
        "street" => 1,
        "address" => 2,
        "city" => 3,
        "town" => 4,
        "village" => 5,
        "county" => 6,
        "state" => 7,
        "zip" => 8,
        "neighborhood" => 9,
        _ => 10,
    }
}

fn read_tantivy(dir: &Path) -> Result<Vec<Rec>> {
    let index = Index::open_in_dir(dir).with_context(|| format!("opening {}", dir.display()))?;
    let schema = index.schema();
    let field = |n: &str| schema.get_field(n).ok();
    let (f_kind, f_name, f_label, f_cat, f_norm, f_num, f_zip, f_lat, f_lon, f_imp, f_phone, f_web) = (
        field("kind"),
        field("name"),
        field("label"),
        field("category"),
        field("norm"),
        field("number"),
        field("zip"),
        field("lat"),
        field("lon"),
        field("importance"),
        field("phone"),
        field("website"),
    );
    let reader = index.reader()?;
    let searcher = reader.searcher();
    let mut out = Vec::new();
    for (si, seg) in searcher.segment_readers().iter().enumerate() {
        let store = seg.get_store_reader(64)?;
        let alive = seg.alive_bitset();
        for doc_id in 0..seg.max_doc() {
            if let Some(a) = alive {
                if !a.is_alive(doc_id) {
                    continue;
                }
            }
            let doc: TantivyDocument = store.get(doc_id)?;
            let s = |f: Option<tantivy::schema::Field>| -> String {
                f.and_then(|f| doc.get_first(f).and_then(|v| v.as_str().map(str::to_string))).unwrap_or_default()
            };
            let n = |f: Option<tantivy::schema::Field>| -> f64 {
                f.and_then(|f| doc.get_first(f).and_then(|v| v.as_f64())).unwrap_or_default()
            };
            out.push(Rec {
                kind: s(f_kind),
                name: s(f_name),
                label: s(f_label),
                category: s(f_cat),
                norm: s(f_norm),
                number: s(f_num),
                zip: s(f_zip),
                lat: n(f_lat),
                lon: n(f_lon),
                importance: n(f_imp),
                phone: s(f_phone),
                website: s(f_web),
                addrs: Vec::new(),
            });
        }
        let _ = si;
    }
    Ok(out)
}

fn to_json(r: &Rec) -> serde_json::Value {
    serde_json::json!({
        "kind": r.kind, "name": r.name, "label": r.label, "category": r.category, "norm": r.norm,
        "number": r.number, "zip": r.zip, "lat": r.lat, "lon": r.lon, "importance": r.importance,
        "phone": r.phone, "website": r.website,
    })
}

fn from_json(v: &serde_json::Value) -> Rec {
    let s = |k: &str| v.get(k).and_then(|x| x.as_str()).unwrap_or("").to_string();
    let n = |k: &str| v.get(k).and_then(|x| x.as_f64()).unwrap_or(0.0);
    Rec {
        kind: s("kind"),
        name: s("name"),
        label: s("label"),
        category: s("category"),
        norm: s("norm"),
        number: s("number"),
        zip: s("zip"),
        lat: n("lat"),
        lon: n("lon"),
        importance: n("importance"),
        phone: s("phone"),
        website: s("website"),
        addrs: Vec::new(),
    }
}

fn leading_number(s: &str) -> Option<u64> {
    let d: String = s.trim().chars().take_while(|c| c.is_ascii_digit()).collect();
    d.parse().ok()
}

/// Folds address records into their street: a street record holds the house
/// numbers and positions of its addresses.
fn group_addresses(recs: Vec<Rec>) -> Vec<Rec> {
    let mut out: Vec<Rec> = Vec::with_capacity(recs.len() / 4);
    let mut street_idx: HashMap<(String, String), usize> = HashMap::new();
    let mut addrs: Vec<Rec> = Vec::new();
    for r in recs {
        match r.kind.as_str() {
            "address" => addrs.push(r),
            "street" => {
                let town = r.label.split(", ").next().unwrap_or("").to_string();
                let key = (normalize(&r.name), normalize(&town));
                if street_idx.contains_key(&key) {
                    continue; // duplicate street record
                }
                street_idx.insert(key, out.len());
                out.push(r);
            }
            _ => out.push(r),
        }
    }
    let mut made = 0usize;
    for a in addrs {
        let name = a.name.trim();
        let (num, street) = match name.split_once(' ') {
            Some((n, s)) if n.chars().next().is_some_and(|c| c.is_ascii_digit()) => (n.to_string(), s.to_string()),
            _ => continue,
        };
        let town = a.label.split(", ").next().unwrap_or("").to_string();
        let key = (normalize(&street), normalize(&town));
        let idx = match street_idx.get(&key) {
            Some(&i) => i,
            None => {
                let label = a.label.clone();
                let norm = normalize(&format!("{street} {label}"));
                out.push(Rec {
                    kind: "street".into(),
                    name: street.clone(),
                    label,
                    norm,
                    zip: a.zip.clone(),
                    lat: a.lat,
                    lon: a.lon,
                    importance: 0.1,
                    ..Default::default()
                });
                made += 1;
                street_idx.insert(key, out.len() - 1);
                out.len() - 1
            }
        };
        out[idx].addrs.push((num, a.lat, a.lon));
    }
    // Sort house numbers; place streets made from addresses at their middle address.
    for r in out.iter_mut() {
        if r.addrs.is_empty() {
            continue;
        }
        r.addrs.sort_by(|a, b| (leading_number(&a.0), &a.0).cmp(&(leading_number(&b.0), &b.0)));
        r.addrs.dedup_by(|a, b| a.0 == b.0);
        if r.importance <= 0.1 && r.kind == "street" && r.phone.is_empty() {
            let m = &r.addrs[r.addrs.len() / 2];
            if r.lat == 0.0 && r.lon == 0.0 {
                r.lat = m.1;
                r.lon = m.2;
            }
        }
    }
    eprintln!("[group] {} records ({} streets made from addresses)", out.len(), made);
    out
}

fn hilbert(lat: f64, lon: f64) -> u64 {
    let n: u64 = 1 << 31;
    let mut x = (((lon + 180.0) / 360.0 * n as f64) as u64).min(n - 1);
    let mut y = (((lat + 90.0) / 180.0 * n as f64) as u64).min(n - 1);
    let mut d = 0u64;
    let mut s = n / 2;
    while s > 0 {
        let rx = u64::from(x & s > 0);
        let ry = u64::from(y & s > 0);
        d += s * s * ((3 * rx) ^ ry);
        if ry == 0 {
            if rx == 1 {
                x = n - 1 - x;
                y = n - 1 - y;
            }
            std::mem::swap(&mut x, &mut y);
        }
        s /= 2;
    }
    d
}

fn varint(out: &mut Vec<u8>, mut v: u64) {
    while v >= 0x80 {
        out.push((v as u8) | 0x80);
        v >>= 7;
    }
    out.push(v as u8);
}

fn put_str(out: &mut Vec<u8>, s: &str) {
    let b = s.as_bytes();
    let b = &b[..b.len().min(1000)];
    varint(out, b.len() as u64);
    out.extend_from_slice(b);
}

fn zigzag(v: i64) -> u64 {
    ((v << 1) ^ (v >> 63)) as u64
}

const FLAG_NAME: u8 = 0x10;
const FLAG_CAT: u8 = 0x20;

fn build(mut recs: Vec<Rec>, out_path: &Path) -> Result<()> {
    // The packs' text was normalized by reflectmaps' Rust code; run it
    // through the device's normalizer so index and queries agree exactly.
    let mut changed = 0usize;
    for r in recs.iter_mut() {
        let n2 = normalize(&r.norm);
        if n2 != r.norm {
            changed += 1;
            r.norm = n2;
        }
    }
    eprintln!("[norm] {changed} records re-normalized");
    recs.retain(|r| r.lat.is_finite() && r.lon.is_finite() && !(r.lat == 0.0 && r.lon == 0.0) && !r.name.is_empty());
    recs.sort_by_key(|r| hilbert(r.lat, r.lon));
    let n = recs.len();
    if n == 0 {
        bail!("no records");
    }
    let (mut min_lat, mut min_lon, mut max_lat, mut max_lon) = (90.0f64, 180.0f64, -90.0f64, -180.0f64);
    for r in &recs {
        min_lat = min_lat.min(r.lat);
        max_lat = max_lat.max(r.lat);
        min_lon = min_lon.min(r.lon);
        max_lon = max_lon.max(r.lon);
    }
    let qlat = |v: f64| -> u16 { (((v - min_lat) / (max_lat - min_lat).max(1e-9)) * 65535.0).round() as u16 };
    let qlon = |v: f64| -> u16 { (((v - min_lon) / (max_lon - min_lon).max(1e-9)) * 65535.0).round() as u16 };

    // Postings.
    let mut tokmap: HashMap<String, Vec<(u32, u8)>> = HashMap::new();
    for (i, r) in recs.iter().enumerate() {
        let mut name_norm = normalize(&r.name);
        if let Some(rest) = name_norm.strip_prefix("street ") {
            name_norm = format!("{name_norm} saint {rest}");
        }
        let name_toks: Vec<&str> = name_norm.split(' ').filter(|t| !t.is_empty()).collect();
        let cat_norm = normalize(&r.category.replace(['_', '-'], " "));
        let cat_toks: Vec<&str> = cat_norm.split(' ').filter(|t| !t.is_empty()).collect();
        let mut seen: HashMap<&str, u8> = HashMap::new();
        for t in r.norm.split(' ').chain(name_toks.iter().copied()).filter(|t| !t.is_empty()) {
            if t.len() > 40 {
                continue;
            }
            let mut f = 0u8;
            if name_toks.contains(&t) {
                f |= FLAG_NAME;
            }
            if cat_toks.contains(&t) {
                f |= FLAG_CAT;
            }
            *seen.entry(t).or_insert(0) |= f;
        }
        for (t, f) in seen {
            tokmap.entry(t.to_string()).or_default().push((i as u32, f));
        }
    }
    let mut tokens: Vec<(String, Vec<(u32, u8)>)> = tokmap.into_iter().collect();
    tokens.sort_by(|a, b| a.0.as_bytes().cmp(b.0.as_bytes()));

    let f = std::fs::File::create(out_path)?;
    let mut w = BufWriter::with_capacity(4 << 20, f);
    let mut pos: u64 = 128;
    w.write_all(&[0u8; 128])?;
    let mut offs = [0u64; 5];

    // Token entries + strings.
    offs[0] = pos;
    let mut blob: Vec<u8> = Vec::new();
    let mut post_first: u32 = 0;
    for (t, list) in &tokens {
        let mut e = Vec::with_capacity(12);
        e.extend_from_slice(&(blob.len() as u32).to_le_bytes());
        e.extend_from_slice(&post_first.to_le_bytes());
        e.extend_from_slice(&(list.len() as u32).to_le_bytes());
        w.write_all(&e)?;
        pos += 12;
        blob.extend_from_slice(t.as_bytes());
        post_first += list.len() as u32;
    }
    let mut e = Vec::with_capacity(12);
    e.extend_from_slice(&(blob.len() as u32).to_le_bytes());
    e.extend_from_slice(&post_first.to_le_bytes());
    e.extend_from_slice(&0u32.to_le_bytes());
    w.write_all(&e)?;
    pos += 12;
    offs[1] = pos;
    w.write_all(&blob)?;
    pos += blob.len() as u64;
    drop(blob);

    // Postings: most important first, so readers can stop early on very common words.
    offs[2] = pos;
    let n_postings = post_first;
    for (_, list) in tokens.iter_mut() {
        list.sort_by(|a, b| {
            let ia = recs[a.0 as usize].importance;
            let ib = recs[b.0 as usize].importance;
            ib.total_cmp(&ia).then(a.0.cmp(&b.0))
        });
        let mut b = Vec::with_capacity(list.len() * 10);
        for &(ri, fl) in list.iter() {
            let r = &recs[ri as usize];
            b.extend_from_slice(&ri.to_le_bytes());
            b.extend_from_slice(&qlat(r.lat).to_le_bytes());
            b.extend_from_slice(&qlon(r.lon).to_le_bytes());
            b.push((r.importance.clamp(0.0, 1.0) * 255.0).round() as u8);
            b.push(kind_code(&r.kind) | fl);
        }
        w.write_all(&b)?;
        pos += b.len() as u64;
    }
    let n_tokens = tokens.len();
    drop(tokens);

    // Records.
    let mut rb: Vec<u8> = Vec::new();
    let mut roffs: Vec<u32> = Vec::with_capacity(n + 1);
    for r in &recs {
        if rb.len() > u32::MAX as usize {
            bail!("record section over 4 GiB");
        }
        roffs.push(rb.len() as u32);
        rb.push(kind_code(&r.kind));
        rb.push((r.importance.clamp(0.0, 1.0) * 255.0).round() as u8);
        let la = (r.lat * 1e7).round() as i32;
        let lo = (r.lon * 1e7).round() as i32;
        rb.extend_from_slice(&la.to_le_bytes());
        rb.extend_from_slice(&lo.to_le_bytes());
        for s in [&r.name, &r.label, &r.category, &r.norm, &r.phone, &r.website, &r.zip, &r.number] {
            put_str(&mut rb, s);
        }
        varint(&mut rb, r.addrs.len() as u64);
        let mut pla = (r.lat * 1e6).round() as i64;
        let mut plo = (r.lon * 1e6).round() as i64;
        for (num, alat, alon) in &r.addrs {
            put_str(&mut rb, num);
            let a = (alat * 1e6).round() as i64;
            let o = (alon * 1e6).round() as i64;
            varint(&mut rb, zigzag(a - pla));
            varint(&mut rb, zigzag(o - plo));
            pla = a;
            plo = o;
        }
    }
    roffs.push(rb.len() as u32);
    offs[3] = pos;
    let mut ob = Vec::with_capacity(roffs.len() * 4);
    for o in &roffs {
        ob.extend_from_slice(&o.to_le_bytes());
    }
    w.write_all(&ob)?;
    pos += ob.len() as u64;
    offs[4] = pos;
    w.write_all(&rb)?;
    pos += rb.len() as u64;

    let mut h = Vec::with_capacity(128);
    h.extend_from_slice(b"EMSX");
    h.extend_from_slice(&1u32.to_le_bytes());
    h.extend_from_slice(&(n as u32).to_le_bytes());
    h.extend_from_slice(&(n_tokens as u32).to_le_bytes());
    h.extend_from_slice(&n_postings.to_le_bytes());
    h.extend_from_slice(&0u32.to_le_bytes());
    for v in [min_lat, min_lon, max_lat, max_lon] {
        h.extend_from_slice(&((v * 1e7).round() as i32).to_le_bytes());
    }
    for o in offs {
        h.extend_from_slice(&o.to_le_bytes());
    }
    h.extend_from_slice(&pos.to_le_bytes());
    h.resize(128, 0);
    w.flush()?;
    let mut f = w.into_inner().map_err(|e| anyhow::anyhow!("{e}"))?;
    use std::io::{Seek, SeekFrom};
    f.seek(SeekFrom::Start(0))?;
    f.write_all(&h)?;
    eprintln!("[write] {} records, {} tokens, {} postings, {} bytes", n, n_tokens, n_postings, pos);
    Ok(())
}

fn main() -> Result<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    match args.as_slice() {
        [flag, dir] if flag == "--dump" => {
            let recs = read_tantivy(Path::new(dir))?;
            let stdout = std::io::stdout();
            let mut o = BufWriter::new(stdout.lock());
            for r in &recs {
                writeln!(o, "{}", to_json(r))?;
            }
            Ok(())
        }
        [flag, input, output] if flag == "--jsonl" => {
            let f = std::io::BufReader::new(std::fs::File::open(input)?);
            let mut recs = Vec::new();
            for line in f.lines() {
                let line = line?;
                if line.trim().is_empty() {
                    continue;
                }
                recs.push(from_json(&serde_json::from_str(&line)?));
            }
            build(group_addresses(recs), Path::new(output))
        }
        [dir, output] => {
            let recs = read_tantivy(Path::new(dir))?;
            eprintln!("[read] {} records from {}", recs.len(), dir);
            build(group_addresses(recs), Path::new(output))
        }
        _ => bail!("usage: em-search-build INDEX_DIR OUTPUT.emsx | --dump INDEX_DIR | --jsonl FILE OUTPUT.emsx"),
    }
}
