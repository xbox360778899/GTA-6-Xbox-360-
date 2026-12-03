#include <algorithm>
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
#include <xsdk/text.h>

#define STBI_ONLY_JPEG
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#include "texture_shaders.h"
#include "triangle_shaders.h"

namespace {

constexpr std::uint32_t kWhite = 0xFFFFFFFF;
constexpr std::uint32_t kGold = 0xFFFFC65C;
constexpr std::uint32_t kRed = 0xFFE7473F;
constexpr std::uint32_t kDark = 0xFF090C12;
constexpr std::uint32_t kPanel = 0xFF121923;
constexpr std::uint32_t kGray = 0xFF9AA4B1;
constexpr std::size_t kMaxRects = 24;
constexpr std::size_t kRectVertices = 6;
constexpr std::size_t kRectFloats = 8;
constexpr std::size_t kRectBytes = kRectVertices * kRectFloats * sizeof(float);
constexpr std::size_t kVideoQuadFloats = 6 * 6;
constexpr std::uint64_t kUnitsPerSecond = 10000000ull; // KeQuerySystemTime uses 100 ns units.
constexpr std::uint64_t kVideoFramePeriod = kUnitsPerSecond / 30ull;
constexpr std::uint32_t kMaxVideoWidth = 1280;
constexpr std::uint32_t kMaxVideoHeight = 720;

struct Rect {
    float x, y, width, height;
    std::uint32_t color;
};

void sleep_100ns(std::uint64_t duration)
{
    if (duration == 0 || duration > static_cast<std::uint64_t>(INT64_MAX)) return;
    const std::int64_t interval = -static_cast<std::int64_t>(duration);
    KeDelayExecutionThread(KERNEL_MODE, 0, &interval);
}

std::uint64_t system_time_100ns()
{
    std::uint64_t time = 0;
    KeQuerySystemTime(&time);
    return time;
}

class XsdkRenderer {
public:
    bool initialize(std::uint32_t width, std::uint32_t height)
    {
        width_ = width;
        height_ = height;
        const XsdkVertexElement rect_layout[] = {
            {XSDK_USAGE_POSITION, 0, XSDK_VERTEX_FLOAT4, 0, 0, {0, 0, 0, 0}, false},
            {XSDK_USAGE_COLOR, 0, XSDK_VERTEX_FLOAT4, 0, 16, {0, 0, 0, 0}, false},
        };
        const XsdkVertexElement texture_layout[] = {
            {XSDK_USAGE_POSITION, 0, XSDK_VERTEX_FLOAT4, 0, 0, {0, 0, 0, 0}, false},
            {XSDK_USAGE_TEXCOORD, 0, XSDK_VERTEX_FLOAT2, 0, 16, {0, 0, 0, 0}, false},
        };
        const std::uint32_t rect_stride = kRectFloats * sizeof(float);
        const std::uint32_t texture_stride = 6 * sizeof(float);
        if (!NT_SUCCESS(xsdk_shader_load(&rect_vs_, triangle_vertex_shader, sizeof(triangle_vertex_shader))) ||
            !NT_SUCCESS(xsdk_shader_load(&rect_ps_, triangle_pixel_shader, sizeof(triangle_pixel_shader))) ||
            !NT_SUCCESS(xsdk_shader_set_vertex_layout(&rect_vs_, rect_layout, 2, &rect_stride)) ||
            !NT_SUCCESS(xsdk_shader_load(&texture_vs_, texture_vertex_shader, sizeof(texture_vertex_shader))) ||
            !NT_SUCCESS(xsdk_shader_load(&texture_ps_, texture_pixel_shader, sizeof(texture_pixel_shader))) ||
            !NT_SUCCESS(xsdk_shader_set_vertex_layout(&texture_vs_, texture_layout, 2, &texture_stride))) {
            xsdk_log_write("GTA6 demo: shader setup failed");
            shutdown();
            return false;
        }
        const std::uint32_t bytes = static_cast<std::uint32_t>(kMaxRects * kRectBytes);
        for (volatile std::uint32_t*& buffer : rect_buffers_) {
            buffer = xsdk_gpu_alloc(bytes);
            if (buffer == nullptr) {
                xsdk_log_write("GTA6 demo: UI GPU buffer allocation failed");
                shutdown();
                return false;
            }
        }
        quad_buffer_ = xsdk_gpu_alloc(static_cast<std::uint32_t>(sizeof(video_quad_)));
        if (quad_buffer_ == nullptr) {
            xsdk_log_write("GTA6 demo: video quad allocation failed");
            shutdown();
            return false;
        }
        store_words(quad_buffer_, video_quad_, kVideoQuadFloats);
        xsdk_gpu_invalidate(xsdk_gpu_address(quad_buffer_), sizeof(video_quad_));

        const XsdkSampler sampler = {
            XSDK_FILTER_LINEAR, XSDK_FILTER_LINEAR, XSDK_FILTER_POINT,
            XSDK_ADDRESS_CLAMP, XSDK_ADDRESS_CLAMP, 0.0f, 1, 0, 1,
            XSDK_ADDRESS_CLAMP, XSDK_BORDER_BLACK};
        xsdk_texture_sampler_state(&video_sampler_, &sampler);
        ready_ = true;
        return true;
    }

