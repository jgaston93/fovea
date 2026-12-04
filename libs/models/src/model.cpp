#include "fovea/models/model.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <unordered_map>

#include <cgltf.h>

#include "fovea/core/colour.hpp"
#include "fovea/core/file.hpp"
#include "fovea/core/image_file.hpp"
#include "fovea/core/math.hpp"

namespace fovea {

namespace {

struct DataDeleter {
    void operator()(cgltf_data* d) const { cgltf_free(d); }
};
using Data = std::unique_ptr<cgltf_data, DataDeleter>;

std::string name_or(const char* name, const char* what, std::size_t index) {
    return name != nullptr && *name != '\0' ? std::string(what) + " '" + name + "'"
                                            : std::string(what) + " " + std::to_string(index);
}

std::string result_text(cgltf_result r) {
    switch (r) {
        case cgltf_result_data_too_short:
            return "truncated";
        case cgltf_result_unknown_format:
            return "not glTF";
        case cgltf_result_invalid_json:
            return "malformed JSON";
        case cgltf_result_invalid_gltf:
            return "not valid glTF";
        case cgltf_result_out_of_memory:
            return "out of memory";
        case cgltf_result_legacy_gltf:
            return "glTF 1.0, not 2.0";
        default:
            return "unreadable (cgltf error " + std::to_string(static_cast<int>(r)) + ")";
    }
}

// A small walk over JSON text (cgltf keeps extras as text): enough to find
// a top-level key's value, skipping everything else whole.
class JsonWalk {
public:
    explicit JsonWalk(std::string_view text) : t_(text) {}

    // The text of `key`'s value in the top-level object, or nothing.
    std::optional<std::string_view> top_level(std::string_view key) {
        space();
        if (!take('{')) {
            return std::nullopt;
        }
        for (;;) {
            space();
            const auto name = string();
            space();
            if (!name || !take(':')) {
                return std::nullopt;
            }
            space();
            const std::size_t start = i_;
            if (!value()) {
                return std::nullopt;
            }
            if (*name == key) {
                return t_.substr(start, i_ - start);
            }
            space();
            if (!take(',')) {
                return std::nullopt;  // the end, '}', or malformed
            }
        }
    }

private:
    static bool blank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
    void space() {
        while (i_ < t_.size() && blank(t_[i_])) {
            ++i_;
        }
    }
    bool take(char c) {
        if (i_ < t_.size() && t_[i_] == c) {
            ++i_;
            return true;
        }
        return false;
    }
    // A string's raw contents (escapes kept: a key with one isn't ours).
    std::optional<std::string_view> string() {
        if (!take('"')) {
            return std::nullopt;
        }
        const std::size_t start = i_;
        while (i_ < t_.size() && t_[i_] != '"') {
            i_ += t_[i_] == '\\' ? std::size_t{2} : std::size_t{1};
        }
        if (i_ >= t_.size()) {
            return std::nullopt;
        }
        return t_.substr(start, i_++ - start);
    }
    bool value() {
        if (i_ >= t_.size()) {
            return false;
        }
        if (t_[i_] == '"') {
            return string().has_value();
        }
        if (t_[i_] == '{' || t_[i_] == '[') {
            int depth = 0;
            while (i_ < t_.size()) {
                const char c = t_[i_];
                if (c == '"') {
                    if (!string()) {
                        return false;
                    }
                    continue;
                }
                if (c == '{' || c == '[') {
                    ++depth;
                } else if (c == '}' || c == ']') {
                    --depth;
                }
                ++i_;
                if (depth == 0) {
                    return true;
                }
            }
            return false;
        }
        const std::size_t start = i_;
        while (i_ < t_.size() && t_[i_] != ',' && t_[i_] != '}' && t_[i_] != ']' &&
               !blank(t_[i_])) {
            ++i_;
        }
        return i_ > start;
    }

