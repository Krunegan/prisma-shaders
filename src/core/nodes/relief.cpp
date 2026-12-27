// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/nodes/relief.hpp"
#include "core/nodes/nodes.hpp"
#include "core/hooks/glapi.hpp"
#include "common/log.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <thread>
#include <unordered_map>
#include <vector>

/*
	Light pixels standing out and dark ones sinking is only noise. What the
	eye reads as relief in a small texture are its joints: the lines, darker
	or lighter than the rest, that cross it and meet (mortar, the gaps
	between boards, the cracks around cobbles). Those sink; the rest hardly
	waves. Everything repeats at the sides, as the tiles do.
*/
namespace prisma::nodes {

constexpr int k_most_side = 64;   // of a node, in the level of its texture that is looked at
constexpr int k_most_width = 256; // of that level

struct Plane {
	int w = 0, h = 0;
	std::vector<float> v;
	Plane(int w_, int h_, float value = 0.f) : w(w_), h(h_), v((size_t)(w_ * h_), value) {}
	float &at(int x, int y) { return v[(size_t)(((y % h) + h) % h * w + ((x % w) + w) % w)]; }
	float at(int x, int y) const { return const_cast<Plane *>(this)->at(x, y); }
};

static float smooth(float a, float b, float x)
{
	const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
	return t * t * (3.f - 2.f * t);
}

// The highest value within `r` (`sign` -1: the lowest)
static Plane widen(const Plane &p, int r, float sign)
{
	Plane across(p.w, p.h), out(p.w, p.h);
	for (int pass = 0; pass < 2; pass++) {
		const Plane &from = pass ? across : p;
		Plane &to = pass ? out : across;
		for (int y = 0; y < p.h; y++)
			for (int x = 0; x < p.w; x++) {
				float most = -1e9f;
				for (int i = -r; i <= r; i++)
					most = std::max(most, sign * (pass ? from.at(x, y + i) : from.at(x + i, y)));
				to.at(x, y) = sign * most;
			}
	}
	return out;
}

static Plane blur(const Plane &p, float size)
{
	const int r = std::max((int)std::ceil(2.f * size), 1);
	std::vector<float> weight((size_t)(2 * r + 1));
	for (int i = -r; i <= r; i++)
		weight[(size_t)(i + r)] = std::exp(-(float)(i * i) / (2.f * size * size));
	const float all = std::accumulate(weight.begin(), weight.end(), 0.f);
	Plane from = p;
	for (int pass = 0; pass < 2; pass++) {
		Plane to(p.w, p.h);
		for (int y = 0; y < p.h; y++)
			for (int x = 0; x < p.w; x++) {
				float sum = 0.f;
				for (int i = -r; i <= r; i++)
					sum += weight[(size_t)(i + r)] * (pass ? from.at(x, y + i) : from.at(x + i, y));
				to.at(x, y) = sum / all;
			}
		from = std::move(to);
	}
	return from;
}

// What of the mask is in straight lines of a third of a node. A texture
// covers `spans` nodes each way
static std::vector<uint8_t> straight_lines(const std::vector<uint8_t> &mask, int w, int h, int spans)
{
	std::vector<uint8_t> keep(mask.size(), 0);
	for (int way = 0; way < 2; way++) {
		const int length = std::max((way ? h : w) / (3 * spans), 3);
		auto index = [&](int x, int y, int i) {
			return (size_t)((way ? (y + i) % h : y) * w + (way ? x : (x + i) % w));
		};
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				int run = 0;
				while (run < length && mask[index(x, y, run)])
					run++;
				if (run == length)
					for (int i = 0; i < length; i++)
						keep[index(x, y, i)] = 1;
			}
	}
	return keep;
}

// The share of the mask that is in its largest piece, or in pieces that are
// large for a node
static float joined_share(const std::vector<uint8_t> &mask, int w, int h, int spans)
{
	std::vector<uint8_t> seen(mask.size(), 0);
	std::vector<int> open;
	std::vector<int> sizes;
	int total = 0, best = 0;
	for (int start = 0; start < w * h; start++) {
		if (!mask[(size_t)start])
			continue;
		total++;
		if (seen[(size_t)start])
			continue;
		int size = 0;
		seen[(size_t)start] = 1;
		open.assign(1, start);
		while (!open.empty()) {
			const int at = open.back();
			open.pop_back();
			size++;
			for (int dy = -1; dy <= 1; dy++)
				for (int dx = -1; dx <= 1; dx++) {
					const int next = (at / w + dy + h) % h * w + (at % w + dx + w) % w;
					if (mask[(size_t)next] && !seen[(size_t)next]) {
						seen[(size_t)next] = 1;
						open.push_back(next);
					}
				}
		}
		best = std::max(best, size);
		sizes.push_back(size);
	}
	int large = 0;
	for (int size : sizes)
		large += spans > 1 && size * spans * spans * 2 >= total ? size : 0;
	return total ? (float)std::max(best, large) / (float)total : 0.f;
}