    void begin(std::uint32_t clear_color)
    {
        rect_count_ = 0;
        framebuffer_ = 0;
        if (!ready_ || !NT_SUCCESS(xsdk_present_begin(&framebuffer_, 5000))) {
            frame_open_ = false;
            return;
        }
        xsdk_gpu_set_target(width_, height_);
        add_rect(0, 0, static_cast<float>(width_), static_cast<float>(height_), clear_color);
        frame_open_ = true;
    }

    void begin_video()
    {
        // The video quad covers the full target; do not queue the usual solid
        // background rectangle, which would otherwise be drawn over the JPEG.
        rect_count_ = 0;
        framebuffer_ = 0;
        if (!ready_ || !NT_SUCCESS(xsdk_present_begin(&framebuffer_, 5000))) {
            frame_open_ = false;
            return;
        }
        xsdk_gpu_set_target(width_, height_);
        frame_open_ = true;
    }

    void add_rect(float x, float y, float width, float height, std::uint32_t color)
    {
        if (rect_count_ < rects_.size() && width > 0.0f && height > 0.0f)
            rects_[rect_count_++] = {x, y, width, height, color};
    }

    void draw_rectangles()
    {
        if (!frame_open_ || rect_count_ == 0) return;
        const std::uint32_t resolve_bytes = xsdk_gpu_resolve_bytes(width_, height_);
        const std::uint32_t second_buffer = xsdk_present_buffer_address(1);
        const std::uint32_t buffer_index = framebuffer_ >= second_buffer &&
            framebuffer_ - second_buffer < resolve_bytes ? 1u : 0u;
        volatile std::uint32_t* const memory = rect_buffers_[buffer_index];
        std::array<float, kMaxRects * kRectVertices * kRectFloats> vertices{};
        std::size_t out = 0;
        for (std::size_t i = 0; i < rect_count_; ++i) {
            const Rect& rect = rects_[i];
            const float left = 2.0f * rect.x / width_ - 1.0f;
            const float right = 2.0f * (rect.x + rect.width) / width_ - 1.0f;
            const float top = 1.0f - 2.0f * rect.y / height_;
            const float bottom = 1.0f - 2.0f * (rect.y + rect.height) / height_;
            const float red = static_cast<float>((rect.color >> 16) & 0xFF) / 255.0f;
            const float green = static_cast<float>((rect.color >> 8) & 0xFF) / 255.0f;
            const float blue = static_cast<float>(rect.color & 0xFF) / 255.0f;
            const float alpha = static_cast<float>((rect.color >> 24) & 0xFF) / 255.0f;
            const float quad[kRectVertices][kRectFloats] = {
                {left, top, 0, 1, red, green, blue, alpha},
                {right, top, 0, 1, red, green, blue, alpha},
                {left, bottom, 0, 1, red, green, blue, alpha},
                {left, bottom, 0, 1, red, green, blue, alpha},
                {right, top, 0, 1, red, green, blue, alpha},
                {right, bottom, 0, 1, red, green, blue, alpha},
            };
            std::memcpy(vertices.data() + out, quad, sizeof(quad));
            out += sizeof(quad) / sizeof(float);
        }
        store_words(memory, vertices.data(), out);
        const std::uint32_t bytes = static_cast<std::uint32_t>(out * sizeof(float));
        xsdk_gpu_invalidate(xsdk_gpu_address(memory), bytes);
        xsdk_gpu_set_shaders(&rect_vs_, &rect_ps_);
        xsdk_gpu_set_vertices(0, xsdk_gpu_address(memory), bytes);
        xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_LIST, static_cast<std::uint32_t>(rect_count_ * kRectVertices));
    }

