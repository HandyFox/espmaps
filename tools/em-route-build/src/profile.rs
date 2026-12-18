//! Car profile for US roads: which ways a car may drive, in which direction,
//! and how fast.

/// Road classes, stored in the routing file (one byte per edge).
pub const CLASS_MOTORWAY: u8 = 0;
pub const CLASS_TRUNK: u8 = 1;
pub const CLASS_PRIMARY: u8 = 2;
pub const CLASS_SECONDARY: u8 = 3;
pub const CLASS_TERTIARY: u8 = 4;
pub const CLASS_UNCLASSIFIED: u8 = 5;
pub const CLASS_RESIDENTIAL: u8 = 6;
pub const CLASS_LIVING: u8 = 7;
pub const CLASS_SERVICE: u8 = 8;
pub const CLASS_OTHER: u8 = 9;
pub const CLASS_FERRY: u8 = 10;

/// Edge flags (one byte per edge).
pub const F_FWD: u8 = 1;
pub const F_BWD: u8 = 2;
pub const F_TOLL: u8 = 4;
pub const F_FERRY: u8 = 8;
pub const F_ROUNDABOUT: u8 = 16;
pub const F_LINK: u8 = 32;
pub const F_TUNNEL: u8 = 64;
pub const F_BRIDGE: u8 = 128;

#[derive(Debug, Clone, Default)]
pub struct WayInfo {
    pub class: u8,
    pub flags: u8,
    /// Expected travel speed in km/h (already reduced from the limit).
    pub speed_kph: f32,
    /// Fixed duration for the whole way in seconds (ferries with a duration tag).
    pub duration_s: Option<f32>,
    pub name: String,
    pub reference: String,
    pub destination: String,
}

fn get<'a>(tags: &'a [(&'a str, &'a str)], k: &str) -> Option<&'a str> {
    tags.iter().find(|(kk, _)| *kk == k).map(|(_, v)| *v)
}

fn is_yes(v: Option<&str>) -> bool {
    matches!(v, Some("yes" | "true" | "1" | "designated" | "permissive" | "destination"))
}

fn is_no(v: Option<&str>) -> bool {
    matches!(v, Some("no" | "private" | "false" | "0" | "agricultural" | "forestry" | "delivery" | "customers" | "emergency"))
}

/// Parses "45 mph", "45mph", "70" (km/h), "50 km/h". Returns km/h.
pub fn parse_maxspeed(v: &str) -> Option<f32> {
    let v = v.trim().to_ascii_lowercase();
    let first = v.split(';').next()?.trim().to_string();
    let digits: String = first.chars().take_while(|c| c.is_ascii_digit() || *c == '.').collect();
    let n: f32 = digits.parse().ok()?;
    if n <= 0.0 || n > 200.0 {
        return None;
    }
    if first.contains("mph") {
        Some(n * 1.609_344)
    } else if first.contains("knots") {
        Some(n * 1.852)
    } else {
        Some(n)
    }
}

/// "PT1H30M", "01:30", "1:30:00", "90" (minutes) -> seconds.
pub fn parse_duration(v: &str) -> Option<f32> {
    let v = v.trim();
    if let Some(rest) = v.strip_prefix("PT") {
        let mut total = 0.0;
        let mut num = String::new();
        for c in rest.chars() {
            if c.is_ascii_digit() || c == '.' {
                num.push(c);
            } else {
                let n: f32 = num.parse().ok()?;
                num.clear();
                total += match c {
                    'H' => n * 3600.0,
                    'M' => n * 60.0,
                    'S' => n,
                    _ => return None,
                };
            }
        }
        return if total > 0.0 { Some(total) } else { None };
    }
    let parts: Vec<&str> = v.split(':').collect();
    let nums: Option<Vec<f32>> = parts.iter().map(|p| p.trim().parse::<f32>().ok()).collect();
    let nums = nums?;
    let s = match nums.as_slice() {
        [m] => m * 60.0,
        [h, m] => h * 3600.0 + m * 60.0,
        [h, m, s] => h * 3600.0 + m * 60.0 + s,
        _ => return None,
    };
    if s > 0.0 {
        Some(s)
    } else {
        None
    }
}

/// "I 95" -> "I-95"; "US 1;VA 7" -> "US 1 / VA 7".
pub fn format_ref(r: &str) -> String {
    r.split(';')
        .map(|p| {
            let p = p.trim();
            if let Some(rest) = p.strip_prefix("I ") {
                format!("I-{rest}")
            } else {
                p.to_string()
            }
        })
        .filter(|p| !p.is_empty())
        .collect::<Vec<_>>()
        .join(" / ")
}

