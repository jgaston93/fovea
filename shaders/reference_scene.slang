// The milestone 1 reference scene (step 6): a flat ground grid at the eye
// height, a horizon line and the sky, for checking each channel's off-axis
// view and that lines continue across screens. No geometry: every pixel
// turns its NDC back into a view ray through the inverse of the channel's
// projection and shades what that ray sees. The sky is the atmosphere's
// (milestone 6 step 2): each view's sky-view table, and the sun's disc.
//
// Then a tone-map pass draws the linear HDR scene into the output (step 6
// keeps scene-referred light values until here: foundational decision 3).

#include "include/atmosphere.slang"
// The frame set is set 1 of the scene pass: set 0 is the tone map's.
#define FRAME_SET 1
#include "include/frame.slang"
[[vk::binding(3, 1)]] ConstantBuffer<Atmosphere> atmosphere;

struct Fullscreen {
    float4 position : SV_Position;
    float2 ndc;  // Vulkan NDC: x right, y down, in [-1, 1]
};

// One triangle covering the screen: (-1,-1), (3,-1), (-1,3). Vulkan's own
// vertex index, which (unlike SV_VertexID) needs no DrawParameters feature.
[shader("vertex")]
Fullscreen vs_fullscreen(uint id: SV_VulkanVertexID) {
    const float2 p = float2(float((id << 1) & 2), float(id & 2));
    Fullscreen o;
    o.ndc = p * 2.0 - 1.0;
    o.position = float4(o.ndc, 0.0, 1.0);
    return o;
}

struct ScenePush {
    // Clip space to the local level frame (x north, y east, z down): the
    // eye's rotation times the inverse projection. One matrix keeps the
    // block within the 128 bytes of push constants every GPU has.
    float4x4 clip_to_local;
    float eye_height_m;
    float grid_spacing_m;
    // The eye's offset north and east of the nearest grid crossing (within
    // half a cell): the grid repeats, so this is all the shader needs, and it
    // stays small however far the eye is. Not a position: anything that
    // doesn't repeat with the grid needs its own camera-relative input.
    float2 eye_offset_m;
    // 0 once terrain is loaded: below the horizon is then the sky-view
    // table's hazy ground wherever no terrain is drawn over it, with no
    // grid and no horizon line (milestone 6 step 3).
    uint grid;
};
[[vk::push_constant]] ConstantBuffer<ScenePush> scene;

static const float3 kGround = float3(0.16, 0.18, 0.12);  // albedos, lit
// Infrared (D-061): the grid's ground as bare soil (tan: not grey, not green).
static const float3 kIrBareSoil = float3(0.30, 0.22, 0.15);
static const float3 kGridLine = float3(0.85, 0.85, 0.80);
static const float3 kHorizonLine = float3(1.00, 0.85, 0.50);

// Coverage of a line at every integer of g: full on the line, falling to
// zero one pixel either side (so one pixel wide at half coverage),
// antialiased with the screen-space width w of one unit of g, and faded out
// where lines get denser than a few pixels apart (towards the horizon)
// instead of aliasing.
float grid_lines(float2 g, float2 w_raw) {
    const float2 w = max(w_raw, float2(1e-6));
    const float2 distance_px = abs(frac(g + 0.5) - 0.5) / w;
    const float line = 1.0 - saturate(min(distance_px.x, distance_px.y));
    const float fade = saturate(1.0 - (max(w.x, w.y) - 0.15) * 4.0);
    return line * fade;
}

// The sky seen along a ray of the level frame (x north, y east, z down),
// from the view's sky-view table: by its zenith angle, and its azimuth from
// the sun's.
// One layer of the table: lit by a light whose direction is `light`, its
// azimuth taken from that light's.
float3 sky_layer(float3 ray, float3 light, uint layer) {
    const float zenith = acos(clamp(-ray.z, -1.0, 1.0));
    const float2 h = ray.xy;
    const float2 light_h = light.xy;
    float azimuth = 0.0;
    if (dot(h, h) > 1e-10 && dot(light_h, light_h) > 1e-10) {
        azimuth = acos(clamp(dot(normalize(h), normalize(light_h)), -1.0, 1.0));
    }
    const float2 uv = sky_view_uv(atmosphere, lighting.eye_radius, zenith, azimuth);
    return sky_view_table.SampleLevel(float3(uv, float(layer)), 0.0).rgb;
}

