"""Run the scale planner and record the actual upload blit with game-free Vulkan stubs."""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]

PRELUDE = r"""
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <cassert>
#include <initializer_list>
#include <map>
#include <memory>
#include <vector>
#include "gpu/vk/ps5_texture_scale.h"

#include "gpu/render/nvn_api.h"
struct Texture { uint32_t key_cls{}; bool scale_superseded{}, uploaded{}; };
struct nvn_tex { uint64_t gpu; struct { int target, flags, samples, format; } d; };
struct VkFormatInfo { VkFormat format; bool astc; };
struct Key { uint32_t cls; bool operator<(Key rhs) const { return cls < rhs.cls; } };
constexpr uint32_t kMaterialScaleClass = 1u << 31;
std::map<Key,std::unique_ptr<Texture>> textures;
std::multimap<uint64_t,Texture*> by_gpu;
int percent = 100;
int menu_ps5_texture_scale() { return percent; }
bool native = false, defer = false;
VkFormatInfo vk_format(int fmt) {
    if (fmt == 0) return {VK_FORMAT_R8_UNORM, false};
    return native ? VkFormatInfo{VK_FORMAT_ASTC_4x4_UNORM_BLOCK, false} : VkFormatInfo{VK_FORMAT_R8G8B8A8_UNORM,true};
}
bool is_astc(VkFormat f) { return f == VK_FORMAT_ASTC_4x4_UNORM_BLOCK; }
int nvn_block_size(int, int* w, int* h) { *w = *h = 4; return 16; }
Key texture_key(const nvn_tex*, VkFormatInfo, int) { return {3}; }
int creations = 0;
Texture* create(Key key, const nvn_tex* t, VkFormat, bool decode, int, int, int, bool target) {
    assert(decode && !target && (key.cls & kMaterialScaleClass));
    auto& x = textures[key];
    x = std::make_unique<Texture>(); x->key_cls = key.cls;
    by_gpu.emplace(t->gpu,x.get());
    ++creations;
    return x.get();
}
Texture* texture_touch(Texture* t, bool sampling) {
    assert(sampling);
    if (defer) return nullptr;
    t->uploaded = true;
    return t;
}
constexpr uint32_t kBcDim = 2048;
VkImage bc_scratch{}, bc_scratch2{};
VkImageView bc_scratch2_view{};
void full_barrier(VkCommandBuffer) {}
struct Recording {
    VkImageBlit region;
    VkFilter filter;
    uint32_t w, h, layers, mip, layer;
} record{};
std::vector<VkImageCopy> edges;
void vkCmdCopyImage(VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout,
                    uint32_t count, const VkImageCopy* regions) {
    edges.assign(regions, regions + count);
}
void vkCmdBlitImage(VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout,
                    uint32_t count, const VkImageBlit* region, VkFilter filter) {
    assert(count == 1);
    record.region = *region;
    record.filter = filter;
}
void bc_encode_into(VkCommandBuffer, uint32_t w, uint32_t h, uint32_t layers, Texture&, uint32_t mip,
                    uint32_t layer, int, int, VkImageView) {
    record.w = w; record.h = h; record.layers = layers; record.mip = mip; record.layer = layer;
}
"""

