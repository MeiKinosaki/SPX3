#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace spx3::rsx {

// Deterministic CPU framebuffer/rasterizer foundation. This is a real software
// rendering path, but it is not yet a decoder for the PS3 RSX draw-method ABI.
class SoftwareRenderer {
public:
    // Color and depth buffers use eight host bytes per pixel. Keep the default
    // conservative for low-memory Windows x64 systems; callers may raise it
    // explicitly on larger targets.
    static constexpr std::size_t kDefaultFramebufferBudgetBytes = 32U * 1024U * 1024U;

    explicit SoftwareRenderer(std::size_t memoryBudgetBytes = kDefaultFramebufferBudgetBytes) noexcept
        : memoryBudgetBytes_(memoryBudgetBytes), normalMemoryBudgetBytes_(memoryBudgetBytes) {}

    void ApplyMemoryPressure(bool active) noexcept {
        memoryPressure_ = active;
        memoryBudgetBytes_ = active
            ? std::min(normalMemoryBudgetBytes_, kPressureFramebufferBudgetBytes)
            : normalMemoryBudgetBytes_;
        if (color_.size() > memoryBudgetBytes_ / (sizeof(std::uint32_t) + sizeof(float))) {
            std::vector<std::uint32_t>().swap(color_);
            std::vector<float>().swap(depth_);
            width_ = 0;
            height_ = 0;
        }
    }
    bool IsMemoryPressureActive() const noexcept { return memoryPressure_; }
    static constexpr std::size_t kPressureFramebufferBudgetBytes = 8U * 1024U * 1024U;

    bool SetMemoryBudgetBytes(std::size_t bytes) noexcept {
        const std::size_t effectiveBudget = memoryPressure_
            ? std::min(bytes, kPressureFramebufferBudgetBytes) : bytes;
        if (color_.size() > effectiveBudget / (sizeof(std::uint32_t) + sizeof(float)))
            return false;
        normalMemoryBudgetBytes_ = bytes;
        memoryBudgetBytes_ = effectiveBudget;
        return true;
    }
    std::size_t MemoryBudgetBytes() const noexcept { return memoryBudgetBytes_; }
    struct Vertex {
        float x = 0.0f; // framebuffer coordinates
        float y = 0.0f;
        float z = 0.0f; // normalized depth [0, 1]
        float r = 1.0f;
        float g = 1.0f;
        float b = 1.0f;
        float a = 1.0f;
    };

    bool Resize(std::uint32_t width, std::uint32_t height) noexcept {
        if (!width || !height || width > 4096U || height > 4096U ||
            static_cast<std::uint64_t>(width) * height > 16U * 1024U * 1024U)
            return false;
        const std::uint64_t pixelCount = static_cast<std::uint64_t>(width) * height;
        constexpr std::size_t bytesPerPixel = sizeof(std::uint32_t) + sizeof(float);
        if (pixelCount > memoryBudgetBytes_ / bytesPerPixel ||
            pixelCount > std::numeric_limits<std::size_t>::max()) return false;
        const std::size_t pixels = static_cast<std::size_t>(pixelCount);
        try {
            std::vector<std::uint32_t> color(pixels, 0xff000000U);
            std::vector<float> depth(pixels, 1.0f);
            color_.swap(color);
            depth_.swap(depth);
        } catch (...) {
            return false;
        }
        width_ = width;
        height_ = height;
        return true;
    }

    void Clear(float r, float g, float b, float a = 1.0f,
               float depth = 1.0f) noexcept {
        const std::uint32_t packed = Pack(r, g, b, a);
        std::fill(color_.begin(), color_.end(), packed);
        std::fill(depth_.begin(), depth_.end(), Clamp(depth, 0.0f, 1.0f));
    }

