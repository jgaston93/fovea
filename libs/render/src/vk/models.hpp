#pragma once

// Models placed on the terrain (milestone 4 step 3, D-023 to D-026). The
// terrain database's placements name models (models/<name>.glb); the paging
// thread reads each the first time a placement needs it (libs/models),
// stages its vertices, indices, materials and images, and records their
// uploads, as it does tiles'; the render thread takes them in and draws
// what has arrived, never waiting. Meshes share one vertex and one index
// buffer, materials one storage buffer, images one bindless array; each
// view draws all its placements' primitives with one indirect draw, each
// placement's transform relative to the eye made in double on the CPU.
//
// Placements come from the root tiles for now (always resident: KHSV's are
// at level 12, its roots); finer levels, paged with their tiles, are for
// when an area needs them.
//
// Entities' models (D-059) are loaded the same way, from their own files,
// and drawn where the render thread last put their entities
// (set_entity_poses), in observer views only (SceneView::shows_entity_models)
// and their shadow maps; their articulated parts (D-063) each turned as the
// host last said.

#include <volk.h>

#include <vk_mem_alloc.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "fovea/core/math.hpp"
#include "fovea/models/model.hpp"
#include "fovea/render/renderer.hpp"
#include "fovea/render/shadow_cascades.hpp"
#include "fovea/terrain/tile_file.hpp"
#include "gpu_context.hpp"

namespace fovea {

// Room on the GPU for every model a database places: the vertex and index
// buffers are each twice the models' files together (a model's vertices
// and indices on the GPU take about what its file does), from 1 to 64 MB.
inline constexpr VkDeviceSize kMinModelBufferBytes = VkDeviceSize{1} << 20;
inline constexpr VkDeviceSize kMaxModelBufferBytes = VkDeviceSize{64} << 20;
inline constexpr std::uint32_t kMaxModelImages = 1024;
inline constexpr std::uint32_t kMaxModelMaterials = 4096;
inline constexpr std::uint32_t kMaxModelDraws = 8192;  // primitives drawn per view and frame
// Every placement is tested against each view every frame: few enough
// for that (a spatial structure comes with more).
inline constexpr std::uint32_t kMaxPlacements = 4096;
// Remote entities placed a frame (D-068): every one a DIS adapter can keep.
inline constexpr std::size_t kMaxRemotePlacements = kMaxRemoteEntities;

// The models' shader modules.
struct ModelShaders {
    VkShaderModule vertex = VK_NULL_HANDLE;
    VkShaderModule fragment = VK_NULL_HANDLE;
    VkShaderModule shadow_vertex = VK_NULL_HANDLE;    // step 5
    VkShaderModule shadow_fragment = VK_NULL_HANDLE;  // cut-outs
};

class ModelGpu {
public:
    // Throws std::runtime_error.
    ModelGpu(const GpuContext& gpu, std::filesystem::path database_dir,
             std::span<const Placement> placements,
             std::span<const EntityModelConfig> entity_models,
             std::span<const RemoteModelConfig> remote_models, std::uint32_t slots,
             std::uint32_t outputs, const ModelShaders& shaders, VkFormat colour, VkFormat depth);
    ~ModelGpu();  // the GPU must be idle, the paging thread stopped
    ModelGpu(const ModelGpu&) = delete;
    ModelGpu& operator=(const ModelGpu&) = delete;

    // The distinct models placed, each to be loaded once.
    std::uint32_t model_count() const { return static_cast<std::uint32_t>(models_.size()); }
    const std::string& model_name(std::uint32_t m) const { return models_[m].name; }

    // Paging thread: reads a model (nothing, with why, if it can't be
    // used), how much staging it takes, and stages it at `at` (that much
    // room), recording its uploads into `cmd` and filling in what the
    // render thread will need. Throws on GPU errors.
    std::optional<Model> prepare(std::uint32_t m, std::string& problem);
    static VkDeviceSize staged_bytes(const Model& model);
    void stage_and_record(VkCommandBuffer cmd, VkBuffer staging, std::uint8_t* mapped,
                          VkDeviceSize at, std::uint32_t m, const Model& model);

    // Render thread: a model staged and handed over (its uploads go with
    // this frame's).
    void arrived(std::uint32_t m);

    // Render thread: where the entities are for the frames drawn from now
    // on (D-059), and the frame's period: a spinning part is blurred across
    // the turn it makes in it (D-065). No allocation.
    void set_entity_poses(std::span<const EntityPose> poses, double frame_period_s);
    // Render thread: the remote entities (D-068), each matched to its type's
    // model, carried on by its dead reckoning to `at` and placed for every
    // view (and its shadows) from now on. No allocation.
    void set_remote_entities(const RemoteFrame* frame, LocalTime at);

