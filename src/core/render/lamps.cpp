// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/render/lamps.hpp"
#include "core/render/voxels.hpp"
#include "core/tracking/tracker.hpp"

#include <algorithm>
#include <cmath>

namespace prisma::lamps {

constexpr float k_farthest = 40;      // nodes from the camera to an entity
constexpr size_t k_entities = 24;     // looked at each frame
constexpr size_t k_candidates = 32;   // pairs whose way is looked at
constexpr float k_reach = 0.75f;      // nodes a lamp reaches for each of its levels
constexpr float k_fade = 5;           // per second

struct Entity {
	std::vector<const geometry::Draw *> draws;
	Vec3 center;
	float radius;
};

struct Pair {
	size_t entity;
	voxels::Lamp lamp;
	float score, shown;
};

// How much of a lamp's light gets past the nodes to an entity, followed from
// frame to frame so that it doesn't jump
struct Way {
	int x, y, z;
	Vec3 center;
	float open;
};
static std::vector<Way> g_ways;

static float ramp(float from, float to, float v)
{
	return std::clamp((v - from) / (to - from), 0.f, 1.f);
}

static bool ball_of(const geometry::Draw &d, Vec3 &center, float &radius)
{
	float lo[3], hi[3];
	if (d.has_bounds) {
		std::copy_n(d.bounds_min, 3, lo);
		std::copy_n(d.bounds_max, 3, hi);
	} else if (!tracker::buffer_bounds(d.vbo, lo, hi)) {
		return false;
	}
	double least[3] = {1e30, 1e30, 1e30}, most[3] = {-1e30, -1e30, -1e30};
	for (int i = 0; i < 8; i++) {
		const double c[3] = {(i & 1) ? hi[0] : lo[0], (i & 2) ? hi[1] : lo[1], (i & 4) ? hi[2] : lo[2]};
		double o[3];
		d.world.apply(c, o);
		for (int k = 0; k < 3; k++) {
			least[k] = std::min(least[k], o[k]);
			most[k] = std::max(most[k], o[k]);
		}
	}
	center = {(float)((least[0] + most[0]) / 2), (float)((least[1] + most[1]) / 2), (float)((least[2] + most[2]) / 2)};
	radius = (Vec3{(float)most[0], (float)most[1], (float)most[2]} - center).length();
	if (d.skinned) // the pose moves its limbs
		radius *= 1.15f;
	return std::isfinite(radius) && radius > 0.02f && radius < 24;
}

static void gather(const std::vector<const geometry::Draw *> &draws, const Vec3 &camera, std::vector<Entity> &out)
{
	out.clear();
	for (const geometry::Draw *d : draws) {
		Entity e;
		if (!d->object || d->client || d->transparent || !ball_of(*d, e.center, e.radius) ||
				(e.center - camera).length() - e.radius > k_farthest)
			continue;
		e.draws.push_back(d);
		out.push_back(std::move(e));
	}
	std::stable_sort(out.begin(), out.end(), [](const Entity &a, const Entity &b) { return a.radius > b.radius; });
	size_t kept = 0;
	for (size_t i = 0; i < out.size(); i++) {
		size_t into = kept;
		for (size_t k = 0; k < kept && into == kept; k++)
			if ((out[k].center - out[i].center).length() < out[k].radius * 0.9f)
				into = k;
		if (into == kept) {
			if (kept != i)
				out[kept] = std::move(out[i]);
			kept++;
			continue;
		}
		Entity &e = out[into];
		const Vec3 apart = out[i].center - e.center;
		const float distance = apart.length(), radius = std::max(e.radius, (distance + e.radius + out[i].radius) / 2);
		if (distance > 1e-4f)
			e.center = e.center + apart * ((radius - e.radius) / distance);
		e.radius = radius;
		e.draws.push_back(out[i].draws[0]);
	}
	out.resize(kept);
	auto nearness = [&](const Entity &e) { return e.radius / (1 + (e.center - camera).length()); };
	if (out.size() > k_entities) {
		std::stable_sort(out.begin(), out.end(), [&](const Entity &a, const Entity &b) { return nearness(a) > nearness(b); });
		out.resize(k_entities);
	}
}

void choose(const std::vector<const geometry::Draw *> &draws, const GameState &s, size_t most, std::vector<Shadow> &out)
{
	static std::vector<Entity> entities;
	static std::vector<voxels::Lamp> lamps;
	static std::vector<Pair> pairs;
	static std::vector<Way> ways;
	out.clear();
	pairs.clear();
	ways.clear();
	gather(draws, s.camera_pos, entities);
	auto at = [](const voxels::Lamp &l) { return Vec3{(float)l.x, (float)l.y, (float)l.z}; };
	for (size_t i = 0; i < entities.size(); i++) {
		const Entity &e = entities[i];
		voxels::lamps_near(e.center, 15 * k_reach, lamps);
		const float near = e.radius / (1 + (e.center - s.camera_pos).length() / 8);
		for (const voxels::Lamp &l : lamps) {
			const float far = (at(l) - e.center).length(), reach = (float)l.level * k_reach, strength = (float)l.level / 14;
			const float score = strength * strength * std::exp(-far / 8) / std::max(far, 0.7f) *
				ramp(reach, reach * 0.6f, far) * ramp(0.3f, 0.7f, far) * near;
			if (score > 0)
				pairs.push_back({i, l, score, 0});
		}
	}
	auto brighter = [](const Pair &a, const Pair &b) { return a.score > b.score; };
	if (pairs.size() > k_candidates) {
		std::nth_element(pairs.begin(), pairs.begin() + k_candidates, pairs.end(), brighter);
		pairs.resize(k_candidates);
	}
	for (Pair &p : pairs) {
		const Entity &e = entities[p.entity];
		float open = 0;
		for (float up : {-0.6f, 0.f, 0.6f})
			open += voxels::open_way(at(p.lamp), e.center + Vec3{0, up * e.radius, 0}) ? 1.f / 3 : 0.f;
		for (const Way &w : g_ways)
			if (w.x == p.lamp.x && w.y == p.lamp.y && w.z == p.lamp.z && (w.center - e.center).length() < 1) {
				const float step = k_fade * std::min(s.frame_time, 0.1f);
				open = std::clamp(open, w.open - step, w.open + step);
				break;
			}
		ways.push_back({p.lamp.x, p.lamp.y, p.lamp.z, e.center, open});
		p.shown = std::min(open * 1.5f, 1.f);
		p.score *= p.shown;
	}
	g_ways.swap(ways);
	std::sort(pairs.begin(), pairs.end(), brighter);
	// The last ones fade out before others take their place
	const float left_out = pairs.size() > most ? pairs[most].score : 0;
	for (size_t i = 0; i < std::min(pairs.size(), most); i++) {
		const Pair &p = pairs[i];
		if (p.score <= 0)
			break;
		const Entity &e = entities[p.entity];
		const float weight = p.shown * std::min((p.score - left_out) / (0.4f * p.score), 1.f) *
			ramp(0.3f, 0.7f, (at(p.lamp) - e.center).length());
		if (weight > 0.004f)
			out.push_back({e.draws, at(p.lamp), e.center, e.radius, weight});
	}
}

} // namespace prisma::lamps