    std::string_view t_;
    std::size_t i_ = 0;
};

// "fovea_material": an integer from 0 to 255, at the top level of a
// material's extras.
std::optional<int> fovea_material(const cgltf_extras& extras) {
    if (extras.data == nullptr) {
        return std::nullopt;
    }
    const auto v = JsonWalk(extras.data).top_level("fovea_material");
    if (!v || v->empty() || v->size() > 3 ||
        !std::all_of(v->begin(), v->end(), [](char c) { return c >= '0' && c <= '9'; })) {
        return std::nullopt;
    }
    int value = 0;
    for (const char c : *v) {
        value = value * 10 + (c - '0');
    }
    if (value > 255) {
        return std::nullopt;
    }
    return value;
}

TextureWrap wrap(cgltf_wrap_mode m) {
    switch (m) {
        case cgltf_wrap_mode_clamp_to_edge:
            return TextureWrap::clamp;
        case cgltf_wrap_mode_mirrored_repeat:
            return TextureWrap::mirror;
        default:
            return TextureWrap::repeat;
    }
}

class Reader {
public:
    Reader(cgltf_data* d, std::span<const std::string> parts) : d_(d), part_names_(parts) {}

    bool read(Model& m) {
        if (d_->extensions_required_count > 0) {
            error_ = "requires extension";
            for (cgltf_size i = 0; i < d_->extensions_required_count; ++i) {
                error_ += std::string(i == 0 ? " " : ", ") + d_->extensions_required[i];
            }
            return false;
        }
        for (cgltf_size i = 0; i < d_->materials_count; ++i) {
            if (!material(i, m)) {
                return false;
            }
        }
        if (!find_parts()) {
            return false;
        }
        // The scene's nodes, or with no scene, every node without a parent.
        const cgltf_scene* scene = d_->scene;
        if (scene == nullptr && d_->scenes_count > 0) {
            scene = d_->scenes;
        }
        if (scene != nullptr) {
            for (cgltf_size i = 0; i < scene->nodes_count; ++i) {
                if (!node(scene->nodes[i], m)) {
                    return false;
                }
            }
        } else {
            for (cgltf_size i = 0; i < d_->nodes_count; ++i) {
                if (d_->nodes[i].parent == nullptr && !node(&d_->nodes[i], m)) {
                    return false;
                }
            }
        }
        // Each part after the rest, its vertices about its pivot.
        const std::size_t rest_vertices = m.vertices.size();
        std::vector<std::size_t> part_vertices;
        for (std::size_t i = 0; i < parts_.size(); ++i) {
            const cgltf_node* n = parts_[i];
            if (!seen_[i]) {
                error_ = "node '" + part_names_[i] + "' isn't in the scene";
                return false;
            }
            ModelPart part;
            part.node = part_names_[i];
            if (!part_frame(n, part)) {
                return false;
            }
            part.first_primitive = static_cast<std::uint32_t>(m.primitives.size());
            part_vertices.push_back(m.vertices.size());
            base_ = Mat4(1.0F);
            base_[3] = Vec4(-part.pivot[0], -part.pivot[1], -part.pivot[2], 1.0F);
            in_part_ = true;
            if (!node(n, m)) {
                return false;
            }
            in_part_ = false;
            part.primitive_count =
                static_cast<std::uint32_t>(m.primitives.size()) - part.first_primitive;
            m.parts.push_back(part);
        }
        part_vertices.push_back(m.vertices.size());
        if (m.primitives.empty()) {
            error_ = "has no triangles";
            return false;
        }
        // Bounds at rest: a part's vertices back at its pivot.
        bool first = true;
        const auto grow = [&](const std::array<float, 3>& v) {
            for (std::size_t a = 0; a < 3; ++a) {
                m.min[a] = first ? v[a] : std::min(m.min[a], v[a]);
                m.max[a] = first ? v[a] : std::max(m.max[a], v[a]);
            }
            first = false;
        };
        for (std::size_t v = 0; v < rest_vertices; ++v) {
            grow(m.vertices[v].position);
        }
        for (std::size_t i = 0; i < m.parts.size(); ++i) {
            ModelPart& part = m.parts[i];
            for (std::size_t v = part_vertices[i]; v < part_vertices[i + 1]; ++v) {
                const auto& at = m.vertices[v].position;
                part.radius_m = std::max(part.radius_m, glm::length(Vec3(at[0], at[1], at[2])));
                grow({at[0] + part.pivot[0], at[1] + part.pivot[1], at[2] + part.pivot[2]});
            }
        }
        return true;
    }

