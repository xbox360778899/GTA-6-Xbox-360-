#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include <xsdk/gpu.h>
#include <xsdk/kernel.h>
#include <xsdk/log.h>
#include <xsdk/present.h>
#include <xsdk/shader.h>

#define STBI_ONLY_JPEG
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#include "texture_shaders.h"

namespace {

constexpr std::uint64_t kUnitsPerSecond = 10000000ull; // KeQuerySystemTime uses 100 ns units.
constexpr std::uint64_t kFramePeriod = kUnitsPerSecond / 30ull;
constexpr std::uint32_t kMaxVideoWidth = 1280;
constexpr std::uint32_t kMaxVideoHeight = 720;

const float kVideoQuad[] = {
    -1.0f,  1.0f, 0.0f, 1.0f, 0.0f, 0.0f,
     1.0f,  1.0f, 0.0f, 1.0f, 1.0f, 0.0f,
    -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f,
    -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f,
     1.0f,  1.0f, 0.0f, 1.0f, 1.0f, 0.0f,
     1.0f, -1.0f, 0.0f, 1.0f, 1.0f, 1.0f,
};

void sleep_100ns(std::uint64_t duration)
{
    if (duration == 0) return;
    const std::int64_t interval = -static_cast<std::int64_t>(duration);
    KeDelayExecutionThread(KERNEL_MODE, 0, &interval);
}

std::uint64_t system_time_100ns()
{
    std::uint64_t time = 0;
    KeQuerySystemTime(&time);
    return time;
}

class XsdkVideoPlayer {
public:
    bool initialize(std::uint32_t width, std::uint32_t height)
    {
        width_ = width;
        height_ = height;
        const XsdkVertexElement texture_layout[] = {
            {XSDK_USAGE_POSITION, 0, XSDK_VERTEX_FLOAT4, 0, 0, {0, 0, 0, 0}, false},
            {XSDK_USAGE_TEXCOORD, 0, XSDK_VERTEX_FLOAT2, 0, 16, {0, 0, 0, 0}, false},
        };
        const std::uint32_t stride = 6 * sizeof(float);
        if (!NT_SUCCESS(xsdk_shader_load(&texture_vs_, texture_vertex_shader, sizeof(texture_vertex_shader))) ||
            !NT_SUCCESS(xsdk_shader_load(&texture_ps_, texture_pixel_shader, sizeof(texture_pixel_shader))) ||
            !NT_SUCCESS(xsdk_shader_set_vertex_layout(&texture_vs_, texture_layout, 2, &stride))) {
            xsdk_log_write("GTA6 player: texture shader setup failed");
            shutdown();
            return false;
        }

        quad_buffer_ = xsdk_gpu_alloc(static_cast<std::uint32_t>(sizeof(kVideoQuad)));
        if (quad_buffer_ == nullptr) {
            xsdk_log_write("GTA6 player: video quad allocation failed");
            shutdown();
            return false;
        }
        store_words(quad_buffer_, kVideoQuad, sizeof(kVideoQuad) / sizeof(kVideoQuad[0]));
        xsdk_gpu_invalidate(xsdk_gpu_address(quad_buffer_), sizeof(kVideoQuad));

        const XsdkSampler sampler = {
            XSDK_FILTER_LINEAR, XSDK_FILTER_LINEAR, XSDK_FILTER_POINT,
            XSDK_ADDRESS_CLAMP, XSDK_ADDRESS_CLAMP, 0.0f, 1, 0, 1,
            XSDK_ADDRESS_CLAMP, XSDK_BORDER_BLACK};
        xsdk_texture_sampler_state(&video_sampler_, &sampler);
        ready_ = true;
        return true;
    }

