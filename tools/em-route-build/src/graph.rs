//! Turns OSM ways into a routing graph: nodes at intersections, edges with
//! their shape, length and travel time. Drops unreachable fragments and
//! numbers nodes along a Hilbert curve so nearby nodes sit close together in
//! the file (fewer SD card reads on the device).

use crate::osm::{Camera, OsmData};
use crate::profile::{F_BWD, F_FWD};
use rayon::prelude::*;

#[derive(Clone)]
pub struct Edge {
    pub from: u32,
    pub to: u32,
    pub len_dm: u32,
    pub time_ds: u32,
    pub name: u32,
    pub class: u8,
    pub flags: u8,
    pub limit_fwd: u8,
    pub limit_bwd: u8,
    /// Index into `Graph::lane_pairs` (0 = none).
    pub lanes: u32,
    /// Interior shape points (1e-7 degrees), from `from` to `to`, excluding both ends.
    pub geom_start: u32,
    pub geom_len: u32,
}

pub struct Graph {
    pub lat: Vec<i32>,
    pub lon: Vec<i32>,
    pub edges: Vec<Edge>,
    pub geom: Vec<(i32, i32)>,
    pub names: Vec<String>,
    pub exits: Vec<(u32, u32)>,
    pub lane_pairs: Vec<(u32, u32)>,
    pub cameras: Vec<Camera>,
}

pub fn haversine_m(lat1: f64, lon1: f64, lat2: f64, lon2: f64) -> f64 {
    let r = 6_371_008.8;
    let (p1, p2) = (lat1.to_radians(), lat2.to_radians());
    let dp = (lat2 - lat1).to_radians();
    let dl = (lon2 - lon1).to_radians();
    let a = (dp / 2.0).sin().powi(2) + p1.cos() * p2.cos() * (dl / 2.0).sin().powi(2);
    2.0 * r * a.sqrt().asin()
}

fn seg_len(a: (i32, i32), b: (i32, i32)) -> f64 {
    haversine_m(a.0 as f64 * 1e-7, a.1 as f64 * 1e-7, b.0 as f64 * 1e-7, b.1 as f64 * 1e-7)
}