CHECKS = r"""
int main() {
    using namespace ps5_texture_scale;
    assert(setting(-3) == 0 && setting(111) == 100 && setting(139) == 150 && setting(12345) == 200);
    nvn_tex guest{0x1234,{NVN_TEXTURE_TARGET_2D_ARRAY,0,1,1}};
    bool deferred = true;
    assert(!texture_get_material(&guest, deferred) && !deferred && !creations);
    percent = 200;
    guest.d.flags = NVN_TEXTURE_FLAGS_IMAGE;
    assert(!texture_get_material(&guest, deferred) && !creations);
    guest.d.flags = 0;
    guest.d.format = 0;
    assert(!texture_get_material(&guest, deferred) && !creations);
    guest.d.format = 1;
    defer = true;
    assert(!texture_get_material(&guest, deferred) && deferred && creations == 1);
    defer = false;
    assert(texture_get_material(&guest, deferred) && !deferred && creations == 1);
    Texture canonical{};
    by_gpu.emplace(guest.gpu, &canonical);
    assert(!texture_get_material(&guest, deferred) && !deferred);
    by_gpu.clear(); textures.clear();
    native = true; percent = 50;
    auto* scaled = texture_get_material(&guest, deferred);
    assert(scaled && creations == 2);
    scaled->scale_superseded = true;
    assert(!texture_get_material(&guest, deferred));

    Texture tex;
    for (const unsigned percent : {25u,50u,75u,100u,125u,150u,175u,200u}) {
        // No source mips: both downscale and upscale must run through the resize blit.
        auto p = plan(1365, 513, 1, percent);
        assert(p.width == 1365 * percent / 100 && p.height == 513 * percent / 100 && !p.skip && p.levels == 1);
        if (percent == 100) continue;
        edges.clear();
        bc_encode_resized({}, 1365, 513, p.width, p.height, 1, tex, 0, 89);
        if (percent > 100) {
            assert(edges.size() == 3);
            assert(edges[0].dstOffset.x == 1365 && edges[0].srcOffset.x == 1364);
            assert(edges[1].dstOffset.y == 513 && edges[1].srcOffset.y == 512);
            assert(edges[2].dstOffset.x == 1365 && edges[2].dstOffset.y == 513);
        } else assert(edges.empty());
        auto& b = record.region;
        assert(b.srcOffsets[1].x == 1365 && b.srcOffsets[1].y == 513);
        assert(b.dstOffsets[1].x == int(p.width) && b.dstOffsets[1].y == int(p.height));
        assert(record.w == p.width && record.h == p.height && record.filter == VK_FILTER_LINEAR);
        assert(record.layers == 1 && record.layer == 89 && record.mip == 0);
    }
    auto twice = plan(1365, 1365, 11, 200);
    assert(twice.width == 2730 && twice.height == 2730 && twice.levels == 11 && !twice.skip);
    auto half = plan(1365, 1365, 11, 50);
    assert(half.width == 682 && half.skip == 1 && half.levels == 10);
    bc_encode_resized({}, 1365, 1365, twice.width, twice.height, 1, tex, 0, 89);
    assert(record.w == 2730 && record.h == 2730);
    auto no_mips = plan(1365, 1365, 1, 50);
    bc_encode_resized({}, 1365, 1365, no_mips.width, no_mips.height, 1, tex, 0, 89);
    assert(record.w == 682 && record.h == 682);
    auto quarter = plan(1365, 1365, 11, 25);
    assert(quarter.width == 341 && quarter.skip == 2 && quarter.levels == 9);
    auto fraction = plan(256, 64, 9, 75);
    assert(fraction.width == 192 && fraction.height == 48 && !fraction.skip && fraction.levels == 8);
    auto tiny = plan(1, 3, 2, 25);
    assert(tiny.width == 1 && tiny.height == 1 && tiny.skip == 1 && tiny.levels == 1);

    std::vector<uint32_t> spv{0x07230203u,0,0,0,0,5u<<16|87u,0,0,0,0};
    assert(filtered_stage(spv.data(), spv.size()));
    for (unsigned op : {95u,96u,98u,99u,103u,104u,105u}) {
        spv.push_back(1u<<16 | op);
        assert(!filtered_stage(spv.data(), spv.size()));
        spv.pop_back();
    }
    spv[5] = 7u<<16 | 88u; spv.push_back(2); spv.push_back(0);
    assert(filtered_stage(spv.data(), spv.size()));
    spv[10] = 8; // ConstOffset
    assert(!filtered_stage(spv.data(), spv.size()));
    assert(!filtered_stage(spv.data(), 7));
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--headers", required=True)
    args = parser.parse_args()
    source = (ROOT / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8")
    create = block(source, "Texture* create(const Key& key")
    upload = block(source, "bool upload_astc_gpu(Texture& tex")
    assert "x.width = scale.width;" in create and "x.height = scale.height;" in create
    assert "ci.extent = {x.width, x.height, x.depth}" in create and "ci.mipLevels = x.levels" in create
    assert "bc_encode_resized(cmd, g.w, g.h, iw, ih, n, tex" in upload
    # Skip the forward declaration above the encoder.
    definition = block(source[source.index("void bc_encode_into("):], "void bc_encode_resized(")
    definition += "\n" + block(source, "Texture* texture_get_material(")
    with tempfile.TemporaryDirectory() as temp:
        fixture = Path(temp) / "scale.cpp"
        exe = fixture.with_suffix(".exe")
        fixture.write_text(PRELUDE + definition + CHECKS, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-D__PROSPERO__", "-I", str(ROOT), "-I", args.headers,
                        str(fixture), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASSED: 25%-200% material scale, source mips, exact-access exclusions and Vulkan blit extents")


if __name__ == "__main__":
    main()
