# geostream

GStreamer elements for querying locally hosted geospatial rasters, transforming
geometry, and estimating position from video and local rasters.

The scope is raster-centered: geometries drive raster queries, but feature
streams and feature assembly are not included. `mavstream` and `geostream` are
independent packages that interoperate through GStreamer caps and metadata.

---

## 1. Scope

**In scope**
- Reading rasters from local storage: GDAL datasets (GeoTIFF, COG, VRT, GTI/tile index, MBTiles,
  GPKG tiles, ...) and, if GDAL can't cover them, local XYZ/TMS tile folders.
- Geometry streams as timestamped GeoJSON, WKB, or GML buffers; WKT is supported as source
  configuration text.
- Converting selected MAVLink telemetry into geometry streams and encoding a selected
  geometry-derived MAVLink command.
- Carrying georeferencing (CRS + affine transform) with every raster buffer.
- Generating ground footprints for nadir-facing cameras.
- MatchAnything video-to-raster georeferencing with local terrain.

**Out of scope**
- Network map services (WMS/WMTS/XYZ over HTTP). These are request/response APIs, not
  streaming formats; their latency doesn't fit a streaming thread. Mirror the data locally first.
- Vector rendering or styling.
- MAVLink command acknowledgements, retries, authorization, and mission upload.

---

## 2. Implementation choices

| Topic       | Choice                                     | Rationale |
|-------------|--------------------------------------------|-----------|
| Language    | C and C++ with GStreamer, GDAL/OGR, and Meson | Uses GDAL's native geometry and OpenCV APIs |
| GDAL        | ≥ 3.6                                      | Raster and geometry processing |
| GStreamer   | ≥ 1.22                                     | Streaming, caps, and metadata APIs |
| Plugin name | `geostream`                                | Element collection |

### Build and test

Prerequisites: Meson, Ninja, C and C++ compilers, GStreamer 1.22+, GDAL/OGR
3.6+, OpenCV 4, and ONNX Runtime development packages.

```sh
meson setup build
meson compile -C build
meson test -C build --print-errorlogs
```

Inspect the source element and emit a one-shot geometry:

```sh
GST_PLUGIN_PATH="$PWD/build/src" gst-inspect-1.0 geoquerysrc
GST_PLUGIN_PATH="$PWD/build/src" gst-launch-1.0 \
  geoquerysrc geometry="POINT (24.5 60.25)" ! \
  'application/x-wkb,crs=EPSG:4326,framerate=0/1' ! \
  fakesink
```

### Debian Packaging

The repository includes a `debian/` directory for building the
`gstreamer1.0-geostream` package. To build packages for amd64 and arm64 using
Docker, run from the `geostream/` directory:

```sh
sh docker/build-debs.sh
```

The first run builds a Debian Trixie builder image. The resulting `.deb` files
are written to `dist/deb/`. The arm64 package is cross-compiled, so its tests
are skipped; the amd64 package tests run normally. On an arm64 host, Docker
must be configured to run amd64 images.

To choose a different output directory:

```sh
sh docker/build-debs.sh /path/to/output
```

To build a package directly, install the packaging and build prerequisites:

```sh
sudo apt install build-essential debhelper devscripts dpkg-dev meson ninja-build \
  pkg-config libgdal-dev libgstreamer1.0-dev libgstreamer-plugins-base1.0-dev \
  libopencv-dev libonnxruntime-dev
```

Build the package from the `geostream/` directory:

```sh
dpkg-buildpackage -us -uc -b
```

The binary package and the `.buildinfo` and `.changes` files are written to the
parent directory.

---

## 3. Elements overview

```text
geoquerysrc ! georasterquery ! video/x-raw ! videoconvert ! ...
3D point source ! georastersample ! geocamerafootprint ! ...
geoquerysrc ! georasterquery ! application/x-georaster ! geowarp ! ...
```