// The share of the mask in the nodes that have some of it
static float share_where_any(const std::vector<uint8_t> &mask, int w, int h, int spans)
{
	const int across = w / spans, down = std::max(h / spans, 1);
	float sum = 0.f;
	int nodes = 0;
	for (int ny = 0; ny + down <= h; ny += down)
		for (int nx = 0; nx + across <= w; nx += across) {
			int count = 0;
			for (int y = 0; y < down; y++)
				for (int x = 0; x < across; x++)
					count += mask[(size_t)((ny + y) * w + nx + x)];
			const float share = (float)count / (float)(across * down);
			if (spans > 1 && share < 0.06f)
				continue;
			sum += share;
			nodes++;
		}
	return nodes ? sum / (float)nodes : 0.f;
}

// How much of a joint each texel is
static Plane find_joints(const Plane &light, int spans)
{
	const int w = light.w, h = light.h, r = std::max(w / (16 * spans), 1);
	Plane joints(w, h);
	float best = 0.f;
	for (float sign : {1.f, -1.f}) { // darker than the rest, lighter than it
		Plane l = light;
		for (float &v : l.v)
			v *= sign;
		Plane hat = widen(widen(l, r, 1.f), r, -1.f);
		for (size_t i = 0; i < hat.v.size(); i++)
			hat.v[i] -= l.v[i];
		std::vector<float> sorted = hat.v;
		auto high = sorted.begin() + (std::ptrdiff_t)((float)(sorted.size() - 1) * 0.97f);
		std::nth_element(sorted.begin(), high, sorted.end());
		const float top = *high;
		if (top < 0.05f)
			continue;
		std::vector<uint8_t> mask(hat.v.size());
		int count = 0;
		for (size_t i = 0; i < mask.size(); i++)
			count += mask[i] = hat.v[i] > std::max(0.45f * top, 0.035f);
		if (!count)
			continue;
		const std::vector<uint8_t> lines = straight_lines(mask, w, h, spans);
		const float area = share_where_any(mask, w, h, spans);
		const float straight = (float)std::accumulate(lines.begin(), lines.end(), 0) / (float)count;
		const float joined = joined_share(mask, w, h, spans);
		// Over several nodes, long lines say enough: they may be far apart
		const float enough = spans > 1 ? smooth(0.07f, 0.12f, area) : smooth(0.12f, 0.22f, area);
		float sure = sign > 0.f
			? std::max(smooth(0.35f, 0.65f, straight), smooth(0.45f, 0.8f, joined) * enough * 0.8f)
			: smooth(0.6f, 0.85f, straight) * smooth(0.10f, 0.16f, area) * smooth(0.35f, 0.7f, joined);
		sure *= 1.f - smooth(0.5f, 0.62f, area);
		const float score = sure * (straight + joined);
		if (score <= best)
			continue;
		best = score;
		for (size_t i = 0; i < mask.size(); i++)
			joints.v[i] = (sign > 0.f ? mask[i] : lines[i]) ? std::clamp(hat.v[i] / top * 1.4f, 0.f, 1.f) * sure : 0.f;
		// A line that crosses it all but for some texels crosses it all
		for (int way = 0; way < 2 && straight > 0.85f && spans == 1; way++)
			for (int row = 0; row < (way ? w : h); row++) {
				const int length = way ? h : w;
				auto joint = [&](int i) -> float & { return way ? joints.at(row, i) : joints.at(i, row); };
				float whole = 0.f;
				for (int i = 0; i < length; i++)
					whole += joint(i) > 0.5f * sure ? 1.f : 0.f;
				if (whole >= 0.75f * (float)length)
					for (int i = 0; i < length; i++)
						joint(i) = std::max(joint(i), sure);
			}
	}
	return joints;
}

