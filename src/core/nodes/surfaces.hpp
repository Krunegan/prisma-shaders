// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "core/nodes/nodes.hpp"

#include <string_view>
#include <utility>
#include <vector>

namespace prisma::nodes {

struct Clues {
	std::string_view name;
	std::string_view footstep, dug;
	const std::vector<std::pair<std::string_view, int>> &groups;
	int kind; // voxels::Kind
};

Surface guess_surface(const Clues &clues);

} // namespace prisma::nodes
