// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/nodes/surfaces.hpp"
#include "core/render/voxels.hpp"

#include <algorithm>
#include <cctype>
#include <string>

namespace prisma::nodes {

// Whole words: "ice" is in "packed_ice", not in "slice". "*wood" is in "junglewood" too.
static bool has(std::string_view text, std::string_view word)
{
	const bool ending = word.starts_with('*');
	if (ending)
		word.remove_prefix(1);
	auto letter = [](char c) { return std::isalpha((unsigned char)c) != 0; };
	for (size_t at = text.find(word); at != std::string_view::npos; at = text.find(word, at + 1)) {
		const size_t end = at + word.size();
		if ((ending || at == 0 || !letter(text[at - 1])) && (end == text.size() || !letter(text[end])))
			return true;
	}
	return false;
}

struct Word {
	const char *word;
	Surface surface;
};

template <size_t N> static Surface find(std::string_view text, const Word (&words)[N])
{
	for (const Word &w : words)
		if (has(text, w.word))
			return w.surface;
	return SURFACE_UNKNOWN;
}

Surface guess_surface(const Clues &c)
{
	auto group = [&](std::string_view name) {
		return std::any_of(c.groups.begin(), c.groups.end(), [&](const auto &g) { return g.first == name && g.second != 0; });
	};
	if (c.kind == voxels::KIND_EMPTY)
		return SURFACE_UNKNOWN;
	std::string_view name = c.name;
	if (size_t colon = name.find(':'); colon != std::string_view::npos)
		name.remove_prefix(colon + 1);

	if (c.kind == voxels::KIND_LIQUID)
		return group("lava") || has(name, "lava") || has(name, "magma") ? SURFACE_LAVA : SURFACE_WATER;
	if (c.kind == voxels::KIND_LEAVES && (group("leaves") || has(name, "leaves") || has(name, "*needles")))
		return SURFACE_FOLIAGE;

	const bool ore = has(name, "ore") || has(name, "with") || has(name, "in");
	const Word first[] = {
		{"ice", SURFACE_ICE}, {"wool", SURFACE_CLOTH}, {"carpet", SURFACE_CLOTH}, {"concrete", SURFACE_STONE},
		{"terracotta", SURFACE_STONE}, {"glass", SURFACE_GLASS}, {"pane", SURFACE_GLASS},
		{"coral", c.kind == voxels::KIND_SOLID ? SURFACE_STONE : SURFACE_FOLIAGE}, {"dried_kelp", SURFACE_FOLIAGE},
		{"hay", SURFACE_FOLIAGE}, {"hayblock", SURFACE_FOLIAGE}, {"nether_gold", SURFACE_STONE},
		{"sandstone", SURFACE_STONE}, {"sand", SURFACE_SAND}, {"gravel", SURFACE_SAND},
	};
	static constexpr Word metals[] = {
		{"*steelblock", SURFACE_METAL}, {"steel", SURFACE_METAL}, {"*ironblock", SURFACE_METAL},
		{"iron", SURFACE_METAL},
		{"copper", SURFACE_METAL}, {"*copperblock", SURFACE_METAL}, {"bronze", SURFACE_METAL},
		{"*bronzeblock", SURFACE_METAL},
		{"gold", SURFACE_METAL}, {"*goldblock", SURFACE_METAL}, {"tin", SURFACE_METAL}, {"*tinblock", SURFACE_METAL},
		{"silverblock", SURFACE_METAL}, {"silver_block", SURFACE_METAL}, {"brass", SURFACE_METAL},
		{"metal", SURFACE_METAL}, {"netheriteblock", SURFACE_METAL},
		{"anvil", SURFACE_METAL}, {"chain", SURFACE_METAL}, {"cauldron", SURFACE_METAL}, {"hopper", SURFACE_METAL},
	};
	static constexpr Word gems[] = {
		{"obsidian", SURFACE_GEM}, {"diamond", SURFACE_GEM}, {"*diamondblock", SURFACE_GEM}, {"mese", SURFACE_GEM},
		{"emerald", SURFACE_GEM},
		{"*emeraldblock", SURFACE_GEM}, {"amethyst", SURFACE_GEM}, {"crystal", SURFACE_GEM},
		{"lapisblock", SURFACE_GEM},
		{"ruby", SURFACE_GEM}, {"sapphire", SURFACE_GEM},
	};
	if (Surface s = find(name, first))
		return s;
	const bool whole = c.kind == voxels::KIND_SOLID || c.kind == voxels::KIND_SLAB || c.kind == voxels::KIND_TRANSLUCENT;
	if (!ore) {
		if (Surface s = find(name, metals))
			return s;
		if (Surface s = whole ? find(name, gems) : SURFACE_UNKNOWN)
			return s;
	}

	static constexpr std::pair<const char *, Surface> materials[] = {
		{"material_glass", SURFACE_GLASS}, {"material_wood", SURFACE_WOOD}, {"material_stone", SURFACE_STONE},
		{"material_sand", SURFACE_SAND}, {"material_wool", SURFACE_CLOTH},
	};
	for (const auto &[name_of, surface] : materials)
		if (group(name_of))
			return surface;

	static constexpr Word sounds[] = {
		{"metal", SURFACE_METAL}, {"glass", SURFACE_GLASS}, {"wood", SURFACE_WOOD}, {"ice", SURFACE_ICE},
		{"snow", SURFACE_SNOW}, {"gravel", SURFACE_SAND}, {"sand", SURFACE_SAND}, {"wool", SURFACE_CLOTH},
		{"cloth", SURFACE_CLOTH}, {"dirt", SURFACE_EARTH}, {"mud", SURFACE_EARTH}, {"hard", SURFACE_STONE},
		{"stone", SURFACE_STONE}, {"amethyst", SURFACE_GEM}, {"crystal", SURFACE_GEM},
	};
	for (std::string_view sound : {c.footstep, c.dug}) {
		if (Surface s = find(sound, sounds))
			return s;
		if (has(sound, "grass") || has(sound, "leaves"))
			return whole ? SURFACE_GRASS : SURFACE_FOLIAGE;
	}

	static constexpr std::pair<const char *, Surface> groups[] = {
		{"wool", SURFACE_CLOTH}, {"leaves", SURFACE_FOLIAGE}, {"flora", SURFACE_FOLIAGE}, {"plant", SURFACE_FOLIAGE},
		{"flower", SURFACE_FOLIAGE},
		{"sapling", SURFACE_FOLIAGE}, {"wood", SURFACE_WOOD}, {"tree", SURFACE_WOOD}, {"choppy", SURFACE_WOOD},
		{"axey", SURFACE_WOOD}, {"sand", SURFACE_SAND}, {"soil", SURFACE_EARTH},
		{"stone", SURFACE_STONE}, {"cracky", SURFACE_STONE}, {"pickaxey", SURFACE_STONE}, {"crumbly", SURFACE_EARTH},
		{"shovely", SURFACE_EARTH}, {"snappy", SURFACE_FOLIAGE},
	};
	for (const auto &[name_of, surface] : groups)
		if (group(name_of))
			return surface;

	static constexpr Word names[] = {
		{"*stone", SURFACE_STONE}, {"*rock", SURFACE_STONE}, {"*brick", SURFACE_STONE}, {"*bricks", SURFACE_STONE},
		{"*wood", SURFACE_WOOD}, {"plank", SURFACE_WOOD}, {"planks", SURFACE_WOOD}, {"*dirt", SURFACE_EARTH},
		{"*snow", SURFACE_SNOW}, {"metal", SURFACE_METAL},
	};
	return find(name, names);
}

} // namespace prisma::nodes