    const std::string& error() const { return error_; }

private:
    // Each part's node: exactly one of that name, none under another part.
    bool find_parts() {
        for (const std::string& name : part_names_) {
            const cgltf_node* found = nullptr;
            for (cgltf_size i = 0; i < d_->nodes_count; ++i) {
                if (d_->nodes[i].name != nullptr && name == d_->nodes[i].name) {
                    if (found != nullptr) {
                        error_ = "two nodes are named '" + name + "'";
                        return false;
                    }
                    found = &d_->nodes[i];
                }
            }
            if (found == nullptr) {
                error_ = "has no node named '" + name + "'";
                return false;
            }
            if (std::find(parts_.begin(), parts_.end(), found) != parts_.end()) {
                error_ = "node '" + name + "' is asked for twice";
                return false;
            }
            parts_.push_back(found);
        }
        for (std::size_t i = 0; i < parts_.size(); ++i) {
            for (const cgltf_node* up = parts_[i]->parent; up != nullptr; up = up->parent) {
                const auto at = std::find(parts_.begin(), parts_.end(), up);
                if (at != parts_.end()) {
                    error_ = "node '" + part_names_[i] + "' is under node '" +
                             part_names_[static_cast<std::size_t>(at - parts_.begin())] +
                             "' (parts within parts aren't read yet)";
                    return false;
                }
            }
        }
        seen_.assign(parts_.size(), false);
        return true;
    }

    // A part's pivot and axes from its node's world transform: the
    // translation, and the rotation with any scale taken out (Gram-Schmidt).
    bool part_frame(const cgltf_node* n, ModelPart& part) {
        std::array<float, 16> world{};
        cgltf_node_transform_world(n, world.data());
        const Vec3 c0(world[0], world[1], world[2]);
        const Vec3 c1(world[4], world[5], world[6]);
        const Vec3 c2(world[8], world[9], world[10]);
        const float l0 = glm::length(c0);
        const float l2 = glm::length(c2);
        const Vec3 y = c1 - glm::dot(c1, c0 / std::max(l0, 1e-30F)) * (c0 / std::max(l0, 1e-30F));
        const float l1 = glm::length(y);
        if (!(l0 > 1e-6F) || !(l1 > 1e-6F) || !(l2 > 1e-6F) || !std::isfinite(l0) ||
            !std::isfinite(l1) || !std::isfinite(l2)) {
            error_ = "node '" + part.node + "': its transform is degenerate";
            return false;
        }
        // Sheared (a parent's uneven scale under a turn): its axes aren't at
        // right angles, so there's no one axis to turn it about. Refused.
        const Vec3 n1 = c1 / glm::length(c1);
        const Vec3 n2 = c2 / l2;
        constexpr float kSkew = 1e-3F;  // cosines: about 0.06 degrees off square
        if (std::abs(glm::dot(c0 / l0, n1)) > kSkew || std::abs(glm::dot(c0 / l0, n2)) > kSkew ||
            std::abs(glm::dot(n1, n2)) > kSkew) {
            error_ = "node '" + part.node +
                     "': its transform is sheared (a parent's uneven scale): apply the scale "
                     "before export";
            return false;
        }
        const Vec3 ax = c0 / l0;
        const Vec3 ay = y / l1;
        const Vec3 az = glm::cross(ax, ay);
        if (glm::dot(az, c2) <= 0.0F) {
            error_ = "node '" + part.node + "': its transform mirrors it";
            return false;
        }
        part.pivot = {world[12], world[13], world[14]};
        part.axes = {ax.x, ax.y, ax.z, ay.x, ay.y, ay.z, az.x, az.y, az.z};
        return true;
    }

