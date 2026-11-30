#include "core_installer.hpp"
#include "net/http.hpp"
#include "platform/log.hpp"
#include "scrapers/cache.hpp"

#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>

#include <yyjson.h>

namespace foyer::library {
namespace {

constexpr const char* kCoresDir = "/foyer/content/cores";

// Self-contained FIPS 180-4 SHA-256 so core integrity checks work identically
// on Switch (no OpenSSL/mbedtls header dependency) and host builds.
struct Sha256 {
    std::uint32_t state[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    std::uint64_t bitlen = 0;
    std::uint8_t  buf[64]{};
    std::size_t   buflen = 0;

    static constexpr std::uint32_t k[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u,
    };

    static std::uint32_t rotr(std::uint32_t x, unsigned n) {
        return (x >> n) | (x << (32u - n));
    }

    void transform(const std::uint8_t block[64]) {
        std::uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = ((std::uint32_t)block[i*4] << 24)
                 | ((std::uint32_t)block[i*4 + 1] << 16)
                 | ((std::uint32_t)block[i*4 + 2] << 8)
                 | ((std::uint32_t)block[i*4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            std::uint32_t s0 = rotr(w[i-15], 7) ^ rotr(w[i-15], 18) ^ (w[i-15] >> 3);
            std::uint32_t s1 = rotr(w[i-2], 17) ^ rotr(w[i-2], 19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        std::uint32_t a=state[0], b=state[1], c=state[2], d=state[3];
        std::uint32_t e=state[4], f=state[5], g=state[6], h=state[7];
        for (int i = 0; i < 64; ++i) {
            std::uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            std::uint32_t ch = (e & f) ^ ((~e) & g);
            std::uint32_t temp1 = h + S1 + ch + k[i] + w[i];
            std::uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            std::uint32_t temp2 = S0 + maj;
            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        state[0] += a; state[1] += b; state[2] += c; state[3] += d;
        state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    }

    void update(const std::uint8_t* data, std::size_t len) {
        for (std::size_t i = 0; i < len; ++i) {
            buf[buflen++] = data[i];
            if (buflen == 64) {
                transform(buf);
                bitlen += 512;
                buflen = 0;
            }
        }
    }

    std::string final_hex() {
        bitlen += buflen * 8;
        buf[buflen++] = 0x80;
        if (buflen > 56) {
            while (buflen < 64) buf[buflen++] = 0;
            transform(buf);
            buflen = 0;
        }
        while (buflen < 56) buf[buflen++] = 0;
        for (int i = 7; i >= 0; --i) {
            buf[buflen++] = (std::uint8_t)((bitlen >> (i * 8)) & 0xffu);
        }
        transform(buf);
        char hex[65];
        for (int i = 0; i < 8; ++i) {
            std::snprintf(hex + i * 8, 9, "%08x", state[i]);
        }
        hex[64] = '\0';
        return std::string(hex);
    }
};

std::string sha256_file(const std::string& path) {
    auto* f = std::fopen(path.c_str(), "rb");
    if (!f) return {};
    Sha256 h;
    std::array<std::uint8_t, 16384> chunk;
    for (;;) {
        const auto n = std::fread(chunk.data(), 1, chunk.size(), f);
        if (n > 0) h.update(chunk.data(), n);
        if (n < chunk.size()) break;
    }
    const bool err = std::ferror(f) != 0;
    std::fclose(f);
    return err ? std::string{} : h.final_hex();
}

bool hex_equals_ci(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower((unsigned char)a[i]) != std::tolower((unsigned char)b[i]))
            return false;
    }
    return true;
}

void set_field(std::string& dst, yyjson_val* obj, const char* key) {
    auto* v = yyjson_obj_get(obj, key);
    if (v && yyjson_is_str(v)) dst = yyjson_get_str(v);
}

std::size_t file_size(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) return 0;
    return (std::size_t)st.st_size;
}

void write_version_sidecar(const std::string& nro_path,
                           const std::string& version) {
    if (version.empty()) return;
    const std::string side = nro_path + ".version";
    if (auto* f = std::fopen(side.c_str(), "wb")) {
        std::fwrite(version.data(), 1, version.size(), f);
        std::fclose(f);
    }
}

} // namespace

std::string installed_core_version(std::string_view core_nro) {
    const std::string side = std::string{kCoresDir} + "/"
                           + std::string{core_nro} + ".version";
    auto* f = std::fopen(side.c_str(), "rb");
    if (!f) return {};
    char buf[64];
    auto n = std::fread(buf, 1, sizeof(buf), f);
    std::fclose(f);
    while (n > 0 && (buf[n-1] == '\n' || buf[n-1] == '\r' || buf[n-1] == ' '))
        n--;
    return std::string(buf, n);
}

CoreManifest fetch_manifest(const std::string& url) {
    CoreManifest m;
    auto resp = foyer::net::get(url);
    if (resp.code < 200 || resp.code >= 300 || resp.body.empty()) {
        foyer::log::write("[core_install] manifest fetch failed: code=%ld\n", resp.code);
        return m;
    }

    auto* doc = yyjson_read(resp.body.data(), resp.body.size(), 0);
    if (!doc) {
        foyer::log::write("[core_install] manifest is not valid JSON\n");
        return m;
    }
    auto* root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        return m;
    }