/// Decides whether a way is drivable and how. `None` means not for cars.
pub fn evaluate(tags: &[(&str, &str)]) -> Option<WayInfo> {
    let highway = get(tags, "highway");
    let route = get(tags, "route");
    let mut w = WayInfo::default();

    if highway.is_none() && route == Some("ferry") {
        if !(is_yes(get(tags, "motor_vehicle")) || is_yes(get(tags, "motorcar"))) {
            return None;
        }
        w.class = CLASS_FERRY;
        w.flags |= F_FERRY | F_FWD | F_BWD;
        w.speed_kph = 20.0;
        w.duration_s = get(tags, "duration").and_then(parse_duration);
        w.name = get(tags, "name").unwrap_or("").to_string();
        return Some(w);
    }
    let highway = highway?;
    if get(tags, "area") == Some("yes") {
        return None;
    }
    let (class, link, default_kph) = match highway {
        "motorway" => (CLASS_MOTORWAY, false, 105.0),
        "motorway_link" => (CLASS_MOTORWAY, true, 70.0),
        "trunk" => (CLASS_TRUNK, false, 88.0),
        "trunk_link" => (CLASS_TRUNK, true, 60.0),
        "primary" => (CLASS_PRIMARY, false, 70.0),
        "primary_link" => (CLASS_PRIMARY, true, 50.0),
        "secondary" => (CLASS_SECONDARY, false, 62.0),
        "secondary_link" => (CLASS_SECONDARY, true, 45.0),
        "tertiary" => (CLASS_TERTIARY, false, 55.0),
        "tertiary_link" => (CLASS_TERTIARY, true, 40.0),
        "unclassified" => (CLASS_UNCLASSIFIED, false, 45.0),
        "residential" => (CLASS_RESIDENTIAL, false, 38.0),
        "living_street" => (CLASS_LIVING, false, 15.0),
        "service" => (CLASS_SERVICE, false, 22.0),
        "road" => (CLASS_OTHER, false, 30.0),
        _ => return None,
    };

    // Access: the most specific tag wins.
    let mut allowed = true;
    for key in ["access", "vehicle", "motor_vehicle", "motorcar"] {
        let v = get(tags, key);
        if is_no(v) {
            allowed = false;
        } else if is_yes(v) {
            allowed = true;
        }
    }
    if !allowed {
        return None;
    }
    // Parking lot aisles and driveways: shown on the map, left out of routing
    // (destinations snap to the street, as in Google Maps; keeps the US graph small).
    if matches!(get(tags, "service"), Some("emergency_access" | "parking_aisle" | "driveway" | "drive-through")) {
        return None;
    }

    let mut kph: f32 = default_kph;
    if class == CLASS_SERVICE {
        kph = match get(tags, "service") {
            Some("alley") => 15.0,
            _ => 22.0,
        };
    }
    if let Some(ms) = get(tags, "maxspeed").and_then(parse_maxspeed) {
        // Real travel is slower than the limit except on motorways.
        let f = if class == CLASS_MOTORWAY && !link { 0.95 } else if link { 0.75 } else { 0.85 };
        kph = (ms * f).max(5.0);
    }
    if matches!(get(tags, "surface"), Some("gravel" | "dirt" | "unpaved" | "ground" | "sand" | "grass")) {
        kph = kph.min(30.0);
    }

    let mut flags = F_FWD | F_BWD;
    let oneway = get(tags, "oneway");
    let junction = get(tags, "junction");
    let roundabout = matches!(junction, Some("roundabout" | "circular"));
    match oneway {
        Some("yes" | "true" | "1") => flags = F_FWD,
        Some("-1" | "reverse") => flags = F_BWD,
        Some("no" | "false" | "0") => {}
        _ => {
            if roundabout || highway == "motorway" || highway == "motorway_link" {
                flags = F_FWD;
            }
        }
    }
    if roundabout {
        flags |= F_ROUNDABOUT;
    }
    if link {
        flags |= F_LINK;
    }
    if is_yes(get(tags, "toll")) {
        flags |= F_TOLL;
    }
    if get(tags, "tunnel").is_some_and(|v| v != "no") {
        flags |= F_TUNNEL;
    }
    if get(tags, "bridge").is_some_and(|v| v != "no") {
        flags |= F_BRIDGE;
    }

    w.class = class;
    w.flags = flags;
    w.speed_kph = kph;
    w.name = get(tags, "name").unwrap_or("").to_string();
    w.reference = format_ref(get(tags, "ref").unwrap_or(""));
    if link {
        let mut d = String::new();
        if let Some(r) = get(tags, "destination:ref") {
            d.push_str(&format_ref(r));
        }
        if let Some(dest) = get(tags, "destination") {
            if !d.is_empty() {
                d.push_str(" / ");
            }
            d.push_str(&dest.split(';').map(str::trim).collect::<Vec<_>>().join(" / "));
        }
        w.destination = d;
    }
    Some(w)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn speeds() {
        assert!((parse_maxspeed("45 mph").unwrap() - 72.42).abs() < 0.1);
        assert_eq!(parse_maxspeed("50"), Some(50.0));
        assert_eq!(parse_maxspeed("none"), None);
        assert_eq!(parse_duration("PT1H30M"), Some(5400.0));
        assert_eq!(parse_duration("01:30"), Some(5400.0));
    }

    #[test]
    fn access_and_oneway() {
        assert!(evaluate(&[("highway", "footway")]).is_none());
        assert!(evaluate(&[("highway", "residential"), ("access", "private")]).is_none());
        assert!(evaluate(&[("highway", "residential"), ("access", "private"), ("motorcar", "yes")]).is_some());
        let m = evaluate(&[("highway", "motorway"), ("ref", "I 95")]).unwrap();
        assert_eq!(m.flags & (F_FWD | F_BWD), F_FWD);
        assert_eq!(m.reference, "I-95");
        let r = evaluate(&[("highway", "residential"), ("oneway", "-1")]).unwrap();
        assert_eq!(r.flags & (F_FWD | F_BWD), F_BWD);
        let rb = evaluate(&[("highway", "primary"), ("junction", "roundabout")]).unwrap();
        assert!(rb.flags & F_ROUNDABOUT != 0 && rb.flags & F_BWD == 0);
    }
}
