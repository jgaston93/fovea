#pragma once

#include "atmosphere.slang"

// Each view's lighting (milestone 6, D-029 to D-031): what the scene's
// shaders light with. With FRAME_SET defined (the set number the pipeline
// binds it as), the frame set's bindings too.

static const float kInvPi = 1.0 / kPi;

// Written by the CPU for each view: mirrored as ViewLighting in
// gpu_context.hpp (std140).
struct ViewLighting {
    float3 sun;        // towards the sun, ECEF axes
    float moon_lit;    // the fraction of the moon's disc lit
    float3 moon;       // towards the moon from the eye, ECEF axes
    float sun_up;      // how much of the sun's disc is above the eye's horizon
    float3 sun_local;  // towards the sun, the eye's level frame (x north, y east, z down)
    uint view;         // this view's entries in the arrays below
    float eye_radius;  // km: the atmosphere's bottom radius plus the eye's height
    float inv_width;   // 1 / the view's render width, pixels (single floats: a float3
    float inv_height;  // would align to 16 and grow the block)
    uint views;        // how many views share the sky's arrays
    float3 moon_local;  // towards the moon, the eye's level frame
    float moon_up;      // how much of the moon's disc is above the eye's horizon
    // The shadow maps (step 5, D-032): points relative to the eye (ECEF
    // axes, metres) to each cascade's map, x and y -1 to 1, z 0 nearest the
    // light; a texel's width there, metres; and whose light they are.
    float4x4 cascade[4];
    float4 cascade_texel;
    uint shadow_light;  // 0 none, 1 the sun, 2 the moon
    // The weather (step 6, D-034; weather.slang): the eye's height above
    // the ellipsoid, metres; how many layers; the up at the eye (ECEF); and
    // the layers, lowest first: base and top (metres), extinction per metre,
    // and 0 for fog, 1 for rain or snow. Cloud layers aren't drawn yet
    // (#73).
    float eye_height_m;
    uint layer_count;
    float ground_radius_m;  // the atmosphere's bottom radius: weather heights are above it
    float3 up;
    uint infrared;  // an infrared view (D-061): the scene's shaders write temperatures
    float4 layer[6];
    // Infrared (D-061, D-062; thermal.hpp), kelvin over the air: x the
    // sky's temperature under the air's, y the air's extinction per metre;
    // each surface class in shade, what level sun adds, its sunlit change per
    // unit of albedo, and its albedo.
    float4 ir;
    float4 ir_shade[2];
    float4 ir_sun[2];
    float4 ir_per_albedo[2];
    float4 ir_albedo[2];
};

// Written by the sky's compute passes for each view: mirrored as ViewSky in
// sky.hpp (std430). Light is pre-exposed where it's used: multiplied by
// `exposure`, the same in every view (D-031).
struct ViewSky {
    float3 sun_irradiance;  // at the eye, on a surface facing the sun
    float exposure;
    float3 sky_irradiance;  // at the eye, on a level surface (moonlit sky and airglow too)
    float unused;
    float3 moon_irradiance;  // at the eye, on a surface facing the moon (step 4)
    float unused1;
};

// The night sky's own faint glow (airglow and starlight, about 2e-4 lux on
// level ground; the sun's 10,000 units are 100,000 lux): what a moonless
// sky shows, so night isn't black (milestone 6 step 4). Radiance, per
// steradian, slightly blue-green as airglow is.
static const float3 kAirglow = float3(0.55, 0.65, 0.6) * (2e-5 / kPi);

#ifdef FRAME_SET
[[vk::binding(0, FRAME_SET)]] ConstantBuffer<ViewLighting> lighting;
[[vk::binding(1, FRAME_SET)]] StructuredBuffer<ViewSky> view_sky;
[[vk::binding(2, FRAME_SET)]] Sampler2DArray<float4> sky_view_table;
// The views' aerial-perspective volumes, stacked in depth: view v's slices
// are v * 64 to v * 64 + 63 (milestone 6 step 3).
[[vk::binding(4, FRAME_SET)]] Sampler3D<float4> aerial_volume;
// The atmosphere's transmittance table (for the stars and the moon's disc).
[[vk::binding(5, FRAME_SET)]] Sampler2D<float4> transmittance_table;
// The views' shadow maps, kShadowCascades layers a view (step 5).
[[vk::binding(6, FRAME_SET)]] Texture2DArray<float> shadow_maps;
// Nearest-texel, the comparison made in shadow_lit.
[[vk::binding(7, FRAME_SET)]] SamplerState shadow_sampler;

// Infrared views (D-061). The scene pass writes each pixel's apparent
// temperature over the air's, in kelvin, plus kIrOffset: the HDR target's
// half floats then step 0.03 K below the air's temperature and 0.06 K above
// it, under the sensor's noise, and nothing in the resolve meets a negative. The tone-map pass turns it into the sensor's grey.
static const float kIrOffset = 64.0;
// The surface classes (thermal.hpp's ThermalClass).
static const uint kIrVegetation = 0;
static const uint kIrSoil = 1;
static const uint kIrAsphalt = 2;
static const uint kIrConcrete = 3;
static const uint kIrBuilding = 5;

