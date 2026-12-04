// Models (milestone 4 step 3): each primitive of each placement drawn is one
// indirect draw command, its instance one record: the placement's frame
// (glTF's: +Y up, +Z its front) to ECEF axes, and its origin relative to
// the eye (made in double on the CPU), and the primitive's material.
// Vertices come from the shared vertex buffer.

struct ModelDraw {
    float4 row0;  // xyz: the frame to ECEF axes; w: the origin relative to the eye
    float4 row1;
    float4 row2;
    uint material;
    // A spinning part's blur (D-065): this copy's moment of blur_copies
    // (1: no blur), the frame's dither seed. Single uints: a uint3 would
    // align to 16.
    uint blur_copy;
    uint blur_copies;
    uint blur_seed;
};

struct Material {
    float4 base_colour;  // linear
    uint image;          // 0xFFFFFFFF: none
    uint sampler;        // wrap u x 3 + wrap v
    uint alpha_mode;     // 0 opaque, 1 mask, 2 blend (drawn opaque for now)
    float alpha_cutoff;
    float3 emissive;        // radiance it gives off, in the sky's units (step 8)
    uint emissive_image;    // 0xFFFFFFFF: none
    uint emissive_sampler;
    uint unused0;
    uint unused1;
    uint unused2;
};

struct ModelPush {
    float4x4 ecef_to_clip;  // directions relative to the eye to clip space
    uint samples;           // the scene pass's per pixel
};
[[vk::push_constant]] ConstantBuffer<ModelPush> push;

// Each view's lighting (milestone 6), set 1.
#define FRAME_SET 1
#include "include/frame.slang"

[[vk::binding(0, 0)]] StructuredBuffer<ModelDraw> draws;
[[vk::binding(1, 0)]] StructuredBuffer<Material> materials;
[[vk::binding(2, 0)]] SamplerState samplers[9];
[[vk::binding(3, 0)]] Texture2D<float4> images[];

struct VertexIn {
    [[vk::location(0)]] float3 position;
    [[vk::location(1)]] float3 normal;
    [[vk::location(2)]] float2 uv;
};

struct ModelVertex {
    float4 position : SV_Position;
    float3 normal;
    float2 uv;
    float3 rel;  // the point relative to the eye, ECEF axes, metres
    nointerpolation uint material;
    nointerpolation uint3 blur;  // copy, copies, seed (D-065)
};

// A spinning part's blur (D-065): each of a pixel's (or shadow texel's)
// `samples` samples sees the part at one moment of the frame, the moments
// spread evenly from an offset random to the pixel and the frame, so the
// copies (one per moment) average over the samples, and over neighbouring
// pixels and frames. The samples this copy, `blur.x` of `blur.y`, may write.
uint blur_mask(uint3 blur, uint2 pixel, uint samples) {
    if (blur.y <= 1u) {
        return 0xFFFFFFFFu;
    }
    // The offset: interleaved gradient noise, its pattern moved each frame
    // (the seed), spread more evenly across neighbouring pixels than a
    // hash's, so the average a pixel's neighbours make is grainless sooner.
    const float2 p = float2(pixel) + 5.588238 * float(blur.z % 64u);
    const float u0 = frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
    uint mask = 0u;
    for (uint s = 0u; s < samples; ++s) {
        const float u = frac(u0 + float(s) / float(samples));
        if (min(uint(u * float(blur.y)), blur.y - 1u) == blur.x) {
            mask |= 1u << s;
        }
    }
    return mask;
}

[shader("vertex")]
ModelVertex vs_model(VertexIn v, uint instance: SV_VulkanInstanceID) {
    const ModelDraw d = draws[instance];
    const float4 p = float4(v.position, 1.0);
    const float3 rel = float3(dot(d.row0, p), dot(d.row1, p), dot(d.row2, p));
    // The frame is a rotation: normals turn with it.
    const float3 n = float3(dot(d.row0.xyz, v.normal), dot(d.row1.xyz, v.normal),
                            dot(d.row2.xyz, v.normal));
    ModelVertex o;
    o.position = mul(push.ecef_to_clip, float4(rel, 1.0));
    o.rel = rel;
    o.normal = n;
    o.uv = v.uv;
    o.material = d.material;
    o.blur = uint3(d.blur_copy, d.blur_copies, d.blur_seed);
    return o;
}

