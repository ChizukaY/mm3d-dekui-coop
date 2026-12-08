// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Animated partner in every form: which skeleton is the local Player's?
//
// Human Link's skeleton is known by its bone names (LinkPoseCapture), the
// Deku, Goron and Zora ones are not. While human, the link between the Player
// actor and the skeleton instance seen by the pose hook is looked for:
//   Inside   the instance lies inside the Player actor;
//   Pointer  the Player actor holds a pointer to it;
//   Indirect the Player actor points to a block that holds a pointer to it;
//   Back     the instance holds a pointer to the Player actor.
// That link does not depend on the form, so afterwards the Player's skeleton is
// known in any form and its pose is shared too. The search is logged.
#include <cstdint>
#include <optional>
#include <string>
#include <fmt/format.h>
#include "common/logging/log.h"
#include "mm3d/coop/coop_probe.h"
#include "mm3d/link_pose_capture.h"

namespace MM3D::Coop {
class PlayerSkeleton {
public:
    static constexpr U32 Span = 0x12000;        // the Player actor (flags1 at +0x11DB0)
    static constexpr U32 BlockSpan = 0x100;     // Indirect: words looked at in a pointed block
    static constexpr U32 BackSpan = 0x400;      // Back: words looked at in the instance
    static constexpr unsigned ScanEvery = 30;   // a search a second at most
    static constexpr unsigned Confirmations = 2, GiveUp = 120;

    enum class Kind { Inside, Pointer, Indirect, Back };
    struct Place {
        Kind kind = Kind::Pointer;
        U32 offset = 0, inner = 0; // Indirect: Player+offset -> block, block+inner -> instance
        bool operator==(const Place&) const = default;
    };

    template <class M> static std::optional<Place> Find(M& m, U32 player, U32 instance) {
        if (!instance) return {};
        if (instance >= player && instance - player < Span) return Place{Kind::Inside, instance - player};
        for (U32 offset = 0; offset < Span; offset += 4)
            if (m.Read(player + offset) == std::optional<U32>(instance)) return Place{Kind::Pointer, offset};
        for (U32 offset = 0; offset < BackSpan; offset += 4)
            if (m.Read(instance + offset) == std::optional<U32>(player)) return Place{Kind::Back, offset};
        for (U32 offset = 0; offset < Span; offset += 4) {
            const U32 block = m.Read(player + offset).value_or(0);
            if (!GuestPointer(block, BlockSpan) || (block >= player && block - player < Span)) continue;
            for (U32 inner = 0; inner < BlockSpan; inner += 4)
                if (m.Read(block + inner) == std::optional<U32>(instance)) return Place{Kind::Indirect, offset, inner};
        }
        return {};
    }

    // The instance named by the place (Inside, Pointer, Indirect); 0 for Back.
    template <class M> static U32 Instance(M& m, U32 player, const Place& place) {
        U32 value = 0;
        switch (place.kind) {
        case Kind::Inside: return player + place.offset;
        case Kind::Pointer: value = m.Read(player + place.offset).value_or(0); break;
        case Kind::Indirect: {
            const U32 block = m.Read(player + place.offset).value_or(0);
            if (GuestPointer(block, BlockSpan)) value = m.Read(block + place.inner).value_or(0);
            break;
        }
        case Kind::Back: return 0;
        }
        return GuestPointer(value, 0x28) ? value : 0;
    }

    // Once per game update (emulator thread).
    template <class M> U32 Tick(M& m, const PlayerState& local, bool share) {
        ++ticks;
        U32 instance = 0, actor = 0;
        const auto game = local.in_game && share ? PlayContext(m) : std::nullopt;
        const auto player = game ? PlayerActor(m, *game) : std::nullopt;
        if (player) {
            actor = *player;
            if (!found && local.form == 4 && ticks >= next_scan && attempts < GiveUp) {
                next_scan = ticks + ScanEvery;
                Learn(m, *player);
            }
            if (found) instance = Instance(m, *player, *found);
        }
        LinkPoseCapture::player_instance = instance;
        LinkPoseCapture::player_actor = found && found->kind == Kind::Back ? actor : 0;
        LinkPoseCapture::player_back_offset = found && found->kind == Kind::Back ? found->offset : 0;
        return instance;
    }

    std::optional<Place> Found() const { return found; }

private:
    static const char* Name(Kind kind) {
        switch (kind) {
        case Kind::Inside: return "inside the actor";
        case Kind::Pointer: return "pointer";
        case Kind::Indirect: return "pointer to a pointer";
        default: return "back pointer";
        }
    }

    template <class M> void Learn(M& m, U32 player) {
        ++attempts;
        std::optional<Place> place;
        std::string seen_instances;
        for (const auto& slot : LinkPoseCapture::human_instances) {
            const U32 instance = slot.load();
            if (!instance) continue;
            seen_instances += fmt::format(" {:08X}", instance);
            if ((place = Find(m, player, instance))) break;
        }
        if (!place) {
            if (attempts == 10 || attempts == GiveUp)
                LOG_INFO(Core_ARM11, "Co-op partner display: Link's skeleton not linked to the Player actor {:08X} "
                                     "(instances{}){}",
                         player, seen_instances.empty() ? " none" : seen_instances,
                         attempts == GiveUp ? ", other forms keep the statue" : ", still looking");
            candidate.reset();
            return;
        }
        if (candidate != place) {
            candidate = place;
            seen = 1;
            return;
        }
        if (++seen < Confirmations) return;
        found = place;
        LOG_INFO(Core_ARM11, "Co-op partner display: Link's skeleton found ({} at Player+{:#x}{}), "
                             "the partner is animated in every form",
                 Name(place->kind), place->offset,
                 place->kind == Kind::Indirect ? fmt::format(" then +{:#x}", place->inner) : std::string{});
    }

    unsigned ticks = 0, next_scan = 0, seen = 0, attempts = 0;
    std::optional<Place> candidate, found;
};
} // namespace MM3D::Coop