    bool material(cgltf_size i, Model& m) {
        const cgltf_material& src = d_->materials[i];
        const std::string what = name_or(src.name, "material", i);
        ModelMaterial mat;
        mat.name = src.name != nullptr ? src.name : "";
        const auto id = fovea_material(src.extras);
        if (!id) {
            error_ = what + ": needs a Fovea material ID, extras {\"fovea_material\": 0 to 255}";
            return false;
        }
        mat.fovea_material = static_cast<std::uint8_t>(*id);
        if (src.alpha_mode == cgltf_alpha_mode_mask) {
            mat.alpha_mode = AlphaMode::mask;
        } else if (src.alpha_mode == cgltf_alpha_mode_blend) {
            mat.alpha_mode = AlphaMode::blend;
        }
        mat.alpha_cutoff = src.alpha_cutoff;
        mat.double_sided = src.double_sided != 0;
        if (src.has_pbr_metallic_roughness != 0) {
            const cgltf_pbr_metallic_roughness& pbr = src.pbr_metallic_roughness;
            std::copy(std::begin(pbr.base_color_factor), std::end(pbr.base_color_factor),
                      mat.base_colour.begin());
            if (!texture_view(pbr.base_color_texture, "base colour", m, what,
                              mat.base_colour_texture)) {
                return false;
            }
        }
        // Emission (D-033): its factor scaled by KHR_materials_emissive_strength.
        const float strength =
            src.has_emissive_strength != 0 ? src.emissive_strength.emissive_strength : 1.0F;
        for (std::size_t c = 0; c < 3; ++c) {
            mat.emissive[c] = src.emissive_factor[c] * strength;
        }
        if (!std::all_of(mat.emissive.begin(), mat.emissive.end(),
                         [](float e) { return std::isfinite(e) && e >= 0.0F; })) {
            error_ = what + ": its emission isn't finite and at least 0";
            return false;
        }
        if (!texture_view(src.emissive_texture, "emissive", m, what, mat.emissive_texture)) {
            return false;
        }
        m.materials.push_back(std::move(mat));
        return true;
    }

    // A material's texture, if it has one: on the first texture
    // coordinates, untransformed.
    bool texture_view(const cgltf_texture_view& view, const char* slot, Model& m,
                      const std::string& what, std::optional<std::uint32_t>& out) {
        if (view.texture == nullptr) {
            return true;
        }
        if (view.texcoord != 0 || view.has_transform != 0) {
            error_ = what + ": its " + slot +
                     " texture needs the first texture coordinates, untransformed";
            return false;
        }
        out = texture(view.texture, m, what);
        return out.has_value();
    }

    std::optional<std::uint32_t> texture(const cgltf_texture* t, Model& m,
                                         const std::string& what) {
        if (const auto found = textures_.find(t); found != textures_.end()) {
            return found->second;
        }
        const auto img = image(t->image, m, what);
        if (!img) {
            return std::nullopt;
        }
        ModelTexture tex;
        tex.image = *img;
        if (t->sampler != nullptr) {
            tex.wrap_u = wrap(t->sampler->wrap_s);
            tex.wrap_v = wrap(t->sampler->wrap_t);
        }
        const auto index = static_cast<std::uint32_t>(m.textures.size());
        m.textures.push_back(tex);
        textures_.emplace(t, index);
        return index;
    }

    // Each image decoded once, however many textures use it, within the
    // budget for decoded images.
    std::optional<std::uint32_t> image(const cgltf_image* img, Model& m, const std::string& what) {
        if (const auto found = images_.find(img); found != images_.end()) {
            return found->second;
        }
        if (img == nullptr || img->buffer_view == nullptr) {
            error_ = what + ": its texture's image isn't in the file";
            return std::nullopt;
        }
        const std::uint8_t* bytes = cgltf_buffer_view_data(img->buffer_view);
        if (bytes == nullptr) {
            error_ = what + ": its texture's image has no data";
            return std::nullopt;
        }
        auto decoded = decode_image({bytes, img->buffer_view->size}, kMaxTextureSide);
        if (!decoded) {
            error_ = what + ": its texture isn't a PNG or JPEG image of at most " +
                     std::to_string(kMaxTextureSide) + " pixels a side";
            return std::nullopt;
        }
        ModelImage out;
        out.srgb = true;
        out.levels =
            make_mips({decoded->width, decoded->height, std::move(decoded->pixels)}, out.srgb);
        for (const TextureLevel& l : out.levels) {
            image_bytes_ += l.pixels.size();
        }
        if (image_bytes_ > kMaxImageBytes) {
            error_ = what + ": the model's images take more than " +
                     std::to_string(kMaxImageBytes >> 20) + " MB decoded";
            return std::nullopt;
        }
        const auto index = static_cast<std::uint32_t>(m.images.size());
        m.images.push_back(std::move(out));
        images_.emplace(img, index);
        return index;
    }

