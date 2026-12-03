// F12: the picture on screen (HUD included) as a PNG in the user's pictures
// folder, in a "Voxelforge" subfolder. VF_SCREENSHOT_DIR names another folder.
#include "app/app.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>

#include <spdlog/spdlog.h>

namespace vf {
namespace app {

namespace {

namespace fs = std::filesystem;

fs::path picturesDir()
{
    if (const char* d = std::getenv("VF_SCREENSHOT_DIR"); d && *d)
        return d;
    const char* home = std::getenv("HOME");
    const fs::path base = home ? home : ".";
    // the desktop's own name for it ("Bilder", "Pictures", ...)
    std::ifstream dirs(base / ".config" / "user-dirs.dirs");
    for (std::string line; std::getline(dirs, line);) {
        const std::string key = "XDG_PICTURES_DIR=\"$HOME/";
        if (line.rfind(key, 0) == 0 && line.size() > key.size() + 1)
            return base / line.substr(key.size(), line.rfind('"') - key.size()) / "Voxelforge";
    }
    // none named (or named as the home folder itself): the usual ones
    std::error_code ec;
    if (fs::is_directory(base / "Bilder", ec))
        return base / "Bilder" / "Voxelforge";
    return base / "Pictures" / "Voxelforge";
}

void be32(std::vector<uint8_t>& out, uint32_t v)
{
    for (int s = 24; s >= 0; s -= 8)
        out.push_back(uint8_t(v >> s));
}

void chunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data)
{
    be32(out, uint32_t(data.size()));
    const size_t from = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = from; i < out.size(); ++i) {
        crc ^= out[i];
        for (int k = 0; k < 8; ++k)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    be32(out, ~crc);
}

// An RGB PNG with stored (uncompressed) deflate blocks: no library needed.
std::vector<uint8_t> encodePng(const std::vector<uint8_t>& rows, uint32_t w, uint32_t h)
{
    std::vector<uint8_t> z { 0x78, 0x01 };
    for (size_t at = 0; at < rows.size();) {
        const size_t n = std::min<size_t>(rows.size() - at, 65535);
        z.push_back(at + n == rows.size() ? 1 : 0);
        z.push_back(uint8_t(n));
        z.push_back(uint8_t(n >> 8));
        z.push_back(uint8_t(~n));
        z.push_back(uint8_t(~n >> 8));
        z.insert(z.end(), rows.begin() + at, rows.begin() + at + n);
        at += n;
    }
    uint32_t a = 1, b = 0;
    for (const uint8_t v : rows) {
        a = (a + v) % 65521;
        b = (b + a) % 65521;
    }
    be32(z, (b << 16) | a);
    std::vector<uint8_t> png { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    std::vector<uint8_t> head;
    be32(head, w);
    be32(head, h);
    head.insert(head.end(), { 8, 2, 0, 0, 0 });
    chunk(png, "IHDR", head);
    chunk(png, "IDAT", z);
    chunk(png, "IEND", {});
    return png;
}

} // namespace

void App::recordScreenshotCopy(VkCommandBuffer cmd, VkImage image)
{
    const VkExtent2D e = m_swapchain.extent();
    m_screenshotBuf = makeBuffer(m_ctx, VkDeviceSize(e.width) * e.height * 4,
                                 VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                 VMA_MEMORY_USAGE_AUTO_PREFER_HOST, true);
    if (!m_screenshotBuf.buf)
        return;
    vf::transitionImage(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT,
                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    VkBufferImageCopy region {};
    region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
    region.imageExtent = { e.width, e.height, 1 };
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           m_screenshotBuf.buf, 1, &region);
    vf::transitionImage(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT,
                        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
}

// After the frame holding the copy was submitted.
void App::saveScreenshot()
{
    m_screenshotPending = false;
    if (!m_screenshotBuf.buf || !m_screenshotBuf.mapped)
        return;
    vkQueueWaitIdle(m_ctx.graphicsQueue());
    vmaInvalidateAllocation(m_ctx.allocator(), m_screenshotBuf.alloc, 0, VK_WHOLE_SIZE);
    const VkExtent2D e = m_swapchain.extent();
    const bool bgr = m_swapchain.format() == VK_FORMAT_B8G8R8A8_UNORM ||
                     m_swapchain.format() == VK_FORMAT_B8G8R8A8_SRGB;
    const auto* px = static_cast<const uint8_t*>(m_screenshotBuf.mapped);
    std::vector<uint8_t> rows;
    rows.reserve(size_t(e.height) * (size_t(e.width) * 3 + 1));
    for (uint32_t y = 0; y < e.height; ++y) {
        rows.push_back(0); // no filter
        for (uint32_t x = 0; x < e.width; ++x) {
            const uint8_t* p = px + (size_t(y) * e.width + x) * 4;
            rows.push_back(p[bgr ? 2 : 0]);
            rows.push_back(p[1]);
            rows.push_back(p[bgr ? 0 : 2]);
        }
    }
    destroyBuffer(m_ctx, m_screenshotBuf);
    m_screenshotBuf = {};

    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    const int ms = int(std::chrono::duration_cast<std::chrono::milliseconds>(
                           now.time_since_epoch()).count() % 1000);
    char stamp[64];
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", std::localtime(&t));
    const fs::path dir = picturesDir();
    std::error_code ec;
    fs::create_directories(dir, ec);
    const fs::path file = dir / fmt::format("voxelforge-{}-{:03d}.png", stamp, ms);
    const std::vector<uint8_t> png = encodePng(rows, e.width, e.height);
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
    out.close();
    const bool ok = bool(out);
    if (ok)
        spdlog::info("screenshot saved: {}", file.string());
    else
        spdlog::error("screenshot: cannot write {}", file.string());
    if (m_game.active)
        gameMessage(ok ? "Screenshot saved: " + file.string()
                       : std::string("The screenshot could not be saved."));
}

} // namespace app
} // namespace vf