| Element or feature | Implemented | Missing or deferred |
|--------------------|-------------|---------------------|
| `geoquerysrc` | Constant WKT, GeoJSON, or GML configuration; negotiated GeoJSON, WKB, or GML output; one-shot or repeated output | - |
| `georasterquery` | Local GDAL datasets; geometry reprojection, point expansion, polygon masking, padding, and single-band raster output | Multiband and additional datatypes; rotated datasets; more format and renegotiation tests |
| `geowarp` | Single-band analytic raster reprojection, nearest-neighbor resampling, CRS and nodata metadata | More formats, interpolation options, destination grid controls, and inputs without nodata |
| `mav2geo` | Selected global/local position messages and global waypoint items as 3D WGS84 points | Vertical-reference metadata, mission paths, fence geometries, and additional message mappings |
| `geocamerafootprint` | Nadir footprint from a WGS84 point with per-buffer height above ground and configured FOV | Camera heading, lens distortion, and terrain-aware intersection |
| `geo2mav` | Explicitly selected external position estimate command from a WGS84 point | Additional explicitly selected message mappings |
| `GeoRasterMeta` | CRS, affine transform, nodata and query ID; full-buffer copy | Georeferencing-aware resize and metadata serialization |
| `geoconvert` | GeoJSON/WKB/GML conversion, horizontal reprojection, and explicit vertical CRS conversion; preserves unchanged custom vertical references | Additional CRS operation and missing-grid coverage |
| `georastersample` | Sample a selected local raster band into a 2D point's Z, or subtract it from a 3D point's Z for AGL | Other geometry encodings, interpolation methods, vertical datum conversion, and streamed raster input |
| `georeference` | MatchAnything ONNX matching, DEM-assisted PnP, WGS84 position, approximate query raster and optional match visualization | Multiple bands, rotated reference grids, orthorectification, and richer vertical datum metadata |

## 4. Data formats

`application/x-mavlink` carries one complete MAVLink frame per buffer. `mavstream`
owns transport and framing; `geostream` does not duplicate its parser. `mav2geo`
expects a CRC-validated frame from `mavstream` but validates the frame layout it
needs to decode the message itself.

### Video georeferencing

`georeference` accepts three timestamped inputs: `query` and `ortho` are
`video/x-raw,format=GRAY8`, and `dem` is tightly packed single-band
`application/x-georaster,datatype=f32,layout=pixel-interleaved`. The `ortho`
and `dem` buffers must carry `GeoRasterMeta` with matching query IDs, CRS and
north-up affine transforms. CRS may differ between the rasters and may be
WGS84; coordinates are transformed for metric pose estimation and output.
DEM samples are assumed to be elevation in metres. The current raster metadata
does not identify the vertical datum; ensure the inputs use a consistent
datum. Nodata and non-finite terrain samples are excluded.

For custom buffer producers, reference images may instead carry
`GstGeoReferenceMeta` with `crs=EPSG:3857`, double-valued `west`, `south`,
`east`, and `north` bounds, and an optional uint64 `request-id`. The
corresponding DEM caps are `application/x-geodem,format=F32LE,width=...,height=...`;
its custom metadata must also declare `elevation-units=metres` and a nonempty
`vertical-datum`. Prefer `GeoRasterMeta` and `application/x-georaster` for
new pipelines.

Frames are paired by running time (`sync-tolerance-ms`); reference timestamps
and query IDs must match. Each `georasterquery` instance assigns its own
incrementing IDs, so feed both instances the same geometry stream from their
start without dropping or inserting queries on either branch. A successful
pose produces a 2D WGS84 point (`application/x-wkb,crs=EPSG:4326`) on `src`;
failed pose estimates produce no point. Use `geo2mav message=43003` to convert
the point into an external-position command, and `mavsink` for transport.
Neither `georeference` nor `geo2mav` opens a socket.