    set_field(m.version, root, "version");

    auto* arr = yyjson_obj_get(root, "cores");
    if (arr && yyjson_is_arr(arr)) {
        std::size_t i, max; yyjson_val* item;
        yyjson_arr_foreach(arr, i, max, item) {
            if (!yyjson_is_obj(item)) continue;
            CoreManifestEntry e;
            set_field(e.name,    item, "name");
            set_field(e.version, item, "version");
            set_field(e.nro,     item, "nro");
            set_field(e.sha256,  item, "sha256");
            set_field(e.url,     item, "url");
            if (auto* sv = yyjson_obj_get(item, "size"); sv && yyjson_is_int(sv))
                e.size = (std::size_t)yyjson_get_int(sv);
            if (e.name.empty() || e.url.empty() || e.nro.empty()) continue;
            m.cores.push_back(std::move(e));
        }
    }
    yyjson_doc_free(doc);
    return m;
}

InstallTotals install_cores(const CoreManifest& manifest,
                            std::function<void(const InstallProgress&)> progress,
                            bool force,
                            foyer::net::CancelHook cancel) {
    InstallTotals out;
    foyer::scrapers::ensure_parent_dir(std::string{kCoresDir} + "/.placeholder");

    int idx = 0;
    for (const auto& c : manifest.cores) {
        if (cancel && cancel()) break;
        idx++;
        InstallProgress p;
        p.index = idx;
        p.total = (int)manifest.cores.size();
        p.name  = c.name;

        // Surface the per-core name BEFORE the skip-or-download decision
        // so the UI can update its banner ("Installing fceumm..." etc.)
        // for every core walked, even ones that end up skipped. Without
        // this the banner stays frozen on the click-time text.
        p.action = InstallAction::Started;
        if (progress) progress(p);

        const std::string dest = std::string{kCoresDir} + "/" + c.nro;
        const auto have = file_size(dest);
        const bool was_present = (have > 0);

        // Skip when the installed version sidecar matches the manifest's
        // version exactly. Sidecar is the source of truth — size compare
        // is a fragile proxy (recompiles with no functional change can
        // shift bytes; genuine fixes can preserve them). `force` bypasses
        // the skip — used by the explicit "Re-install" action.
        if (was_present && !force) {
            const auto installed = installed_core_version(c.nro);
            if (!installed.empty() && installed == c.version) {
                p.action = InstallAction::Skipped;
                out.skipped++;
                if (progress) progress(p);
                continue;
            }
        }

        const std::string tmp = dest + ".tmp";
        foyer::log::write("[core_install] %s: GET %s -> %s\n",
            c.name.c_str(), c.url.c_str(), tmp.c_str());
        bool ok = foyer::net::get_to_file(c.url, tmp, {}, cancel);
        if (ok && c.size > 0) {
            const auto got_sz = file_size(tmp);
            if (got_sz != c.size) {
                foyer::log::write(
                    "[core_install] %s: size mismatch (got=%zu expected=%zu)\n",
                    c.name.c_str(), got_sz, c.size);
                ok = false;
            }
        }
        if (ok && !c.sha256.empty()) {
            const auto got_sum = sha256_file(tmp);
            if (!hex_equals_ci(got_sum, c.sha256)) {
                foyer::log::write(
                    "[core_install] %s: sha256 mismatch (got=%s expected=%s)\n",
                    c.name.c_str(), got_sum.c_str(), c.sha256.c_str());
                ok = false;
            }
        }
        if (ok && std::rename(tmp.c_str(), dest.c_str()) != 0) {
            foyer::log::write("[core_install] %s: atomic rename failed\n",
                c.name.c_str());
            ok = false;
        }
        if (!ok) {
            std::remove(tmp.c_str());
            p.action = InstallAction::Failed;
            out.failed++;
            foyer::log::write("[core_install] %s: download/verify FAILED (url=%s)\n",
                c.name.c_str(), c.url.c_str());
        } else {
            write_version_sidecar(dest, c.version);
            p.action = was_present ? InstallAction::Updated : InstallAction::Installed;
            (was_present ? out.updated : out.installed)++;
            foyer::log::write("[core_install] %s %s v%s (%zu bytes)\n",
                was_present ? "updated" : "installed",
                c.nro.c_str(), c.version.c_str(), file_size(dest));
        }

        if (progress) progress(p);
    }
    return out;
}

} // namespace foyer::library
