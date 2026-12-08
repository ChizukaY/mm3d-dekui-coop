// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Lockstep resync (coop_lockstep.h): at one game update both PCs stop; the host
// sends the pages of its game memory (the writable regions below 0x1F000000:
// data, heap, stack, linear heap) that differ from the joining PC's, which writes them.
//   host -> joining  'S' + u64 game update + regions + one hash per 4 KiB page
//   joining -> host  'N' + u64 game update + u32 count + u32 page numbers
//   host -> joining  'P' + u64 game update + zstd(u32 page number + 4 KiB, ...)
// Page numbers count the pages of the regions in order.
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "mm3d/coop/coop_lockstep.h"

namespace MM3D::Lockstep::Resync {

inline constexpr std::uint32_t PageSize = 0x1000;

struct Region {
    std::uint32_t base = 0, size = 0;
    bool operator==(const Region&) const = default;
};

// Whole pages of the game's address space (the caller keeps its private memory, linear
// heap and stack: not code, shared memory, I/O or VRAM).
inline bool Wanted(std::uint32_t base, std::uint32_t size) {
    return base >= 0x00100000 && base < 0x40000000 && size && size <= 0x40000000 - base && base % PageSize == 0 &&
           size % PageSize == 0;
}

inline std::size_t Pages(const std::vector<Region>& regions) {
    std::size_t n = 0;
    for (const auto& r : regions) n += r.size / PageSize;
    return n;
}
// The guest address of page number `page`.
inline std::optional<std::uint32_t> Address(const std::vector<Region>& regions, std::size_t page) {
    for (const auto& r : regions) {
        const std::size_t n = r.size / PageSize;
        if (page < n) return r.base + static_cast<std::uint32_t>(page) * PageSize;
        page -= n;
    }
    return std::nullopt;
}

struct Hashes {
    std::uint64_t update = 0;
    std::vector<Region> regions;
    std::vector<std::uint64_t> pages;
};
inline std::string Encode(const Hashes& h) {
    std::string s = "S";
    Wire::Put(s, h.update, 8);
    Wire::Put(s, h.regions.size(), 4);
    for (const auto& r : h.regions) {
        Wire::Put(s, r.base, 4);
        Wire::Put(s, r.size, 4);
    }
    s.reserve(s.size() + h.pages.size() * 8);
    for (const auto v : h.pages) Wire::Put(s, v, 8);
    return s;
}
inline std::optional<Hashes> DecodeHashes(std::string_view s) {
    if (s.size() < 13 || s[0] != 'S') return std::nullopt;
    Hashes h;
    h.update = Wire::Get(s, 1, 8);
    const std::size_t count = Wire::Get(s, 9, 4);
    if (count > 4096 || s.size() < 13 + count * 8) return std::nullopt;
    for (std::size_t i = 0; i < count; ++i) {
        const Region r{static_cast<std::uint32_t>(Wire::Get(s, 13 + i * 8, 4)),
                       static_cast<std::uint32_t>(Wire::Get(s, 17 + i * 8, 4))};
        if (!Wanted(r.base, r.size)) return std::nullopt;
        h.regions.push_back(r);
    }
    const std::size_t at = 13 + count * 8;
    if ((s.size() - at) != Pages(h.regions) * 8) return std::nullopt;
    h.pages.reserve(Pages(h.regions));
    for (std::size_t i = at; i < s.size(); i += 8) h.pages.push_back(Wire::Get(s, i, 8));
    return h;
}

// Joining PC: the pages to ask for (its own page hashes against the host's).
inline std::vector<std::uint32_t> Differing(const std::vector<std::uint64_t>& host, const std::vector<std::uint64_t>& mine) {
    std::vector<std::uint32_t> out;
    for (std::size_t i = 0; i < host.size(); ++i)
        if (i >= mine.size() || host[i] != mine[i]) out.push_back(static_cast<std::uint32_t>(i));
    return out;
}

inline std::string EncodeNeed(std::uint64_t update, const std::vector<std::uint32_t>& pages) {
    std::string s = "N";
    Wire::Put(s, update, 8);
    Wire::Put(s, pages.size(), 4);
    for (const auto p : pages) Wire::Put(s, p, 4);
    return s;
}
inline std::optional<std::pair<std::uint64_t, std::vector<std::uint32_t>>> DecodeNeed(std::string_view s) {
    if (s.size() < 13 || s[0] != 'N') return std::nullopt;
    const std::size_t count = Wire::Get(s, 9, 4);
    if (s.size() != 13 + count * 4) return std::nullopt;
    std::vector<std::uint32_t> pages;
    pages.reserve(count);
    for (std::size_t i = 0; i < count; ++i) pages.push_back(static_cast<std::uint32_t>(Wire::Get(s, 13 + i * 4, 4)));
    return std::pair{Wire::Get(s, 1, 8), std::move(pages)};
}

// 'P': the page data is compressed by the caller (zstd); here the raw layout.
inline std::string PagesRaw(const std::vector<std::uint32_t>& pages, std::span<const std::uint8_t> memory) {
    std::string s;
    s.reserve(pages.size() * (4 + PageSize));
    for (const auto p : pages) {
        if ((std::size_t(p) + 1) * PageSize > memory.size()) continue;
        Wire::Put(s, p, 4);
        s.append(reinterpret_cast<const char*>(memory.data()) + std::size_t(p) * PageSize, PageSize);
    }
    return s;
}
// Calls write(page number, 4 KiB) for each page; false when damaged.
template <class F> bool ForEachPage(std::string_view raw, F&& write) {
    if (raw.size() % (4 + PageSize)) return false;
    for (std::size_t at = 0; at < raw.size(); at += 4 + PageSize)
        write(static_cast<std::uint32_t>(Wire::Get(raw, at, 4)), raw.substr(at + 4, PageSize));
    return true;
}
inline std::string EncodePages(std::uint64_t update, std::string_view compressed) {
    std::string s = "P";
    Wire::Put(s, update, 8);
    s.append(compressed);
    return s;
}

} // namespace MM3D::Lockstep::Resync