    bool node(const cgltf_node* n, Model& m) {
        if (++depth_ > 64) {
            error_ = "nodes nested more than 64 deep";
            return false;
        }
        if (!in_part_) {
            const auto at = std::find(parts_.begin(), parts_.end(), n);
            if (at != parts_.end()) {
                seen_[static_cast<std::size_t>(at - parts_.begin())] = true;  // drawn later, apart
                --depth_;
                return true;
            }
        }
        if (n->mesh != nullptr && n->skin != nullptr) {
            error_ = name_or(n->name, "node", static_cast<std::size_t>(n - d_->nodes)) +
                     ": a skinned mesh (an armature's); skins aren't read yet";
            return false;
        }
        if (n->mesh != nullptr) {
            std::array<float, 16> world{};
            cgltf_node_transform_world(n, world.data());
            Mat4 to_world(1.0F);
            for (std::size_t c = 0; c < 4; ++c) {
                for (std::size_t r = 0; r < 4; ++r) {
                    to_world[static_cast<glm::length_t>(c)][static_cast<glm::length_t>(r)] =
                        world[c * 4 + r];
                }
            }
            const Mat4 to_model = base_ * to_world;
            const cgltf_mesh& mesh = *n->mesh;
            for (cgltf_size p = 0; p < mesh.primitives_count; ++p) {
                const std::string what =
                    name_or(mesh.name, "mesh", static_cast<std::size_t>(&mesh - d_->meshes)) +
                    " primitive " + std::to_string(p);
                if (!primitive(mesh.primitives[p], to_model, m, what)) {
                    return false;
                }
            }
        }
        for (cgltf_size i = 0; i < n->children_count; ++i) {
            if (!node(n->children[i], m)) {
                return false;
            }
        }
        --depth_;
        return true;
    }