// The sunlit layer, the moonlit one (step 4) and the night's airglow.
float3 sky_radiance(float3 ray) {
    return sky_layer(ray, lighting.sun_local, lighting.view) +
           sky_layer(ray, lighting.moon_local, lighting.view + lighting.views) + kAirglow;
}

static const float kMoonAngularRadius = 0.00452;  // radians: kMoonRadiusDeg (celestial.hpp)
// The moon's albedo, as a Lambertian sphere giving its 2.5e-6 of the sun's
// illuminance when full (its real 0.12, with the opposition surge).
static const float kMoonAlbedo = 0.18;

// How much brighter the moon is at phase angle a than a Lambertian sphere:
// Allen's magnitude law (the moonlight's, celestial.cpp) over the Lambert
// phase law, both 1 when full. The disc then gives the light it casts.
float moon_phase_correction(float lit_fraction) {
    const float a = acos(clamp(2.0 * lit_fraction - 1.0, -1.0, 1.0));
    const float lambert = (sin(a) + (kPi - a) * cos(a)) / kPi;
    const float ad = degrees(a);
    const float allen = pow(10.0, -0.4 * (0.026 * ad + 4e-9 * ad * ad * ad * ad));
    return lambert > 1e-4 ? allen / lambert : 0.0;
}

// The moon's disc where the ray meets it: its sunlit part (the phase, from
// the sun's direction), seen through the air. Before exposure.
float3 moon_disc(float3 ray, float edge_width) {
    const float3 d = lighting.moon_local;
    const float c = dot(ray, d);
    const float angle = acos(clamp(c, -1.0, 1.0));
    const float cover = saturate((kMoonAngularRadius - angle) / edge_width + 0.5);
    // Below the horizon it is hidden by the ground the scene draws there; its
    // part above isn't dimmed by moon_up (which is for its light).
    if (cover <= 0.0) {
        return float3(0.0);
    }
    // The point of the sphere this ray meets, as seen from far off: its
    // offset across the disc, in radii, and the normal facing the eye.
    const float3 across = (ray - d * c) / sin(kMoonAngularRadius);
    const float3 n = across - d * sqrt(saturate(1.0 - dot(across, across)));
    const float lit = saturate(dot(n, lighting.sun_local));
    const float3 through =
        transmittance_table.SampleLevel(transmittance_uv(atmosphere, lighting.eye_radius, -d.z), 0.0)
            .rgb;
    return cover * moon_phase_correction(lighting.moon_lit) * kMoonAlbedo * kInvPi * lit *
           atmosphere.sun_illuminance * through;
}

struct ScenePixel {
    float4 colour : SV_Target;
    // The ground plane's depth (reverse-Z) where the grid draws it, so what
    // is drawn after the resolve and reads the depth (particles, D-040) is
    // hidden by it; 0, the sky's, elsewhere.
    float depth : SV_Depth;
};

