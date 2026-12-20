//! Writes the routing file. Layout (little-endian) is documented in
//! docs/FORMATS.md and read by core/src/em_route.c.

use crate::ch::ChOut;
use crate::graph::Graph;
use anyhow::{bail, Result};
use std::io::{BufWriter, Seek, SeekFrom, Write};
use std::path::Path;

pub const MAGIC: &[u8; 4] = b"EMRT";
pub const VERSION: u32 = 2;
pub const HEADER_SIZE: u64 = 256;
/// Snapping grid cells per degree.
pub const CELL_DIV: u32 = 128;

fn zigzag(v: i64) -> u64 {
    ((v << 1) ^ (v >> 63)) as u64
}

fn varint(out: &mut Vec<u8>, mut v: u64) {
    while v >= 0x80 {
        out.push((v as u8) | 0x80);
        v >>= 7;
    }
    out.push(v as u8);
}

fn div_round(v: i32, d: i32) -> i32 {
    ((v as f64) / d as f64).round() as i32
}

pub fn cell_key(lat: i32, lon: i32) -> u32 {
    let row = (((lat as i64 + 900_000_000) * CELL_DIV as i64) / 10_000_000) as u32;
    let col = (((lon as i64 + 1_800_000_000) * CELL_DIV as i64) / 10_000_000) as u32;
    row * (360 * CELL_DIV) + col
}

struct Sections {
    off: [u64; 10],
    /// Version 2: speed limits, lane edges, lane pairs, cameras.
    off2: [u64; 4],
    n_lane_edges: u32,
    n_lane_pairs: u32,
    n_cameras: u32,
}

/// The file after the first phase: everything except the hierarchy.
pub struct Partial {
    w: BufWriter<std::fs::File>,
    pos: u64,
    s: Sections,
    adj_first: Vec<u32>,
    n_edges: u32,
    n_names: u32,
    n_exits: u32,
    ncells: u32,
    n_adj: u32,
}

