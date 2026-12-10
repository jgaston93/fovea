# Integration guide: driving Fovea from a host

This guide is for connecting a host program, such as a flight simulator, to Fovea over CIGI 3.3. It covers what Fovea handles today and the config it needs on both sides. Fovea's CIGI code is written from the CIGI 3.3 ICD and its errata. The section and page numbers below are the ICD's; `tools/fetch-cigi-icd.sh` downloads it into `docs/reference/`.

The design behind it: [D-011](decisions.md) (protocols are adapters), [D-013](decisions.md) (CIGI 3.3 first), [D-014](decisions.md) (Fovea's own codec), [D-035](decisions.md) (the height datum), [D-036](decisions.md) (HAT/HOT) and [D-037](decisions.md) (WGS-84). `docs/integration-1.md` records the first integration, with the team's simulator.

## Connecting

Fovea listens when its config has a `[host]` section. Without one, nothing listens, and the views stand at the config's `[reference_scene]` origin.

```toml
[host]
protocol = "cigi"
port = 8004                  # where the host's messages arrive (8004 if left out)
listen_address = "127.0.0.1" # optional: listen on one address only
host_address = "127.0.0.1"   # where Fovea's messages go (left out: wherever the host sends from)
host_port = 8005             #   and at which port (8005 if left out; 0: the one it sends from)
byte_order = "network"       # what Fovea sends: "network" (big-endian, the default) or "native"
geoid_height_m = -29.55      # the geoid above the WGS-84 ellipsoid: must match the host's
```

`config/channels.example.toml` documents the keys, and `config/khsv.toml` is a working example.

- **`geoid_height_m` defaults to 0.** Left out, MSL altitudes are taken as ellipsoidal heights, about 30 m off at KHSV.
- **Without `host_address`, nothing is sent until the host's first message.** A host that waits for a Start of Frame before sending must have `host_address` set.
- **A loopback `listen_address`** (127.x.x.x) with a `host_address` on another computer is refused: Start of Frame couldn't leave this one.

- **Transport:** UDP, one CIGI message per datagram, each way.
- **Ports:** the ICD names none. 8004 for the IG and 8005 for the host are the usual pair, and the defaults here.
- **Byte order:** Fovea reads either order, telling them apart by the Byte Swap Magic Number in IG Control and Start of Frame (2.5, p. 7). `byte_order` sets the order it sends.
- **Version:** Fovea sends Major Version 3, Minor Version 2, as the 3.3 ICD gives it (IG Control p. 44, Start of Frame p. 215). It accepts any minor version.

### Startup and frames

- **Every host message starts with IG Control** (4.1.1, p. 42). A message that doesn't is rejected whole.
- **Startup:** the IG starts in Reset/Standby and ignores everything else until IG Control asks for Operate. The rest of the message that asks for Operate is ignored too. The host should send IG Control alone until a Start of Frame shows Operate, then start sending data (2.8, p. 13).
- **Entering Reset/Standby** destroys every entity, ends every periodic HAT/HOT request, and puts the config's environment back (2.7.3, p. 13; p. 214).
- **Start of Frame** (4.2.1, p. 212) goes to the host once a rendered frame, at 60 Hz. Any HAT/HOT answers ready by then ride in the same message.
- **Either CIGI mode works.** A synchronous host answers each Start of Frame; an asynchronous host sends at its own rate. The render thread never waits for the host, and each frame draws the newest state that has arrived.
  - **Asynchronous hosts:** set Extrapolation/Interpolation Enable (IG Control and Entity Control) so the IG smooths samples to its frame times. At the desk, a 60 Hz asynchronous host without smoothing showed visible hitches in turns.
- **Timestamps** are 10 µs ticks (p. 44), used when IG Control's Timestamp Valid is set. Smoothing then follows the host's clock; without it, it follows when messages arrive, which network jitter disturbs, so asynchronous hosts should set it. The clock may roll over or restart. A stamped message up to a second earlier than the last one is taken as out of order and dropped.

## What Fovea handles

| Packet | ICD | Direction | What Fovea does |
|---|---|---|---|
| IG Control (1) | 4.1.1, p. 42 | host → IG | IG mode, frame number, timestamp, smoothing |
| Entity Control (2) | 4.1.2, p. 48 | host → IG | positions entities; entity 0 carries the views |
| Articulated Part Control (6) | 4.1.6, p. 71 | host → IG | an entity's parts: offsets, angles, shown (D-063) |
| Short Articulated Part Control (7) | 4.1.7, p. 75 | host → IG | the same, one or two values at a time |
| Rate Control (8) | 4.1.8, p. 78 | host → IG | an articulated part's rates, kept until changed (D-064) |
| Celestial Sphere Control (9) | 4.1.9, p. 82 | host → IG | date and time, and whether time runs |
| Atmosphere Control (10) | 4.1.10, p. 85 | host → IG | global visibility |
| Weather Control (12) | 4.1.12, p. 100 | host → IG | global fog, cloud, rain and snow layers |
| HAT/HOT Request (24) | 4.1.24, p. 152 | host → IG | terrain heights, answered in the next message |
| Start of Frame (101) | 4.2.1, p. 212 | IG → host | every frame |
| HAT/HOT Response (102) | 4.2.2, p. 217 | IG → host | answers to Request Type 0 and 1 |
| HAT/HOT Extended Response (103) | 4.2.3, p. 219 | IG → host | answers to Request Type 2 |

Every other packet is skipped by its size field. A host can send its full set without breaking anything. A packet Fovea handles but whose values are out of range is rejected: see each below.

### Entities and the eyepoint

- **Entity Control** gives an entity's geodetic position, with altitude above mean sea level, and its yaw, pitch and roll. The first one creates the entity; Entity State Destroyed removes it.
- **The views ride entity 0** by default. Each channel adds its own eye offset and view rotation in the entity's body axes (`[[channel]] eye_offset`, `view_rotation`). A channel's `entity` key picks another entity. A channel with an `observer` table (D-057) watches its entity from outside instead, steered by the operator from Fovea's keyboard and mouse: orbiting it at a bearing from north, tethered behind or beside it at a bearing from its heading, or straight above it, north up (`config/channels.example.toml` has the keys and the controls). The host sends nothing more for it. An `[[entity_model]]` table draws a model (a `.glb`) at an entity in observer channels, so the operator sees the aircraft itself (D-059).
- **Articulated Part Control and Short Articulated Part Control** (D-063) set an entity's articulated parts: each part's offsets along and angles about its own axes, applied where the packet enables them, and whether it's shown (every full packet; in the short form, for each DOF Select that isn't Not Used, the second winning over the first). They're kept until changed, and go with their entity. A DOF Select of 7 (undefined) rejects the packet; angles outside the ICD's ranges are taken as they are. Up to 8 parts an entity; parts of an entity the IG doesn't have yet are counted and dropped, so send Entity Control first. An `[[entity_model]]`'s `parts` (D-063) names which of its model's nodes each part ID turns, so an observer's view shows a helicopter's rotors turning: each node and everything under it, turned about the node's own axes (glTF's +Z forward, -X right, -Y down, as the model's are), at rest until the host sends it, hidden when Articulated Part Enable is off. A part spinning about its node's vertical takes yaw; author one that spins about another axis with its node turned so that axis is the node's vertical (a tail rotor's node rolled 90 degrees). **Rate Control** (D-064) gives a part rates, kept until the host changes them: the part turns (and moves) at them between the host's messages, carrying on from any angle or offset the host sets; all zero, it stops where it is. Send a spinning part's rate with its angle each frame, and a rate of zero when the host freezes: otherwise the IG keeps it turning if the host stops sending, and draws it jittering a little past its angle if the host keeps sending it. Extrapolation/Interpolation Enable doesn't stop a part's rates (they're the host's commands). A part turning fast is drawn blurred across the turn it makes in a frame (D-065), as a spinning rotor is seen: send its rate, and it blurs; 8 samples a pixel (`[display] msaa = 8`) make the blur finer than 4. Rate Control for a whole entity (Apply to Articulated Part off) is counted and not read: an entity's motion between its Entity Controls is Fovea's smoothing's.
- **Other entities are tracked but not drawn yet** (milestone 9). Their HAT/HOT entity-point requests work.
- **Attached (child) entities** are counted but not supported yet (#20). A top-level entity that becomes attached stops being drawn or ridden.
- **The entity table holds 1,024.** New entities beyond that are dropped.

### Time and weather

Until a host sets them, the date, time, visibility and weather layers come from the config's `[environment]`.

- **Celestial Sphere Control:**
  - The date and time are taken when Date/Time Valid is set. Ephemeris Model Enable decides whether the clock runs.
  - A time within the minute the IG's clock is already in leaves the clock running, so a host may send its time every frame.
  - Dates from 1950 to 2050 are accepted. A date outside them, an hour over 23 or a minute over 59 rejects the whole packet, its Ephemeris Model Enable included.
  - The sun, moon and star enables and the star intensity are ignored: the sky always draws them.
- **Atmosphere Control** sets the global visibility; a visibility of 0 or less rejects it. A visibility is the WMO's meteorological optical range (D-048): where a black object's contrast against the horizon falls to 5%. An ordinary clear day is about 150 km; 50 km is visibly hazy, more so toward a low sun. Below a clear day's, the extra aerosol is a rural haze (D-060): about 2 km deep, redder light through it, its glow around the sun broad rather than a bright core. The weather layers' visibilities mean the same. Humidity, temperature, wind and pressure change nothing drawn yet.
- **Weather Control** sets or removes a whole global layer:
  - **Layers handled:** Layer IDs 0 to 5 (fog, three cloud layers, rain, snow). Each takes its base (above MSL), thickness, visibility and coverage. A negative thickness or visibility rejects the packet.
  - **What's drawn:** fog as a band of reduced visibility; rain and snow as visibility within them. Cloud layers aren't drawn yet (#73).
  - **Ignored:** sleet, hail, sand, dust, the IG's own layer IDs, regional layers, weather entities and Environmental Region Control.

## Heights and the datum

Fovea's database is WGS-84 (D-037). CIGI altitudes are above mean sea level. Fovea converts between the two with a single constant, `[host] geoid_height_m`: the geoid's height above the WGS-84 ellipsoid (D-035).

- **The same constant applies everywhere:** entity positions, weather layer bases, HAT/HOT altitudes, and the HOT answers.
- **It must match the host's own constant** (one host calls it `ellipsoid_minus_msl_m`). Then the two agree on MSL exactly. A mismatch shifts the whole world up or down by the difference.
- **At KHSV it is −29.55 m.** That is GEOID18's −28.25 m less the 1.30 m from NAD83(2011) to WGS-84.
- **Fovea doesn't use a geoid grid.** A host that uses a geoid model will drift from the constant away from the area it was set for (#19).

## HAT/HOT

A host asks for the terrain's height under a point with HAT/HOT Request (4.1.24, p. 152). The answer comes back with a Start of Frame: usually the next one, or a frame later when the query thread hasn't finished it in time.

- **Points:**
  - **Geodetic:** latitude, longitude, and altitude above MSL.
  - **Entity:** X, Y, Z in an entity's body axes, from its latest pose.
- **Request Types:**
  - **0, HAT:** the point's height above the terrain.
  - **1, HOT:** the terrain's height above MSL.
  - **2, Extended:** both, plus the surface normal's azimuth and elevation.
  - **3:** undefined, and rejected.
- **Update Period:**
  - **0:** one answer.
  - **n > 0:** an answer every nth frame, the first at once, until a request with the same ID sets the period to 0, the entity is destroyed (a last answer with Valid 0), or the IG enters Reset/Standby.
  - **Table size:** up to 64 periodic requests are held. More are answered once.
- **The answers:**
  - **Source:** the finest terrain that reads cleanly at the point, not whatever level of detail a distant view draws (D-036).
  - **Scope:** terrain only. Models and placed buildings aren't included.
  - **Material code:** 0 until terrain materials exist.
  - **Host Frame Number:** every answer carries the low 4 bits of the last one received when it was asked.
- **Valid is 0** outside the database, where no tile reads, for a latitude beyond ±90° or a coordinate that isn't a number, for an entity that doesn't exist or is inactive, or when Fovea has no database.
- **Rate:** they're answered on their own thread, away from rendering. A test sends 100 requests in one message and gets all of them back within the next two.

## Trying it without a simulator

`cigi-test-host` is a scripted CIGI host. It flies entity 0 through a script's segments, asynchronously at the script's rate or once per Start of Frame (`--sync`), and reports the Start of Frame round trip.

```sh
./build/release/apps/fovea/fovea --overlay config/khsv.toml
./build/release/tools/cigi-test-host/cigi-test-host tools/cigi-test-host/scripts/khsv-approach.toml
```

- **Scripts:** `tools/cigi-test-host/scripts/` has an approach to KHSV 36L, low passes over KHSV and KHUA, a dawn flight in which the host sets the time and fog, and others. Each script's header says what it shows.
- **Matching addresses:** the script's `[ig] address` must reach Fovea. Fovea's `[host] port` must be the script's `[ig] port`, and its `host_port` the script's `[host] port`.

### Headless, for a host's tests

With `--headless` and a `[host]` (or a config whose presenter is `offscreen`), Fovea runs as it does on screen (CIGI, a Start of Frame each frame, HAT/HOT, particle volumes) with no display or windows, rendering offscreen (on any Vulkan 1.3 driver, a software one too). It stops after `--seconds`, or at SIGINT or SIGTERM, and with `--dump DIR` writes each channel's last frame as `DIR/<channel>.png`: what it drew for the host's last pose. A host can check its own runs against an IG with no display: its poses, time of day and visibility as drawn.

```sh
./build/release/apps/fovea/fovea --headless --seconds 30 --dump out config/cigi-test-host.toml
```

## Checking a connection

When Fovea exits, it prints what the host link did: messages received and rejected, messages ignored in Reset/Standby, entity updates, Start of Frame messages sent, and HAT/HOT requests, answers, invalid answers and lost answers. Packets skipped or rejected one by one, ignored weather and dropped entities are counted inside Fovea but not printed yet. Common problems:

| Symptom | Likely cause |
|---|---|
| Every message rejected | A message doesn't start with IG Control |
| Messages ignored in Reset/Standby | The host never asked for Operate |
| No Start of Frame at the host | `host_address`/`host_port` don't point at it, or a firewall blocks it |
| The aircraft floats above or sinks into the runway | `geoid_height_m` differs from the host's constant |
| HAT/HOT answers all invalid | The point is outside the database, or no database is loaded |

## Particle volumes

A simulation of dust, smoke or spray sends its particles to Fovea on a UDP port of their own, apart from CIGI ([D-039](decisions.md)). Each is a *cluster*, an anisotropic Gaussian with a velocity that spreads as it goes, or a *puff*, a sphere of uniform density with a velocity. Fovea draws them in every view ([D-040](decisions.md)):
- cut off softly where the ground or anything else is nearer;
- lit by the sun, moon and sky, the sun's light shadowed by the cloud itself ([D-041](decisions.md));
- each particle an anisotropic Gaussian, its optical depth along each pixel's ray worked out exactly ([D-053](decisions.md));
- its density varied by one field of billowy noise across the whole cloud, swirled and drifting, the mass kept on average ([D-043](decisions.md)), which can also eat into the cloud's thin parts ([D-051](decisions.md));
- moved on its velocity between updates.

Drawn as puffs by default, or as a volume ([D-052](decisions.md)): the puffs added each frame into one box of voxels around them all, shared by every view, and marched through per pixel. The volume shows one continuous cloud and costs far less with many particles (about 0.5 ms against 20 ms for 20 000 on an RTX 5070 Ti, three views at half resolution: [D-053](decisions.md)); with more than a few thousand particles, use it. Each particle goes in as sent: its extinction kept exactly, wherever it falls on the grid. Particles far apart stay apart, so a sender wanting one cloud sends ones that overlap. The box is at most 256 m a side.

```toml
[particles]
port = 47102                 # required
listen_address = "127.0.0.1" # optional: listen on one address only (with group: the interface it's joined on)
group = "239.255.77.2"       # optional (D-055): join this multicast group, so several IGs read one sender's stream
capacity = 200000            # the most particles kept (200000 if left out)
fade_s = 0.25                # fade in when new, and out when no longer refreshed
# How they look (D-040 has the sources):
extinction_m2_per_kg = 320.0 # optical depth per kg/m^2 along a ray: mineral dust's (Mie, from measured sizes)
albedo = { r = 0.96, g = 0.942, b = 0.91 }  # the light scattered, linear sRGB: mineral dust's, measured (D-054); set your soil's
ground_albedo = { r = 0.45, g = 0.33, b = 0.22 }  # optional (D-054): the ground lighting the volume's dust from below, linear sRGB; left out, the atmosphere's 0.3
forward_scattering = 0.68    # Cornette-Shanks g: 0 even, toward 1 forward; the same dust's asymmetry
# Detail (D-043; chosen, tune by eye): one field of noise shared by all the particles
detail = 0.6                 # 0 to 1: how much it varies their density, mass kept on average (0: smooth Gaussians, no cost)
detail_size = 2.0            # 0.1 to 100: its features, metres
swirl = 0.5                  # 0 to 4: curl noise swirling it, in features; it drifts in time
erosion = 0.0                # 0 to 1 (D-051): the noise eats into each puff's edge, or the volume's cloud's; its mass given back (needs detail)
renderer = "puffs"           # or "volume" (D-052): one box over them all, marched per pixel; the next three don't apply to it
# Cost against look (D-042; the overlay and --stats show the particle pass's GPU time):
self_shadowing = true        # false: no light pass, one slice
slices = 32                  # 1 to 128
light_buffer = 512           # texels a side, 64 to 2048
resolution = "full"          # or "half": a quarter of the fill, softer edges against nearer scenery
```

Origins' heights are MSL, made ellipsoidal with `[host]`'s `geoid_height_m` (0 without a `[host]`).

### The stream

Every datagram stands alone: a header, then an origin, whole puffs or whole clusters. There are no frames or chunks to reassemble. Little-endian, no padding; at most 1472 bytes, so IP never fragments one (up to 39 puffs or 22 clusters at this version). Version 0.2.

**Header (48 bytes):**

| Offset | Field | Type | |
|---|---|---|---|
| 0 | `magic` | u32 | `PUFF` in memory |
| 4 | `version_major`, `version_minor` | u16, u16 | 0, 2. Another major is rejected; any minor of 0 is read. |
| 8 | `type` | u8 | 1 an origin, 2 puffs, 3 clusters; any other is a newer minor's, skipped |
| 9 | `flags` | u8 | bit 0: the sender is frozen (its particles aren't moved on their velocity, nor clusters grown) |
| 10 | `header_bytes` | u16 | where the body starts: at least 48 (a newer, longer header is skipped) |
| 12 | `source_id` | u32 | the sender; particles and origins are per source |
| 16 | `sim_time_ns` | u64 | the sender's own time: orders one particle's records |
| 24 | `sequence` | u32 | +1 per datagram, per source and session; for counting losses only |
| 28 | `origin_id` | u32 | puffs, clusters: the origin their positions are from; an origin: its own id |
| 32 | `hold_us` | u32 | puffs, clusters: µs a particle lives without a refresh, on Fovea's clock |
| 36 | `record_bytes` | u16 | puffs, clusters: one record's size, at least 36 or 64 (a newer, longer record is read for what's known) |
| 38 | `count` | u16 | puffs, clusters: records in this datagram |
| 40 | `session` | u32 | the sender's run, new at each start: a new one resets the source |
| 44 | reserved | u32 | 0 |

**An origin (type 1): the header, then three f64:** latitude and longitude in radians (WGS-84 geodetic), and height in metres above MSL. Puffs are placed east-north-up on the tangent plane at that point; only the origin's height is MSL.

**Puffs (type 2): the header, then `count` records:**

| Offset | Field | Type | |
|---|---|---|---|
| 0 | `id` | u32 | the same particle keeps its id for its life, moving continuously |
| 4 | `east`, `north`, `up` | 3 × f32 | m from the origin |
| 16 | `v_east`, `v_north`, `v_up` | 3 × f32 | m/s |
| 28 | `radius` | f32 | m, the sphere's extent |
| 32 | `bulk_density` | f32 | kg/m³, the particle's mass over its sphere's volume |

**Clusters (type 3): the header, then `count` records of 64 bytes**, each an anisotropic Gaussian:

| Offset | Field | Type | |
|---|---|---|---|
| 0 | `id` | u32 | the same particle keeps its id; one id space with puffs (either replaces the other) |
| 4 | `east`, `north`, `up` | 3 × f32 | m, its centre, from the origin |
| 16 | `v_east`, `v_north`, `v_up` | 3 × f32 | m/s |
| 28 | `c_ee`, `c_en`, `c_eu`, `c_nn`, `c_nu`, `c_uu` | 6 × f32 | m², its covariance Σ in east-north-up: symmetric, positive definite |
| 52 | `diffusivity` | f32 | m²/s, K: Σ grows by 2K I a second |
| 56 | `extinction` | f32 | m², its total extinction cross-section: what all of it blocks |
| 60 | reserved | u32 | 0 |

Its extinction coefficient at x from its centre is `extinction` / ((2π)^1.5 √det Σ) · exp(−xᵀ Σ⁻¹ x / 2) per metre.

### What Fovea does with it

- **Origins** are kept by source and id. Puffs naming an origin not yet heard are dropped, so a sender sends a new origin (three times) before puffs name it, then about once a second.
- **A particle takes a record unless it holds a newer one** (`sim_time_ns`); an equal time is taken. A late datagram loses to newer data.
- **It moves on its velocity** from when its record arrived, on Fovea's clock, unless the record was frozen.
- **It fades** in over `fade_s` when new, and out over `fade_s` once `hold_us` passes without a refresh; then it is dropped. A sender retires a particle by not refreshing it.
- **A new `session`** from a source drops that source's particles and origins. A datagram from the session before it (a stray, after a restart) is rejected. Each sender needs its own `source_id`: two sharing one would reset each other.
- **Limits:** 8 sources and 64 origins at once, and `capacity` particles. A source silent for 10 s with no particles left is forgotten, and an origin no particle names is forgotten 2 s after it was last sent or named, so senders and origins come and go freely within those limits.
- **Every particle is drawn as a Gaussian** ([D-053](decisions.md)). A puff becomes the Gaussian with σ half its radius (74 % of it inside the sphere) and its mass, times `extinction_m2_per_kg`. A cluster's own extinction is used, and the coefficient doesn't apply to it. A cluster's covariance grows by 2Kt I with time since its record arrived, unless frozen.
- **Floor and cap:** (5 cm)² is added to every particle's variances, so a tiny one isn't a sub-pixel point of extreme density. One whose 3σ bound (by Gershgorin's bound on Σ's largest eigenvalue) is past 2 km isn't drawn. Each is drawn out to 3σ (97 % of it).
- **Rejected records:** non-finite values, a negative radius or density (puffs), or a negative diffusivity or extinction, or a covariance that isn't positive definite (clusters). Particles over the capacity are dropped.
- **Losses** are counted from gaps in `sequence` over each second, continuing from one second to the next; reordering isn't counted, nor a jump of more than 65 536 (a corrupt number: counting starts again from it).
- **On exit,** Fovea prints the stream's counts: datagrams (rejected, skipped, lost), records taken, late and rejected, origins, sessions, and particles dropped for an unknown origin or a full table. A failure of the particle thread stops Fovea with an error.

## Other simulations' entities (DIS)

Beside its host's CIGI, Fovea can listen to a network of simulations speaking DIS (IEEE Std 1278.1-2012; D-066), as many image generators do: the host drives the ownship and the views over CIGI, the IG hears everyone else from DIS directly. Turn it on with a `[dis]` table (`config/channels.example.toml`): the UDP `port` and the `exercise` read are required; `listen_address` and `group` (a multicast group, `listen_address` its interface) as `[particles]`'s; `timeout_s` and `stationary_timeout_s` (12 s and 144 s, the standard's defaults, Table 25); `capacity`, the most entities kept (1,024, at most 4,096).

- **Read:** Entity State and Entity State Update PDUs of protocol version 7 (1278.1-2012) or 6 (1278.1A-1998) and the configured exercise, one or several to a datagram; every other PDU, version and exercise counted and skipped. An Entity State Update for an entity not yet stated is counted and skipped (its type comes with an Entity State).
- **Kept:** each entity by its Entity ID (site, application, entity), where its latest state put it (its location ECEF, its orientation from psi, theta, phi about ECEF's axes), with its type, force, appearance and dead reckoning parameters. A PDU older than the one held (its timestamp behind by less than the entity's timeout) is discarded as out of order; further behind, the sender's clock has gone back, and it's taken. A PDU with a value that isn't finite is refused.
- **Removed:** at once when its appearance says Deactivated (bit 23); after its timeout with no state (the stationary one when its dead reckoning is Static). Remove Entity PDUs are a request to the entity's owner, not a notice to receivers (5.6.5.3), so they're skipped.
- **Drawn by type** (D-068): each `[[dis.model]]` table names a DIS entity type pattern (`type`, `kind.domain.country.category.subcategory.specific.extra`, each a number or `*`, fields left off the end matching anything) and a `.glb` model (`file`); an entity is drawn with the first that matches, and not at all if none does, so list specific types before general ones. Drawn in every view (out the window as well as an observer's) and their shadows, where its dead reckoning (D-067: Annex E's nine algorithms, by the algorithm its state names) has it when the frame is seen. A DIS entity's location is the centre of its bounding volume, so the model's bounds' centre is put there; `offset_m` (body axes, x forward, y right, z down) puts the model's origin there instead. Up to 64 tables; several may name one file, which is loaded once if spelled the same (D-070), so a mapping by category costs one model a file. Needs `[terrain]`, as `[[entity_model]]` does. Fovea counts what it received at exit.
- **Watched in an observer view** (D-071): with `[dis]`, an observer channel's operator steps its camera from its own entity to the others with Tab (the next, nearest first, from its own entity) and Shift+Tab (the previous); past the farthest, Tab comes back to its own, as Home (or R) does. The camera watches the chosen entity as it would its own (orbit, tether at a bearing from that entity's heading, or straight above), where its dead reckoning has it when the frame is seen; an entity that leaves the network gives way to its own. A line at the view's bottom left says what it watches: the entity's marking (its printable ASCII), its site:application:entity, its type and its distance from its own; or, watching its own, how many others Tab steps through (the first observer channel's, in a window: not headless).
- **The types a network sends** (D-069): when an entity arrives with a type not seen before, Fovea prints it, the entity that brought it, and the model that draws it, or that none does (`DIS: a new entity type, 1.2.225.21.2.1.0 (entity 1:1:42): drawn with helicopter.glb`); at exit it lists every type seen, how many entities had it, and its model. Build `[[dis.model]]` from that list. The first 256 types are listed; past them, entities are counted. An entity over `capacity` lists its type, with none of its entities counted.

## Not supported yet

- **Entities:** drawing entities other than the eyepoint, attached entities and articulated parts (milestone 9, #20). Line of sight and other terrain queries over CIGI (milestone 9).
- **Weather:** drawing cloud layers (#73), and regional weather.
- **Airport lights:** they are always on, at one brightness. A host can't switch them or set their intensity step yet, and approach lighting systems aren't drawn.
- **Infrared views:** a channel can be an infrared camera's (`mode = "infrared"`, D-061), set up in the config alone: a host can't point it, set its field of view or its sensor (View Control, View Definition, Sensor Control) yet (`docs/milestone-sensors.md`, step 2), and Atmosphere Control's air temperature, humidity and wind aren't used (the config's `[environment]` `air_temperature_c`, `air_temperature_range_k`, `relative_humidity_pct` and `surface_wind_mps` are; D-062).
- **Other packets:** view and sensor control, component control, Rate Control for a whole entity, and the remaining packets, which are skipped.
- **Recording:** recording and replaying CIGI traffic (#29).
- **Control plane:** a control and stats channel separate from CIGI (milestone 12).
- **Particle volumes:** the terrain's shadow on the dust.