/// Hilbert curve index of a point (order 31 per axis).
pub fn hilbert(lat: i32, lon: i32) -> u64 {
    let n: u64 = 1 << 31;
    let mut x = (((lon as i64 + 1_800_000_000) as u64) * n / 3_600_000_001).min(n - 1);
    let mut y = (((lat as i64 + 900_000_000) as u64) * n / 1_800_000_001).min(n - 1);
    let mut d: u64 = 0;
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

/// Longest interior run before an edge gets split (fits the u16 count in the file).
const MAX_GEOM: usize = 60_000;

pub fn build(osm: OsmData, min_component: usize) -> Graph {
    let t0 = std::time::Instant::now();
    let OsmData { ways, refs: ref_idx, node_lat, node_lon, mut node_uses, names, exits, lane_pairs, cameras } = osm;

    // Ways cut by missing coordinates: the nodes on both sides become ends.
    for w in &ways {
        let r = &ref_idx[w.start..w.start + w.len as usize];
        for (i, &k) in r.iter().enumerate() {
            if node_lat[k as usize] == i32::MIN {
                if i > 0 {
                    node_uses[r[i - 1] as usize] = node_uses[r[i - 1] as usize].max(2);
                }
                if i + 1 < r.len() {
                    node_uses[r[i + 1] as usize] = node_uses[r[i + 1] as usize].max(2);
                }
            }
        }
    }
    // Loops (a way leaving and returning to the same graph node) get a
    // graph node in the middle so they stay usable; very long runs get split.
    loop {
        let mut changed = false;
        for w in &ways {
            let r = &ref_idx[w.start..w.start + w.len as usize];
            let mut last = 0usize;
            for i in 1..r.len() {
                let k = r[i] as usize;
                if node_uses[k] >= 2 || i + 1 == r.len() {
                    if r[last] == r[i] && i - last >= 2 {
                        node_uses[r[(last + i) / 2] as usize] = 2;
                        changed = true;
                    }
                    last = i;
                } else if i - last > MAX_GEOM {
                    node_uses[k] = 2;
                    changed = true;
                    last = i;
                }
            }
        }
        if !changed {
            break;
        }
    }

    // Graph node numbering (temporary, in OSM order).
    let mut gid: Vec<u32> = vec![u32::MAX; node_lat.len()];
    let mut lat = Vec::new();
    let mut lon = Vec::new();
    for k in 0..node_lat.len() {
        if node_uses[k] >= 2 && node_lat[k] != i32::MIN {
            gid[k] = lat.len() as u32;
            lat.push(node_lat[k]);
            lon.push(node_lon[k]);
        }
    }

    // Edges.
    let mut edges: Vec<Edge> = Vec::new();
    let mut geom: Vec<(i32, i32)> = Vec::new();
    for w in &ways {
        let r = &ref_idx[w.start..w.start + w.len as usize];
        // Whole-way length, for ferries priced by duration.
        let mut way_len = 0.0;
        for i in 1..r.len() {
            let (a, b) = (r[i - 1] as usize, r[i] as usize);
            if node_lat[a] != i32::MIN && node_lat[b] != i32::MIN {
                way_len += seg_len((node_lat[a], node_lon[a]), (node_lat[b], node_lon[b]));
            }
        }
        let mut start: Option<usize> = None; // index in r of the current edge's start
        let mut len = 0.0;
        let mut gstart = geom.len();
        for i in 0..r.len() {
            let k = r[i] as usize;
            if node_lat[k] == i32::MIN {
                start = None;
                geom.truncate(gstart);
                continue;
            }
            let Some(s) = start else {
                if gid[k] != u32::MAX {
                    start = Some(i);
                    len = 0.0;
                    gstart = geom.len();
                }
                continue;
            };
            let p = r[i - 1] as usize;
            if p == k {
                continue; // repeated node
            }
            len += seg_len((node_lat[p], node_lon[p]), (node_lat[k], node_lon[k]));
            if gid[k] != u32::MAX {
                let from = gid[r[s] as usize];
                let to = gid[k];
                if from != to {
                    let secs = match w.duration_s {
                        Some(d) if way_len > 0.0 => d as f64 * len / way_len,
                        _ => len / (w.speed_kph as f64 / 3.6),
                    };
                    edges.push(Edge {
                        from,
                        to,
                        len_dm: (len * 10.0).round().max(1.0) as u32,
                        time_ds: (secs * 10.0).round().max(1.0) as u32,
                        name: w.name,
                        class: w.class,
                        flags: w.flags,
                        limit_fwd: w.limit_fwd,
                        limit_bwd: w.limit_bwd,
                        lanes: w.lanes,
                        geom_start: gstart as u32,
                        geom_len: (geom.len() - gstart) as u32,
                    });
                } else {
                    geom.truncate(gstart);
                }
                start = Some(i);
                len = 0.0;
                gstart = geom.len();
            } else {
                geom.push((node_lat[k], node_lon[k]));
            }
        }
        if start.is_some() {
            geom.truncate(gstart);
        }
    }
    drop(ref_idx);
    eprintln!("[graph] {} nodes, {} edges, {} shape points ({:.1}s)", lat.len(), edges.len(), geom.len(), t0.elapsed().as_secs_f32());

    // Strongly connected components; keep the ones big enough to matter.
    let n = lat.len();
    let keep = big_components(n, &edges, min_component);
    let kept = keep.iter().filter(|&&k| k).count();
    eprintln!("[graph] {kept} of {n} nodes in components of {min_component}+ nodes");

    // Hilbert order.
    let mut order: Vec<u32> = (0..n as u32).filter(|&i| keep[i as usize]).collect();
    order.par_sort_by_key(|&i| hilbert(lat[i as usize], lon[i as usize]));
    let mut newid = vec![u32::MAX; n];
    for (ni, &oi) in order.iter().enumerate() {
        newid[oi as usize] = ni as u32;
    }
    let lat2: Vec<i32> = order.iter().map(|&i| lat[i as usize]).collect();
    let lon2: Vec<i32> = order.iter().map(|&i| lon[i as usize]).collect();
    let mut edges2: Vec<Edge> = edges
        .into_iter()
        .filter(|e| keep[e.from as usize] && keep[e.to as usize])
        .map(|mut e| {
            e.from = newid[e.from as usize];
            e.to = newid[e.to as usize];
            e
        })
        .collect();
    // Edges ordered by their start node (they are read with their node).
    edges2.par_sort_by_key(|e| (e.from, e.to));
    let exits2: Vec<(u32, u32)> = {
        let mut v: Vec<(u32, u32)> = exits
            .into_iter()
            .filter_map(|(k, name)| {
                let g = gid[k as usize];
                if g == u32::MAX || newid[g as usize] == u32::MAX {
                    None
                } else {
                    Some((newid[g as usize], name))
                }
            })
            .collect();
        v.sort();
        v.dedup_by_key(|x| x.0);
        v
    };
    Graph { lat: lat2, lon: lon2, edges: edges2, geom, names, exits: exits2, lane_pairs, cameras }
}

/// Marks nodes that belong to a strongly connected component with at least
/// `min` nodes (iterative Tarjan).
fn big_components(n: usize, edges: &[Edge], min: usize) -> Vec<bool> {
    // Forward adjacency (CSR).
    let mut deg = vec![0u32; n + 1];
    for e in edges {
        if e.flags & F_FWD != 0 {
            deg[e.from as usize] += 1;
        }
        if e.flags & F_BWD != 0 {
            deg[e.to as usize] += 1;
        }
    }
    let mut first = vec![0u32; n + 1];
    for i in 0..n {
        first[i + 1] = first[i] + deg[i];
    }
    let mut pos = first.clone();
    let mut adj = vec![0u32; first[n] as usize];
    for e in edges {
        if e.flags & F_FWD != 0 {
            adj[pos[e.from as usize] as usize] = e.to;
            pos[e.from as usize] += 1;
        }
        if e.flags & F_BWD != 0 {
            adj[pos[e.to as usize] as usize] = e.from;
            pos[e.to as usize] += 1;
        }
    }
    drop(pos);
    const NONE: u32 = u32::MAX;
    let mut index = vec![NONE; n];
    let mut low = vec![0u32; n];
    let mut on_stack = vec![false; n];
    let mut stack: Vec<u32> = Vec::new();
    let mut keep = vec![false; n];
    let mut counter = 0u32;
    let mut call: Vec<(u32, u32)> = Vec::new(); // (node, next edge position)
    for root in 0..n as u32 {
        if index[root as usize] != NONE {
            continue;
        }
        call.push((root, first[root as usize]));
        index[root as usize] = counter;
        low[root as usize] = counter;
        counter += 1;
        stack.push(root);
        on_stack[root as usize] = true;
        while let Some(&mut (v, ref mut ei)) = call.last_mut() {
            let end = first[v as usize + 1];
            if *ei < end {
                let w = adj[*ei as usize];
                *ei += 1;
                if index[w as usize] == NONE {
                    index[w as usize] = counter;
                    low[w as usize] = counter;
                    counter += 1;
                    stack.push(w);
                    on_stack[w as usize] = true;
                    call.push((w, first[w as usize]));
                } else if on_stack[w as usize] {
                    low[v as usize] = low[v as usize].min(index[w as usize]);
                }
            } else {
                call.pop();
                if let Some(&(p, _)) = call.last() {
                    low[p as usize] = low[p as usize].min(low[v as usize]);
                }
                if low[v as usize] == index[v as usize] {
                    let mut comp = Vec::new();
                    loop {
                        let w = stack.pop().unwrap();
                        on_stack[w as usize] = false;
                        comp.push(w);
                        if w == v {
                            break;
                        }
                    }
                    if comp.len() >= min {
                        for w in comp {
                            keep[w as usize] = true;
                        }
                    }
                }
            }
        }
    }
    keep
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn hilbert_is_local() {
        let a = hilbert(389_000_000, -770_000_000);
        let b = hilbert(389_000_100, -770_000_100);
        let c = hilbert(-330_000_000, 1_510_000_000);
        assert!(a.abs_diff(b) < a.abs_diff(c));
    }
}