The optional `raster` pad outputs the original GRAY8 query pixels as tightly
packed `application/x-georaster,datatype=u8,bands=1,layout=pixel-interleaved`
with `GeoRasterMeta` in EPSG:3857. Its affine transform is an approximation
fitted to the four camera-footprint corners on a flat plane at the sampled
terrain origin elevation. It does not account for perspective or terrain
relief, and is not an orthorectification; do not treat it as precise pixel
geolocation. No raster is emitted if the pose or footprint cannot be computed.
The existing `geowarp` element does not currently support u8 rasters.

When a pipeline clock is available and the query timestamp is not in the future,
the point carries `GstGeoCaptureTimeMeta` with the capture time in that
pipeline clock's domain. `geo2mav` uses it to estimate processing delay at
encoding, including time spent queued. Without this metadata the delay is zero.

Set `model-path` to the MatchAnything ELoFTR ONNX model and supply the
calibrated `focal-length-x` and `focal-length-y` of the nadir-aligned query
before internal resizing. `principal-point-x` and `principal-point-y` default
to the image center. The query can come from `mavstream`'s `mavgimbal`
followed by conversion to GRAY8. Set `visualize-matches=true` and link the
`visualization` pad to receive side-by-side BGR frames with inlier matches,
and the estimated footprint; use a queue on each output branch to avoid
blocking.
Visualization buffers carry `GstGeoMatchMeta`, including a `status` field
of `matched` or `no-match`.

For example, after connecting timestamp-aligned `georasterquery` outputs and
a nadir video stream to the named input pads:

```sh
georeference name=ref model-path=/path/to/matchanything.onnx \
  focal-length-x=640 focal-length-y=640 visualize-matches=true \
  ! queue ! geo2mav message=43003 target-system=1 \
  ! mavsink transport=udp host=127.0.0.1 port=14550 \
  ref.visualization ! queue ! videoconvert ! autovideosink
```

This is the tail of a pipeline, not a standalone command: link separate
sources to `ref.query`, `ref.ortho`, and `ref.dem`. Tests requiring actual
inference use `GEOSTREAM_MODEL_PATH=/path/to/matchanything.onnx`.

### 4.1 Geometry stream caps

Geometry encodings use distinct media types. GStreamer negotiates between the caps alternatives
normally; the encoding does not need a custom `format` field. `text/plain` is intentionally not
used because it does not identify a geometry encoding.

```
application/geo+json, framerate=(fraction)[0/1,MAX]
application/x-wkb, crs=(string)..., framerate=(fraction)[0/1,MAX]
application/gml+xml, crs=(string)..., framerate=(fraction)[0/1,MAX]
```

- **One geometry per buffer.** PTS is the time the geometry applies to. DURATION is optional.
- `application/geo+json`: one GeoJSON `Geometry` object; Features and FeatureCollections are not
  supported. RFC 7946 fixes coordinates to `OGC:CRS84` longitude/latitude order.
- `application/x-wkb`: one WKB geometry; CRS comes from caps. Axis order follows GDAL's
  `OAMS_TRADITIONAL_GIS_ORDER` strategy.
- `application/gml+xml`: one GML geometry; CRS comes from caps and any payload `srsName` must agree.
- WKT is accepted by the `geoquerysrc geometry` property but is not a streamed media type.
- 3D geometries are allowed. Z is ignored by the raster query elements.
- Point geometries are valid input. The query element expands them using its `point-radius`
  property (§5.2).

### 4.2 Raster stream

**Resolution is negotiated, not fixed by the query.** Query geometries change from buffer to
buffer, but the output `width`/`height` come from caps negotiation with downstream. The query
element always resamples the queried extent into the negotiated size. As a result:
- Encoders and sinks see stable caps even when the query extent changes.
- Downstream can change the resolution at any time with a RECONFIGURE event (for example a
  capsfilter changed at runtime, or an adaptive encoder). The query element renegotiates and the
  next buffer uses the new size. No scaling element is needed between them.
- Set output dimensions in downstream caps; `georasterquery` has no width or height properties.

**`video/x-raw`** currently supports `GRAY8` and `GRAY16_LE`.
This works with existing elements as-is (`videoconvert`, encoders, sinks, `compositor`).

