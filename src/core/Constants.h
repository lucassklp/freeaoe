/*
    <one line to give the program's name and a brief idea of what it does.>
    Copyright (C) 2011  <copyright holder> <email>

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

namespace Constants {

static constexpr int TILE_SIZE = 48;
static constexpr float TILE_SIZE_F = 48.f;

/// Game seconds in a millisecond: what the animations, training, gathering
/// etc. run on (one game second is about 667 ms)
static constexpr float GAME_SECONDS_PER_MS = 0.0015f;
/// Speeds in the data are in tiles per game second; this makes them map
/// units per millisecond, on the same clock as the walking animations
static constexpr float SPEED_TO_MAP_UNITS_PER_MS = TILE_SIZE_F * GAME_SECONDS_PER_MS;

static constexpr int MAP_MAX_SIZE = 255;

// Isometric sizes:
static constexpr int TILE_SIZE_VERTICAL = 48;
static constexpr int TILE_SIZE_HORIZONTAL = 96;
static constexpr int TILE_SIZE_HEIGHT = 24; //Mountain

}
