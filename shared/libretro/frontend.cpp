#include "frontend.hpp"
#include "core_options.hpp"
#include "platform/log.hpp"
#include "video_hw.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sys/stat.h>

// libretro core symbols. Declared `extern` because the core is statically
// linked into the same binary as the frontend.
extern "C" {
    void retro_init(void);
    void retro_deinit(void);
    void retro_set_environment(retro_environment_t);
    void retro_set_video_refresh(retro_video_refresh_t);
    void retro_set_audio_sample(retro_audio_sample_t);
    void retro_set_audio_sample_batch(retro_audio_sample_batch_t);
    void retro_set_input_poll(retro_input_poll_t);
    void retro_set_input_state(retro_input_state_t);
    void retro_get_system_info(struct retro_system_info*);
    void retro_get_system_av_info(struct retro_system_av_info*);
    void retro_set_controller_port_device(unsigned, unsigned);
    void retro_reset(void);
    void retro_run(void);
    bool retro_load_game(const struct retro_game_info*);
    void retro_unload_game(void);
    unsigned retro_get_region(void);
    unsigned retro_api_version(void);
    void* retro_get_memory_data(unsigned id);
    size_t retro_get_memory_size(unsigned id);
}

namespace foyer::libretro {

// Forward decls so the env_cb dispatcher can reference log_cb before its
// definition further down.
bool        env_cb(unsigned, void*);
void        video_refresh_cb(const void*, unsigned, unsigned, std::size_t);
void        audio_sample_cb(std::int16_t, std::int16_t);
std::size_t audio_sample_batch_cb(const std::int16_t*, std::size_t);
void        input_poll_cb();
std::int16_t input_state_cb(unsigned, unsigned, unsigned, unsigned);
void        log_cb(retro_log_level, const char*, ...);

// ---------------------------------------------------------------------------
// Static callback dispatch — these are the function pointers we register on
// the core. Each one looks up the singleton and forwards.
// ---------------------------------------------------------------------------

bool env_cb(unsigned cmd, void* data) {
    auto& fe = Frontend::instance();
    switch (cmd) {
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: {
            const auto fmt = *static_cast<retro_pixel_format*>(data);
            // Accept the three standard formats. fceumm asks for XRGB8888.
            if (fmt != RETRO_PIXEL_FORMAT_0RGB1555 &&
                fmt != RETRO_PIXEL_FORMAT_XRGB8888 &&
                fmt != RETRO_PIXEL_FORMAT_RGB565) {
                return false;
            }
            const_cast<retro_pixel_format&>(fe.m_pixel_format) = fmt;
            return true;
        }
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE: {
            auto* iface = static_cast<retro_log_callback*>(data);
            iface->log = log_cb;
            return true;
        }
        case RETRO_ENVIRONMENT_GET_CAN_DUPE: {
            *static_cast<bool*>(data) = true;
            return true;
        }
        case RETRO_ENVIRONMENT_GET_VARIABLE: {
            auto* var = static_cast<retro_variable*>(data);
            var->value = CoreOptions::instance().get(var->key);
            return var->value != nullptr;
        }
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: {
            *static_cast<bool*>(data) = CoreOptions::instance().consume_dirty();
            return true;
        }
        case RETRO_ENVIRONMENT_SET_VARIABLES: {
            CoreOptions::instance().ingest_legacy(
                static_cast<const retro_variable*>(data));
            return true;
        }
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS: {
            CoreOptions::instance().ingest_v1(
                static_cast<const retro_core_option_definition*>(data));
            return true;
        }
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL: {
            // Use the english (default) definitions; ignore the intl table.
            auto* intl = static_cast<const retro_core_options_intl*>(data);
            if (intl) CoreOptions::instance().ingest_v1(intl->us);
            return true;
        }
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2: {
            CoreOptions::instance().ingest_v2(
                static_cast<const retro_core_options_v2*>(data));
            return true;
        }
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL: {
            auto* intl = static_cast<const retro_core_options_v2_intl*>(data);
            if (intl) CoreOptions::instance().ingest_v2(intl->us);
            return true;
        }
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
            // We don't honour visibility hints yet — show every option.
            return true;
        case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
            return true;
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY: {
            // BIOS/firmware/system files for the core. Path can be
            // overridden per-core via set_system_directory() — PPSSPP
            // for instance points it at /foyer/system/ppsspp/ where
            // its assets/fonts get seeded on first boot.
            *static_cast<const char**>(data) =
                Frontend::instance().system_directory().c_str();
            return true;
        }
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: {
            static const char* path = "/foyer/saves";
            *static_cast<const char**>(data) = path;
            return true;
        }
        case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
            return true;
        case RETRO_ENVIRONMENT_SET_GEOMETRY: {
            if (!data) return false;
            fe.m_av_info.geometry = *static_cast<const retro_game_geometry*>(data);
            if (fe.m_av_info_sink) fe.m_av_info_sink(fe.m_av_info);
            return true;
        }
        case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO: {
            if (!data) return false;
            fe.m_av_info = *static_cast<const retro_system_av_info*>(data);
            foyer::log::write("[av] updated: base=%ux%u sample=%g fps=%g\n",
                fe.m_av_info.geometry.base_width,
                fe.m_av_info.geometry.base_height,
                fe.m_av_info.timing.sample_rate,
                fe.m_av_info.timing.fps);
            if (fe.m_av_info_sink) fe.m_av_info_sink(fe.m_av_info);
            return true;
        }
        case RETRO_ENVIRONMENT_SET_HW_RENDER: {
            // Core wants a GL/Vulkan context. HwContext::request rejects
            // anything other than GLES2/3 (the only thing Switch's
            // EGL/Mesa portlibs give us). On rejection the core typically
            // falls back to its software renderer.
            auto* cb = static_cast<retro_hw_render_callback*>(data);
            return HwContext::instance().request(cb);
        }
        case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER: {
            // Tell the core we'd prefer GLES3 if it has a choice.
            *static_cast<unsigned*>(data) = RETRO_HW_CONTEXT_OPENGLES3;
            return true;
        }
        default:
            return false;
    }
}

void video_refresh_cb(const void* data, unsigned w, unsigned h, std::size_t pitch) {
    auto& fe = Frontend::instance();
    if (!fe.m_video_sink || !data) return;
    // RETRO_HW_FRAME_BUFFER_VALID = (void*)-1 is a sentinel the core
    // passes when it rendered to our HW FBO instead of a CPU buffer.
    // HwContext::end_frame() (called from Frontend::run_frame after
    // retro_run returns) glReadPixels()'s the FBO and pushes a real
    // CPU frame through; ignoring the sentinel here just suppresses
    // the duplicate signal — the alternative is dereferencing
    // (void*)-1 as a pixel pointer, which is the data abort the
    // PPSSPP GLES2 build hit on the first frame.
    if (data == reinterpret_cast<const void*>(static_cast<std::intptr_t>(-1))) return;
    Frontend::VideoFrame frame{ data, w, h, pitch, fe.m_pixel_format };
    fe.m_video_sink(frame);
}

void audio_sample_cb(std::int16_t l, std::int16_t r) {
    auto& fe = Frontend::instance();
    if (!fe.m_audio_sink) return;
    const std::int16_t pair[2] = { l, r };
    Frontend::AudioFrame frame{ pair, 1 };
    fe.m_audio_sink(frame);
}

std::size_t audio_sample_batch_cb(const std::int16_t* data, std::size_t frames) {
    auto& fe = Frontend::instance();
    if (!fe.m_audio_sink) return frames;
    Frontend::AudioFrame frame{ data, frames };
    fe.m_audio_sink(frame);
    return frames;
}

void input_poll_cb() {
    // Polling already happened on the platform side before run_frame() was
    // called; this is a no-op so the core can call it freely.
}

std::int16_t input_state_cb(unsigned port, unsigned device, unsigned index, unsigned id) {
    auto& fe = Frontend::instance();
    if (port != 0) return 0;
    if (device == RETRO_DEVICE_JOYPAD) {
        if (id < 16) {
            return (fe.m_input.buttons >> id) & 1u;
        }
    } else if (device == RETRO_DEVICE_ANALOG) {
        // libretro spec: index 0 = LEFT stick, index 1 = RIGHT stick;
        // id 0 = X axis, id 1 = Y axis.
        if (index < 2 && id < 2) {
            return fe.m_input.axes[index * 2 + id];
        }
    }
    return 0;
}

void log_cb(retro_log_level level, const char* fmt, ...) {
    char buf[1024];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    auto& fe = Frontend::instance();
    if (fe.m_log_sink) {
        fe.m_log_sink(level, buf);
    } else {
        foyer::log::write("[core] %s", buf);
    }
}

// ---------------------------------------------------------------------------
// Frontend implementation
// ---------------------------------------------------------------------------

Frontend& Frontend::instance() {
    static Frontend g;
    return g;
}

bool Frontend::init() {
    if (m_initialised) return true;

    // CoreOptions needs the core name before SET_VARIABLES fires so the
    // overrides JSONC at /foyer/config/cores/<name>.jsonc resolves.
#if defined(FOYER_CORE_NAME)
#  define FOYER_STR2(x) #x
#  define FOYER_STR(x)  FOYER_STR2(x)
    CoreOptions::instance().set_core_name(FOYER_STR(FOYER_CORE_NAME));
#  undef FOYER_STR
#  undef FOYER_STR2
#endif

    // Per libretro spec, retro_set_environment is the ONLY callback
    // that must run before retro_init — cores often dispatch env_cb
    // from inside their init to read system_directory / log handles
    // / hw_render setup. The rest of the retro_set_* callbacks come
    // AFTER retro_init: most cores just stash the function pointer
    // either way, but strict cores (mesen calls
    // _console->GetVideoRenderer() inside retro_set_video_refresh —
    // and _console only exists after retro_init has run) crash hard
    // when they're set too early. atmosphère report 01778050927
    // caught exactly this on the v0.2.29 mesen build: PC inside
    // shared_ptr_base.h:1529 from a null-control-block copy out of
    // _videoRenderer.
    retro_set_environment(env_cb);
    retro_init();
    retro_set_video_refresh(video_refresh_cb);
    retro_set_audio_sample(audio_sample_cb);
    retro_set_audio_sample_batch(audio_sample_batch_cb);
    retro_set_input_poll(input_poll_cb);
    retro_set_input_state(input_state_cb);

    retro_system_info info{};
    retro_get_system_info(&info);
    if (info.library_name)     m_sys.library_name     = info.library_name;
    if (info.library_version)  m_sys.library_version  = info.library_version;
    if (info.valid_extensions) m_sys.valid_extensions = info.valid_extensions;
    m_sys.need_fullpath = info.need_fullpath;
    m_sys.block_extract = info.block_extract;

    foyer::log::write("[core] %s %s (api %u, fullpath=%d)\n",
        m_sys.library_name.c_str(),
        m_sys.library_version.c_str(),
        retro_api_version(),
        (int)m_sys.need_fullpath);

    // NOTE: don't call retro_set_controller_port_device() here. Some cores
    // (fceumm) deref internal state that only exists after retro_load_game(),
    // so doing it pre-load null-derefs. Cores default port 0 to JOYPAD; the
    // pause overlay will let the user override later.

    m_initialised = true;
    return true;
}

void Frontend::shutdown() {
    if (m_game_loaded) unload_game();
    if (m_initialised) retro_deinit();
    m_initialised = false;
}

bool Frontend::load_game(const std::string& rom_path) {
    if (!m_initialised) return false;
    if (m_game_loaded) unload_game();

    // Stamp the rom path BEFORE retro_load_game so any SET_VARIABLES
    // ingested during load already see the per-rom override layer.
    CoreOptions::instance().set_rom_path(rom_path);

    retro_game_info gi{};
    gi.path = rom_path.c_str();

    if (!m_sys.need_fullpath) {
        // Slurp into RAM; the core wants the data buffer.
        std::ifstream in{rom_path, std::ios::binary};
        if (!in) {
            foyer::log::write("[load] open failed: %s\n", rom_path.c_str());
            return false;
        }
        in.seekg(0, std::ios::end);
        const auto size = (std::size_t)in.tellg();
        in.seekg(0, std::ios::beg);
        m_rom_buffer.assign(size, 0);
        if (!in.read(reinterpret_cast<char*>(m_rom_buffer.data()), (std::streamsize)size)) {
            foyer::log::write("[load] read failed: %s\n", rom_path.c_str());
            return false;
        }
        gi.data = m_rom_buffer.data();
        gi.size = m_rom_buffer.size();
    }

    if (!retro_load_game(&gi)) {
        foyer::log::write("[load] retro_load_game refused %s\n", rom_path.c_str());
        m_rom_buffer.clear();
        m_rom_buffer.shrink_to_fit();
        return false;
    }

    retro_get_system_av_info(&m_av_info);
    foyer::log::write("[av] base=%ux%u max=%ux%u sample=%g fps=%g\n",
        m_av_info.geometry.base_width,
        m_av_info.geometry.base_height,
        m_av_info.geometry.max_width,
        m_av_info.geometry.max_height,
        m_av_info.timing.sample_rate,
        m_av_info.timing.fps);

    // If the core asked for a HW context during retro_set_environment,
    // create it now (av_info gives us the framebuffer size we need)
    // and fire context_reset so the core can upload shaders / textures.
    if (HwContext::instance().active()) {
        const unsigned w = m_av_info.geometry.max_width
                         ? m_av_info.geometry.max_width
                         : m_av_info.geometry.base_width;
        const unsigned h = m_av_info.geometry.max_height
                         ? m_av_info.geometry.max_height
                         : m_av_info.geometry.base_height;
        if (!HwContext::instance().ensure_context(w, h)) {
            foyer::log::write("[hw_render] context init failed — core may fall back to software\n");
        }
    }

    m_game_loaded        = true;
    m_rom_path           = rom_path;
    m_sram_flush_counter = 0;

    // Restore battery-backed RAM if a previous run wrote one. Cores
    // map their SRAM region after retro_load_game returns, which is
    // why this lives down here rather than alongside set_rom_path.
    load_sram_for(rom_path);
    return true;
}

void Frontend::flush_sram() {
    if (!m_rom_path.empty()) {
        save_sram_for(m_rom_path, true);
    }
}

void Frontend::unload_game() {
    if (!m_game_loaded) return;
    // Capture SRAM before retro_unload_game tears down the memory
    // map. After unload retro_get_memory_data returns nullptr.
    if (!m_rom_path.empty()) {
        save_sram_for(m_rom_path, true);
    }
    if (HwContext::instance().active()) {
        HwContext::instance().shutdown();
    }
    retro_unload_game();
    m_rom_buffer.clear();
    m_rom_buffer.shrink_to_fit();
    m_rom_path.clear();
    m_has_sram_hash = false;
    m_last_sram_hash = 0;
    m_game_loaded = false;
}

namespace {

std::uint64_t fnv1a_64(const void* data, std::size_t len) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    std::uint64_t h = 14695981039346656037ULL;
    for (std::size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

std::string rom_stem_of(const std::string& rom_path) {
    auto slash = rom_path.find_last_of('/');
    auto start = (slash == std::string::npos) ? 0 : slash + 1;
    auto dot   = rom_path.find_last_of('.');
    auto end   = (dot != std::string::npos && dot > start) ? dot
                                                           : rom_path.size();
    return rom_path.substr(start, end - start);
}

std::string legacy_sram_path_for(const std::string& rom_path) {
    return std::string{"/foyer/saves/"} + rom_stem_of(rom_path) + ".srm";
}

// /foyer/saves/<system>/<rom_basename>.srm when system_folder is known,
// preventing cross-system collisions (e.g. gb/Tetris.gb vs nes/Tetris.nes).
std::string sram_path_for(const std::string& rom_path,
                          const std::string& system_folder) {
    if (!system_folder.empty()) {
        return std::string{"/foyer/saves/"} + system_folder + "/"
             + rom_stem_of(rom_path) + ".srm";
    }
    return legacy_sram_path_for(rom_path);
}

} // namespace

void Frontend::load_sram_for(const std::string& rom_path) {
    void* mem = retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    const size_t sz = retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    foyer::log::write(
        "[sram] load_sram_for rom=%s mem=%p size=%zu\n",
        rom_path.c_str(), mem, sz);
    if (!mem || sz == 0) {
        foyer::log::write("[sram] core has no SAVE_RAM region — skip load\n");
        return;
    }

    auto path = sram_path_for(rom_path, m_system_folder);
    std::ifstream in{path, std::ios::binary};
    if (!in && !m_system_folder.empty()) {
        // Seamless fallback for saves written before per-system namespacing.
        const auto legacy = legacy_sram_path_for(rom_path);
        in.open(legacy, std::ios::binary);
        if (in) {
            foyer::log::write("[sram] migrating legacy save %s -> %s\n",
                legacy.c_str(), path.c_str());
            path = legacy;
        }
    }
    if (!in) {
        foyer::log::write("[sram] no .srm yet (first launch / never saved)\n");
        m_last_sram_hash = fnv1a_64(mem, sz);
        m_has_sram_hash  = true;
        return;
    }
    foyer::log::write("[sram] reading from %s\n", path.c_str());
    in.seekg(0, std::ios::end);
    const auto file_sz = (std::size_t)in.tellg();
    in.seekg(0, std::ios::beg);
    if (file_sz != sz) {
        foyer::log::write(
            "[sram] size mismatch (file=%zu core=%zu) — skipping load\n",
            file_sz, sz);
        return;
    }
    in.read(reinterpret_cast<char*>(mem), (std::streamsize)sz);
    m_last_sram_hash = fnv1a_64(mem, sz);
    m_has_sram_hash  = true;
    foyer::log::write("[sram] loaded %zu bytes from %s\n", sz, path.c_str());
}

void Frontend::save_sram_for(const std::string& rom_path, bool force) {
    void* mem = retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
    const size_t sz = retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
    if (!mem || sz == 0) {
        return;
    }

    const std::uint64_t hash = fnv1a_64(mem, sz);
    if (!force && m_has_sram_hash && hash == m_last_sram_hash) {
        return;
    }

    if (::mkdir("/foyer", 0755) != 0 && errno != EEXIST) {
        foyer::log::write(
            "[sram] mkdir /foyer failed errno=%d\n", errno);
    }
    if (::mkdir("/foyer/saves", 0755) != 0 && errno != EEXIST) {
        foyer::log::write(
            "[sram] mkdir /foyer/saves failed errno=%d\n", errno);
    }
    if (!m_system_folder.empty()) {
        const std::string sys_dir = std::string{"/foyer/saves/"} + m_system_folder;
        if (::mkdir(sys_dir.c_str(), 0755) != 0 && errno != EEXIST) {
            foyer::log::write(
                "[sram] mkdir %s failed errno=%d\n", sys_dir.c_str(), errno);
        }
    }

    const auto path = sram_path_for(rom_path, m_system_folder);
    const auto tmp  = path + ".tmp";
    std::ofstream out{tmp, std::ios::binary | std::ios::trunc};
    if (!out) {
        foyer::log::write(
            "[sram] open(%s) for write failed errno=%d\n",
            tmp.c_str(), errno);
        return;
    }
    out.write(reinterpret_cast<const char*>(mem), (std::streamsize)sz);
    out.flush();
    if (!out) {
        foyer::log::write(
            "[sram] write to %s failed (errno=%d)\n", tmp.c_str(), errno);
        out.close();
        std::remove(tmp.c_str());
        return;
    }
    out.close();
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        foyer::log::write(
            "[sram] rename(%s -> %s) failed errno=%d\n",
            tmp.c_str(), path.c_str(), errno);
        std::remove(tmp.c_str());
        return;
    }
    m_last_sram_hash = hash;
    m_has_sram_hash  = true;
    foyer::log::write("[sram] saved %zu bytes to %s\n", sz, path.c_str());
}

void Frontend::run_frame() {
    if (!m_game_loaded) return;
    auto& hw = HwContext::instance();
    if (hw.active()) {
        hw.begin_frame();
        retro_run();
        hw.end_frame();
    } else {
        retro_run();
    }

    // Periodic SRAM flush (dirty-checked via hash) so a hard power-off or
    // atmosphère crash doesn't lose progress without wearing the SD card
    // when SRAM hasn't changed. ~every 30s at 60fps.
    if (++m_sram_flush_counter >= 1800 && !m_rom_path.empty()) {
        m_sram_flush_counter = 0;
        save_sram_for(m_rom_path, false);
    }
}

} // namespace foyer::libretro