**`application/x-georaster`** is for analytic data that `video/x-raw` can't hold
(float DEMs, more than 4 bands, signed types):

```
application/x-georaster,
    datatype  = (string) { u16, i16, f32, f64 },
    bands     = (int) 1,
    width     = (int) [ 1, MAX ],
    height    = (int) [ 1, MAX ],
    framerate = (fraction) [ 0/1, MAX ],
    layout    = (string) pixel-interleaved
```

  The currently implemented single-band `f32`, `f64`, `i16`, and `u16` samples use native
  byte order and tightly packed rows. Other datatypes and multiband output are planned.

### 4.3 `GeoRasterMeta` (GstMeta)

Added to every raster buffer by the query elements.

| Field          | Type               | Notes |
|----------------|--------------------|-------|
| `crs`          | string             | CRS string copied with the metadata |
| `geotransform` | `[f64; 6]`         | GDAL convention: `x = gt0 + col*gt1 + row*gt2`, `y = gt3 + col*gt4 + row*gt5` |
| `has_nodata`, `nodata` | boolean, double | Optional nodata value for the single raster band |
| `query_id`     | `u64`              | Sequence number of the geometry buffer that produced this raster |

**Meta API registration and transforms.** Correct georeferencing matters more than keeping the
meta at all costs: a wrong geotransform is worse than none.

- API tags: `video`, `size`, `orientation`. Elements that change geometry and don't understand
  the meta will then drop it.
- `transform_func`:
  - `gst-copy` → copy all fields.
  - partial buffer copies, video scale transforms, and other transforms → drop.
- Pipeline tests cover both bordered and borderless scaling through `videoscale` and
  `videoconvertscale`, and verify that `videocrop` and `videoflip` drop the meta for the tested
  crop and rotation. An element that passes a buffer through unchanged may retain its metadata.
- Generic scale transforms drop georeferencing even with `add-borders=false`: the metadata callback
  cannot determine whether borders were inserted or where they are. Negotiate the desired raster
  dimensions with `georasterquery` when georeferencing must survive a resize. A dedicated
  georeferencing-aware scaler is future work.
- Later: `gst_meta_serialize` support, so the meta survives `gdppay` and `unixfdsink`.
- Later: an export element that maps the meta to MISB ST 0601 KLV (`meta/x-klv`) for third-party tools.

---

## 5. Element specifications

### 5.1 `geoquerysrc`

Emits a constant geometry. This replaces the "static query" sources from the first draft.

| Property    | Type     | Default       | Description |
|-------------|----------|---------------|-------------|
| `geometry`  | string   | –             | Geometry text (WKT, GeoJSON, or GML, auto-detected) |
| `crs`       | string   | `EPSG:4326`   | CRS of the geometry |
| `framerate` | fraction | `0/1`         | `0/1`: push one buffer, then EOS. Otherwise repeat at this rate |
| `is-live`   | bool     | `false`       | Timestamp against the pipeline clock |

The encoding is selected by caps negotiation. The configured `crs` and `framerate`
are advertised on the source caps. GeoJSON input or
output requires `crs=OGC:CRS84`; WKT and WKB use the configured CRS, defaulting to `EPSG:4326`.

### 5.2 `georasterquery`

For each incoming GeoJSON, WKB, or GML geometry, reads a matching window of a local GDAL dataset and
pushes one raster buffer. Input geometry vertices are transformed into the dataset CRS as needed;
the output raster remains in the dataset CRS. The current implementation is limited to axis-aligned
datasets and does not yet warp the raster into another CRS. Point inputs can be expanded by a
metre-based radius in a local azimuthal-equidistant CRS. Optional polygon masking
sets output pixels whose centers fall outside the query Polygon/MultiPolygon to nodata or fallback
fill. It reads
one configured band (`band`, 1-based) and supports
`application/x-georaster,datatype=f32|f64|i16|u16,bands=1`, `video/x-raw,format=GRAY8`, or
`video/x-raw,format=GRAY16_LE`, selected by downstream caps. Every output carries `GeoRasterMeta`.
Grayscale video buffers use GStreamer's negotiated video row stride, including for odd widths.

