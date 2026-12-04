#pragma once

// Models (milestone 4 step 2, D-023): glTF 2.0 binary files (.glb), as
// Blender exports them, read into what the renderer uploads: one vertex and
// one index array, primitives drawing ranges of them with a material each,
// and textures decoded with their mip chains (D-024). CPU only and no
// Vulkan, like libs/terrain; it allocates freely, so it runs on the paging
// thread (or anywhere a host wants it), never on the render path.
//
// A model is flattened: every mesh of its scene, through its nodes'
// transforms, in the model's own frame, glTF's: metres, +Y up, +Z the
// model's front, its ground line at y = 0. Except its articulated parts
// (D-063), when asked for by node name: each named node's subtree kept
// apart (ModelPart), so it can be turned about its node's own axes.
//
// Each material names its Fovea material in its extras (in Blender, a custom
// property): {"fovea_material": 12}, an ID from 0 to 255, as terrain
// material maps will use (fovea-plan.md: material IDs from day one).
//
// Read: triangles with positions and normals (texture coordinates where a
// material has a texture), indexed or not, any accessor types (sparse
// vertex data too, not sparse indices);
// materials' base colour factor and texture (PNG or JPEG in the file),
// emissive factor, strength (KHR_materials_emissive_strength) and texture,
// alpha mode, double-sidedness. Refused, with a reason: anything else a file
// requires (extensions it lists as required, other primitive modes,
// external files), skinned meshes (milestone 9), and limits past those
// below.

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace fovea {

struct ModelVertex {
    std::array<float, 3> position{};
    std::array<float, 3> normal{};
    std::array<float, 2> uv{};
};

enum class AlphaMode : std::uint8_t { opaque, mask, blend };
enum class TextureWrap : std::uint8_t { repeat, clamp, mirror };

struct ModelMaterial {
    std::string name;
    std::uint8_t fovea_material = 0;
    std::array<float, 4> base_colour{1.0F, 1.0F, 1.0F, 1.0F};  // linear
    std::optional<std::uint32_t> base_colour_texture;          // into Model::textures
    // Light it gives off (lit windows, D-033): luminance in cd/m², linear,
    // the emissive factor times its strength, times the texture where it has
    // one. glTF leaves emission's units open; Fovea reads them as nits.
    std::array<float, 3> emissive{};
    std::optional<std::uint32_t> emissive_texture;  // into Model::textures, sRGB
    AlphaMode alpha_mode = AlphaMode::opaque;
    float alpha_cutoff = 0.5F;
    bool double_sided = false;
};

// One mip level: RGBA8, rows top to bottom (as the image file has them).
struct TextureLevel {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> pixels;
};

// An image, decoded once however many textures use it.
struct ModelImage {
    std::vector<TextureLevel> levels;  // full chain, down to 1 x 1
    bool srgb = true;                  // base colour and emissive are
};

// An image and how it's sampled.
struct ModelTexture {
    std::uint32_t image = 0;  // into Model::images
    TextureWrap wrap_u = TextureWrap::repeat;
    TextureWrap wrap_v = TextureWrap::repeat;
};

struct ModelPrimitive {
    std::uint32_t first_index = 0;
    std::uint32_t index_count = 0;
    std::uint32_t material = 0;  // into Model::materials
};

// An articulated part (D-063): a named node and everything under it, its
// vertices relative to its pivot (the node's origin), in the model's axes;
// drawn at rest at pivot + vertex. Its own axes, which an articulation turns
// it about, are the node's at rest (its world transform's rotation, scale
// taken out).
struct ModelPart {
    std::string node;
    std::array<float, 3> pivot{};  // the node's origin, model frame
    std::array<float, 9> axes{1, 0, 0, 0, 1,
                              0, 0, 0, 1};  // its x, y, z in the model frame (columns)
    float radius_m = 0.0F;                  // its farthest vertex from the pivot
    std::uint32_t first_primitive = 0;
    std::uint32_t primitive_count = 0;
};

struct Model {
    std::vector<ModelVertex> vertices;
    std::vector<std::uint32_t> indices;  // into vertices, three per triangle, counter-clockwise
    std::vector<ModelPrimitive> primitives;
    std::vector<ModelMaterial> materials;
    std::vector<ModelTexture> textures;
    std::vector<ModelImage> images;
    std::array<float, 3> min{};  // bounds of the vertices, at rest
    std::array<float, 3> max{};
    // The parts asked for, in that order; their primitives come after the
    // rest's, each part's together.
    std::vector<ModelPart> parts;
};

// Limits past which a model is refused rather than read.
inline constexpr std::size_t kMaxModelBytes = std::size_t{256} << 20;
inline constexpr std::uint32_t kMaxModelVertices = 1U << 24;
inline constexpr std::uint32_t kMaxModelIndices = 3U << 24;
inline constexpr std::uint32_t kMaxTextureSide = 8192;
inline constexpr std::size_t kMaxImageBytes = std::size_t{1} << 30;  // decoded, mips included

struct ModelResult {
    std::optional<Model> model;
    std::string error;  // why not, when there's no model
};

// A .glb in memory. `parts`: node names to keep apart (D-063): each must
// name one node of the scene, none under another.
ModelResult read_glb(std::span<const std::uint8_t> bytes, std::span<const std::string> parts = {});
// A .glb file ("<file>: why" in the error).
ModelResult read_model_file(const std::filesystem::path& file,
                            std::span<const std::string> parts = {});

// A mip chain for an RGBA8 image (2 x 2 boxes, an odd edge folded into the
// last box; colour averaged in linear light when `srgb`, alpha as is).
std::vector<TextureLevel> make_mips(TextureLevel base, bool srgb);

}  // namespace fovea