    bool primitive(const cgltf_primitive& prim, const Mat4& to_model, Model& m,
                   const std::string& what) {
        if (prim.type != cgltf_primitive_type_triangles) {
            error_ = what + ": not triangles (strips, fans, lines and points aren't read)";
            return false;
        }
        if (prim.material == nullptr) {
            error_ = what + ": has no material (each needs one, with a Fovea material ID)";
            return false;
        }
        const auto material = static_cast<std::uint32_t>(prim.material - d_->materials);
        const cgltf_accessor* pos = cgltf_find_accessor(&prim, cgltf_attribute_type_position, 0);
        const cgltf_accessor* nrm = cgltf_find_accessor(&prim, cgltf_attribute_type_normal, 0);
        const cgltf_accessor* uv = cgltf_find_accessor(&prim, cgltf_attribute_type_texcoord, 0);
        if (pos == nullptr || pos->type != cgltf_type_vec3) {
            error_ = what + ": has no positions";
            return false;
        }
        if (nrm == nullptr || nrm->type != cgltf_type_vec3 || nrm->count != pos->count) {
            error_ = what + ": has no normals (export them from Blender)";
            return false;
        }
        const ModelMaterial& mat = m.materials[material];
        const bool textured = mat.base_colour_texture || mat.emissive_texture;
        if (textured && (uv == nullptr || uv->type != cgltf_type_vec2 || uv->count != pos->count)) {
            error_ = what + ": its material has a texture but it has no texture coordinates";
            return false;
        }
        const std::size_t count = pos->count;
        if (count == 0 || m.vertices.size() + count > kMaxModelVertices) {
            error_ = what + (count == 0 ? ": has no vertices"
                                        : ": more than " + std::to_string(kMaxModelVertices) +
                                              " vertices in the model");
            return false;
        }
        std::vector<float> p(count * 3);
        std::vector<float> nv(count * 3);
        std::vector<float> t(uv != nullptr && uv->count == count ? count * 2 : 0);
        if (cgltf_accessor_unpack_floats(pos, p.data(), p.size()) != p.size() ||
            cgltf_accessor_unpack_floats(nrm, nv.data(), nv.size()) != nv.size() ||
            (!t.empty() && cgltf_accessor_unpack_floats(uv, t.data(), t.size()) != t.size())) {
            error_ = what + ": its vertex data can't be read";
            return false;
        }
        // Normals by the inverse transpose; a mirroring transform turns the
        // triangles over, so their winding is swapped back.
        const glm::mat3 linear(to_model);
        const glm::mat3 normals = glm::transpose(glm::inverse(linear));
        const bool mirrored = glm::determinant(linear) < 0.0F;
        const auto base = static_cast<std::uint32_t>(m.vertices.size());
        for (std::size_t i = 0; i < count; ++i) {
            const Vec4 at = to_model * Vec4(p[i * 3], p[i * 3 + 1], p[i * 3 + 2], 1.0F);
            Vec3 n = normals * Vec3(nv[i * 3], nv[i * 3 + 1], nv[i * 3 + 2]);
            const float len = glm::length(n);
            n = len > 0.0F ? n / len : Vec3(0.0F, 1.0F, 0.0F);
            ModelVertex v;
            v.position = {at.x, at.y, at.z};
            v.normal = {n.x, n.y, n.z};
            if (!t.empty()) {
                v.uv = {t[i * 2], t[i * 2 + 1]};
            }
            if (!std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z)) {
                error_ = what + ": a position isn't finite";
                return false;
            }
            m.vertices.push_back(v);
        }
        if (prim.indices != nullptr && prim.indices->is_sparse != 0) {
            error_ = what + ": its indices are sparse (cgltf can't read those)";
            return false;
        }
        const std::size_t indices = prim.indices != nullptr ? prim.indices->count : count;
        if (indices % 3 != 0 || m.indices.size() + indices > kMaxModelIndices) {
            error_ = what + (indices % 3 != 0 ? ": its indices aren't whole triangles"
                                              : ": more than " + std::to_string(kMaxModelIndices) +
                                                    " indices in the model");
            return false;
        }
        const auto first = static_cast<std::uint32_t>(m.indices.size());
        for (std::size_t i = 0; i < indices; i += 3) {
            std::array<std::size_t, 3> tri{};
            for (std::size_t k = 0; k < 3; ++k) {
                tri[k] = prim.indices != nullptr ? cgltf_accessor_read_index(prim.indices, i + k)
                                                 : i + k;
                if (tri[k] >= count) {
                    error_ = what + ": an index past its vertices";
                    return false;
                }
            }
            if (mirrored) {
                std::swap(tri[1], tri[2]);
            }
            for (const std::size_t k : tri) {
                m.indices.push_back(base + static_cast<std::uint32_t>(k));
            }
        }
        m.primitives.push_back({first, static_cast<std::uint32_t>(indices), material});
        return true;
    }

    cgltf_data* d_;
    std::span<const std::string> part_names_;
    std::vector<const cgltf_node*> parts_;  // their nodes, by name
    std::vector<bool> seen_;                // each found in the scene's walk
    bool in_part_ = false;                  // walking a part's subtree
    Mat4 base_{1.0F};                       // after the world transform: a part's -pivot
    std::string error_;
    std::unordered_map<const cgltf_texture*, std::uint32_t> textures_;
    std::unordered_map<const cgltf_image*, std::uint32_t> images_;
    std::size_t image_bytes_ = 0;
    int depth_ = 0;
};

}  // namespace