Geometry boundaries are densified before CRS transformation (maximum input segment lengths of
0.01 degrees for geographic inputs and 1 km for projected inputs). The transformed geometry
envelope is snapped outward to source pixel boundaries to define the read window. Width and height
are negotiated downstream; the source window is resampled using nearest-neighbour sampling. Rotated
geotransforms fail explicitly. Requests outside the dataset retain their full requested grid and
are padded with the band's nodata value, or `fill` if the band has no nodata.
Nodata is converted to the output datatype and reported in `GeoRasterMeta`; conversions to an
integer format may clamp it to a value that also occurs in valid data. With no band nodata, `fill`
is not marked as nodata in the metadata.

**Properties**

| Property         | Type   | Default     | Description |
|------------------|--------|-------------|-------------|
| `dataset`        | string | –           | Local path. Network-backed paths are not part of the current implementation |
| `band`           | int    | 1           | One-based raster band index |
| `mask`           | bool   | `false`     | For Polygon/MultiPolygon queries, set output pixels outside the geometry to nodata or fallback `fill` |
| `point-radius`   | double | `0`         | Half-width in metres for a square point footprint, expanded in a local azimuthal-equidistant CRS. `0` rejects point queries |
| `fill`           | double | 0           | Value for areas outside the dataset when it has no nodata |

**Caps**
- Src template: `video/x-raw` and `application/x-georaster`, with any size.
- GDAL converts the selected band to the negotiated output datatype, including integer
  saturation when values are outside the target range.
- The framerate is copied from the upstream geometry caps if set. Otherwise it's `0/1` (variable).
- Checks for RECONFIGURE on the src pad before each buffer and renegotiates if needed.

**Processing for each geometry buffer**
1. Parse the geometry, expand points when configured, and transform vertices into the dataset CRS.
2. Read its axis-aligned envelope into the negotiated grid with nearest-neighbor resampling.
3. Optionally mask pixels outside a polygon, attach `GeoRasterMeta`, and preserve buffer timing.

**Errors and edge cases**
- Empty, invalid or unparsable geometry → warning message and buffer dropped.
- Queries partly or fully outside the dataset produce padded output instead of being clipped.
- Dataset can't be opened → error on the READY→PAUSED state change.

**Threading and latency**
- The GDAL dataset is opened when the element starts and used by the streaming thread.
- The element doesn't queue geometries. To get "latest wins" behaviour with fast-moving inputs,
  use `queue leaky=downstream max-size-buffers=1` in front of it (documented pattern).
- GDAL configuration such as `GDAL_CACHEMAX` can be set through the environment.

### 5.3 `geoconvert`

Converts GeoJSON Geometry, WKB, and GML buffers and reprojects geometry coordinates;
`geowarp` operates on raster pixels instead. The input caps must identify their
horizontal `crs`, and downstream caps select the output encoding. Set `output-crs`
to change the horizontal CRS; otherwise the input CRS is retained. GeoJSON requires
`OGC:CRS84`, so projected output uses WKB or GML. Buffer timestamps and offsets
are preserved.

For 3D geometry, `vertical-reference` in the input caps identifies the Z reference.
Set `output-vertical-reference` to a PROJ-supported vertical CRS (for example,
`EPSG:5703` or `EPSG:6360`) to convert to a different vertical datum or unit.
The input reference must also be a vertical CRS recognized by PROJ; the converter
builds compound horizontal/vertical CRSs and disables ballpark operations. The
required transformation grids must be installed. If no suitable operation is
available, conversion fails instead of silently relabeling Z. Output caps include
the target reference and unit (`m`, `ft`, `us-ft`, or the PROJ unit name).

