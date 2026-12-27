// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Comparing Prisma's versions: "1.3.0", "1.3", or "1.3.0-dev" for a build on the way to 1.3.0
#include "common/version.hpp"

#include <array>
#include <cctype>
#include <string_view>

namespace prisma::versions {

using Numbers = std::array<int, 3>;

// Two or three numbers. "-something" after them is only accepted, and told of, with `suffix`
inline bool parse(std::string_view text, Numbers &out, bool *suffix = nullptr)
{
	out = {};
	if (suffix)
		*suffix = false;
	std::size_t at = 0, count = 0;
	while (count < 3) {
		std::size_t from = at;
		while (at < text.size() && at - from < 5 && std::isdigit((unsigned char)text[at]))
			out[count] = out[count] * 10 + (text[at++] - '0');
		if (at == from)
			return false;
		count++;
		if (count == 3 || at >= text.size() || text[at] != '.')
			break;
		at++;
	}
	if (count < 2)
		return false;
	if (at == text.size())
		return true;
	if (!suffix || text[at] != '-')
		return false;
	return *suffix = true;
}

// Whether `current` has what came with `minimum`: 1.3.0-dev counts as 1.3.0
inline bool meets(std::string_view minimum, std::string_view current = PRISMA_VERSION)
{
	Numbers a, b;
	bool dev;
	return parse(minimum, a) && parse(current, b, &dev) && b >= a;
}

// Whether the release `candidate` is an update for `current`: 1.3.0 is one for 1.3.0-dev
inline bool newer(std::string_view candidate, std::string_view current = PRISMA_VERSION)
{
	Numbers a, b;
	bool dev;
	return parse(candidate, a) && parse(current, b, &dev) && (a > b || (a == b && dev));
}

} // namespace prisma::versions