    // Draws one view's placements whose models have arrived, inside the
    // rendering pass, lit as the terrain is. No allocation. Returns the placements drawn, and
    // counts in `dropped` those visible but past kMaxModelDraws.
    std::uint32_t record(VkCommandBuffer cmd, std::uint32_t slot, std::uint32_t output,
                         const SceneView& view, std::uint32_t lighting_offset,
                         std::uint32_t& dropped);
    // Draws the placements inside a shadow map's box into it (step 5),
    // inside its depth-only pass: `to_map` takes points relative to the
    // eye to the map. Counts in `dropped` those past kMaxModelDraws. No
    // allocation.
    void record_shadow(VkCommandBuffer cmd, std::uint32_t slot, std::uint32_t output,
                       std::uint32_t cascade, const SceneView& view, const Mat4& to_map,
                       std::uint32_t& dropped);
    std::uint32_t loaded() const { return loaded_; }

private:
    struct Buffer {
        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation memory = nullptr;
        void* mapped = nullptr;
    };
    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VmaAllocation memory = nullptr;
        VkImageView view = VK_NULL_HANDLE;
    };
    struct Primitive {
        std::uint32_t first_index = 0;  // in the shared index buffer
        std::uint32_t index_count = 0;
        std::uint32_t material = 0;  // in the shared materials
    };
    // An articulated part (D-063): its primitives, and how it's turned.
    struct Part {
        std::uint8_t id = 0;  // the host's Articulated Part ID
        std::uint32_t first_primitive = 0;
        std::uint32_t primitive_count = 0;
        DVec3 pivot{0.0};       // model frame; its vertices are about it
        DMat3 axes{1.0};        // its axes in the model frame
        double radius_m = 0.0;  // its farthest vertex from the pivot (its blur, D-065)
    };
    // Written by the paging thread before the hand-over, read by the render
    // thread after it.
    struct Entry {
        std::string name;
        std::filesystem::path file;  // where it's read from
        std::int32_t vertex_offset = 0;
        std::vector<Primitive> primitives;  // the rest, then each part's
        std::vector<Part> parts;
        std::vector<std::string> part_nodes;  // asked of the model (config)
        std::vector<std::uint8_t> part_ids;   // likewise, the IDs they answer to
        DVec3 centre{0.0};                    // a sphere around it, in its own frame
        double radius_m = 0.0;
        std::vector<std::uint32_t> images;  // its slots in the image array
        bool ready = false;                 // render thread: arrived
    };
    struct Placed {
        std::uint32_t model = 0;
        DVec3 origin_ecef{0.0};            // its ground line's point
        DMat3 rotation{1.0};               // its frame (glTF's) to ECEF
        const EntityPose* pose = nullptr;  // an entity's: its parts' angles
    };
    struct RemoteModel {  // a type's model (D-068)
        std::uint32_t model = 0;
        std::uint64_t value = 0;
        std::uint64_t mask = 0;
        std::optional<DVec3> offset_m;  // its origin from the entity's, body axes; else centred
    };
    struct Attached {  // an entity's model (D-059)
        std::uint32_t model = 0;
        EntityId entity = 0;
        DVec3 offset_m{0.0};  // its origin from the entity's, body axes
    };

    // The entities' models placed where their poses say, appended to
    // `out` (no allocation: `out` has room for kMaxEntityModels).
    std::size_t place_entities(std::span<Placed> out) const;
    // The k-th placement drawn: the observer's entities' (`entities`), then
    // the remote entities' (D-068), then the database's.
    const Placed& nth_placed(std::size_t k, std::span<const Placed> entities) const;
    // One placement's draws into records[n], commands[n] on (n advanced),
    // relative to the eye at `offset`; its parts turned, hidden ones left
    // out. The caller has checked there's room for draw_count's draws.
    void add_draws(const Placed& p, const Entry& e, const DVec3& offset, std::uint32_t base,
                   void* records, VkDrawIndexedIndirectCommand* commands, std::uint32_t& n) const;
    // How many draws add_draws makes for a placement: its parts' each times
    // its blur's copies (D-065).
    std::size_t draw_count(const Placed& p, const Entry& e) const;
    // A part's articulation in the placement's pose, or null (at rest).
    static const Articulation* articulation_of(const Placed& p, std::uint8_t id);
    // How far a placement's parts are offset at most (its sphere grows by it).
    static double part_reach(const Placed& p);

    Buffer make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host) const;
    void destroy(Buffer& b) const;
    void destroy(Image& i) const;
    void release();  // every Vulkan object, once

    GpuContext gpu_;
    std::filesystem::path dir_;
    std::uint32_t outputs_ = 1;
    std::vector<Entry> models_;
    std::vector<Placed> placed_;
    std::vector<Attached> attached_;
    std::vector<RemoteModel> remote_models_;
    std::vector<Placed> remote_placed_;  // sized at construction; the first remote_count_ live
    std::size_t remote_count_ = 0;
    std::array<EntityPose, kMaxEntityModels> poses_{};
    std::size_t pose_count_ = 0;
    double frame_period_s_ = 1.0 / 60.0;  // a spinning part's blur spans it (D-065)
    std::uint32_t blur_seed_ = 0;         // its dither, new each frame
    std::uint32_t loaded_ = 0;

    // The paging thread's: where the next model's data goes.
    VkDeviceSize vertex_capacity_ = 0;
    VkDeviceSize index_capacity_ = 0;
    VkDeviceSize vertex_used_ = 0;
    VkDeviceSize index_used_ = 0;
    std::uint32_t images_used_ = 0;
    std::uint32_t materials_used_ = 0;
    std::vector<Image> images_;  // kMaxModelImages, made as models arrive

    Buffer vertices_;
    Buffer indices_;
    Buffer materials_;
    Buffer draws_;     // host-visible: slots x outputs x kMaxModelDraws records
    Buffer commands_;  // likewise, the indirect commands

    std::array<VkSampler, 9> samplers_{};  // by wrap u x 3 + wrap v
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
    VkPipeline shadow_pipeline_ = VK_NULL_HANDLE;
    // Per slot and output: the view's region of draws, then a cascade's each.
    static constexpr std::uint32_t kRegions = 1 + kShadowCascades;
};

}  // namespace fovea
