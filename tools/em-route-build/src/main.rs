//! em-route-build: OpenStreetMap PBF -> espmaps routing file.
//!
//! Usage:
//!   em-route-build INPUT.osm.pbf OUTPUT.emrt [--min-component N] [--verify N] [--tests FILE N]
//!
//! --verify N   compares N random hierarchy queries against plain Dijkstra
//! --tests F N  writes N random node pairs with their exact travel time (for the C tests)

mod ch;
mod graph;
mod osm;
mod profile;
mod write;

use anyhow::{bail, Context, Result};
use std::io::Write as _;
use std::path::PathBuf;

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
}

/// Hierarchy input: one arc per drivable direction, payload = edge id plus
/// avoid flags.
fn hierarchy_arcs(edges: &[graph::Edge]) -> Vec<(u32, u32, u32, u32)> {
    // EM_NO_AVOID: build without avoid flags (for comparing build cost).
    let no_avoid = std::env::var("EM_NO_AVOID").is_ok();
    let mut arcs = Vec::with_capacity(edges.len() * 2);
    for (i, e) in edges.iter().enumerate() {
        let mut f = 0;
        if e.flags & profile::F_TOLL != 0 {
            f |= ch::AF_TOLL;
        }
        if e.flags & profile::F_FERRY != 0 {
            f |= ch::AF_FERRY;
        }
        if e.class == profile::CLASS_MOTORWAY {
            f |= ch::AF_HIGHWAY;
        }
        if no_avoid {
            f = 0;
        }
        let p = (f << ch::FLAG_SHIFT) | i as u32;
        if e.flags & profile::F_FWD != 0 {
            arcs.push((e.from, e.to, e.time_ds, p));
        }
        if e.flags & profile::F_BWD != 0 {
            arcs.push((e.to, e.from, e.time_ds, p));
        }
    }
    arcs
}