// `texels`: RGBA. `out`: `fine` times bigger each way, as relief_texture() says
static void work_out(const uint8_t *texels, int w, int h, int spans, int fine, uint8_t *out)
{
	Plane light(w, h);
	float sum = 0.f, covered = 0.f;
	for (size_t i = 0; i < light.v.size(); i++) {
		const uint8_t *t = texels + i * 4;
		light.v[i] = (0.3f * t[0] + 0.59f * t[1] + 0.11f * t[2]) / 255.f;
		sum += light.v[i] * t[3];
		covered += t[3];
	}
	const float mean = covered > 0.f ? sum / covered : 0.f;
	for (size_t i = 0; i < light.v.size(); i++)
		light.v[i] = mean + (light.v[i] - mean) * (texels[i * 4 + 3] / 255.f);

	const float unit = std::max((float)w / (float)(16 * spans), 1.f);
	const Plane joints = find_joints(light, spans);
	Plane rest = blur(light, 2.2f * unit);
	float spread = 0.f;
	for (size_t i = 0; i < rest.v.size(); i++) {
		rest.v[i] = light.v[i] - rest.v[i];
		spread += rest.v[i] * rest.v[i];
	}
	spread = std::max(std::sqrt(spread / (float)rest.v.size()), 0.02f);
	const Plane waves = blur(rest, 0.45f * unit);
	Plane height(w * fine, h * fine);
	for (int y = 0; y < height.h; y++)
		for (int x = 0; x < height.w; x++) {
			const float j = joints.at(x / fine, y / fine);
			height.at(x, y) = -j + 0.11f * std::tanh(waves.at(x / fine, y / fine) / (2.2f * spread)) *
				std::min(spread / 0.06f, 1.f) * (1.f - j);
		}
	Plane soft = height;
	for (int pass = 0; pass < 2; pass++) {
		const Plane from = soft;
		for (int y = 0; y < soft.h; y++)
			for (int x = 0; x < soft.w; x++)
				soft.at(x, y) = 0.5f * from.at(x, y) + 0.25f * (pass ? from.at(x, y - 1) + from.at(x, y + 1)
					: from.at(x - 1, y) + from.at(x + 1, y));
	}
	const Plane around = blur(soft, 0.8f * unit * (float)fine);
	const float steep = unit * (float)fine * 0.5f;
	auto slope = [](float s) { return (uint8_t)std::lround(std::clamp(128.f + s * 63.5f, 1.f, 255.f)); };
	for (int y = 0; y < soft.h; y++)
		for (int x = 0; x < soft.w; x++) {
			uint8_t *o = out + (size_t)(y * soft.w + x) * 4;
			o[0] = slope((soft.at(x + 1, y) - soft.at(x - 1, y)) * steep);
			o[1] = slope((soft.at(x, y + 1) - soft.at(x, y - 1)) * steep);
			const float open = 1.f - 0.75f * std::max(around.at(x, y) - soft.at(x, y), 0.f);
			o[2] = (uint8_t)std::lround(std::clamp(open, 0.f, 1.f) * 255.f);
			o[3] = 255;
		}
}

static std::unordered_map<GLuint, GLuint> g_reliefs;

// Whole rows to and from memory, whatever the game had set; and that back
struct PixelStore {
	static constexpr GLenum k_what[10] = {0x0D02, 0x0D03, 0x0D04, 0x0D05, 0x0CF2, 0x0CF3, 0x0CF4, 0x0CF5, 0x806D, 0x806E};
	static constexpr GLenum UNPACK_BUFFER = 0x88EC, UNPACK_BUFFER_BINDING = 0x88EF;
	GLint was[10], buffers[2] = {};
	PixelStore()
	{
		for (int i = 0; i < 10; i++) {
			gl::GetIntegerv(k_what[i], &was[i]);
			gl::PixelStorei(k_what[i], i == 3 || i == 7 ? 4 : 0);
		}
		gl::GetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &buffers[0]);
		gl::GetIntegerv(UNPACK_BUFFER_BINDING, &buffers[1]);
		gl::BindBuffer(GL_PIXEL_PACK_BUFFER, 0);
		gl::BindBuffer(UNPACK_BUFFER, 0);
	}
	~PixelStore()
	{
		for (int i = 0; i < 10; i++)
			gl::PixelStorei(k_what[i], was[i]);
		gl::BindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)buffers[0]);
		gl::BindBuffer(UNPACK_BUFFER, (GLuint)buffers[1]);
	}
};