[shader("fragment")]
ScenePixel fs_scene(Fullscreen i) {
    // Any depth works for the direction; 1 is the near plane (reverse-Z).
    // The rotation leaves w alone, so the divide still gives the point.
    const float4 p = mul(scene.clip_to_local, float4(i.ndc, 1.0, 1.0));
    const float3 ray = normalize(p.xyz / p.w);

    // Derivatives (fwidth) are taken outside any branch: inside one that
    // neighbouring pixels take differently, as along the horizon, they are
    // undefined. The ground point is computed for every pixel and used only
    // below the horizon.
    const float t = scene.eye_height_m / max(ray.z, 1e-6);
    const float2 ground_m = scene.eye_offset_m + ray.xy * t;  // north, east
    const float2 g = ground_m / scene.grid_spacing_m;
    const float2 g_width = fwidth(g);
    const float ray_z_width = fwidth(ray.z);
    // The sun's disc: its edge a pixel wide.
    const float sun_angle = acos(clamp(dot(ray, lighting.sun_local), -1.0, 1.0));
    const float sun_width = max(fwidth(sun_angle), 1e-6);

    if (lighting.infrared != 0) {
        // Infrared (D-061): the grid's ground as bare soil, else the sky.
        ScenePixel ir;
        if (ray.z > 0.0 && scene.grid != 0) {
            const float sunlit = saturate(-lighting.sun_local.z) * lighting.sun_up;
            ir.colour = ir_pixel(ir_through(ir_ground(kIrBareSoil, sunlit), t), 1.0);
            ir.depth = saturate(length(p.xyz / p.w) / t);
        } else {
            ir.colour = ir_pixel(ir_sky(-ray.z), 1.0);
            ir.depth = 0.0;
        }
        return ir;
    }
    const ViewSky s = view_sky[lighting.view];
    // Under rain or snow (step 6): the eye sees their overcast's base above,
    // and the ground plane has only its light.
    const float overcast = precipitation_above(lighting.eye_height_m);
    const float ground_kind = precipitation_above(lighting.eye_height_m - scene.eye_height_m);
    float3 colour;
    if (ray.z > 0.0 && scene.grid == 0) {
        colour = sky_toward_white(sky_radiance(ray) * s.exposure);
    } else if (ray.z > 0.0) {
        // Below the horizon: the ground plane, eye_height_m below the eye,
        // lit as level ground.
        const float3 e = ground_kind > 0.5 ? overcast_light(s, ground_kind) : level_light(s);
        const float3 lit = lerp(kGround, kGridLine, grid_lines(g, g_width)) * e * kInvPi;
        // Through the air to the eye (step 3): t is the distance, metres.
        const float4 air = aerial_perspective(i.position.xy, t * 0.001);
        colour = (lit * air.a + air_under(air.rgb, s, ground_kind)) * s.exposure;
    } else if (overcast > 0.5) {
        // The overcast's base, lit from above: its light, diffused.
        colour = overcast_light(s, overcast) * kInvPi * s.exposure;
    } else {
        colour = sky_radiance(ray) * s.exposure;
        const float r = atmosphere.sun_angular_radius;
        const float disc = saturate((r - sun_angle) / sun_width + 0.5);
        // Its radiance: the irradiance it gives over the solid angle it
        // covers. Kept within half floats (a low sun, bright against a
        // dim sky, would pass their largest).
        colour += disc * min(s.sun_irradiance * s.exposure / (kPi * r * r), float3(60000.0));
        colour += min(moon_disc(ray, sun_width) * s.exposure, float3(60000.0));
        colour = sky_toward_white(colour);
    }
    // Through the fog, rain and snow (step 6): to the ground plane, or out
    // of them.
    colour = through_bands(colour, -ray.z, ray.z > 0.0 && scene.grid != 0 ? t : 1e9, s, s.exposure);
    // Within half floats, the sum too (the sky and the sun's disc, each
    // within them, can pass their largest together: an infinity a cloud
    // over it would only multiply, on NVIDIA, which rounds to it).
    colour = min(colour, float3(60000.0));
    // The horizon line: where the ray is level, as wide as a grid line.
    if (scene.grid != 0) {
        const float level = abs(ray.z) / max(ray_z_width, 1e-6);
        colour = lerp(colour, kHorizonLine, 1.0 - saturate(level));
    }
    ScenePixel o;
    o.colour = float4(colour, 1.0);
    // p is this pixel's point on the near plane, where depth is 1: depth
    // falls as 1 over the distance along the ray (any ray, reverse-Z).
    o.depth = ray.z > 0.0 && scene.grid != 0 ? saturate(length(p.xyz / p.w) / t) : 0.0;
    return o;
}

struct TonemapPush {
    float exposure;     // linear multiplier (2^EV)
    uint encode_srgb;   // 1: the target stores what it gets (UNORM), so encode here
    uint infrared;      // the sensor's look in place of the tone map (D-061)
    uint frame;         // its noise's seed
    float level;        // infrared: the middle grey, kelvin over the air
    float span;         // black to white, kelvin (negative: black hot)
    float noise;        // kelvin, standard deviation
    float blur;         // render pixels, sigma
};
[[vk::push_constant]] ConstantBuffer<TonemapPush> tonemap;
[[vk::binding(0, 0)]] Sampler2D<float4> hdr_scene;