    bool create_video_textures(std::uint32_t width, std::uint32_t height)
    {
        if (textures_ready_) return width == texture_width_ && height == texture_height_;
        if (width == 0 || height == 0 || width > kMaxVideoWidth || height > kMaxVideoHeight) return false;
        for (XsdkTexture& texture : video_textures_) {
            if (!NT_SUCCESS(xsdk_texture_create(&texture, XSDK_FORMAT_A8R8G8B8, width, height, 1, true))) {
                xsdk_log_write("GTA6 player: cannot create %ux%u frame texture", width, height);
                destroy_video_textures();
                return false;
            }
        }
        texture_width_ = width;
        texture_height_ = height;
        textures_ready_ = true;
        return true;
    }

    void upload_video(std::uint32_t index, const std::uint8_t* rgba)
    {
        if (!textures_ready_ || rgba == nullptr || index > 1) return;
        const std::size_t pixel_count = static_cast<std::size_t>(texture_width_) * texture_height_;
        if (packed_pixels_.size() != pixel_count) packed_pixels_.resize(pixel_count);
        for (std::size_t i = 0; i < pixel_count; ++i) {
            const std::uint8_t* pixel = rgba + i * 4;
            packed_pixels_[i] = (static_cast<std::uint32_t>(pixel[3]) << 24) |
                                (static_cast<std::uint32_t>(pixel[0]) << 16) |
                                (static_cast<std::uint32_t>(pixel[1]) << 8) |
                                static_cast<std::uint32_t>(pixel[2]);
        }
        xsdk_texture_upload(&video_textures_[index], 0, packed_pixels_.data(), texture_width_ * 4);
        xsdk_gpu_invalidate(video_textures_[index].address, video_textures_[index].size_bytes);
    }

    bool begin_frame()
    {
        framebuffer_ = 0;
        if (!ready_ || !NT_SUCCESS(xsdk_present_begin(&framebuffer_, 5000))) {
            frame_open_ = false;
            return false;
        }
        xsdk_gpu_set_target(width_, height_);
        frame_open_ = true;
        return true;
    }

    void draw_frame(std::uint32_t texture_index)
    {
        if (!frame_open_ || !textures_ready_ || texture_index > 1) return;
        xsdk_gpu_set_shaders(&texture_vs_, &texture_ps_);
        xsdk_gpu_set_texture(0, &video_textures_[texture_index], &video_sampler_);
        xsdk_gpu_set_vertices(0, xsdk_gpu_address(quad_buffer_), sizeof(kVideoQuad));
        xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_LIST, 6);
    }

    void finish_frame()
    {
        if (!frame_open_) return;
        xsdk_gpu_resolve(framebuffer_, width_, height_, 0xFF000000);
        xsdk_present_end();
        frame_open_ = false;
    }

    void shutdown()
    {
        if (frame_open_) finish_frame();
        destroy_video_textures();
        if (quad_buffer_ != nullptr) xsdk_gpu_free(quad_buffer_);
        quad_buffer_ = nullptr;
        if (texture_ps_.microcode != nullptr) xsdk_shader_free(&texture_ps_);
        if (texture_vs_.microcode != nullptr) xsdk_shader_free(&texture_vs_);
        packed_pixels_.clear();
        ready_ = false;
    }

private:
    static void store_words(volatile std::uint32_t* destination, const float* source, std::size_t count)
    {
        for (std::size_t i = 0; i < count; ++i) {
            std::uint32_t word = 0;
            std::memcpy(&word, source + i, sizeof(word));
            destination[i] = word;
        }
        __asm__ volatile("sync" ::: "memory");
    }

    void destroy_video_textures()
    {
        for (XsdkTexture& texture : video_textures_) {
            if (texture.address != 0) xsdk_texture_free(&texture);
            texture = XsdkTexture{};
        }
        textures_ready_ = false;
        texture_width_ = texture_height_ = 0;
    }

    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::uint32_t framebuffer_ = 0;
    XsdkShader texture_vs_{};
    XsdkShader texture_ps_{};
    XsdkSamplerState video_sampler_{};
    volatile std::uint32_t* quad_buffer_ = nullptr;
    std::array<XsdkTexture, 2> video_textures_{};
    std::vector<std::uint32_t> packed_pixels_;
    std::uint32_t texture_width_ = 0;
    std::uint32_t texture_height_ = 0;
    bool textures_ready_ = false;
    bool ready_ = false;
    bool frame_open_ = false;
};