    bool create_video_textures(std::uint32_t width, std::uint32_t height)
    {
        if (textures_ready_) return width == texture_width_ && height == texture_height_;
        if (width == 0 || height == 0 || width > kMaxVideoWidth || height > kMaxVideoHeight) return false;
        for (XsdkTexture& texture : video_textures_) {
            if (!NT_SUCCESS(xsdk_texture_create(&texture, XSDK_FORMAT_A8R8G8B8, width, height, 1, true))) {
                xsdk_log_write("GTA6 demo: could not create %ux%u video texture", width, height);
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

    void draw_video(std::uint32_t texture_index, std::uint32_t frame_number)
    {
        if (!frame_open_ || !textures_ready_ || texture_index > 1) return;
        xsdk_gpu_set_shaders(&texture_vs_, &texture_ps_);
        xsdk_gpu_set_texture(0, &video_textures_[texture_index], &video_sampler_);
        xsdk_gpu_set_vertices(0, xsdk_gpu_address(quad_buffer_), sizeof(video_quad_));
        xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_LIST, 6);
        add_rect(0, static_cast<float>(height_ - 28), static_cast<float>(width_), 28, 0xCC080B10);
        draw_rectangles();
        char label[96]{};
        std::snprintf(label, sizeof(label), "UNOFFICIAL FAN PRANK DEMO  |  FRAME %05u  |  B: EXIT", frame_number);
        xsdk_text_draw(16, height_ - 24, 1, kWhite, label);
    }

    void finish()
    {
        if (!frame_open_) return;
        xsdk_gpu_resolve(framebuffer_, width_, height_, 0xFF000000);
        xsdk_present_end();
        frame_open_ = false;
    }

    void shutdown()
    {
        if (frame_open_) finish();
        destroy_video_textures();
        if (quad_buffer_ != nullptr) xsdk_gpu_free(quad_buffer_);
        quad_buffer_ = nullptr;
        for (volatile std::uint32_t*& buffer : rect_buffers_) {
            if (buffer != nullptr) xsdk_gpu_free(buffer);
            buffer = nullptr;
        }
        if (texture_ps_.microcode != nullptr) xsdk_shader_free(&texture_ps_);
        if (texture_vs_.microcode != nullptr) xsdk_shader_free(&texture_vs_);
        if (rect_ps_.microcode != nullptr) xsdk_shader_free(&rect_ps_);
        if (rect_vs_.microcode != nullptr) xsdk_shader_free(&rect_vs_);
        packed_pixels_.clear();
        ready_ = false;
    }

    bool ready() const { return ready_; }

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
    XsdkShader rect_vs_{};
    XsdkShader rect_ps_{};
    XsdkShader texture_vs_{};
    XsdkShader texture_ps_{};
    XsdkSamplerState video_sampler_{};
    std::array<volatile std::uint32_t*, 2> rect_buffers_{};
    volatile std::uint32_t* quad_buffer_ = nullptr;
    std::array<XsdkTexture, 2> video_textures_{};
    std::vector<std::uint32_t> packed_pixels_;
    std::array<Rect, kMaxRects> rects_{};
    std::size_t rect_count_ = 0;
    std::uint32_t texture_width_ = 0;
    std::uint32_t texture_height_ = 0;
    bool textures_ready_ = false;
    bool ready_ = false;
    bool frame_open_ = false;

    const float video_quad_[kVideoQuadFloats] = {
        -1.0f,  1.0f, 0.0f, 1.0f, 0.0f, 0.0f,
         1.0f,  1.0f, 0.0f, 1.0f, 1.0f, 0.0f,
        -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f,
        -1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f,
         1.0f,  1.0f, 0.0f, 1.0f, 1.0f, 0.0f,
         1.0f, -1.0f, 0.0f, 1.0f, 1.0f, 1.0f,
    };
};

std::uint32_t read_pressed(std::uint32_t& previous_buttons)
{
    INPUT_STATE input{};
    if (XamInputGetState(0, 0, &input) != ERROR_SUCCESS) {
        previous_buttons = 0;
        return 0;
    }
    const std::uint32_t buttons = input.gamepad.buttons;
    const std::uint32_t pressed = buttons & ~previous_buttons;
    previous_buttons = buttons;
    return pressed;
}

void draw_loading(XsdkRenderer& renderer, std::uint32_t progress)
{
    renderer.begin(kDark);
    renderer.add_rect(0, 0, 14, 720, kRed);
    renderer.add_rect(116, 112, 1048, 492, 0xFF111722);
    renderer.add_rect(116, 112, 1048, 3, 0xFF373E49);
    renderer.add_rect(250, 450, 780, 18, 0xFF303743);
    renderer.add_rect(250, 450, 780.0f * progress / 100.0f, 18, kRed);
    renderer.add_rect(250, 450, 6, 18, kGold);
    renderer.draw_rectangles();
    xsdk_text_draw(472, 176, 2, kGold, "R*");
    xsdk_text_draw(420, 237, 1, kWhite, "ROCKSTAR GAMES");
    xsdk_text_draw(286, 310, 2, kWhite, "GRAND THEFT AUTO");
    xsdk_text_draw(574, 365, 3, kWhite, "VI");
    char progress_text[40]{};
    std::snprintf(progress_text, sizeof(progress_text), "LOADING  %u%%", progress);
    xsdk_text_draw(250, 485, 1, kWhite, progress_text);
    xsdk_text_draw(250, 548, 1, kGray, "UNOFFICIAL FAN PRANK DEMO - NO GAMEPLAY");
    renderer.finish();
}

void show_loading(XsdkRenderer& renderer, std::uint32_t& previous_buttons)
{
    (void)previous_buttons;
    const std::uint64_t start = system_time_100ns();
    const std::uint64_t duration = 3ull * kUnitsPerSecond;
    std::uint64_t next_frame = start;
    while (true) {
        const std::uint64_t now = system_time_100ns();
        const std::uint64_t elapsed = now > start ? now - start : 0;
        const std::uint32_t progress = static_cast<std::uint32_t>(std::min<std::uint64_t>(100, elapsed * 100 / duration));
        draw_loading(renderer, progress);
        if (elapsed >= duration) break;
        next_frame += kUnitsPerSecond / 30;
        const std::uint64_t after = system_time_100ns();
        if (after < next_frame) sleep_100ns(next_frame - after);
    }
}

struct SetupState {
    std::uint32_t selection = 0;
    std::uint32_t language = 0;
    int brightness = 65;
    bool hdr_simulation = false;
};

void draw_setup(XsdkRenderer& renderer, const SetupState& setup)
{
    static const char* languages[] = {"ENGLISH", "ESPANOL", "FRANCAIS", "HINDI"};
    renderer.begin(0xFF10151D);
    renderer.add_rect(0, 0, 16, 720, kRed);
    renderer.add_rect(76, 82, 1128, 555, kPanel);
    renderer.add_rect(76, 82, 1128, 4, kGold);
    renderer.add_rect(152, 244 + static_cast<float>(setup.selection) * 88.0f, 976, 66, 0xFF263442);
    renderer.add_rect(188, 256 + static_cast<float>(setup.selection) * 88.0f, 340, 4, kRed);
    renderer.add_rect(152, 572, 976, 3, 0xFF39414D);
    renderer.draw_rectangles();
    xsdk_text_draw(144, 119, 2, kWhite, "FIRST-TIME SETUP");
    xsdk_text_draw(144, 172, 1, kGray, "Choose your display preferences. These are local demo settings only.");
    char line[96]{};
    std::snprintf(line, sizeof(line), "LANGUAGE: %s", languages[setup.language]);
    xsdk_text_draw(196, 259, 1, kWhite, line);
    std::snprintf(line, sizeof(line), "BRIGHTNESS: %d%%", setup.brightness);
    xsdk_text_draw(196, 347, 1, kWhite, line);
    std::snprintf(line, sizeof(line), "HDR CALIBRATION: %s (VISUAL SIMULATION)", setup.hdr_simulation ? "ON" : "OFF");
    xsdk_text_draw(196, 435, 1, kWhite, line);
    xsdk_text_draw(196, 523, 1, kGold, "CONTINUE");
    xsdk_text_draw(144, 596, 1, kGray, "D-PAD: NAVIGATE / CHANGE  A: SELECT  B: BACK");
    xsdk_text_draw(144, 663, 1, kGray, "UNOFFICIAL FAN PRANK DEMO - NOT A ROCKSTAR GAMES PRODUCT");
    renderer.finish();
}

bool run_setup(XsdkRenderer& renderer, SetupState& setup, std::uint32_t& previous_buttons)
{
    bool done = false;
    while (!done) {
        draw_setup(renderer, setup);
        const std::uint32_t pressed = read_pressed(previous_buttons);
        if ((pressed & INPUT_GAMEPAD_B) != 0) return false;
        if ((pressed & INPUT_GAMEPAD_DPAD_UP) != 0)
            setup.selection = (setup.selection + 3) % 4;
        if ((pressed & INPUT_GAMEPAD_DPAD_DOWN) != 0)
            setup.selection = (setup.selection + 1) % 4;
        const bool left = (pressed & INPUT_GAMEPAD_DPAD_LEFT) != 0;
        const bool right = (pressed & INPUT_GAMEPAD_DPAD_RIGHT) != 0;
        if (left || right) {
            const int step = right ? 1 : -1;
            if (setup.selection == 0)
                setup.language = static_cast<std::uint32_t>((static_cast<int>(setup.language) + step + 4) % 4);
            else if (setup.selection == 1)
                setup.brightness = std::max(20, std::min(100, setup.brightness + step * 5));
            else if (setup.selection == 2)
                setup.hdr_simulation = !setup.hdr_simulation;
        }
        if ((pressed & INPUT_GAMEPAD_A) != 0) {
            if (setup.selection == 0) setup.language = (setup.language + 1) % 4;
            else if (setup.selection == 1) setup.brightness = setup.brightness >= 100 ? 20 : setup.brightness + 5;
            else if (setup.selection == 2) setup.hdr_simulation = !setup.hdr_simulation;
            else done = true;
        }
        sleep_100ns(kUnitsPerSecond / 60);
    }
    return true;
}

void draw_main_menu(XsdkRenderer& renderer)
{
    renderer.begin(0xFF0B1018);
    renderer.add_rect(0, 0, 16, 720, kRed);
    renderer.add_rect(112, 98, 1056, 520, 0xFF111923);
    renderer.add_rect(192, 430, 896, 84, 0xFF252F3B);
    renderer.add_rect(192, 430, 896, 6, kGold);
    renderer.add_rect(235, 628, 810, 2, 0xFF3A414B);
    renderer.draw_rectangles();
    xsdk_text_draw(180, 138, 1, kGold, "ROCKSTAR GAMES - FAN-MADE MOCKUP");
    xsdk_text_draw(222, 218, 3, kWhite, "GRAND THEFT AUTO VI");
    xsdk_text_draw(264, 368, 1, kGray, "A CINEMATIC TRAILER PLAYER - NO GAMEPLAY INCLUDED");
    xsdk_text_draw(404, 456, 2, kWhite, "START GAME");
    xsdk_text_draw(234, 572, 1, kGray, "Press A to play the locally stored trailer frames.");
    xsdk_text_draw(234, 643, 1, kGray, "UNOFFICIAL PRANK DEMO - NOT AFFILIATED WITH ROCKSTAR GAMES");
    renderer.finish();
}

bool run_main_menu(XsdkRenderer& renderer, std::uint32_t& previous_buttons)
{
    while (true) {
        draw_main_menu(renderer);
        const std::uint32_t pressed = read_pressed(previous_buttons);
        if ((pressed & INPUT_GAMEPAD_A) != 0) return true;
        if ((pressed & INPUT_GAMEPAD_B) != 0) return false;
        sleep_100ns(kUnitsPerSecond / 60);
    }
}

bool play_video(XsdkRenderer& renderer, std::uint32_t& previous_buttons)
{
    std::uint32_t frame_number = 1;
    std::uint64_t next_frame = system_time_100ns();
    bool played_at_least_one = false;
    while (frame_number <= 99999) {
        char path[96]{};
        std::snprintf(path, sizeof(path), "hdd:/gta6_video/frame_%05u.jpg", frame_number);
        int image_width = 0, image_height = 0, channels = 0;
        stbi_uc* rgba = stbi_load(path, &image_width, &image_height, &channels, 4);
        if (rgba == nullptr) {
            xsdk_log_write("GTA6 demo: end of JPEG sequence at frame %u (%s)", frame_number, path);
            break;
        }
        if (image_width <= 0 || image_height <= 0 || image_width > static_cast<int>(kMaxVideoWidth) ||
            image_height > static_cast<int>(kMaxVideoHeight) ||
            !renderer.create_video_textures(static_cast<std::uint32_t>(image_width),
                                            static_cast<std::uint32_t>(image_height))) {
            xsdk_log_write("GTA6 demo: invalid or unsupported JPEG size at frame %u (%dx%d)",
                           frame_number, image_width, image_height);
            stbi_image_free(rgba);
            break;
        }
        played_at_least_one = true;
        const std::uint32_t texture_index = (frame_number - 1) % 2;
        renderer.upload_video(texture_index, rgba);
        stbi_image_free(rgba);

        renderer.begin_video();
        renderer.draw_video(texture_index, frame_number);
        renderer.finish();

        const std::uint32_t pressed = read_pressed(previous_buttons);
        if ((pressed & INPUT_GAMEPAD_B) != 0) break;
        ++frame_number;
        next_frame += kVideoFramePeriod;
        const std::uint64_t now = system_time_100ns();
        if (now < next_frame) sleep_100ns(next_frame - now);
        else if (now > next_frame + kVideoFramePeriod) next_frame = now;
    }
    return played_at_least_one;
}

void draw_no_frames(XsdkRenderer& renderer)
{
    renderer.begin(kDark);
    renderer.add_rect(160, 194, 960, 310, kPanel);
    renderer.add_rect(160, 194, 960, 5, kRed);
    renderer.draw_rectangles();
    xsdk_text_draw(270, 244, 2, kWhite, "NO JPEG FRAMES FOUND");
    xsdk_text_draw(270, 326, 1, kGray, "Copy frame_00001.jpg, frame_00002.jpg, ... to hdd:/gta6_video/");
    xsdk_text_draw(270, 378, 1, kGray, "The demo will return to the dashboard shortly.");
    xsdk_text_draw(270, 452, 1, kGold, "UNOFFICIAL FAN PRANK DEMO");
    renderer.finish();
    sleep_100ns(2ull * kUnitsPerSecond);
}

} // namespace

int main()
{
    xsdk_log_write("GTA VI Fan Prank: XSDK title booting (unofficial demo)");
    NTSTATUS status = xsdk_gpu_open();
    if (!NT_SUCCESS(status)) {
        xsdk_log_write("GTA6 demo: GPU init failed 0x%08X", static_cast<unsigned>(status));
        return 1;
    }
    std::uint32_t width = 0, height = 0;
    status = xsdk_present_open(XSDK_DISPLAY_720P, 2, 1, &width, &height);
    if (!NT_SUCCESS(status)) {
        xsdk_log_write("GTA6 demo: display init failed 0x%08X", static_cast<unsigned>(status));
        xsdk_gpu_close();
        return 1;
    }
    status = xsdk_text_open();
    if (!NT_SUCCESS(status)) {
        xsdk_log_write("GTA6 demo: text init failed 0x%08X", static_cast<unsigned>(status));
        xsdk_present_close();
        xsdk_gpu_close();
        return 1;
    }

    XsdkRenderer renderer;
    if (!renderer.initialize(width, height)) {
        xsdk_log_write("GTA6 demo: renderer init failed");
        xsdk_text_close();
        xsdk_present_close();
        xsdk_gpu_close();
        return 1;
    }

    std::uint32_t previous_buttons = 0;
    show_loading(renderer, previous_buttons);
    SetupState setup{};
    if (run_setup(renderer, setup, previous_buttons) && run_main_menu(renderer, previous_buttons)) {
        if (!play_video(renderer, previous_buttons)) draw_no_frames(renderer);
    }

    renderer.shutdown();
    xsdk_text_close();
    xsdk_present_close();
    status = xsdk_gpu_close();
    if (!NT_SUCCESS(status)) xsdk_log_write("GTA6 demo: GPU close failed 0x%08X", static_cast<unsigned>(status));
    xsdk_log_write("GTA VI Fan Prank: returning to dashboard");
    return 0;
}