/// Phase 1 (before the hierarchy is built, so edges and shapes can be freed):
/// edges, geometry, names, exits, snapping grid and adjacency.
pub fn write_static(path: &Path, g: &Graph) -> Result<Partial> {
    let n = g.lat.len();
    let ne = g.edges.len();
    let f = std::fs::File::create(path)?;
    let mut w = BufWriter::with_capacity(8 << 20, f);
    w.write_all(&[0u8; HEADER_SIZE as usize])?;
    let mut pos = HEADER_SIZE;
    let mut s = Sections { off: [0; 10], off2: [0; 4], n_lane_edges: 0, n_lane_pairs: 0, n_cameras: 0 };
    macro_rules! put {
        ($bytes:expr) => {{
            let b: &[u8] = $bytes;
            w.write_all(b)?;
            pos += b.len() as u64;
        }};
    }
    macro_rules! align8 {
        () => {{
            while pos % 8 != 0 {
                put!(&[0u8]);
            }
        }};
    }

    // Edges and geometry (geometry offsets computed first).
    let mut geom_blob: Vec<u8> = Vec::with_capacity(g.geom.len() * 4);
    let mut geom_off: Vec<u32> = Vec::with_capacity(ne);
    for e in &g.edges {
        if geom_blob.len() > u32::MAX as usize {
            bail!("geometry section exceeds 4 GiB");
        }
        geom_off.push(geom_blob.len() as u32);
        let mut plat = div_round(g.lat[e.from as usize], 10);
        let mut plon = div_round(g.lon[e.from as usize], 10);
        for i in 0..e.geom_len as usize {
            let (la, lo) = g.geom[e.geom_start as usize + i];
            let (la, lo) = (div_round(la, 10), div_round(lo, 10));
            varint(&mut geom_blob, zigzag((la - plat) as i64));
            varint(&mut geom_blob, zigzag((lo - plon) as i64));
            plat = la;
            plon = lo;
        }
    }
    s.off[2] = pos;
    let mut buf = Vec::with_capacity(28 * 4096);
    for (i, e) in g.edges.iter().enumerate() {
        buf.extend_from_slice(&e.from.to_le_bytes());
        buf.extend_from_slice(&e.to.to_le_bytes());
        buf.extend_from_slice(&e.len_dm.to_le_bytes());
        buf.extend_from_slice(&e.time_ds.to_le_bytes());
        buf.extend_from_slice(&e.name.to_le_bytes());
        buf.extend_from_slice(&geom_off[i].to_le_bytes());
        buf.extend_from_slice(&(e.geom_len as u16).to_le_bytes());
        buf.push(e.class);
        buf.push(e.flags);
        if buf.len() >= 28 * 4096 {
            put!(&buf);
            buf.clear();
        }
    }
    put!(&buf);
    buf.clear();
    align8!();
    s.off[3] = pos;
    put!(&geom_blob);
    drop(geom_blob);
    align8!();

    // Names.
    s.off[4] = pos;
    let mut blob: Vec<u8> = Vec::new();
    let mut offs: Vec<u8> = Vec::new();
    for name in &g.names {
        offs.extend_from_slice(&(blob.len() as u32).to_le_bytes());
        blob.extend_from_slice(name.as_bytes());
        blob.push(0);
    }
    offs.extend_from_slice(&(blob.len() as u32).to_le_bytes());
    put!(&offs);
    align8!();
    s.off[5] = pos;
    put!(&blob);
    align8!();

    // Exit numbers.
    s.off[6] = pos;
    for &(node, name) in &g.exits {
        put!(&node.to_le_bytes());
        put!(&name.to_le_bytes());
    }
    align8!();

    // Speed limits: (forward, backward) mph per edge, 0 = not posted.
    s.off2[0] = pos;
    {
        let mut b = Vec::with_capacity(ne * 2);
        for e in &g.edges {
            b.push(e.limit_fwd);
            b.push(e.limit_bwd);
        }
        put!(&b);
    }
    align8!();
    // Lanes: (edge, lane pair) for edges with turn:lanes, by edge id; then
    // the pairs as (forward, backward) name indexes.
    s.off2[1] = pos;
    for (i, e) in g.edges.iter().enumerate() {
        if e.lanes != 0 {
            put!(&(i as u32).to_le_bytes());
            put!(&e.lanes.to_le_bytes());
            s.n_lane_edges += 1;
        }
    }
    align8!();
    s.off2[2] = pos;
    for &(f, b) in &g.lane_pairs {
        put!(&f.to_le_bytes());
        put!(&b.to_le_bytes());
    }
    s.n_lane_pairs = g.lane_pairs.len() as u32;
    align8!();
    // Cameras: lat, lon (1e-7 deg), kind, mph.
    s.off2[3] = pos;
    for c in &g.cameras {
        put!(&c.lat.to_le_bytes());
        put!(&c.lon.to_le_bytes());
        put!(&[c.kind, c.limit_mph, 0, 0]);
    }
    s.n_cameras = g.cameras.len() as u32;
    align8!();

    // Snapping grid.
    let mut pairs: Vec<(u32, u32)> = Vec::new();
    for (i, e) in g.edges.iter().enumerate() {
        let mut pts: Vec<(i32, i32)> = Vec::with_capacity(e.geom_len as usize + 2);
        pts.push((g.lat[e.from as usize], g.lon[e.from as usize]));
        for k in 0..e.geom_len as usize {
            pts.push(g.geom[e.geom_start as usize + k]);
        }
        pts.push((g.lat[e.to as usize], g.lon[e.to as usize]));
        let mut cells: Vec<u32> = Vec::new();
        for win in pts.windows(2) {
            let (a, b) = (win[0], win[1]);
            let (la0, la1) = (a.0.min(b.0), a.0.max(b.0));
            let (lo0, lo1) = (a.1.min(b.1), a.1.max(b.1));
            let r0 = cell_key(la0, 0) / (360 * CELL_DIV);
            let r1 = cell_key(la1, 0) / (360 * CELL_DIV);
            let c0 = cell_key(0, lo0) % (360 * CELL_DIV);
            let c1 = cell_key(0, lo1) % (360 * CELL_DIV);
            if (r1 - r0 + 1) as u64 * (c1 - c0 + 1) as u64 > 4096 {
                // Very long straight segment (ferry): its end cells only.
                cells.push(cell_key(a.0, a.1));
                cells.push(cell_key(b.0, b.1));
                continue;
            }
            for r in r0..=r1 {
                for c in c0..=c1 {
                    cells.push(r * (360 * CELL_DIV) + c);
                }
            }
        }
        cells.sort_unstable();
        cells.dedup();
        for c in cells {
            pairs.push((c, i as u32));
        }
    }
    pairs.sort_unstable();
    s.off[7] = pos;
    let mut ncells = 0u32;
    let mut i = 0;
    while i < pairs.len() {
        let c = pairs[i].0;
        put!(&c.to_le_bytes());
        put!(&(i as u32).to_le_bytes());
        ncells += 1;
        while i < pairs.len() && pairs[i].0 == c {
            i += 1;
        }
    }
    put!(&u32::MAX.to_le_bytes());
    put!(&(pairs.len() as u32).to_le_bytes());
    align8!();
    s.off[8] = pos;
    for chunk in pairs.chunks(1 << 20) {
        let mut b = Vec::with_capacity(chunk.len() * 4);
        for &(_, e) in chunk {
            b.extend_from_slice(&e.to_le_bytes());
        }
        put!(&b);
    }
    drop(pairs);
    align8!();

    // Original adjacency (every edge touching a node, either direction).
    let mut deg = vec![0u32; n + 1];
    for e in &g.edges {
        deg[e.from as usize] += 1;
        if e.to != e.from {
            deg[e.to as usize] += 1;
        }
    }
    let mut adj_first = vec![0u32; n + 1];
    for v in 0..n {
        adj_first[v + 1] = adj_first[v] + deg[v];
    }
    let mut fill = adj_first.clone();
    let mut adj = vec![0u32; adj_first[n] as usize];
    for (i, e) in g.edges.iter().enumerate() {
        adj[fill[e.from as usize] as usize] = i as u32;
        fill[e.from as usize] += 1;
        if e.to != e.from {
            adj[fill[e.to as usize] as usize] = i as u32;
            fill[e.to as usize] += 1;
        }
    }
    drop(fill);
    s.off[9] = pos;
    for chunk in adj.chunks(1 << 20) {
        let mut b = Vec::with_capacity(chunk.len() * 4);
        for &e in chunk {
            b.extend_from_slice(&e.to_le_bytes());
        }
        put!(&b);
    }
    align8!();
    let n_adj = adj.len() as u32;
    drop(adj);
    Ok(Partial {
        w,
        pos,
        s,
        adj_first,
        n_edges: ne as u32,
        n_names: g.names.len() as u32,
        n_exits: g.exits.len() as u32,
        ncells,
        n_adj,
    })
}

