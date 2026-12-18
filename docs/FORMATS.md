# espmaps file formats

All integers are little-endian. Coordinates are degrees x 1e7 (`i32`) unless
noted. Any file may be split into `name.000`, `name.001`, ... parts; readers
treat the parts as one file.

## Routing file (`.emrt`), version 1

Built by `tools/em-route-build` from OpenStreetMap; read by
`core/src/em_route.c`. Nodes are road intersections numbered along a Hilbert
curve, so nearby nodes are stored together. The car graph is preprocessed as
a contraction hierarchy: every node stores only its arcs to higher-ranked
nodes ("up" arcs), forward and backward.

Header (256 bytes):

| Offset | Type | Field |
| --- | --- | --- |
| 0 | `char[4]` | `EMRT` |
| 4 | u32 | version (1) |
| 8 | u32 | node count |
| 12 | u32 | arc count |
| 16 | u32 | edge count |
| 20 | u32 | name count |
| 24 | u32 | exit count |
| 28 | u32 | grid cell count |
| 32 | u32 | adjacency entries |
| 36 | u32 | grid cells per degree (128) |
| 48 | u64 x 10 | section offsets: nodes, arcs, edges, geometry, name offsets, name text, exits, grid cells, grid edges, adjacency |
| 128 | i32 x 4 | bounding box: min lat, min lon, max lat, max lon |
| 144 | u64 | build time (Unix) |
| 152 | u64 | file size |

Sections:

- **Nodes** (24 bytes): lat, lon, first arc (u32), first adjacency entry (u32),
  forward arc count (u16), backward arc count (u16), adjacency count (u16), 0 (u16).
- **Arcs** (12 bytes): head node, weight (deciseconds), payload. The payload is
  an original edge id, or `0x80000000 | middle node` for a shortcut. A
  shortcut u->w via m unpacks into m's backward arc to u and m's forward arc to w.
- **Edges** (28 bytes): from node, to node, length (decimeters), travel time
  (deciseconds), name id, geometry offset (bytes into the geometry section),
  shape point count (u16), road class (u8), flags (u8).
  Classes: 0 motorway, 1 trunk, 2 primary, 3 secondary, 4 tertiary,
  5 unclassified, 6 residential, 7 living street, 8 service, 9 other, 10 ferry.
  Flags: 1 forward allowed, 2 backward allowed, 4 toll, 8 ferry, 16 roundabout,
  32 link (ramp), 64 tunnel, 128 bridge.
- **Geometry**: per edge, its interior shape points as zigzag varint deltas
  (lat then lon) in 1e-6 degrees, starting from the "from" node.
- **Names**: u32 offsets (count + 1) into NUL-terminated UTF-8 strings
  `name<0x1F>ref<0x1F>destination`.
- **Exits**: (node, name id) pairs sorted by node: motorway exit numbers.
- **Grid**: (cell key, first entry) pairs sorted by key plus a sentinel, then
  the edge ids of each cell. Cell key = row x 46080 + column at 1/128 degree.
- **Adjacency**: the edge ids touching each node, used for turn instructions.

## Search index (`.emsx`), version 1

Built by `tools/em-search-build` from reflectmaps search packs; read by
`core/src/em_search.c`. Text is normalized by `core/src/em_normalize.c` on
both sides ("St" = "Street", accents folded, and so on).

Header (128 bytes): `EMSX`, version, record count, token count, posting
count, reserved, bounding box (i32 x 4), section offsets (u64 x 5: token
entries, token text, postings, record offsets, records), file size.

- **Token entries** (12 bytes, sorted by token, plus a sentinel): text offset,
  first posting, posting count.
- **Postings** (10 bytes, most important record first): record id (u32),
  latitude and longitude quantized to the bounding box (u16 each), importance
  (u8), kind (low 4 bits) and flags (0x10 word is in the name, 0x20 word is in
  the category).
- **Records**: kind (u8), importance (u8), lat, lon, then varint-length
  strings: name, label, category, normalized text, phone, website, ZIP,
  number; then the street's addresses: count, and per address its number
  (string) and zigzag varint deltas in 1e-6 degrees.

Record kinds: 0 place, 1 street, 2 address, 3 city, 4 town, 5 village,
6 county, 7 state, 8 ZIP code, 9 neighborhood.

## Map tiles (`.pmtiles`)

Standard [PMTiles v3](https://github.com/protomaps/PMTiles) archives of
gzip-compressed Mapbox Vector Tiles in the
[Protomaps basemap](https://docs.protomaps.com/basemaps/layers) schema,
zoom 0-15. The device draws zoom 16-19 from zoom 15 data.