float ir_class(float4 v[2], uint c) {
    return v[c / 4][c % 4];
}

// A surface's temperature over the air (D-062): class c's in shade, plus the
// sun's share as `sunlit` (its incidence over level ground's, 0 in shadow)
// at albedo `albedo`, about the class's own by its modelled sensitivity.
float ir_surface(uint c, float sunlit, float albedo) {
    const float sun = ir_class(lighting.ir_sun, c) +
                      ir_class(lighting.ir_per_albedo, c) * (albedo - ir_class(lighting.ir_albedo, c));
    return ir_class(lighting.ir_shade, c) + max(sun, 0.0) * sunlit;
}

// The sun's share on a surface of normal n, shadowed by `lit` (1 in full
// sun): its incidence over level ground's (D-062: the model's sunlit
// temperature is level ground's), at most 3 (a slope square to a low sun).
float ir_sunlit(float3 n, float lit) {
    const float level = max(-lighting.sun_local.z, 0.01);  // the model's own sun cut-off
    return min(saturate(dot(n, lighting.sun)) / level, 3.0) * lit * lighting.sun_up;
}

// The ground's, from its photograph (linear albedo; D-061's first cut, till
// a materials layer): green over red and blue is vegetation; of the rest,
// grey and bright is concrete, grey and dark asphalt, the rest bare soil. Darker absorbs
// more of the sun, which gives the picture its texture.
float ir_ground(float3 albedo, float sunlit) {
    const float sum = albedo.r + albedo.g + albedo.b + 1e-4;
    const float luma = dot(albedo, float3(0.2126, 0.7152, 0.0722));
    const float green = (2.0 * albedo.g - albedo.r - albedo.b) / sum;
    const float vegetation = smoothstep(0.0, 0.16, green);
    const float bright = smoothstep(0.10, 0.22, luma);
    const float dark = 1.0 - smoothstep(0.04, 0.10, luma);
    // Pavement is grey; bare soil, however pale or dark, has colour.
    const float top = max(albedo.r, max(albedo.g, albedo.b));
    const float saturation = (top - min(albedo.r, min(albedo.g, albedo.b))) / max(top, 1e-4);
    const float grey = 1.0 - smoothstep(0.12, 0.30, saturation);
    const float concrete = (1.0 - vegetation) * bright * grey;
    const float asphalt = (1.0 - vegetation) * dark * (1.0 - bright) * grey;
    const float soil = max(1.0 - vegetation - concrete - asphalt, 0.0);
    const float proxy = clamp(luma, 0.02, 0.6);
    return vegetation * ir_surface(kIrVegetation, sunlit, proxy) +
           soil * ir_surface(kIrSoil, sunlit, proxy) +
           asphalt * ir_surface(kIrAsphalt, sunlit, proxy) +
           concrete * ir_surface(kIrConcrete, sunlit, proxy);
}

// Through `distance_m` of air, toward the air's own temperature (0 here).
float ir_through(float over_air, float distance_m) {
    return over_air * exp(-lighting.ir.y * distance_m);
}

// The sky (D-062): its effective temperature, the clear sky's long-wave
// as a black body, the same in every direction (no source read gave its
// change with elevation in the window).
float ir_sky(float height) {
    return -lighting.ir.x;
}

// What the scene pass writes for a temperature over the air.
float4 ir_pixel(float over_air, float alpha) {
    const float t = max(over_air + kIrOffset, 0.0);
    return float4(t, t, t, alpha);
}

