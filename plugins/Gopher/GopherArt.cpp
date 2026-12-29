/*
 * GopherArt.cpp - the gopher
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

#include "GopherArt.h"

#include <QPainter>
#include <QPolygonF>
#include <cstdlib>

namespace lmms::gui
{

void paintGopher(QPainter& p, const QPointF& ground, double size, double rise, GopherMood mood)
{
	if (rise <= 0.0) { return; }

	const QColor fur(116, 92, 70);
	const QColor darkFur(78, 60, 45);
	const QColor muzzle(152, 127, 100);
	const QColor skin(158, 104, 94);
	const QColor tooth(217, 181, 92);
	const QColor claw(206, 192, 162);
	const QColor dark(24, 17, 13);

	p.save();
	p.setRenderHint(QPainter::Antialiasing);
	p.translate(ground);
	p.scale(size / 100.0, size / 100.0);
	// Everything below the ground is hidden. The gopher is drawn 100 units tall, standing on y = 0.
	p.setClipRect(QRectF(-80, -140, 160, 140), Qt::IntersectClip);
	p.translate(0, 100.0 * (1.0 - rise));
	p.setPen(Qt::NoPen);

	// Ears, hardly there
	p.setBrush(darkFur);
	p.drawEllipse(QPointF(-31, -80), 7, 8);
	p.drawEllipse(QPointF(30, -81), 7, 8);
	p.setBrush(skin.darker(130));
	p.drawEllipse(QPointF(-32, -79), 3, 4);
	p.drawEllipse(QPointF(31, -80), 3, 4);

	// Head and body in one lump of unkempt fur: flat on top, sagging at the bottom
	static const QPolygonF body{{
		{-52, 10}, {-50, -8}, {-55, -14}, {-50, -20}, {-55, -30}, {-48, -36}, {-51, -46}, {-43, -52}, {-44, -62},
		{-37, -68}, {-38, -78}, {-29, -82}, {-26, -91}, {-18, -89}, {-13, -98}, {-7, -91}, {0, -101}, {5, -92},
		{13, -97}, {17, -89}, {26, -90}, {28, -82}, {38, -77}, {36, -68}, {44, -61}, {42, -52}, {52, -45}, {48, -36},
		{55, -29}, {50, -20}, {54, -13}, {50, -8}, {52, 10}}};
	p.setBrush(fur);
	p.drawPolygon(body);

	// Stuffed cheek pouches
	p.setBrush(fur.darker(122));
	p.drawEllipse(QPointF(-31, -32), 17, 18);
	p.drawEllipse(QPointF(32, -31), 16, 19);
	p.setBrush(fur.lighter(108));
	p.drawEllipse(QPointF(-30, -35), 14, 14);
	p.drawEllipse(QPointF(31, -34), 13, 15);

	// Beady eyes, too far apart, under a heavy brow
	const bool excited = mood == GopherMood::Excited;
	const double eye = excited ? 6.5 : 5.0;
	p.setBrush(skin.darker(150));
	p.drawEllipse(QPointF(-23, -66), eye + 2.5, eye + 1.5);
	p.drawEllipse(QPointF(23, -67), eye + 2.5, eye + 1.5);
	p.setBrush(dark);
	p.drawEllipse(QPointF(-23, -66), eye, eye);
	p.drawEllipse(QPointF(23, -67), eye, mood == GopherMood::Puzzled ? eye * 0.4 : eye);
	p.setBrush(QColor(225, 225, 215));
	p.drawEllipse(QPointF(-21.5, -68), 1.4, 1.4);
	if (mood != GopherMood::Puzzled) { p.drawEllipse(QPointF(24.5, -69), 1.4, 1.4); }
	p.setPen(QPen(darkFur, 5, Qt::SolidLine, Qt::RoundCap));
	const double brow = excited ? -80 : -75;
	p.drawLine(QPointF(-33, brow - 2), QPointF(-14, brow + 4));
	p.drawLine(QPointF(33, brow - (mood == GopherMood::Puzzled ? 9 : 3)), QPointF(14, brow + 4));
	p.setPen(Qt::NoPen);

	// Broad muzzle, with the long yellow teeth that gophers never hide
	const double jaw = excited ? 6 : 0;
	p.setBrush(dark);
	p.drawEllipse(QPointF(0, -34 + jaw / 2), 13, 8 + jaw);
	p.setBrush(tooth);
	p.drawPolygon(QPolygonF{{{-9, -42}, {-0.8, -42}, {-1.2, -14}, {-7.5, -11}}});
	p.setBrush(tooth.darker(112));
	p.drawPolygon(QPolygonF{{{0.8, -42}, {9, -42}, {8.2, -17}, {1.4, -14}}});
	p.setBrush(muzzle);
	p.drawEllipse(QPointF(-10, -46), 14, 9);
	p.drawEllipse(QPointF(10, -46), 14, 9);
	p.drawEllipse(QPointF(0, -54), 12, 9);
	p.setBrush(skin);
	p.drawEllipse(QPointF(0, -56), 10, 6.5);
	p.setBrush(dark);
	p.drawEllipse(QPointF(-4, -55), 2.2, 2.6);
	p.drawEllipse(QPointF(4, -55), 2.2, 2.6);

	// Whiskers
	p.setPen(QPen(QColor(205, 195, 175, 150), 1.2));
	for (int side : {-1, 1})
	{
		p.drawLine(QPointF(side * 17, -48), QPointF(side * 45, -55));
		p.drawLine(QPointF(side * 18, -45), QPointF(side * 47, -44));
		p.drawLine(QPointF(side * 17, -42), QPointF(side * 42, -34));
	}
	p.setPen(Qt::NoPen);

	// Paws with digging claws: hooked over the edge of the burrow, or reaching up
	for (int side : {-1, 1})
	{
		p.save();
		p.translate(side * 33, excited ? -20 : -19);
		p.rotate(excited ? side * 15 : 180);
		p.setBrush(claw);
		for (int i : {-1, 0, 1})
		{
			p.drawPolygon(QPolygonF{{{i * 7.0 - 2.8, 0.0}, {i * 8.5 + side, -19.0 + std::abs(i) * 3}, {i * 7.0 + 2.8, 0.0}}});
		}
		p.setBrush(darkFur);
		p.drawRoundedRect(QRectF(-12, -8, 24, excited ? 40 : 12), 6, 6);
		p.restore();
	}
	p.restore();
}

} // namespace lmms::gui
