/*
 * GopherArt.h - the gopher
 *
 * Copyright (c) 2026 Roland Guerriere
 *
 * This file is part of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#ifndef LMMS_GUI_GOPHER_ART_H
#define LMMS_GUI_GOPHER_ART_H

#include <QPointF>

class QPainter;

namespace lmms::gui
{

enum class GopherMood
{
	Happy,
	Excited, //!< paws up, waiting for a sample
	Puzzled  //!< there is no sample here
};

//! Paint the gopher peeking out of the ground
//! @param ground Middle of its burrow, on the ground line
//! @param size Height of the gopher when it is all the way up
//! @param rise How far it is up, 0 (hidden) to 1
void paintGopher(QPainter& p, const QPointF& ground, double size, double rise, GopherMood mood = GopherMood::Happy);

} // namespace lmms::gui

#endif // LMMS_GUI_GOPHER_ART_H