// A close fit to the ACES filmic curve (K. Narkowicz, 2015).
float aces(float x) {
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

// The curve applied to a colour's brightest channel, the others scaled with
// it, so a colour keeps its hue and saturation however bright (milestone 6
// step 8): lit windows at night stay warm where the curve on each channel
// would clip them all to white.
float3 tone_map(float3 c) {
    const float m = max(c.r, max(c.g, c.b));
    return m > 0.0 ? c * (aces(m) / m) : float3(0.0);
}

float3 encode_srgb(float3 c) {
    return select(c <= 0.0031308, 12.92 * c, 1.055 * pow(c, float3(1.0 / 2.4)) - 0.055);
}

// A number in [0, 1) from a pixel and a salt: integer hashing of its
// coordinates, the same every frame (no shimmer).
float pixel_random(uint2 p, uint salt) {
    uint h = p.x * 0x8da6b343u ^ p.y * 0xd8163841u ^ salt * 0xcb1ab31fu;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return float(h >> 8) * (1.0 / 16777216.0);
}

// Dither for an 8-bit target (D-050): up to one step either way, the
// difference of two uniform numbers (a triangular distribution), per pixel
// and channel, before the target rounds. A slow gradient (dusk's sky, a
// cloud of dust lit from the side) showed as bands a step apart, each about
// a dozen pixels wide.
float3 dither_8bit(float3 c, float2 pixel) {
    const uint2 p = uint2(pixel);
    const float3 n = float3(pixel_random(p, 0u) - pixel_random(p, 1u),
                            pixel_random(p, 2u) - pixel_random(p, 3u),
                            pixel_random(p, 4u) - pixel_random(p, 5u));
    return c + n * (1.0 / 255.0);
}

// An infrared camera's picture (D-061): the scene's temperatures blurred by
// its optics (a Gaussian, nine taps: sigma up to 1.5 px), its noise added,
// then gain and level to grey, white or black hot.
float infrared_grey(float2 uv, float2 pixel) {
    uint w = 0;
    uint h = 0;
    hdr_scene.GetDimensions(w, h);
    const float2 texel = 1.0 / float2(float(max(w, 1u)), float(max(h, 1u)));
    float t = 0.0;
    float weights = 0.0;
    const float sigma = max(tonemap.blur, 1e-3);
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            const float wgt = exp(-float(x * x + y * y) / (2.0 * sigma * sigma));
            t += wgt * hdr_scene.SampleLevel(uv + float2(float(x), float(y)) * texel, 0.0).r;
            weights += wgt;
        }
    }
    t = t / weights - kIrOffset;
    // Noise near enough Gaussian: three uniforms summed (sigma 1 once scaled).
    const uint2 p = uint2(pixel);
    const float u = pixel_random(p, tonemap.frame * 3u) + pixel_random(p, tonemap.frame * 3u + 1u) +
                    pixel_random(p, tonemap.frame * 3u + 2u) - 1.5;
    t += u * 2.0 * tonemap.noise;
    return saturate((t - tonemap.level) / tonemap.span + 0.5);
}

[shader("fragment")]
float4 fs_tonemap(Fullscreen i) : SV_Target {
    const float2 uv = i.ndc * 0.5 + 0.5;
    if (tonemap.infrared != 0) {
        const float g = infrared_grey(uv, i.position.xy);
        if (tonemap.encode_srgb == 0) {
            // An sRGB target encodes what it gets: the grey given as light,
            // so the display shows the grey.
            const float lin = g <= 0.04045 ? g / 12.92 : pow((g + 0.055) / 1.055, 2.4);
            return float4(lin, lin, lin, 1.0);
        }
        const float d = g > 0.0 && g < 1.0 ? dither_8bit(float3(g), i.position.xy).r : g;
        return float4(saturate(d), saturate(d), saturate(d), 1.0);
    }
    // Finite: past 65504 the HDR target holds infinity (single-sampled, no
    // resolve clamps it), and infinity over infinity is a NaN.
    const float3 hdr = clamp(hdr_scene.Sample(uv).rgb, 0.0, 65504.0);
    const float3 mapped = tone_map(hdr * tonemap.exposure);
    // An 8-bit UNORM target (what Fovea asks for, for every swapchain and
    // offscreen output) is encoded and dithered here; an sRGB one (a surface
    // without UNORM) encodes itself, past where a dither can go evenly, and
    // isn't dithered.
    if (tonemap.encode_srgb == 0) {
        return float4(mapped, 1.0);
    }
    // What the tone map leaves at exactly 0 stays 0, and what it clips to
    // white stays white (night's sky isn't black: its airglow is dithered,
    // where banding shows most).
    const float3 encoded = encode_srgb(mapped);
    const float3 dithered = select(encoded > 0.0 && encoded < 1.0, dither_8bit(encoded, i.position.xy), encoded);
    return float4(saturate(dithered), 1.0);
}