[shader("fragment")]
float4 fs_model(ModelVertex i, bool front: SV_IsFrontFace, out uint sample_mask: SV_Coverage)
    : SV_Target {
    // A blurred part's copy: only its moment's samples (D-065).
    sample_mask = blur_mask(i.blur, uint2(i.position.xy), max(push.samples, 1u));
    if (sample_mask == 0u) {
        discard;
    }
    const Material m = materials[i.material];
    float4 colour = m.base_colour;
    if (m.image != 0xFFFFFFFFu) {
        // sRGB images: the sample is linear already.
        colour *= images[NonUniformResourceIndex(m.image)].Sample(
            samplers[NonUniformResourceIndex(m.sampler)], i.uv);
    }
    // Opaque (and blend, drawn opaque for now): all the pixel's samples.
    float coverage = 1.0;
    if (m.alpha_mode == 1) {
        if (push.samples > 1) {
            // Alpha to coverage (milestone 5 step 2, D-027): alpha sharpened
            // about the material's cutoff, so the cut-out falls where its
            // author put it, its edge about a pixel wide.
            // Where alpha doesn't vary, glTF's rule: at the cutoff or over
            // it, opaque. Wholly cut away: nothing to shade.
            const float w = fwidth(colour.a);
            coverage = w > 1e-4 ? saturate((colour.a - m.alpha_cutoff) / w + 0.5)
                                : (colour.a >= m.alpha_cutoff ? 1.0 : 0.0);
            if (coverage <= 0.0) {
                discard;
            }
        } else if (colour.a < m.alpha_cutoff) {
            discard;
        }
    }
    // Both sides are drawn: a back face's normal is turned round.
    const float3 n = normalize(i.normal) * (front ? 1.0 : -1.0);
    // Lambertian under the sun and sky, pre-exposed (D-031).
    const ViewSky s = view_sky[lighting.view];
    // Through the air to the eye (step 3).
    const float4 air = aerial_perspective(i.position.xy, length(i.rel) * 0.001);
    // In the shadows of whatever is between it and the light (step 5).
    const float2 shade = shadowed(shadow_lit(shadow_maps, shadow_sampler, i.rel, n, ddx(i.rel), ddy(i.rel)));
    if (lighting.infrared != 0) {
        // Infrared (D-061, D-062): a roof's, its colour standing in for its
        // albedo, the sun's share where it falls.
        const float albedo = clamp(dot(colour.rgb, float3(0.2126, 0.7152, 0.0722)), 0.02, 0.9);
        return ir_pixel(ir_through(ir_surface(kIrBuilding, ir_sunlit(n, shade.x), albedo),
                                   length(i.rel)),
                        coverage);
    }
    // Under rain or snow, their overcast's light alone (step 6).
    const float kind = precipitation_over(i.rel);
    float3 lit = colour.rgb * irradiance_at(kind, n, s, shade) * kInvPi;
    // What it gives off (lit windows, step 8, D-033), the same by day and
    // night: the exposure (D-031) hides it by day.
    float3 glow = m.emissive;
    if (m.emissive_image != 0xFFFFFFFFu) {
        glow *= images[NonUniformResourceIndex(m.emissive_image)]
                    .Sample(samplers[NonUniformResourceIndex(m.emissive_sampler)], i.uv)
                    .rgb;
    }
    lit += glow;
    // Through the air, then the fog, rain and snow (step 6, D-034).
    const float dist = length(i.rel);
    const float mu = dot(i.rel, lighting.up) / max(dist, 1e-3);
    const float3 seen = through_bands(lit * air.a + air_under(air.rgb, s, kind), mu, dist, s, 1.0);
    return float4(seen * s.exposure, coverage);
}

// The shadow maps (step 5, D-032): depth only, from the light, push's
// matrix taking points relative to the eye to the cascade's map.
struct ShadowVertex {
    float4 position : SV_Position;
    float2 uv;
    nointerpolation uint material;
    nointerpolation uint3 blur;  // D-065
};

[shader("vertex")]
ShadowVertex vs_model_shadow(VertexIn v, uint instance: SV_VulkanInstanceID) {
    const ModelDraw d = draws[instance];
    const float4 p = float4(v.position, 1.0);
    const float3 rel = float3(dot(d.row0, p), dot(d.row1, p), dot(d.row2, p));
    ShadowVertex o;
    o.position = mul(push.ecef_to_clip, float4(rel, 1.0));
    o.uv = v.uv;
    o.material = d.material;
    o.blur = uint3(d.blur_copy, d.blur_copies, d.blur_seed);
    return o;
}

// Masked materials cast only what they don't cut away.
[shader("fragment")]
void fs_model_shadow(ShadowVertex i) {
    // A blurred part's copy casts from its moment's texels only (D-065):
    // the shadow's filter averages them, as the eye does the part.
    if (blur_mask(i.blur, uint2(i.position.xy), 1u) == 0u) {
        discard;
    }
    const Material m = materials[i.material];
    if (m.alpha_mode != 1) {
        return;
    }
    float alpha = m.base_colour.a;
    if (m.image != 0xFFFFFFFFu) {
        alpha *= images[NonUniformResourceIndex(m.image)]
                     .Sample(samplers[NonUniformResourceIndex(m.sampler)], i.uv)
                     .a;
    }
    if (alpha < m.alpha_cutoff) {
        discard;
    }
}