/// Phase 2: nodes and hierarchy arcs, then the header.
pub fn write_hierarchy(p: Partial, lat: &[i32], lon: &[i32], ch: &ChOut) -> Result<()> {
    let Partial { mut w, mut pos, mut s, adj_first, n_edges: ne, n_names, n_exits, ncells, n_adj } = p;
    let n = lat.len();
    let mut buf: Vec<u8> = Vec::with_capacity(24 * 4096);
    macro_rules! put {
        ($bytes:expr) => {{
            let b: &[u8] = $bytes;
            w.write_all(b)?;
            pos += b.len() as u64;
        }};
    }
    macro_rules! align8 {
        () => {{
            while pos % 8 != 0 {
                put!(&[0u8]);
            }
        }};
    }

    // Nodes.
    s.off[0] = pos;
    for v in 0..n {
        buf.extend_from_slice(&lat[v].to_le_bytes());
        buf.extend_from_slice(&lon[v].to_le_bytes());
        buf.extend_from_slice(&ch.first[v].to_le_bytes());
        buf.extend_from_slice(&adj_first[v].to_le_bytes());
        buf.extend_from_slice(&ch.nfwd[v].to_le_bytes());
        buf.extend_from_slice(&ch.nbwd[v].to_le_bytes());
        let nadj = (adj_first[v + 1] - adj_first[v]).min(u16::MAX as u32) as u16;
        buf.extend_from_slice(&nadj.to_le_bytes());
        buf.extend_from_slice(&0u16.to_le_bytes());
        if buf.len() >= 24 * 4096 {
            put!(&buf);
            buf.clear();
        }
    }
    put!(&buf);
    buf.clear();
    align8!();

    // Hierarchy arcs.
    s.off[1] = pos;
    for a in &ch.arcs {
        buf.extend_from_slice(&a.node.to_le_bytes());
        buf.extend_from_slice(&a.w.to_le_bytes());
        buf.extend_from_slice(&a.p.to_le_bytes());
        if buf.len() >= 12 * 4096 {
            put!(&buf);
            buf.clear();
        }
    }
    put!(&buf);
    let total = pos;

    // Header.
    let (mut min_lat, mut min_lon, mut max_lat, mut max_lon) = (i32::MAX, i32::MAX, i32::MIN, i32::MIN);
    for v in 0..n {
        min_lat = min_lat.min(lat[v]);
        max_lat = max_lat.max(lat[v]);
        min_lon = min_lon.min(lon[v]);
        max_lon = max_lon.max(lon[v]);
    }
    let mut h = Vec::with_capacity(HEADER_SIZE as usize);
    h.extend_from_slice(MAGIC);
    h.extend_from_slice(&VERSION.to_le_bytes());
    h.extend_from_slice(&(n as u32).to_le_bytes());
    h.extend_from_slice(&(ch.arcs.len() as u32).to_le_bytes());
    h.extend_from_slice(&ne.to_le_bytes());
    h.extend_from_slice(&n_names.to_le_bytes());
    h.extend_from_slice(&n_exits.to_le_bytes());
    h.extend_from_slice(&ncells.to_le_bytes());
    h.extend_from_slice(&n_adj.to_le_bytes());
    h.extend_from_slice(&CELL_DIV.to_le_bytes());
    h.extend_from_slice(&[0u8; 8]); // 40..48 reserved
    for o in s.off {
        h.extend_from_slice(&o.to_le_bytes());
    }
    h.resize(128, 0);
    for v in [min_lat, min_lon, max_lat, max_lon] {
        h.extend_from_slice(&v.to_le_bytes());
    }
    let ts = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
    h.extend_from_slice(&ts.to_le_bytes());
    h.extend_from_slice(&total.to_le_bytes());
    for o in s.off2 {
        h.extend_from_slice(&o.to_le_bytes()); // 160..192
    }
    for c in [s.n_lane_edges, s.n_lane_pairs, s.n_cameras] {
        h.extend_from_slice(&c.to_le_bytes()); // 192..204
    }
    h.resize(HEADER_SIZE as usize, 0);
    w.flush()?;
    let mut f = w.into_inner().map_err(|e| anyhow::anyhow!("{e}"))?;
    f.seek(SeekFrom::Start(0))?;
    f.write_all(&h)?;
    f.sync_all()?;
    eprintln!(
        "[write] {} bytes: nodes {}, arcs {}, edges {}, cells {}, lane edges {}, cameras {}",
        total,
        n,
        ch.arcs.len(),
        ne,
        ncells,
        s.n_lane_edges,
        s.n_cameras
    );
    Ok(())
}