Caller-defined labels such as `AGL` or `custom:home` are accepted unchanged and
preserved through horizontal and encoding conversions; they cannot be transformed
to another vertical reference without a recognized CRS operation. Unlabeled Z is
preserved as unlabeled and cannot be assigned a reference by downstream caps.
The caller remains responsible for ensuring labels match the actual data. Height
above local ground additionally requires terrain elevation; vertical datum
conversion alone cannot provide it. GDAL 3.8+ is required for vertical conversions
because earlier GDAL versions cannot enforce PROJ's `ONLY_BEST` missing-grid check;
unchanged vertical references and horizontal conversions remain available with GDAL 3.6+.

### 5.5 `mav2geo`

Consumes one complete MAVLink v1 or v2 frame per input buffer from `mavstream`.
`mav2geo` does not verify CRCs or duplicate `mavparse`; it validates the frame
layout needed to decode supported messages. Downstream caps negotiation selects
GeoJSON, WKB, or GML output. Supported messages are emitted as three-dimensional
points; latitude and longitude use the MAVLink integer `1e-7` scale and Z is the
message altitude in metres.

| Message | Coordinates | Current behavior |
|---------|-------------|------------------|
| `GLOBAL_POSITION_INT` | `lat` / `lon` | Z is `alt` (MSL, millimetres converted to metres), not `relative_alt` |
| `GPS_GLOBAL_ORIGIN` | `latitude` / `longitude` | Z is origin altitude in metres; caches the authoritative origin |
| `HOME_POSITION` | `latitude` / `longitude` | Z is home altitude in metres; caches a fallback origin |
| `LOCAL_POSITION_NED` | `x` north / `y` east | Uses the cached origin for WGS84 position and Z = origin altitude minus local down |
| `MISSION_ITEM_INT` | `x` latitude / `y` longitude | Global waypoint Z is the message altitude; its reference depends on the MAVLink frame |

MAVLink 2 trailing-zero payload truncation is accepted when the required position
fields are present. Input PTS, DTS, duration, and offsets are preserved. Other
message IDs and invalid positions are skipped. Origins are isolated by MAVLink
system ID, cleared on a new stream or `FLUSH_STOP`, and `GPS_GLOBAL_ORIGIN`
overrides `HOME_POSITION`. `LOCAL_POSITION_NED` is skipped until that system has
an origin; its altitude calculation does not account for terrain elevation.
Mission items with other commands, non-global frames, or fence/rally mission
types are skipped. Mission paths, fence geometry, and configurable message
filtering are not implemented.

GeoJSON caps use `crs=OGC:CRS84`; WKB and GML use `crs=EPSG:4326`, with
traditional GIS longitude/latitude axis order. The geometry caps do not identify
Z's vertical reference: it depends on the input message and, for mission items,
its frame. These native altitude values are not generally valid height-above-ground
or ellipsoidal-height values, and must not be interpreted interchangeably without
an explicit reference conversion.

### Raster Sampling: `georastersample`

`georastersample` samples one band from a configured local GDAL dataset at each
WGS84 WKB point and emits a 3D WKB point with the same longitude and latitude.
For a 2D point, Z is the sampled raster value. For a 3D point, Z is the input
altitude minus the sampled value, intended for height above ground from an
elevation raster:

```text
height AGL = point altitude - terrain elevation
```

| Property | Default | Description |
|----------|---------|-------------|
| `dataset` | unset | Required local GDAL elevation dataset |
| `band` | 1 | One-based elevation band to sample |
| `terrain-reference` | unset | Required caller-declared vertical datum identifier for the dataset |

Input caps must be `application/x-wkb,crs=EPSG:4326`. For 3D points they must
also declare `vertical-unit=m` and a `vertical-reference` exactly matching
`terrain-reference`. Output caps identify `vertical-unit=m` and either the
declared terrain reference for 2D inputs or `vertical-reference=AGL` for 3D
inputs. Mixed 2D/3D streams can therefore cause output caps changes; downstream
must accept the corresponding reference for each buffer. The caller is responsible for
ensuring the DEM's scaled elevation values are metres and that the declared datum
actually matches the input altitude; matching labels are not automatic datum
verification or conversion. The point producer must explicitly declare the actual
vertical reference; unknown and home-relative heights must not be relabeled as MSL.
`mav2geo` does not currently label its vertical reference, so establish the actual
reference before using its output as input to this element.
`GeoRasterMeta` does not yet explicitly carry a vertical datum or units.

