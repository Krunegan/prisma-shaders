// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/tracking/places.hpp"
#include "common/log.hpp"
#include "core/nodes/nodes.hpp"
#include "core/render/geometry.hpp"

namespace prisma::places {

// On a teleport, Luanti may draw some frames of the world without any sky:
// most of them while the height is still that of the place, and anywhere else
constexpr int FRAMES_WITHOUT_SKY = 100, FRAMES_ELSEWHERE = 4;

static std::vector<pack::Place> g_places;
static int g_place = 0;
static bool g_sure = false; // by its height too, not only its sky
static int g_missed = 0; // frames of the world without any sky, one after another
static unsigned long long g_missed_at = 0;

void set(const std::vector<pack::Place> &places)
{
	g_places = places;
	g_place = 0;
}

static bool shows(const pack::Place &place)
{
	for (GLuint texture : geometry::sky_box())
		if (nodes::texture_name(texture) == place.sky)
			return true;
	return false;
}

static bool within(const pack::Place &place, const GameState &s)
{
	return !s.camera_known || (s.camera_pos.y >= place.low && s.camera_pos.y <= place.high);
}

static int match(const GameState &s)
{
	for (size_t i = 0; i < g_places.size(); i++)
		if (within(g_places[i], s) && shows(g_places[i]))
			return (int)i + 1;
	return 0;
}

// Whether the camera is still in g_place
static bool stays(const GameState &s)
{
	const pack::Place &place = g_places[(size_t)g_place - 1];
	if (!g_sure && !within(place, s))
		return false;
	if (shows(place)) {
		g_missed = 0;
		return true;
	}
	GLuint fbo;
	if (!geometry::scene_drawn())
		return true;
	if (geometry::sky_framebuffer(fbo))
		return false;
	if (g_missed_at != geometry::frame()) {
		g_missed_at = geometry::frame();
		g_missed++;
	}
	return g_missed < (within(place, s) ? FRAMES_WITHOUT_SKY : FRAMES_ELSEWHERE);
}

void find(GameState &s)
{
	s.place = 0;
	if (g_places.empty())
		return;
	// Its height counts only on getting there: after a teleport the camera's isn't known at once
	const int was = g_place;
	if (!g_place || !stays(s)) {
		g_place = match(s);
		g_sure = false;
	}
	g_sure |= s.camera_known;
	if (g_place != was)
		log::info("Place: %s (height %.0f)", g_place ? g_places[(size_t)g_place - 1].id.c_str() : "none of the pack's",
			s.camera_pos.y);
	s.place = g_place;
}

const pack::Place *current(const GameState &s)
{
	return s.place > 0 && (size_t)s.place <= g_places.size() ? &g_places[(size_t)s.place - 1] : nullptr;
}

} // namespace prisma::places