static GLuint make(GLuint source)
{
	if (!gl::GetTexImage || !gl::GetTexLevelParameteriv || !gl::TexImage3D || !gl::has_mipmaps())
		return 0;
	GLint bound[2] = {};
	gl::GetIntegerv(GL_TEXTURE_BINDING_2D_ARRAY, &bound[0]);
	gl::GetIntegerv(GL_TEXTURE_BINDING_2D, &bound[1]);
	// Binding a texture as what it is not is an error, and changes nothing
	while (gl::GetError())
		;
	gl::BindTexture(GL_TEXTURE_2D_ARRAY, source);
	const GLenum target = gl::GetError() ? GL_TEXTURE_2D : GL_TEXTURE_2D_ARRAY;
	if (target == GL_TEXTURE_2D)
		gl::BindTexture(GL_TEXTURE_2D, source);
	GLint w = 0, h = 0, layers = 1, level = 0;
	auto size_at = [&](GLint l) {
		gl::GetTexLevelParameteriv(target, l, 0x1000 /* GL_TEXTURE_WIDTH */, &w);
		gl::GetTexLevelParameteriv(target, l, 0x1001 /* GL_TEXTURE_HEIGHT */, &h);
		if (target == GL_TEXTURE_2D_ARRAY)
			gl::GetTexLevelParameteriv(target, l, 0x8071 /* GL_TEXTURE_DEPTH */, &layers);
	};
	size_at(0);
	std::vector<int> spans((size_t)std::max(layers, 1));
	for (size_t l = 0; l < spans.size(); l++) {
		spans[l] = spans_of(source, (int)l);
		if (w % spans[l] || w / spans[l] < 8)
			spans[l] = 1;
	}
	const int most_spans = *std::max_element(spans.begin(), spans.end());
	const int most = std::min(k_most_side * most_spans, k_most_width);
	while (std::max(w, h) > most)
		size_at(++level);
	GLuint relief = 0;
	if (w >= 8 && h >= 8 && layers > 0) {
		const auto start = std::chrono::steady_clock::now();
		const size_t layer = (size_t)w * (size_t)h * 4;
		const int fine = w <= 32 * most_spans && w <= k_most_width / 2 ? 2 : 1;
		const size_t made = layer * (size_t)(fine * fine);
		std::vector<uint8_t> texels(layer * (size_t)layers), result(made * (size_t)layers);
		const PixelStore whole;
		gl::GetTexImage(target, level, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
		const int workers = std::clamp((int)std::thread::hardware_concurrency() - 1, 1, 8);
		std::vector<std::thread> threads;
		for (int i = 0; i < workers; i++)
			threads.emplace_back([&, i] {
				for (int l = i; l < layers; l += workers)
					work_out(&texels[layer * (size_t)l], w, h, std::max(std::min(spans[(size_t)l], w / 8), 1), fine, &result[made * (size_t)l]);
			});
		for (std::thread &t : threads)
			t.join();
		gl::GenTextures(1, &relief);
		gl::BindTexture(GL_TEXTURE_2D_ARRAY, relief);
		gl::TexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, w * fine, h * fine, layers, 0, GL_RGBA, GL_UNSIGNED_BYTE,
			result.data());
		gl::GenerateMipmap(GL_TEXTURE_2D_ARRAY);
		gl::TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, 0x2703 /* GL_LINEAR_MIPMAP_LINEAR */);
		gl::TexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		if (layers > 1)
			log::info("Relief of %d textures of %d x %d: %.0f ms", layers, w, h,
				std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
	}
	gl::BindTexture(GL_TEXTURE_2D_ARRAY, (GLuint)bound[0]);
	gl::BindTexture(GL_TEXTURE_2D, (GLuint)bound[1]);
	return relief;
}

GLuint relief_texture(GLuint texture)
{
	if (!texture)
		return 0;
	auto [it, fresh] = g_reliefs.try_emplace(texture, 0);
	if (fresh)
		it->second = make(texture);
	return it->second;
}

void forget_relief(GLuint texture)
{
	auto it = g_reliefs.find(texture);
	if (it == g_reliefs.end())
		return;
	const GLuint relief = it->second;
	g_reliefs.erase(it);
	if (relief)
		gl::DeleteTextures(1, &relief);
}

} // namespace prisma::nodes