The element transforms the point into the dataset CRS, samples the containing
pixel using nearest-neighbor lookup, applies band scale and offset, and skips
invalid points, nodata, masked, and out-of-bounds samples. It preserves buffer
timestamps and offsets. Missing datasets or bands fail startup; mismatched
vertical-reference labels fail negotiation. Negative results are emitted as-is;
`geocamerafootprint` skips non-positive heights and rejects explicitly non-AGL
reference caps. A 2D sample contains terrain elevation, not camera AGL, and must
not be fed directly into the footprint element. The DEM must represent the
intended ground surface. Standard GeoJSON Z denotes ellipsoidal height, so this
element uses WKB with explicit AGL caps rather than presenting AGL as ordinary
3D GeoJSON.

For example, a WKB point at 180 m MSL and a DEM band value of 60 m MSL produce
a point at 120 m AGL, usable by `geocamerafootprint`. This pipeline is schematic:
the point source must actually provide the stated MSL caps and values.

```text
3D point source ! application/x-wkb,crs=EPSG:4326,vertical-reference=MSL,vertical-unit=m ! georastersample dataset=/data/dem.tif band=1 terrain-reference=MSL ! geocamerafootprint hfov=1.0 aspect-ratio=1.5 ! ...
```

An external terrain-height source may be used instead of a local DEM, provided it
supplies elevation for the same horizontal location and declares its vertical
reference and units.

### Raster Reprojection: `geowarp`

`geowarp output-crs=EPSG:3857` reprojects a single-band `application/x-georaster`
buffer using its `GeoRasterMeta`. It currently supports `f32`, `f64`, `i16`, and
`u16`, requires input CRS and nodata metadata, and uses nearest-neighbor
resampling. It preserves dimensions, datatype, timestamps, and query id; the
output affine transform and CRS describe the reprojected grid. GDAL's suggested
output bounds are fitted to the input dimensions, so pixel sizes can differ on
the two axes. Areas outside source coverage use the input nodata value.

The upstream query has already resampled the dataset to its negotiated size.
Warping resamples it again and cannot recover source detail or coverage that the
query did not provide. Choose an adequately sized source query window. Inputs
without nodata, multiband and video formats, alternative interpolation, and
explicit destination grid selection are not yet supported.

### 5.6 `geocamerafootprint`

Consumes one three-dimensional WGS84 point per buffer and emits a 2D WGS84 polygon
in negotiated GeoJSON, WKB, or GML caps. X and Y are longitude and latitude; Z is the
camera's height in metres above the assumed flat ground plane. It assumes a vertically downward,
centered, rectilinear camera over a flat horizontal plane, with image axes aligned east/north.
The footprint is centered on the input point; no attitude or heading is used.

| Property | Type | Default | Description |
|----------|------|---------|-------------|
| `hfov` | double | required | Horizontal field of view in radians |
| `vfov` | double | unset (0) | Vertical field of view in radians; set exactly one of this and `aspect-ratio` |
| `aspect-ratio` | double | unset (0) | Image width / height; used with `hfov` to derive `vfov` |

With `hfov` and `aspect-ratio`, derive vertical FOV as
`2 * atan(tan(hfov / 2) / aspect-ratio)`. At height `h`, the footprint width and height are
`2 * h * tan(hfov / 2)` and `2 * h * tan(vfov / 2)` metres, respectively. Height and aspect ratio
must be finite and positive; both fields of view must be finite and strictly between 0 and pi.
Invalid settings prevent the element from starting. Non-point, non-3D, measured, and invalid input geometries
are skipped; output timestamps and buffer offsets are preserved. Footprints crossing the
antimeridian, containing a pole, or with a center-to-corner distance of 10,000 km or more are
skipped rather than emitting ambiguous polygons. GeoJSON uses `OGC:CRS84`, and WKB and GML use
`EPSG:4326`; a GML payload's `srsName`, if present, must match the caps.