// How much of the shadow light reaches a point relative to the eye (ECEF,
// metres) with normal n: the first cascade whose map holds it, its depth
// compared with the nearest caster's over 3 x 3 texels, bilinearly. The point is moved
// a texel along its normal first, and toward the light, so a surface
// doesn't shadow itself. Taking the maps as arguments lets the terrain pass its own copy
// (see terrain.slang). The depths are read with Sample and a nearest
// sampler, and compared here: in the terrain's fragment shader, lavapipe
// (Mesa 25.2.8, LLVM 20) crashes compiling Load, SampleLevel or SampleCmp
// of an image, though not Sample.
// `rel_dx` and `rel_dy` are rel's screen derivatives (ddx, ddy, taken by
// the caller where control flow is uniform): the filter widens to the
// pixel's footprint in the map, so a shadow thinner than the ground a
// distant pixel covers averages out rather than flickering as it moves.
float shadow_lit(Texture2DArray<float> maps, SamplerState nearest, float3 rel, float3 n,
                 float3 rel_dx, float3 rel_dy) {
    if (lighting.shadow_light == 0) {
        return 1.0;
    }
    // Toward the light too, the more the light grazes the surface (a texel
    // there spans more depth): along the light's own ray, which doesn't
    // move a shadow's edge.
    const float3 l = lighting.shadow_light == 1 ? lighting.sun : lighting.moon;
    const float ndl = max(dot(n, l), 0.05);
    // At most 4 (the light 14 degrees off the surface): beyond, the point
    // would pass casters near it and their shadows start detached.
    const float grazing = min(sqrt(saturate(1.0 - ndl * ndl)) / ndl, 4.0);
    for (uint c = 0; c < 4; ++c) {
        const float texel_m = lighting.cascade_texel[c];
        const float3 p = rel + n * texel_m + l * texel_m * (1.0 + 1.5 * grazing);
        const float4 m = mul(lighting.cascade[c], float4(p, 1.0));
        if (all(abs(m.xy) < 0.98) && m.z >= 0.0 && m.z <= 1.0) {
            const float layer = float(lighting.view * 4 + c);
            // A 3 x 3 filter of bilinear comparisons: the 4 x 4 texels around
            // the point, each compared, weighted by where the point falls
            // among them (outer rows and columns by its fraction). A shadow
            // thinner than a few texels then fades as it moves, rather than
            // popping texel by texel.
            // The pixel's footprint in the map, in texels: the filter's taps
            // spread to cover it (a texel apart at the least, eight at most).
            const float2 fx = abs(mul(lighting.cascade[c], float4(rel_dx, 0.0)).xy);
            const float2 fy = abs(mul(lighting.cascade[c], float4(rel_dy, 0.0)).xy);
            const float2 footprint = (fx + fy) * 0.5 * 2048.0;
            const float2 spread = clamp(footprint / 3.0, 1.0, 8.0);
            const float2 f = (m.xy * 0.5 + 0.5) * 2048.0 / spread - 0.5;
            const float2 corner = floor(f) - 1.0;
            const float2 w = f - floor(f);
            const float4 wx = float4(1.0 - w.x, 1.0, 1.0, w.x);
            const float4 wy = float4(1.0 - w.y, 1.0, 1.0, w.y);
            float lit = 0.0;
            for (int y = 0; y < 4; ++y) {
                for (int x = 0; x < 4; ++x) {
                    const float2 at = (corner + float2(x, y) + 0.5) * spread / 2048.0;
                    const float caster = maps.Sample(nearest, float3(at, layer));
                    lit += (m.z <= caster ? 1.0 : 0.0) * wx[x] * wy[y];
                }
            }
            return lit / 9.0;
        }
    }
    return 1.0;
}

// What of the sun's and the moon's light a shadow leaves: (sun, moon).
float2 shadowed(float lit) {
    return float2(lighting.shadow_light == 1 ? lit : 1.0, lighting.shadow_light == 2 ? lit : 1.0);
}
// Binding 3, the atmosphere (atmosphere.slang's Atmosphere), is declared by
// the shaders that take it.

// What the air between the eye and a point adds and takes away (D-030).
// The transmittance is grey, one for all three channels as Hillaire's volume
// keeps it: green's, the light a visibility is set in (D-060). Distant lit
// surfaces lose a little of the reddening that blue's faster extinction
// would give them, while the light scattered in keeps its colour.
// `pixel` the fragment's position (SV_Position.xy), `distance_km` its
// distance from the eye. Returns the light scattered in (rgb, before
// exposure) and the transmittance (a). The volume's first slice is faded in
// from the eye, where nothing is in the way yet.
float4 aerial_perspective(float2 pixel, float distance_km) {
    return aerial_perspective_uv(pixel * float2(lighting.inv_width, lighting.inv_height),
                                 distance_km);
}

// The same, by the point's place on the screen (0 to 1, as SV_Position / size).
float4 aerial_perspective_uv(float2 uv, float distance_km) {
    // The slice coordinate of the point; the volume's texel centres sit at
    // the middle of each slice, so slice s's far edge is at s + 1.
    const float s = aerial_slice(distance_km);
    const float depth = kAerialSize.z;
    const float z = clamp(s - 0.5, 0.5, depth - 0.5);
    float4 a = aerial_volume.SampleLevel(
        float3(uv, (depth * float(lighting.view) + z) / (depth * float(lighting.views))), 0.0);
    const float near = saturate(s);
    a.rgb *= near;
    a.a = lerp(1.0, a.a, near);
    return a;
}

// The light falling on a surface of normal n (ECEF axes): the sun's on it
// (its irradiance counts only the disc above the horizon), and the sky's,
// as on level ground, which a model's walls also take for now. The moon's
// too (step 4).
float3 irradiance_on(float3 n, ViewSky s, float2 lit) {
    return s.sun_irradiance * saturate(dot(n, lighting.sun)) * lit.x +
           s.moon_irradiance * saturate(dot(n, lighting.moon)) * lit.y + s.sky_irradiance;
}

#include "weather.slang"

// The same, under rain or snow of kind `kind` (precipitation_over): only
// their overcast's light (step 6).
float3 irradiance_at(float kind, float3 n, ViewSky s, float2 lit) {
    return kind > 0.5 ? overcast_light(s, kind) : irradiance_on(n, s, lit);
}


#endif
