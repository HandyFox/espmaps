//! Reads the drivable road network from an OpenStreetMap PBF file.

use crate::profile::{self, WayInfo};
use anyhow::{Context, Result};
use osmpbf::{BlobDecode, BlobReader, Element};
use rayon::prelude::*;
use std::collections::HashMap;
use std::path::Path;
use std::sync::atomic::{AtomicU64, Ordering};

pub struct Way {
    pub class: u8,
    pub flags: u8,
    pub speed_kph: f32,
    pub duration_s: Option<f32>,
    pub name: u32,
    /// Index into `OsmData::lane_pairs` (0 = no lane data).
    pub lanes: u32,
    pub limit_fwd: u8,
    pub limit_bwd: u8,
    pub start: usize,
    pub len: u32,
}

pub const CAM_SPEED: u8 = 1;
pub const CAM_RED_LIGHT: u8 = 2;

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Camera {
    pub lat: i32,
    pub lon: i32,
    pub kind: u8,
    pub limit_mph: u8,
}

pub struct OsmData {
    pub ways: Vec<Way>,
    /// Nodes of all ways, back to back (`Way::start`, `Way::len`), as indexes into the node arrays.
    pub refs: Vec<u32>,
    /// Coordinates of `node_ids` in 1e-7 degrees (lat, lon); i32::MIN if missing.
    pub node_lat: Vec<i32>,
    pub node_lon: Vec<i32>,
    /// Number of times each node is referenced (saturating at 255), plus a
    /// way end counts as an extra reference so it becomes a graph node.
    pub node_uses: Vec<u8>,
    /// Interned "name\x1fref\x1fdestination" strings.
    pub names: Vec<String>,
    /// Motorway exit numbers (node index -> name index).
    pub exits: Vec<(u32, u32)>,
    /// (forward, backward) turn:lanes strings as name indexes; entry 0 is "none".
    pub lane_pairs: Vec<(u32, u32)>,
    pub cameras: Vec<Camera>,
}

fn camera_kind(enforcement: &str) -> Option<u8> {
    match enforcement {
        "maxspeed" | "average_speed" | "mindistance" => Some(CAM_SPEED),
        "traffic_signals" => Some(CAM_RED_LIGHT),
        _ => None,
    }
}

struct Interner {
    map: HashMap<String, u32>,
    list: Vec<String>,
}

impl Interner {
    fn new() -> Self {
        let mut s = Self { map: HashMap::new(), list: Vec::new() };
        s.get(String::new());
        s
    }
    fn get(&mut self, s: String) -> u32 {
        if let Some(&i) = self.map.get(&s) {
            return i;
        }
        let i = self.list.len() as u32;
        self.map.insert(s.clone(), i);
        self.list.push(s);
        i
    }
}

fn name_key(w: &WayInfo) -> String {
    if w.name.is_empty() && w.reference.is_empty() && w.destination.is_empty() {
        return String::new();
    }
    format!("{}\x1f{}\x1f{}", w.name, w.reference, w.destination)
}