Z must be supplied as height above ground, not absolute altitude. In particular,
RFC 7946 normally defines GeoJSON Z as height above the WGS84 ellipsoid; using Z
as height above ground here is an element-specific convention, so upstream must
convert ellipsoidal, mean-sea-level, or home-relative altitude before providing it.
`mav2geo` emits native message altitude rather than generally valid height above
ground, so its output must not be connected directly unless its vertical reference
is known to be height above ground at that point.

### 5.7 `geo2mav`

`geo2mav` accepts one 2D WGS84 point in GeoJSON (`OGC:CRS84`), WKB, or GML
(`EPSG:4326`) per buffer. It emits one MAVLink 2 `application/x-mavlink` frame
per accepted point. Other geometries, invalid coordinates, and mismatched GML
CRS are skipped. Input timestamps and offsets are retained on the output buffer.

Set `message=43003` and a nonzero `target-system`. This selects
`MAV_CMD_EXTERNAL_POSITION_ESTIMATE`, sent inside a `COMMAND_INT` (message 75),
not a MAVLink message with ID 43003. `target-component` defaults to 1;
`system-id` and `component-id` default to 255 and 190. Accuracy and altitude are
NaN. Processing time is estimated from `GstGeoCaptureTimeMeta` when present,
and is otherwise zero. Transmission time is measured from the sender's
monotonic clock modulo 240 seconds. It is measured when the frame is created,
not when a downstream sink physically transmits it; subsequent queueing adds
delay. PTS is not treated as the MAVLink timestamp.

This command supplies an external position estimate to a vehicle's estimator
and can affect vehicle state. The element does not send or authorize commands on
its own and does not implement acknowledgements or retries. Connect it to a
MAVLink sink only when the target and use are intentional.
---

## 6. Example pipelines

Nadir footprint from a point with a height of 100 metres above ground:
```sh
gst-launch-1.0 \
  geoquerysrc geometry="POINT Z (24.5 60.25 100)" \
  ! 'application/x-wkb,crs=EPSG:4326' \
  ! geocamerafootprint hfov=1.0 aspect-ratio=1.5 \
  ! fakesink
```

Static query, displayed once:
```sh
gst-launch-1.0 \
  geoquerysrc geometry="POLYGON((24.90 60.15, 24.98 60.15, 24.98 60.19, 24.90 60.19, 24.90 60.15))" \
  ! 'application/x-wkb,crs=EPSG:4326' \
  ! georasterquery dataset=/data/ortho.vrt \
  ! video/x-raw,width=1024,height=1024 \
  ! videoconvert ! imagefreeze ! autovideosink
```

Moving map following a vehicle, with telemetry received over UDP:
```sh
gst-launch-1.0 \
  mavsrc transport=udp address=0.0.0.0 port=14550 \
  ! mav2geo \
  ! queue leaky=downstream max-size-buffers=1 \
  ! georasterquery dataset=/data/ortho.vrt point-radius=500 \
  ! video/x-raw,width=640,height=640 \
  ! videoconvert ! x264enc tune=zerolatency ! rtph264pay \
  ! udpsink host=127.0.0.1 port=5600
```

## 7. Release Checks

- Build and install `geostream` and `mavstream` independently; verify pipelines
  connecting them through `application/x-mavlink`.
- Keep implemented geometry, raster, video, and timestamp contracts documented.
- Maintain tests for malformed and unsupported MAVLink messages, geometry
  parsing, camera footprints, raster pixels and georeferencing, caps
  renegotiation, sampling, and supported reprojections.
- Treat the missing features in the status table as deferred unless needed for a
  specific release workflow.
