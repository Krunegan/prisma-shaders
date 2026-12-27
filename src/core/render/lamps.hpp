// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
/*
	Which entities stand in the light of which lamps of the world grid, for
	the shadows they cast ([lamp_shadows] in pack.toml; lighting.cpp draws
	them). An entity is every draw at about the same place: a player with
	its armour and what it holds.
*/
#include "core/render/geometry.hpp"
#include "core/tracking/state.hpp"

#include <vector>

namespace prisma::lamps {

struct Shadow {
	std::vector<const geometry::Draw *> draws;
	Vec3 lamp;         // absolute, in nodes
	Vec3 center;       // of the entity
	float radius = 0;  // of a ball around it
	float weight = 0;  // 0..1: how much of it to show
};

// The `most` that show the most of this frame's entities, from `draws`
void choose(const std::vector<const geometry::Draw *> &draws, const GameState &state, size_t most, std::vector<Shadow> &out);

} // namespace prisma::lamps