pub fn read(path: &Path) -> Result<OsmData> {
    // Pass 1: ways.
    let t0 = std::time::Instant::now();
    let reader = BlobReader::from_path(path).with_context(|| format!("opening {}", path.display()))?;

    type WayOut = (WayInfo, Vec<i64>);
    // Enforcement relations (red-light and speed cameras): device node -> (kind, mph).
    type CamRel = (i64, u8, u8);
    // Blobs are decoded in parallel as they stream in; results are put back
    // in file order so the output is the same on every run.
    let mut per_blob: Vec<(usize, Vec<WayOut>, Vec<CamRel>)> = reader
        .enumerate()
        .par_bridge()
        .map(|(bi, blob)| -> (usize, Vec<WayOut>, Vec<CamRel>) {
            let mut out = Vec::new();
            let mut cams = Vec::new();
            let Ok(blob) = blob else { return (bi, out, cams) };
            if let Ok(BlobDecode::OsmData(block)) = blob.decode() {
                for el in block.elements() {
                    match el {
                        Element::Way(w) => {
                            let tags: Vec<(&str, &str)> = w.tags().collect();
                            if let Some(info) = profile::evaluate(&tags) {
                                let refs: Vec<i64> = w.refs().collect();
                                if refs.len() >= 2 {
                                    out.push((info, refs));
                                }
                            }
                        }
                        Element::Relation(r) => {
                            let tags: Vec<(&str, &str)> = r.tags().collect();
                            let get = |k: &str| tags.iter().find(|(kk, _)| *kk == k).map(|(_, v)| *v);
                            if get("type") != Some("enforcement") {
                                continue;
                            }
                            let Some(kind) = get("enforcement").and_then(camera_kind) else { continue };
                            let mph = get("maxspeed")
                                .and_then(profile::parse_maxspeed)
                                .map_or(0, |k| (k / 1.609_344).round() as u8);
                            for m in r.members() {
                                if m.member_type == osmpbf::RelMemberType::Node
                                    && m.role().map_or(false, |role| role == "device")
                                {
                                    cams.push((m.member_id, kind, mph));
                                }
                            }
                        }
                        _ => {}
                    }
                }
            }
            (bi, out, cams)
        })
        .collect();
    per_blob.sort_by_key(|(i, _, _)| *i);

    let mut interner = Interner::new();
    let mut pair_map: HashMap<(u32, u32), u32> = HashMap::new();
    let mut lane_pairs: Vec<(u32, u32)> = vec![(0, 0)];
    let mut ways = Vec::new();
    let mut refs: Vec<i64> = Vec::new();
    let mut cam_devices: HashMap<i64, (u8, u8)> = HashMap::new();
    for (_, list, cams) in per_blob {
        for (id, kind, mph) in cams {
            cam_devices.insert(id, (kind, mph));
        }
        for (info, r) in list {
            let name = interner.get(name_key(&info));
            let lanes = if info.lanes_fwd.is_empty() && info.lanes_bwd.is_empty() {
                0
            } else {
                let f = if info.lanes_fwd.is_empty() { 0 } else { interner.get(info.lanes_fwd.clone()) };
                let b = if info.lanes_bwd.is_empty() { 0 } else { interner.get(info.lanes_bwd.clone()) };
                *pair_map.entry((f, b)).or_insert_with(|| {
                    lane_pairs.push((f, b));
                    (lane_pairs.len() - 1) as u32
                })
            };
            ways.push(Way {
                class: info.class,
                flags: info.flags,
                speed_kph: info.speed_kph,
                duration_s: info.duration_s,
                name,
                lanes,
                limit_fwd: info.limit_fwd,
                limit_bwd: info.limit_bwd,
                start: refs.len(),
                len: r.len() as u32,
            });
            refs.extend_from_slice(&r);
        }
    }
    eprintln!("[osm] {} drivable ways, {} node refs ({:.1}s)", ways.len(), refs.len(), t0.elapsed().as_secs_f32());

    // Unique ids and use counts.
    let mut sorted = refs.clone();
    sorted.par_sort_unstable();
    let mut node_ids = Vec::with_capacity(sorted.len() / 2);
    let mut node_uses: Vec<u8> = Vec::with_capacity(sorted.len() / 2);
    let mut i = 0;
    while i < sorted.len() {
        let id = sorted[i];
        let mut j = i;
        while j < sorted.len() && sorted[j] == id {
            j += 1;
        }
        node_ids.push(id);
        node_uses.push((j - i).min(200) as u8);
        i = j;
    }
    drop(sorted);
    // OSM ids -> indexes (halves the memory of the way node lists)
    let refs: Vec<u32> = refs.par_iter().map(|r| node_ids.binary_search(r).unwrap() as u32).collect();
    for w in &ways {
        for &end in [refs[w.start], refs[w.start + w.len as usize - 1]].iter() {
            let k = end as usize;
            node_uses[k] = node_uses[k].saturating_add(1).max(2);
        }
    }
    eprintln!("[osm] {} unique nodes", node_ids.len());

    // Pass 2: coordinates (and exit numbers).
    let coords: Vec<AtomicU64> = (0..node_ids.len()).map(|_| AtomicU64::new(u64::MAX)).collect();
    let reader = BlobReader::from_path(path)?;
    let per_blob2: Vec<(Vec<(usize, String)>, Vec<Camera>)> = reader
        .par_bridge()
        .map(|blob| {
            let mut ex = Vec::new();
            let mut cams = Vec::new();
            let Ok(blob) = blob else { return (ex, cams) };
            if let Ok(BlobDecode::OsmData(block)) = blob.decode() {
                let mut handle = |id: i64, lat: f64, lon: f64, tags: &mut dyn Iterator<Item = (&str, &str)>| {
                    let la7 = (lat * 1e7).round() as i32;
                    let lo7 = (lon * 1e7).round() as i32;
                    if let Some(&(kind, mph)) = cam_devices.get(&id) {
                        cams.push(Camera { lat: la7, lon: lo7, kind, limit_mph: mph });
                    }
                    if let Ok(k) = node_ids.binary_search(&id) {
                        let la = (lat * 1e7).round() as i32 as u32 as u64;
                        let lo = (lon * 1e7).round() as i32 as u32 as u64;
                        coords[k].store((la << 32) | lo, Ordering::Relaxed);
                        let mut junction = false;
                        let mut r = None;
                        for (key, v) in tags {
                            if key == "highway" && v == "motorway_junction" {
                                junction = true;
                            }
                            if key == "ref" {
                                r = Some(v.to_string());
                            }
                        }
                        if junction {
                            if let Some(r) = r {
                                ex.push((k, r));
                            }
                        }
                        return;
                    }
                    // Standalone camera nodes (not on a drivable way).
                    let mut speed_cam = false;
                    let mut mph = 0u8;
                    for (key, v) in tags {
                        if key == "highway" && v == "speed_camera" {
                            speed_cam = true;
                        }
                        if key == "maxspeed" {
                            mph = profile::parse_maxspeed(v).map_or(0, |k| (k / 1.609_344).round() as u8);
                        }
                    }
                    if speed_cam && !cam_devices.contains_key(&id) {
                        cams.push(Camera { lat: la7, lon: lo7, kind: CAM_SPEED, limit_mph: mph });
                    }
                };
                for el in block.elements() {
                    match el {
                        Element::Node(n) => handle(n.id(), n.lat(), n.lon(), &mut n.tags()),
                        Element::DenseNode(n) => handle(n.id(), n.lat(), n.lon(), &mut n.tags()),
                        _ => {}
                    }
                }
            }
            (ex, cams)
        })
        .collect();
    let mut exits_raw: Vec<(usize, String)> = Vec::new();
    let mut cameras: Vec<Camera> = Vec::new();
    for (e, c) in per_blob2 {
        exits_raw.extend(e);
        cameras.extend(c);
    }
    cameras.sort();
    cameras.dedup_by(|a, b| a.lat == b.lat && a.lon == b.lon);
    let mut node_lat = Vec::with_capacity(node_ids.len());
    let mut node_lon = Vec::with_capacity(node_ids.len());
    let mut missing = 0usize;
    for c in &coords {
        let v = c.load(Ordering::Relaxed);
        if v == u64::MAX {
            missing += 1;
            node_lat.push(i32::MIN);
            node_lon.push(i32::MIN);
        } else {
            node_lat.push((v >> 32) as u32 as i32);
            node_lon.push(v as u32 as i32);
        }
    }
    drop(coords);
    let mut exits = Vec::new();
    exits_raw.sort();
    for list in [exits_raw] {
        for (k, r) in list {
            exits.push((k as u32, interner.get(r)));
        }
    }
    eprintln!(
        "[osm] coordinates read, {missing} missing, {} exit numbers, {} cameras, {} lane sets ({:.1}s)",
        exits.len(),
        cameras.len(),
        lane_pairs.len() - 1,
        t0.elapsed().as_secs_f32()
    );
    drop(node_ids);
    Ok(OsmData { ways, refs, node_lat, node_lon, node_uses, names: interner.list, exits, lane_pairs, cameras })
}