std::vector<TextureLevel> make_mips(TextureLevel base, bool srgb) {
    std::vector<TextureLevel> levels;
    levels.push_back(std::move(base));
    while (levels.back().width > 1 || levels.back().height > 1) {
        const TextureLevel& a = levels.back();
        TextureLevel b;
        b.width = std::max(1U, a.width / 2);
        b.height = std::max(1U, a.height / 2);
        b.pixels.resize(std::size_t{b.width} * b.height * 4);
        for (std::uint32_t y = 0; y < b.height; ++y) {
            // An odd last row or column joins the last box.
            const std::uint32_t y0 = y * 2;
            const std::uint32_t y1 = y + 1 == b.height ? a.height : std::min(a.height, y0 + 2);
            for (std::uint32_t x = 0; x < b.width; ++x) {
                const std::uint32_t x0 = x * 2;
                const std::uint32_t x1 = x + 1 == b.width ? a.width : std::min(a.width, x0 + 2);
                std::array<float, 4> sum{};
                for (std::uint32_t yy = y0; yy < y1; ++yy) {
                    for (std::uint32_t xx = x0; xx < x1; ++xx) {
                        const std::uint8_t* px = &a.pixels[(std::size_t{yy} * a.width + xx) * 4];
                        for (std::size_t c = 0; c < 3; ++c) {
                            sum[c] +=
                                srgb ? srgb_to_linear(px[c]) : static_cast<float>(px[c]) / 255.0F;
                        }
                        sum[3] += static_cast<float>(px[3]) / 255.0F;
                    }
                }
                const auto n = static_cast<float>((y1 - y0) * (x1 - x0));
                std::uint8_t* out = &b.pixels[(std::size_t{y} * b.width + x) * 4];
                for (std::size_t c = 0; c < 3; ++c) {
                    out[c] = srgb ? linear_to_srgb(sum[c] / n)
                                  : static_cast<std::uint8_t>(
                                        std::lround(std::clamp(sum[c] / n, 0.0F, 1.0F) * 255.0F));
                }
                out[3] = static_cast<std::uint8_t>(
                    std::lround(std::clamp(sum[3] / n, 0.0F, 1.0F) * 255.0F));
            }
        }
        levels.push_back(std::move(b));
    }
    return levels;
}

ModelResult read_glb(std::span<const std::uint8_t> bytes, std::span<const std::string> parts) {
    ModelResult r;
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "glTF", 4) != 0) {
        r.error = "not a .glb (binary glTF) file";
        return r;
    }
    if (bytes.size() > kMaxModelBytes) {
        r.error = "larger than " + std::to_string(kMaxModelBytes >> 20) + " MB";
        return r;
    }
    cgltf_options options{};
    options.type = cgltf_file_type_glb;
    cgltf_data* parsed = nullptr;
    cgltf_result res = cgltf_parse(&options, bytes.data(), bytes.size(), &parsed);
    const Data data(parsed);
    if (res == cgltf_result_success) {
        // External files are refused before cgltf would open them (data:
        // URIs it decodes itself).
        for (cgltf_size i = 0; i < data->buffers_count; ++i) {
            // Larger than the file: refused before cgltf allocates it.
            if (data->buffers[i].size > bytes.size()) {
                r.error = name_or(data->buffers[i].name, "buffer", i) +
                          ": declares more bytes than the file holds";
                return r;
            }
            const char* uri = data->buffers[i].uri;
            if (uri != nullptr && std::strncmp(uri, "data:", 5) != 0) {
                r.error = name_or(data->buffers[i].name, "buffer", i) + ": an external file (" +
                          uri + "); a .glb holds its own";
                return r;
            }
        }
        res = cgltf_load_buffers(&options, data.get(), nullptr);
    }
    if (res == cgltf_result_success) {
        res = cgltf_validate(data.get());
    }
    if (res != cgltf_result_success) {
        r.error = result_text(res);
        return r;
    }
    Model m;
    Reader reader(data.get(), parts);
    if (!reader.read(m)) {
        r.error = reader.error();
        return r;
    }
    r.model = std::move(m);
    return r;
}

ModelResult read_model_file(const std::filesystem::path& file, std::span<const std::string> parts) {
    ModelResult r;
    std::string why;
    const auto bytes = read_file(file, kMaxModelBytes, why);
    if (!bytes) {
        r.error = file.string() + ": " + why;
        return r;
    }
    r = read_glb(*bytes, parts);
    if (!r.model) {
        r.error = file.string() + ": " + r.error;
    }
    return r;
}

}  // namespace fovea