bool b_pressed(std::uint32_t& previous_buttons)
{
    INPUT_STATE input{};
    if (XamInputGetState(0, 0, &input) != ERROR_SUCCESS) {
        previous_buttons = 0;
        return false;
    }
    const std::uint32_t buttons = input.gamepad.buttons;
    const bool pressed = (buttons & INPUT_GAMEPAD_B) != 0 && (previous_buttons & INPUT_GAMEPAD_B) == 0;
    previous_buttons = buttons;
    return pressed;
}

bool autoplay_jpeg_sequence(XsdkVideoPlayer& player)
{
    std::uint32_t frame_number = 1;
    std::uint32_t previous_buttons = 0;
    std::uint64_t next_frame = system_time_100ns();
    bool played_at_least_one = false;

    while (frame_number <= 99999) {
        char path[96]{};
        std::snprintf(path, sizeof(path), "hdd:/gta6_video/frame_%05u.jpg", frame_number);
        int width = 0, height = 0, channels = 0;
        stbi_uc* rgba = stbi_load(path, &width, &height, &channels, 4);
        if (rgba == nullptr) {
            xsdk_log_write("GTA6 player: sequence ended at frame %u (%s)", frame_number, path);
            break;
        }

        if (width <= 0 || height <= 0 || width > static_cast<int>(kMaxVideoWidth) ||
            height > static_cast<int>(kMaxVideoHeight) ||
            !player.create_video_textures(static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height))) {
            xsdk_log_write("GTA6 player: unsupported JPEG at frame %u (%dx%d)", frame_number, width, height);
            stbi_image_free(rgba);
            break;
        }

        played_at_least_one = true;
        const std::uint32_t texture_index = (frame_number - 1) % 2;
        player.upload_video(texture_index, rgba);
        stbi_image_free(rgba);

        if (!player.begin_frame()) {
            xsdk_log_write("GTA6 player: display frame begin failed at frame %u", frame_number);
            break;
        }
        player.draw_frame(texture_index);
        player.finish_frame();

        if (b_pressed(previous_buttons)) {
            xsdk_log_write("GTA6 player: stopped by controller at frame %u", frame_number);
            break;
        }

        ++frame_number;
        next_frame += kFramePeriod;
        const std::uint64_t now = system_time_100ns();
        if (now < next_frame) sleep_100ns(next_frame - now);
        else if (now > next_frame + kFramePeriod) next_frame = now;
    }

    if (!played_at_least_one) xsdk_log_write("GTA6 player: no JPEG frames found in hdd:/gta6_video/");
    return played_at_least_one;
}

} // namespace

int main()
{
    xsdk_log_write("GTA6 video player: direct-boot autoplay");

    NTSTATUS status = xsdk_gpu_open();
    if (!NT_SUCCESS(status)) {
        xsdk_log_write("GTA6 player: GPU init failed 0x%08X", static_cast<unsigned>(status));
        return 1;
    }

    std::uint32_t width = 0, height = 0;
    status = xsdk_present_open(XSDK_DISPLAY_720P, 2, 1, &width, &height);
    if (!NT_SUCCESS(status)) {
        xsdk_log_write("GTA6 player: display init failed 0x%08X", static_cast<unsigned>(status));
        xsdk_gpu_close();
        return 1;
    }

    XsdkVideoPlayer player;
    if (!player.initialize(width, height)) {
        xsdk_log_write("GTA6 player: renderer init failed");
        player.shutdown();
        xsdk_present_close();
        xsdk_gpu_close();
        return 1;
    }

    autoplay_jpeg_sequence(player);

    player.shutdown();
    xsdk_present_close();
    status = xsdk_gpu_close();
    if (!NT_SUCCESS(status)) xsdk_log_write("GTA6 player: GPU shutdown failed 0x%08X", static_cast<unsigned>(status));
    xsdk_log_write("GTA6 video player: returning to dashboard");
    return 0;
}
