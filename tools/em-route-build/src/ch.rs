//! Contraction hierarchy preprocessing.
//!
//! Nodes are contracted in rounds: each round picks an independent set of
//! nodes with locally lowest priority and contracts them in parallel. A
//! contracted node keeps its arcs to the nodes still in the graph (all of
//! higher rank): those are its "up" arcs. Shortcuts remember the node they
//! bypass, so the device unpacks a shortcut u->w via m by reading m's arcs:
//! both halves (m<-u and m->w) are up arcs of m.
//!
//! Avoid options: every arc carries the toll / ferry / highway bits of the
//! roads it covers. A witness path only counts if it uses no flag the
//! shortcut doesn't have, so skipping flagged arcs at query time still finds
//! the exact best route without those roads.

use rayon::prelude::*;
use std::cell::RefCell;
use std::cmp::Reverse;
use std::collections::BinaryHeap;

pub const SHORTCUT: u32 = 1 << 31;
pub const FLAG_SHIFT: u32 = 28;
pub const ID_MASK: u32 = (1 << FLAG_SHIFT) - 1;
pub const AF_TOLL: u32 = 1;
pub const AF_FERRY: u32 = 2;
pub const AF_HIGHWAY: u32 = 4;

#[inline]
pub fn aflags(p: u32) -> u32 {
    (p >> FLAG_SHIFT) & 7
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Arc {
    pub node: u32,
    pub w: u32,
    /// Original edge id, or `SHORTCUT | middle node`; avoid flags in bits 28..30.
    pub p: u32,
}

pub struct ChOut {
    /// CSR over nodes: arcs of node v are `arcs[first[v]..first[v+1]]`, the
    /// first `nfwd[v]` forward, the rest backward.
    pub first: Vec<u32>,
    pub nfwd: Vec<u16>,
    pub nbwd: Vec<u16>,
    pub arcs: Vec<Arc>,
}

struct Scratch {
    dist: Vec<u32>,
    touched: Vec<u32>,
    heap: BinaryHeap<Reverse<(u32, u32)>>,
}

thread_local! {
    static SCRATCH: RefCell<Option<Scratch>> = const { RefCell::new(None) };
}

fn with_scratch<R>(n: usize, f: impl FnOnce(&mut Scratch) -> R) -> R {
    SCRATCH.with(|s| {
        let mut s = s.borrow_mut();
        if s.as_ref().map_or(true, |x| x.dist.len() != n) {
            *s = Some(Scratch { dist: vec![u32::MAX; n], touched: Vec::new(), heap: BinaryHeap::new() });
        }
        f(s.as_mut().unwrap())
    })
}

struct G {
    out: Vec<Vec<Arc>>,
    inn: Vec<Vec<Arc>>,
    blocked: Vec<bool>, // nodes in the current batch
}

/// Shortcuts needed when `v` is removed: (u, w, weight, flags).
fn shortcuts_for(g: &G, v: u32, settle_limit: usize, n: usize) -> Vec<(u32, u32, u32, u32)> {
    let ins = &g.inn[v as usize];
    let outs = &g.out[v as usize];
    let mut res = Vec::new();
    if ins.is_empty() || outs.is_empty() {
        return res;
    }
    with_scratch(n, |s| {
        for a in ins {
            let u = a.node;
            let fa = aflags(a.p);
            // One witness search per distinct flag set of the paths u -> v -> w.
            let mut groups: [u32; 8] = [0; 8]; // max via weight per flag set (0 = unused)
            let mut used = [false; 8];
            for b in outs {
                if b.node != u {
                    let f = (fa | aflags(b.p)) as usize;
                    groups[f] = groups[f].max(a.w.saturating_add(b.w));
                    used[f] = true;
                }
            }
            for f in 0..8u32 {
                if !used[f as usize] {
                    continue;
                }
                let max_via = groups[f as usize];
                // Dijkstra from u, not through v or the batch, only on roads
                // whose flags are all in f.
                s.dist[u as usize] = 0;
                s.touched.push(u);
                s.heap.push(Reverse((0, u)));
                let mut settled = 0usize;
                while let Some(Reverse((d, x))) = s.heap.pop() {
                    if d > s.dist[x as usize] {
                        continue;
                    }
                    if d > max_via || settled >= settle_limit {
                        break;
                    }
                    settled += 1;
                    for c in &g.out[x as usize] {
                        let y = c.node;
                        if y == v || g.blocked[y as usize] || aflags(c.p) & !f != 0 {
                            continue;
                        }
                        let nd = d.saturating_add(c.w);
                        if nd < s.dist[y as usize] && nd <= max_via {
                            if s.dist[y as usize] == u32::MAX {
                                s.touched.push(y);
                            }
                            s.dist[y as usize] = nd;
                            s.heap.push(Reverse((nd, y)));
                        }
                    }
                }
                for b in outs {
                    if b.node == u || (fa | aflags(b.p)) != f {
                        continue;
                    }
                    let via = a.w.saturating_add(b.w);
                    if s.dist[b.node as usize] > via {
                        res.push((u, b.node, via, f));
                    }
                }
                for &t in &s.touched {
                    s.dist[t as usize] = u32::MAX;
                }
                s.touched.clear();
                s.heap.clear();
            }
        }
    });
    res
}

/// Adds an arc unless an existing arc to the same node is at least as cheap
/// with no more flags; removes arcs the new one beats the same way.
fn insert_or_improve(list: &mut Vec<Arc>, node: u32, w: u32, p: u32) {
    let f = aflags(p);
    let mut i = 0;
    while i < list.len() {
        let a = list[i];
        if a.node == node {
            let fa = aflags(a.p);
            if a.w <= w && fa & !f == 0 {
                return;
            }
            if w <= a.w && f & !fa == 0 {
                list.swap_remove(i);
                continue;
            }
        }
        i += 1;
    }
    list.push(Arc { node, w, p });
}

#[inline]
fn tie(v: u32) -> u32 {
    v.wrapping_mul(2_654_435_761)
}

/// `arcs`: (from, to, weight, edge id). Parallel arcs are reduced to the
/// cheapest. A contracted node keeps its remaining lists: they are exactly
/// its up arcs, so no second copy is needed (memory matters for the US).
pub fn build(n: usize, arcs: Vec<(u32, u32, u32, u32)>) -> ChOut {
    let t0 = std::time::Instant::now();
    let mut g = G { out: vec![Vec::new(); n], inn: vec![Vec::new(); n], blocked: vec![false; n] };
    for &(u, v, w, e) in &arcs {
        if u == v {
            continue;
        }
        insert_or_improve(&mut g.out[u as usize], v, w, e);
        insert_or_improve(&mut g.inn[v as usize], u, w, e);
    }
    drop(arcs);
    let mut contracted = vec![false; n];
    let mut deleted = vec![0u32; n];
    let mut level = vec![0u32; n];
    let prio_of = |g: &G, deleted: &[u32], level: &[u32], v: u32| -> i32 {
        let sc = shortcuts_for(g, v, 60, n).len() as i32;
        let removed = (g.inn[v as usize].len() + g.out[v as usize].len()) as i32;
        2 * (sc - removed) + deleted[v as usize] as i32 + level[v as usize] as i32
    };
    let mut prio: Vec<i32> = (0..n as u32).into_par_iter().map(|v| prio_of(&g, &deleted, &level, v)).collect();
    eprintln!("[ch] initial priorities ({:.1}s)", t0.elapsed().as_secs_f32());

    let mut remaining: Vec<u32> = (0..n as u32).collect();
    let mut up_count = 0usize;
    let mut rounds = 0usize;
    let mut done = 0usize;
    let mut next_report = n / 20;
    while !remaining.is_empty() {
        rounds += 1;
        // Independent set: lower key than every neighbor.
        let key = |v: u32| ((prio[v as usize] as i64) << 32) | tie(v) as i64;
        let batch: Vec<u32> = remaining
            .par_iter()
            .copied()
            .filter(|&v| {
                let kv = key(v);
                g.out[v as usize].iter().chain(g.inn[v as usize].iter()).all(|a| kv < key(a.node))
            })
            .collect();
        for &v in &batch {
            g.blocked[v as usize] = true;
        }
        let limit = if remaining.len() < 2000 { 2000 } else { 500 };
        let results: Vec<(u32, Vec<(u32, u32, u32, u32)>)> =
            batch.par_iter().map(|&v| (v, shortcuts_for(&g, v, limit, n))).collect();
        let mut touched_nb: Vec<u32> = Vec::new();
        for (v, scs) in results {
            let vu = v as usize;
            // v's lists stay as they are: its up arcs
            let outs = g.out[vu].clone();
            let ins = g.inn[vu].clone();
            up_count += outs.len() + ins.len();
            g.out[vu].shrink_to_fit();
            g.inn[vu].shrink_to_fit();
            for a in &outs {
                g.inn[a.node as usize].retain(|x| x.node != v);
                touched_nb.push(a.node);
            }
            for a in &ins {
                g.out[a.node as usize].retain(|x| x.node != v);
                touched_nb.push(a.node);
            }
            for &x in outs.iter().chain(ins.iter()).map(|a| &a.node) {
                deleted[x as usize] += 1;
                level[x as usize] = level[x as usize].max(level[vu] + 1);
            }
            for (u, w, via, f) in scs {
                let p = SHORTCUT | (f << FLAG_SHIFT) | v;
                insert_or_improve(&mut g.out[u as usize], w, via, p);
                insert_or_improve(&mut g.inn[w as usize], u, via, p);
            }
            contracted[vu] = true;
            g.blocked[vu] = false;
        }
        done += batch.len();
        touched_nb.par_sort_unstable();
        touched_nb.dedup();
        let new_prio: Vec<(u32, i32)> = touched_nb
            .par_iter()
            .filter(|&&x| !contracted[x as usize])
            .map(|&x| (x, prio_of(&g, &deleted, &level, x)))
            .collect();
        for (x, p) in new_prio {
            prio[x as usize] = p;
        }
        remaining.retain(|&v| !contracted[v as usize]);
        if done >= next_report {
            eprintln!(
                "[ch] {done}/{n} contracted, {} rounds, {} up arcs ({:.1}s)",
                rounds,
                up_count,
                t0.elapsed().as_secs_f32()
            );
            next_report += n / 20;
        }
    }
    eprintln!("[ch] done: {rounds} rounds, {} up arcs ({:.1}s)", up_count, t0.elapsed().as_secs_f32());
    let mut first = vec![0u32; n + 1];
    let mut nfwd = vec![0u16; n];
    let mut nbwd = vec![0u16; n];
    let mut arcs: Vec<Arc> = Vec::with_capacity(up_count);
    for v in 0..n {
        let mut o = std::mem::take(&mut g.out[v]);
        let mut i = std::mem::take(&mut g.inn[v]);
        o.sort_unstable_by_key(|a| a.node);
        i.sort_unstable_by_key(|a| a.node);
        nfwd[v] = o.len().min(u16::MAX as usize) as u16;
        nbwd[v] = i.len().min(u16::MAX as usize) as u16;
        arcs.extend_from_slice(&o[..nfwd[v] as usize]);
        arcs.extend_from_slice(&i[..nbwd[v] as usize]);
        first[v + 1] = arcs.len() as u32;
    }
    drop(g);
    ChOut { first, nfwd, nbwd, arcs }
}

/// Bidirectional upward Dijkstra on the hierarchy (used to verify it),
/// skipping arcs with any of the `avoid` flags.
pub fn query(ch: &ChOut, s: u32, t: u32, avoid: u32) -> Option<u32> {
    use std::collections::HashMap;
    let mut df: HashMap<u32, u32> = HashMap::new();
    let mut db: HashMap<u32, u32> = HashMap::new();
    let mut hf = BinaryHeap::new();
    let mut hb = BinaryHeap::new();
    df.insert(s, 0);
    db.insert(t, 0);
    hf.push(Reverse((0u32, s)));
    hb.push(Reverse((0u32, t)));
    let mut best = u32::MAX;
    loop {
        let mf = hf.peek().map_or(u32::MAX, |r: &Reverse<(u32, u32)>| r.0 .0);
        let mb = hb.peek().map_or(u32::MAX, |r: &Reverse<(u32, u32)>| r.0 .0);
        if mf.min(mb) >= best {
            break;
        }
        let (heap, dist, other, fwd) = if mf <= mb { (&mut hf, &mut df, &db, true) } else { (&mut hb, &mut db, &df, false) };
        let Reverse((d, x)) = heap.pop().unwrap();
        if d > *dist.get(&x).unwrap_or(&u32::MAX) {
            continue;
        }
        if let Some(&o) = other.get(&x) {
            best = best.min(d.saturating_add(o));
        }
        let a0 = ch.first[x as usize] as usize;
        let nf = ch.nfwd[x as usize] as usize;
        let nb = ch.nbwd[x as usize] as usize;
        let range = if fwd { a0..a0 + nf } else { a0 + nf..a0 + nf + nb };
        for a in &ch.arcs[range] {
            if aflags(a.p) & avoid != 0 {
                continue;
            }
            let nd = d.saturating_add(a.w);
            if nd < *dist.get(&a.node).unwrap_or(&u32::MAX) {
                dist.insert(a.node, nd);
                heap.push(Reverse((nd, a.node)));
            }
        }
    }
    if best == u32::MAX {
        None
    } else {
        Some(best)
    }
}

/// Plain Dijkstra on the original arcs (reference for verification);
/// `adj` holds (head, weight, avoid flags).
pub fn dijkstra(n: usize, adj_first: &[u32], adj: &[(u32, u32, u32)], s: u32, t: u32, avoid: u32) -> Option<u32> {
    let mut dist = vec![u32::MAX; n];
    let mut heap = BinaryHeap::new();
    dist[s as usize] = 0;
    heap.push(Reverse((0u32, s)));
    while let Some(Reverse((d, x))) = heap.pop() {
        if x == t {
            return Some(d);
        }
        if d > dist[x as usize] {
            continue;
        }
        for &(y, w, f) in &adj[adj_first[x as usize] as usize..adj_first[x as usize + 1] as usize] {
            if f & avoid != 0 {
                continue;
            }
            let nd = d + w;
            if nd < dist[y as usize] {
                dist[y as usize] = nd;
                heap.push(Reverse((nd, y)));
            }
        }
    }
    None
}