    bool DrawTriangle(const Vertex& a, const Vertex& b, const Vertex& c,
                      bool depthTest = true, bool depthWrite = true,
                      bool alphaBlend = false) noexcept {
        if (!width_ || !height_ || !Finite(a) || !Finite(b) || !Finite(c))
            return false;
        const float area = Edge(a.x, a.y, b.x, b.y, c.x, c.y);
        if (std::fabs(area) < 1.0e-8f) return true;

        // Clip in floating point before integer conversion. Guest-provided
        // coordinates can be finite yet far outside the host int range.
        const float minX = Clamp(std::min({a.x, b.x, c.x}), 0.0f,
                                 static_cast<float>(width_ - 1U));
        const float maxX = Clamp(std::max({a.x, b.x, c.x}), 0.0f,
                                 static_cast<float>(width_ - 1U));
        const float minY = Clamp(std::min({a.y, b.y, c.y}), 0.0f,
                                 static_cast<float>(height_ - 1U));
        const float maxY = Clamp(std::max({a.y, b.y, c.y}), 0.0f,
                                 static_cast<float>(height_ - 1U));
        const int x0 = static_cast<int>(std::floor(minX));
        const int y0 = static_cast<int>(std::floor(minY));
        const int x1 = static_cast<int>(std::ceil(maxX));
        const int y1 = static_cast<int>(std::ceil(maxY));
        if (x0 > x1 || y0 > y1) return true;

        const float inverseArea = 1.0f / area;
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const float px = static_cast<float>(x) + 0.5f;
                const float py = static_cast<float>(y) + 0.5f;
                const float wa = Edge(b.x, b.y, c.x, c.y, px, py) * inverseArea;
                const float wb = Edge(c.x, c.y, a.x, a.y, px, py) * inverseArea;
                const float wc = 1.0f - wa - wb;
                constexpr float epsilon = -1.0e-6f;
                if (wa < epsilon || wb < epsilon || wc < epsilon) continue;

                const float z = Clamp(wa * a.z + wb * b.z + wc * c.z, 0.0f, 1.0f);
                const std::size_t index = static_cast<std::size_t>(y) * width_ +
                                           static_cast<std::size_t>(x);
                if (depthTest && z > depth_[index]) continue;
                const std::uint32_t source = Pack(
                    wa * a.r + wb * b.r + wc * c.r,
                    wa * a.g + wb * b.g + wc * c.g,
                    wa * a.b + wb * b.b + wc * c.b,
                    wa * a.a + wb * b.a + wc * c.a);
                color_[index] = alphaBlend ? Blend(source, color_[index]) : source;
                if (depthWrite) depth_[index] = z;
            }
        }
        ++drawCalls_;
        return true;
    }

    const std::uint32_t* ColorData() const noexcept {
        return color_.empty() ? nullptr : color_.data();
    }
    const float* DepthData() const noexcept {
        return depth_.empty() ? nullptr : depth_.data();
    }
    std::uint32_t Width() const noexcept { return width_; }
    std::uint32_t Height() const noexcept { return height_; }
    std::size_t PixelCount() const noexcept { return color_.size(); }
    std::uint64_t DrawCalls() const noexcept { return drawCalls_; }

private:
    static float Clamp(float value, float low, float high) noexcept {
        return std::max(low, std::min(value, high));
    }
    static bool Finite(const Vertex& v) noexcept {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) &&
               std::isfinite(v.r) && std::isfinite(v.g) &&
               std::isfinite(v.b) && std::isfinite(v.a);
    }
    static float Edge(float ax, float ay, float bx, float by,
                      float px, float py) noexcept {
        return (px - ax) * (by - ay) - (py - ay) * (bx - ax);
    }
    static std::uint32_t Pack(float r, float g, float b, float a) noexcept {
        const auto channel = [](float v) noexcept -> std::uint32_t {
            return static_cast<std::uint32_t>(Clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
        };
        return (channel(a) << 24U) | (channel(r) << 16U) |
               (channel(g) << 8U) | channel(b);
    }
    static std::uint32_t Blend(std::uint32_t src, std::uint32_t dst) noexcept {
        const std::uint32_t alpha = src >> 24U;
        const std::uint32_t inverse = 255U - alpha;
        const auto mix = [alpha, inverse, src, dst](unsigned shift) noexcept {
            const std::uint32_t s = (src >> shift) & 0xffU;
            const std::uint32_t d = (dst >> shift) & 0xffU;
            return (s * alpha + d * inverse + 127U) / 255U;
        };
        return 0xff000000U | (mix(16U) << 16U) | (mix(8U) << 8U) | mix(0U);
    }

    std::size_t memoryBudgetBytes_ = kDefaultFramebufferBudgetBytes;
    std::size_t normalMemoryBudgetBytes_ = kDefaultFramebufferBudgetBytes;
    bool memoryPressure_ = false;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::uint64_t drawCalls_ = 0;
    std::vector<std::uint32_t> color_;
    std::vector<float> depth_;
};

} // namespace spx3::rsx
