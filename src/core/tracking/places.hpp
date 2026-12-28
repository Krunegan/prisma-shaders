// SPDX-FileCopyrightText: 2026 Flay Krunegan
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Which of the pack's [places.*] the camera is in, by the sky box that Luanti draws
#include "core/pack/pack.hpp"
#include "core/tracking/state.hpp"

#include <vector>

namespace prisma::places {

void set(const std::vector<pack::Place> &places);

// Fills s.place. The sky of this frame must have been drawn
void find(GameState &s);

const pack::Place *current(const GameState &s); // null: none

} // namespace prisma::places