fn main() -> Result<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let mut pos = Vec::new();
    let mut min_component = 30usize;
    let mut verify = 0usize;
    let mut tests: Option<(PathBuf, usize)> = None;
    if args.first().map(String::as_str) == Some("--bench-grid") {
        // Synthetic road grid: k x k local streets plus a highway every 25 rows/cols.
        let k: u32 = args.get(1).context("--bench-grid K")?.parse()?;
        let n = (k * k) as usize;
        let mut rng = Rng(12345);
        let mut arcs = Vec::new();
        let id = |r: u32, c: u32| r * k + c;
        for r in 0..k {
            for c in 0..k {
                for (dr, dc) in [(0u32, 1u32), (1, 0)] {
                    let (r2, c2) = (r + dr, c + dc);
                    if r2 >= k || c2 >= k {
                        continue;
                    }
                    let fast = (dr == 0 && r % 25 == 0) || (dc == 0 && c % 25 == 0);
                    let w = if fast { 30 } else { 80 + (rng.next() % 60) as u32 };
                    // Highways flagged; every 3rd one tolled too.
                    let f = if fast { ch::AF_HIGHWAY | if (r + c) % 75 == 0 { ch::AF_TOLL } else { 0 } } else { 0 };
                    let p = if std::env::var("EM_NO_AVOID").is_ok() { 0 } else { f << ch::FLAG_SHIFT };
                    arcs.push((id(r, c), id(r2, c2), w, p));
                    arcs.push((id(r2, c2), id(r, c), w, p));
                }
            }
        }
        let t = std::time::Instant::now();
        let ch = ch::build(n, arcs.clone());
        eprintln!("[bench] {} nodes, {} arcs in {:.1}s", n, ch.arcs.len(), t.elapsed().as_secs_f32());
        let mut bad = 0;
        let mut sorted = arcs.clone();
        sorted.sort_unstable();
        let mut f = vec![0u32; n + 1];
        let adj: Vec<(u32, u32, u32)> = sorted.iter().map(|a| { f[a.0 as usize + 1] += 1; (a.1, a.2, ch::aflags(a.3)) }).collect();
        for v in 0..n { f[v + 1] += f[v]; }
        for q in 0..50 {
            let s = (rng.next() % n as u64) as u32;
            let t2 = (rng.next() % n as u64) as u32;
            let avoid = (q % 8) as u32;
            if ch::query(&ch, s, t2, avoid) != ch::dijkstra(n, &f, &adj, s, t2, avoid) { bad += 1; }
        }
        eprintln!("[bench] mismatches: {bad}/50");
        return Ok(());
    }
    let mut i = 0;
    while i < args.len() {
        match args[i].as_str() {
            "--min-component" => {
                min_component = args.get(i + 1).context("--min-component N")?.parse()?;
                i += 1;
            }
            "--verify" => {
                verify = args.get(i + 1).context("--verify N")?.parse()?;
                i += 1;
            }
            "--tests" => {
                let f = args.get(i + 1).context("--tests FILE N")?;
                let n = args.get(i + 2).context("--tests FILE N")?.parse()?;
                tests = Some((PathBuf::from(f), n));
                i += 2;
            }
            a if a.starts_with("--") => bail!("unknown option {a}"),
            a => pos.push(PathBuf::from(a)),
        }
        i += 1;
    }
    if pos.len() != 2 {
        bail!("usage: em-route-build INPUT.osm.pbf OUTPUT.emrt [--min-component N] [--verify N] [--tests FILE N]");
    }
    let t0 = std::time::Instant::now();
    let data = osm::read(&pos[0])?;
    let g = graph::build(data, min_component);
    let n = g.lat.len();
    if g.edges.len() > ch::ID_MASK as usize || n > ch::ID_MASK as usize {
        bail!("too many edges or nodes for the arc format");
    }
    let arcs = hierarchy_arcs(&g.edges);
    // Everything but the hierarchy goes to the file now; shapes are then freed.
    let partial = write::write_static(&pos[1], &g)?;
    let keep_edges = verify > 0 || tests.is_some();
    let mut g = g;
    g.geom = Vec::new();
    if !keep_edges {
        g.edges = Vec::new();
    }
    let ch = ch::build(n, arcs);

    if verify > 0 || tests.is_some() {
        let arcs = hierarchy_arcs(&g.edges);
        // Reference adjacency.
        let mut sorted = arcs.clone();
        sorted.sort_unstable();
        let mut adj_first = vec![0u32; n + 1];
        let mut adj: Vec<(u32, u32, u32)> = Vec::with_capacity(sorted.len());
        for &(u, v, w, p) in &sorted {
            adj_first[u as usize + 1] += 1;
            adj.push((v, w, ch::aflags(p)));
        }
        for v in 0..n {
            adj_first[v + 1] += adj_first[v];
        }
        let mut rng = Rng(0x9E37_79B9_7F4A_7C15);
        let mut bad = 0;
        for q in 0..verify {
            let s = (rng.next() % n as u64) as u32;
            let t = (rng.next() % n as u64) as u32;
            let avoid = (q % 8) as u32; // every combination of avoid options
            let a = ch::query(&ch, s, t, avoid);
            let b = ch::dijkstra(n, &adj_first, &adj, s, t, avoid);
            if a != b {
                bad += 1;
                eprintln!("[verify] MISMATCH {s}->{t} avoid {avoid}: ch {a:?} dijkstra {b:?}");
            }
        }
        if verify > 0 {
            eprintln!("[verify] {}/{} queries match", verify - bad, verify);
            if bad > 0 {
                bail!("hierarchy verification failed");
            }
        }
        if let Some((file, count)) = &tests {
            let mut f = std::io::BufWriter::new(std::fs::File::create(file)?);
            let mut k = 0;
            while k < *count {
                let s = (rng.next() % n as u64) as u32;
                let t = (rng.next() % n as u64) as u32;
                // A quarter of the tests use avoid options (4th column).
                let avoid = if k % 4 == 3 { (k / 4 % 7 + 1) as u32 } else { 0 };
                let d = ch::dijkstra(n, &adj_first, &adj, s, t, avoid);
                writeln!(f, "{} {} {} {}", s, t, d.map_or(-1i64, |x| x as i64), avoid)?;
                k += 1;
            }
        }
    }
    drop(g.edges);
    write::write_hierarchy(partial, &g.lat, &g.lon, &ch)?;
    eprintln!("[done] {:.1}s", t0.elapsed().as_secs_f32());
    Ok(())
}
