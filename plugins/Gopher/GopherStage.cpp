/*
 * GopherStage.cpp - keyboard of the Gopher with the samples floating above it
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

#include "GopherStage.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QHelpEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QToolTip>
#include <algorithm>
#include <cmath>
#include <utility>

#include "AudioEngine.h"
#include "DeprecationHelper.h"
#include "Engine.h"
#include "FontHelper.h"
#include "GopherView.h"
#include "InstrumentTrack.h"
#include "InstrumentTrackWindow.h"
#include "MidiEvent.h"
#include "ModernWidgets.h"
#include "PathUtil.h"
#include "Piano.h"
#include "PianoView.h"
#include "SamplerInterface.h"

namespace lmms::gui
{

namespace
{

constexpr int WhiteKeyWidth = 20;
constexpr int BlackKeyWidth = 13;
constexpr int WhiteKeyHeight = 78;
constexpr int BlackKeyHeight = 50;
constexpr int GroundHeight = 13;
constexpr int ScrollBarHeight = 10;

constexpr int CardWidth = 78;
constexpr int CardHeight = 40;
constexpr int MinCardHeight = 22;
constexpr int CardGap = 4;
//! Title strip at the top of a card
constexpr int TitleHeight = 13;
constexpr int StageMargin = 8;
//! Room for the gopher between the ground and the lowest cards
constexpr int BurrowHeight = 34;
constexpr int GopherSize = 30;
constexpr int RangeGrip = 5;

int whiteKeysBelow(int key)
{
	static constexpr auto inOctave = std::array{0, 1, 1, 2, 2, 3, 4, 4, 5, 5, 6, 6};
	return key / KeysPerOctave * static_cast<int>(Piano::WhiteKeysPerOctave) + inOctave[key % KeysPerOctave];
}

//! Left edge of a key from the left end of the keyboard
int keyLeft(int key)
{
	const int x = whiteKeysBelow(key) * WhiteKeyWidth;
	return Piano::isBlackKey(key) ? x - BlackKeyWidth / 2 - 1 : x;
}

int keyWidth(int key)
{
	return Piano::isBlackKey(key) ? BlackKeyWidth : WhiteKeyWidth;
}

constexpr int KeyboardWidth = static_cast<int>(Piano::NumWhiteKeys) * WhiteKeyWidth;

QColor mix(const QColor& a, const QColor& b, double t)
{
	return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * t, a.greenF() + (b.greenF() - a.greenF()) * t,
		a.blueF() + (b.blueF() - a.blueF()) * t);
}

//! Accent color for things that are there but not selected, like the piano roll's bar lines
QColor quietAccent() { return mix(modern::displayColor(), modern::accentColor(), 0.6); }

} // namespace


GopherStage::GopherStage(Gopher* gopher, GopherView* view)
	: QWidget(view)
	, m_gopher(gopher)
	, m_view(view)
	, m_scrollBar(new QScrollBar(Qt::Horizontal, this))
{
	setAcceptDrops(true);
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	setAttribute(Qt::WA_OpaquePaintEvent);

	m_scrollBar->setSingleStep(WhiteKeyWidth);
	connect(m_scrollBar, &QScrollBar::valueChanged, this, qOverload<>(&QWidget::update));

	for (int key = 0; key < NumKeys; ++key) { m_keyHits[key] = m_gopher->keyHits(key); }
	m_timer.setInterval(1000 / 40);
	connect(&m_timer, &QTimer::timeout, this, &GopherStage::animate);

	connect(m_gopher, &Gopher::kitChanged, this, &GopherStage::kitChanged);
	connect(m_gopher, &Gopher::padChanged, this, qOverload<>(&QWidget::update));
	connect(m_gopher->instrumentTrack()->pianoModel(), &Model::dataChanged, this, qOverload<>(&QWidget::update));
	kitChanged();
}




// Geometry

int GopherStage::keyboardTop() const { return height() - ScrollBarHeight - WhiteKeyHeight; }
int GopherStage::groundTop() const { return keyboardTop() - GroundHeight; }

QRect GopherStage::keyRect(int key) const
{
	return QRect(keyLeft(key) - m_scrollBar->value(), keyboardTop(), keyWidth(key),
		Piano::isBlackKey(key) ? BlackKeyHeight : WhiteKeyHeight);
}

QRect GopherStage::rangeRect(const GopherPad* pad) const
{
	const auto low = keyRect(pad->low());
	const auto high = keyRect(pad->high());
	return QRect(QPoint(low.left() + 1, groundTop() + 4), QPoint(high.right() - 1, groundTop() + GroundHeight - 4));
}

QRect GopherStage::cardRect(const GopherPad* pad) const
{
	const auto it = m_cards.find(pad);
	if (it == m_cards.end()) { return QRect(); }

	const int space = groundTop() - BurrowHeight - StageMargin;
	const int cardHeight = std::clamp(space / m_laneCount - CardGap, MinCardHeight, CardHeight);
	// Squeeze the lanes together if there is still not enough room
	const double laneStep = m_laneCount > 1
		? std::min<double>(cardHeight + CardGap, static_cast<double>(space - cardHeight) / (m_laneCount - 1)) : 0.0;
	const int bottom = groundTop() - BurrowHeight - static_cast<int>(it->second.lane * laneStep);
	const QRect root = keyRect(pad->root());
	QRect card(root.center().x() - CardWidth / 2, bottom - cardHeight, CardWidth, cardHeight);
	// Keep the card readable as long as its key can be seen
	if (root.right() >= 0 && root.left() < width())
	{
		card.moveLeft(std::clamp(card.left(), 3, std::max(3, width() - CardWidth - 4)));
	}
	return card;
}

int GopherStage::keyAt(const QPoint& pos) const
{
	const int x = std::clamp(pos.x() + m_scrollBar->value(), 0, KeyboardWidth - 1);
	const int white = x / WhiteKeyWidth;
	static constexpr auto whiteKeys = std::array{0, 2, 4, 5, 7, 9, 11};
	const int key = white / 7 * KeysPerOctave + whiteKeys[white % 7];

	// Above the keyboard, the black keys' columns continue upwards
	if (pos.y() < keyboardTop() + BlackKeyHeight)
	{
		for (int black : {key - 1, key + 1})
		{
			if (black >= 0 && black < NumKeys && Piano::isBlackKey(black)
				&& x >= keyLeft(black) && x < keyLeft(black) + BlackKeyWidth) { return black; }
		}
	}
	return std::min(key, NumKeys - 1);
}

GopherPad* GopherStage::cardAt(const QPoint& pos) const
{
	// The last card is painted on top
	if (m_selected && cardRect(m_selected).contains(pos)) { return m_selected; }
	const auto it = std::find_if(m_pads.rbegin(), m_pads.rend(),
		[&](const auto pad) { return cardRect(pad).contains(pos); });
	return it != m_pads.rend() ? *it : nullptr;
}

GopherPad* GopherStage::rangeEndAt(const QPoint& pos, Action& end) const
{
	if (pos.y() < groundTop() || pos.y() >= keyboardTop()) { return nullptr; }
	// Bars of neighboring keys touch, so prefer the one the mouse is on
	const auto find = [&](int margin) -> GopherPad*
	{
		for (auto pad : m_pads)
		{
			const auto bar = rangeRect(pad);
			if (pos.x() < bar.left() - margin || pos.x() > bar.right() + margin) { continue; }
			const int grip = std::min(RangeGrip, bar.width() / 2);
			if (pos.x() > bar.right() - grip) { end = Action::StretchHigh; return pad; }
			if (pos.x() < bar.left() + grip) { end = Action::StretchLow; return pad; }
		}
		return nullptr;
	};
	if (auto pad = find(0)) { return pad; }
	return find(3);
}

void GopherStage::updateScrollRange()
{
	m_scrollBar->setGeometry(0, height() - ScrollBarHeight, width(), ScrollBarHeight);
	m_scrollBar->setRange(0, std::max(0, KeyboardWidth - width()));
	m_scrollBar->setPageStep(width());
}

void GopherStage::resizeEvent(QResizeEvent*)
{
	updateScrollRange();
}

void GopherStage::scrollToKey(int key)
{
	const auto rect = keyRect(key);
	if (rect.left() < 0 || rect.right() >= width())
	{
		m_scrollBar->setValue(keyLeft(key) - width() / 2);
	}
}

void GopherStage::scrollAtEdges(int x)
{
	constexpr int margin = 24;
	if (x < margin) { m_scrollBar->setValue(m_scrollBar->value() - WhiteKeyWidth / 2); }
	else if (x >= width() - margin) { m_scrollBar->setValue(m_scrollBar->value() + WhiteKeyWidth / 2); }
}




// Kit

void GopherStage::kitChanged()
{
	m_pads = m_gopher->pads();
	std::sort(m_pads.begin(), m_pads.end(), [](const auto a, const auto b) { return a->root() < b->root(); });

	const auto inUse = [this](const GopherPad* pad) { return std::find(m_pads.begin(), m_pads.end(), pad) != m_pads.end(); };
	std::erase_if(m_cards, [&](const auto& entry) { return !inUse(entry.first); });
	for (auto pad : m_pads) { m_cards.try_emplace(pad, Card{.hits = pad->hits()}); }
	layoutCards();

	if (m_actionPad && !inUse(m_actionPad))
	{
		m_action = Action::None;
		m_actionPad = nullptr;
		setTargetKey(-1);
	}
	if (m_selected && !inUse(m_selected)) { selectPad(nullptr); }
	update();
}

void GopherStage::layoutCards()
{
	// First fit: each card goes into the lowest lane where the previous card is far enough away
	std::vector<int> laneEnds;
	for (auto pad : m_pads)
	{
		const int left = keyLeft(pad->root()) + keyWidth(pad->root()) / 2 - CardWidth / 2;
		auto lane = std::find_if(laneEnds.begin(), laneEnds.end(), [&](int end) { return end <= left; });
		if (lane == laneEnds.end()) { lane = laneEnds.insert(laneEnds.end(), 0); }
		*lane = left + CardWidth + CardGap;
		m_cards[pad].lane = static_cast<int>(lane - laneEnds.begin());
	}
	m_laneCount = std::max<int>(1, laneEnds.size());
}

void GopherStage::selectPad(GopherPad* pad)
{
	if (pad == m_selected) { return; }
	m_selected = pad;
	emit padSelected(pad);
	update();
}

void GopherStage::setTargetKey(int key)
{
	if (key == m_targetKey) { return; }
	m_targetKey = key;
	if (key >= 0)
	{
		if (m_gopherKey != key) { m_gopherRise *= 0.4f; }
		m_gopherKey = key;
		m_gopherMood = GopherMood::Excited;
		m_gopherStay = 0.3f;
	}
	update();
}




// Animation

void GopherStage::showEvent(QShowEvent*)
{
	updateScrollRange();
	if (!m_placed)
	{
		// Start at the first sample, or where the first one will go
		const int key = m_pads.empty() ? Gopher::FirstKey : m_pads.front()->low();
		m_scrollBar->setValue(keyLeft(key) - 2 * WhiteKeyWidth);
		m_placed = true;
	}
	m_clock.start();
	m_timer.start();
}

void GopherStage::hideEvent(QHideEvent*)
{
	m_timer.stop();
	releaseKey();
}

void GopherStage::animate()
{
	const float seconds = std::min(0.1f, m_clock.restart() / 1000.f);
	bool changed = false;

	for (auto pad : m_pads)
	{
		auto& card = m_cards[pad];
		if (card.hits != pad->hits())
		{
			card.hits = pad->hits();
			card.bounce = 1.f;
		}
		else if (card.bounce > 0.f) { card.bounce = std::max(0.f, card.bounce - seconds * 4.f); }
		else if (card.position == pad->playPosition()) { continue; }
		card.position = pad->playPosition();
		changed = true;
	}

	for (int key = 0; key < NumKeys; ++key)
	{
		if (const auto hits = m_gopher->keyHits(key); hits != m_keyHits[key])
		{
			m_keyHits[key] = hits;
			m_keyGlow[key] = 1.f;
			if (m_targetKey < 0)
			{
				if (m_gopherKey != key) { m_gopherRise *= 0.4f; }
				m_gopherKey = key;
				m_gopherMood = m_gopher->padAt(key) ? GopherMood::Happy : GopherMood::Puzzled;
				m_gopherStay = 0.9f;
			}
			changed = true;
		}
		else if (m_keyGlow[key] > 0.f)
		{
			m_keyGlow[key] = std::max(0.f, m_keyGlow[key] - seconds * 5.f);
			changed = true;
		}
	}

	if (m_targetKey >= 0) { m_gopherStay = 0.3f; }
	m_gopherStay = std::max(0.f, m_gopherStay - seconds);
	const float goal = m_gopherStay > 0.f ? 1.f : 0.f;
	if (m_gopherRise != goal)
	{
		// Up quickly, down slowly
		const float rate = seconds * (goal > 0.f ? 10.f : 4.f);
		m_gopherRise = goal > m_gopherRise ? std::min(goal, m_gopherRise + rate) : std::max(goal, m_gopherRise - rate);
		changed = true;
	}

	if (changed) { update(); }
}




// Painting

void GopherStage::paintEvent(QPaintEvent*)
{
	QPainter p(this);
	p.setFont(adjustedToPixelSize(font(), SMALL_FONT_SIZE));

	// Columns of the keys, like the rows of the piano roll
	p.fillRect(rect(), modern::displayColor());
	for (int key = 0; key < NumKeys; ++key)
	{
		const auto column = keyRect(key);
		if (column.right() < 0 || column.left() > width()) { continue; }
		if (Piano::isBlackKey(key)) { p.fillRect(QRect(column.left(), 0, column.width(), groundTop()), QColor(0, 0, 0, 60)); }
		else if (key % KeysPerOctave == 0) { p.fillRect(QRect(column.left(), 0, 1, groundTop()), modern::gridColor()); }
	}

	p.setRenderHint(QPainter::Antialiasing);

	if (m_targetKey >= 0)
	{
		// A beam of light down to the key the sample is going to
		const auto key = keyRect(m_targetKey);
		QLinearGradient beam(0, 0, 0, groundTop());
		auto color = modern::accentColor();
		color.setAlpha(0);
		beam.setColorAt(0, color);
		color.setAlpha(70);
		beam.setColorAt(1, color);
		p.fillRect(QRect(key.left(), 0, key.width(), groundTop()), beam);
	}

	// Lines down to the keys first, so that they stay behind all cards
	p.setRenderHint(QPainter::Antialiasing, false);
	for (auto pad : m_pads)
	{
		const auto card = cardRect(pad);
		const int x = keyRect(pad->root()).center().x();
		p.setPen(pad == m_selected ? modern::accentColor() : mix(modern::displayColor(), modern::accentColor(), 0.3));
		// Cards at the edge of the window can be moved away from their key
		const int from = std::clamp(x, card.left(), card.right());
		const int corner = card.bottom() + 6;
		p.drawLine(from, card.bottom(), from, corner);
		p.drawLine(from, corner, x, corner);
		p.drawLine(x, corner, x, groundTop());
	}
	p.setRenderHint(QPainter::Antialiasing);

	if (m_gopherKey >= 0 && m_gopherRise > 0.f)
	{
		const QPointF burrow(keyRect(m_gopherKey).center().x() + 0.5, groundTop() + 1);
		paintGopher(p, burrow, GopherSize, m_gopherRise, m_gopherMood);
		if (m_gopherMood == GopherMood::Puzzled && m_gopherRise > 0.7f)
		{
			p.setPen(modern::textColor());
			p.drawText(burrow + QPointF(GopherSize * 0.5, -GopherSize * 0.75), "?");
		}
	}

	for (auto pad : m_pads)
	{
		if (pad != m_selected) { paintCard(p, pad, m_cards.at(pad)); }
	}
	if (m_selected) { paintCard(p, m_selected, m_cards.at(m_selected)); }

	if (m_pads.empty() && m_targetKey < 0)
	{
		const QRect sky(0, 0, width(), groundTop() - BurrowHeight);
		p.setPen(modern::textColor());
		auto title = adjustedToPixelSize(font(), DEFAULT_FONT_SIZE);
		title.setBold(true);
		p.setFont(title);
		p.drawText(sky.adjusted(0, 0, 0, -18), Qt::AlignCenter, tr("No Samples Loaded"));
		p.setFont(adjustedToPixelSize(font(), SMALL_FONT_SIZE));
		p.setPen(modern::dimTextColor());
		p.drawText(sky.adjusted(0, 18, 0, 0), Qt::AlignCenter, tr("Drop samples here, or right-click a key"));
		if (m_gopherRise <= 0.f)
		{
			paintGopher(p, QPointF(width() / 2.0, groundTop() + 1), GopherSize, 0.75);
		}
	}

	paintGround(p);
	paintKeyboard(p);

	if (m_targetKey >= 0)
	{
		// Name the key next to the mouse
		const auto text = Gopher::keyName(m_targetKey);
		const auto key = keyRect(m_targetKey);
		const QFontMetrics metrics(p.font());
		QRect label(0, 0, metrics.horizontalAdvance(text) + 12, 16);
		label.moveCenter(QPoint(std::clamp(key.center().x(), label.width() / 2 + 2, width() - label.width() / 2 - 3),
			groundTop() - GopherSize - 14));
		p.setPen(Qt::NoPen);
		p.setBrush(modern::accentColor());
		p.drawRoundedRect(label, 3, 3);
		p.setPen(modern::displayColor());
		p.drawText(label, Qt::AlignCenter, text);
	}
}

void GopherStage::paintCard(QPainter& p, const GopherPad* pad, const Card& card) const
{
	auto r = cardRect(pad);
	if (r.right() < 0 || r.left() > width()) { return; }

	const auto& sample = *pad->sample();
	const bool moving = m_action == Action::MoveCard && pad == m_actionPad;
	const bool selected = pad == m_selected;
	const bool missing = !sample.loaded();

	// Hits knock the card up
	r.translate(0, -qRound(4.0 * std::sin(card.bounce * 3.14159f * 0.5f)));
	if (moving) { r.moveCenter(m_mousePos); }

	p.save();
	p.setRenderHint(QPainter::Antialiasing, false);
	if (moving) { p.setOpacity(0.85); }

	// A title strip over a waveform display, framed like the clips in the song editor
	const QRect title(r.left() + 1, r.top() + 1, r.width() - 2, TitleHeight);
	const QRect wave(r.left() + 1, title.bottom() + 1, r.width() - 2, r.bottom() - title.bottom() - 1);
	p.fillRect(title, mix(selected ? modern::activeButtonColor() : modern::buttonColor(), modern::accentColor(), 0.35 * card.bounce));
	p.fillRect(wave, modern::displayColor());
	p.setPen(modern::gridColor());
	p.drawLine(wave.left(), wave.center().y(), wave.right(), wave.center().y());

	if (!missing)
	{
		p.setPen(modern::accentColor());
		// The part that is played, the way it is played
		const auto& played = pad->sampler().sample();
		const auto size = static_cast<float>(std::max<std::size_t>(1, played.sampleSize()));
		p.setClipRect(wave);
		sample.thumbnail.visualize({.sampleRect = wave.adjusted(2, 1, -2, -1), .amplification = played.amplification(),
			.sampleStart = played.startFrame() / size, .sampleEnd = played.endFrame() / size,
			.reversed = played.reversed()}, p);
		p.setClipping(false);
		if (card.position >= 0.f)
		{
			p.setPen(QColor(255, 255, 255, 200));
			const int x = wave.left() + 2 + static_cast<int>(card.position * (wave.width() - 4));
			p.drawLine(x, wave.top(), x, wave.bottom());
		}
	}
	else if (wave.height() >= TitleHeight)
	{
		p.setPen(modern::dimTextColor());
		p.drawText(wave, Qt::AlignCenter, tr("file missing"));
	}

	const auto key = Gopher::keyName(pad->root());
	const QFontMetrics metrics(p.font());
	const int keyWidth = metrics.horizontalAdvance(key);
	const QRect text = title.adjusted(4, 0, -4, 0);
	p.setPen(selected ? modern::accentColor() : modern::dimTextColor());
	p.drawText(text, Qt::AlignRight | Qt::AlignVCenter, key);
	p.setPen(missing ? modern::dimTextColor() : modern::textColor());
	p.drawText(text.adjusted(0, 0, -keyWidth - 4, 0), Qt::AlignLeft | Qt::AlignVCenter,
		metrics.elidedText(sample.name, Qt::ElideRight, text.width() - keyWidth - 4));

	p.setBrush(Qt::NoBrush);
	p.setPen(selected ? modern::accentColor() : modern::buttonColor().lighter(135));
	p.drawRect(r.adjusted(0, 0, -1, -1));
	p.restore();
}

void GopherStage::paintGround(QPainter& p) const
{
	const QRect ground(0, groundTop(), width(), GroundHeight);
	p.setRenderHint(QPainter::Antialiasing, false);
	p.fillRect(ground, modern::sectionColor());

	// Grass, with a tuft here and there that stays in place when scrolling
	const QColor grass = mix(modern::displayColor(), modern::accentColor(), 0.45);
	p.fillRect(QRect(0, ground.top(), width(), 2), grass);
	p.setPen(grass);
	const int scroll = m_scrollBar->value();
	for (int i = scroll / 9; i * 9 - scroll < width(); ++i)
	{
		const int noise = (i * 7919 + 31) % 13;
		if (noise > 6) { continue; }
		const int x = i * 9 - scroll + noise % 5;
		const int blade = 2 + noise % 3;
		p.drawLine(x, ground.top(), x - 1, ground.top() - blade);
		p.drawLine(x + 2, ground.top(), x + 3, ground.top() - blade + 1);
	}

	// The keys each sample covers
	for (auto pad : m_pads)
	{
		const QRect bar = rangeRect(pad);
		if (bar.right() < 0 || bar.left() > width()) { continue; }
		// The gap keeps bars of neighboring keys apart
		p.fillRect(bar.adjusted(-1, 0, 1, 0), modern::sectionColor());
		p.fillRect(bar, pad == m_selected ? modern::accentColor() : quietAccent());
		if (pad->low() != pad->high())
		{
			p.fillRect(QRect(keyRect(pad->root()).center().x() - 1, bar.top() + 1, 3, bar.height() - 2), modern::displayColor());
		}
	}
	p.setRenderHint(QPainter::Antialiasing);
}

void GopherStage::paintKeyboard(QPainter& p) const
{
	const int top = keyboardTop();
	p.setRenderHint(QPainter::Antialiasing, false);
	p.fillRect(QRect(0, top, width(), WhiteKeyHeight), QColor(16, 18, 21));
	p.setRenderHint(QPainter::Antialiasing);

	// Same colors as the keys of the piano roll
	const QColor whiteKey(223, 228, 233);
	const QColor blackKey(32, 36, 41);
	const QColor played(47, 211, 127);
	const auto piano = m_gopher->instrumentTrack()->pianoModel();

	const auto paintKey = [&](int key)
	{
		const bool black = Piano::isBlackKey(key);
		const QRectF r = keyRect(key);
		if (r.right() < 0 || r.left() > width()) { return; }
		const auto pad = m_gopher->padAt(key);
		const bool target = key == m_targetKey;
		const double glow = target || piano->isKeyPressed(key) ? 1.0 : m_keyGlow[key];

		// Keys without a sample are dimmed
		QColor color = black ? blackKey : whiteKey;
		if (!pad) { color = black ? blackKey.darker(125) : whiteKey.darker(140); }
		if (key == m_hoveredKey && m_targetKey < 0) { color = black ? color.lighter(135) : mix(color, Qt::white, 0.35); }
		color = mix(color, target ? modern::accentColor() : played, glow);

		const double shrink = black ? 0.0 : 0.5;
		QPainterPath shape;
		const QRectF body = r.adjusted(shrink, -4, -shrink, 0);
		shape.addRoundedRect(body, 2.5, 2.5);
		p.save();
		p.setClipRect(QRectF(r.left() - 2, top, r.width() + 4, r.height() + 2));
		if (black)
		{
			p.fillPath(shape, QColor(12, 13, 15));
			QPainterPath face;
			face.addRoundedRect(body.adjusted(1, 0, -1, -4), 2, 2);
			p.fillPath(face, color);
		}
		else { p.fillPath(shape, color); }

		if (pad)
		{
			// A lit spot, bright on the root key of the sample
			auto spot = pad == m_selected ? modern::accentColor() : quietAccent();
			if (glow > 0.5) { spot = modern::displayColor(); }
			const bool root = key == pad->root();
			const QRectF mark(r.center().x() - (black ? 3 : 5), r.bottom() - (black ? 13 : 11), black ? 6.5 : 10.5, 4);
			p.setPen(Qt::NoPen);
			if (!root) { spot.setAlpha(110); }
			p.setBrush(spot);
			p.drawRoundedRect(mark, 1, 1);
		}
		p.restore();

		if (key % KeysPerOctave == 0)
		{
			p.setPen(glow > 0.5 ? QColor(11, 31, 20) : QColor(74, 82, 92));
			p.setFont(adjustedToPixelSize(font(), 9));
			p.drawText(r.adjusted(0, 0, 0, -13), Qt::AlignHCenter | Qt::AlignBottom, Gopher::keyName(key));
		}
	};

	for (int key = 0; key < NumKeys; ++key) { if (Piano::isWhiteKey(key)) { paintKey(key); } }
	for (int key = 0; key < NumKeys; ++key) { if (Piano::isBlackKey(key)) { paintKey(key); } }
	p.setFont(adjustedToPixelSize(font(), SMALL_FONT_SIZE));
	p.fillRect(QRect(0, top, width(), 1), QColor(0, 0, 0, 160));
}




// Playing

int GopherStage::velocityAt(int key, int y) const
{
	// Louder towards the front of the key, like the keyboard of other instruments
	const int base = m_gopher->instrumentTrack()->midiPort()->baseVelocity();
	const auto rect = keyRect(key);
	const double depth = static_cast<double>(y - rect.top()) / (rect.height() * 0.75);
	return std::clamp(static_cast<int>(base * depth), 1, base);
}

void GopherStage::playKey(int key, int velocity)
{
	if (key == m_playedKey) { return; }
	releaseKey();
	m_playedKey = key;
	m_gopher->instrumentTrack()->pianoModel()->handleKeyPress(key, velocity);
	update();
}

void GopherStage::releaseKey()
{
	if (m_playedKey < 0) { return; }
	m_gopher->instrumentTrack()->pianoModel()->handleKeyRelease(m_playedKey);
	m_playedKey = -1;
	update();
}

void GopherStage::stretch(int low, int high)
{
	if (low == m_actionPad->low() && high == m_actionPad->high()) { return; }
	if (!std::exchange(m_stretched, true)) { m_gopher->beginEdit(); }
	m_gopher->setPadRange(m_actionPad, low, high);
}

void GopherStage::mousePressEvent(QMouseEvent* event)
{
	if (event->button() != Qt::LeftButton) { return; }
	const auto pos = position(event);
	m_pressPos = m_mousePos = pos;

	if (pos.y() >= keyboardTop())
	{
		const int key = keyAt(pos);
		m_action = Action::PlayKey;
		if (auto pad = m_gopher->padAt(key)) { selectPad(pad); }
		playKey(key, velocityAt(key, pos.y()));
		return;
	}

	// Only keys answer the question which one a sample should go to
	m_view->stopWaitingForKey();

	Action end = Action::None;
	if (auto pad = rangeEndAt(pos, end))
	{
		selectPad(pad);
		m_stretched = false;
		m_action = end;
		m_actionPad = pad;
		return;
	}

	auto pad = cardAt(pos);
	selectPad(pad);
	if (pad && (event->modifiers() & Qt::ShiftModifier)) { m_view->waitForKey(pad); }
	else if (pad)
	{
		m_action = Action::PressCard;
		m_actionPad = pad;
		playKey(pad->root(), m_gopher->instrumentTrack()->midiPort()->baseVelocity());
	}
}

void GopherStage::mouseDoubleClickEvent(QMouseEvent* event)
{
	const bool edit = event->button() == Qt::LeftButton && !(event->modifiers() & Qt::ShiftModifier);
	auto pad = edit && position(event).y() < groundTop() ? cardAt(position(event)) : nullptr;
	if (pad) { m_view->editPad(pad); }
	else { mousePressEvent(event); }
}

void GopherStage::mouseMoveEvent(QMouseEvent* event)
{
	const auto pos = position(event);
	m_mousePos = pos;

	switch (m_action)
	{
	case Action::PlayKey:
	{
		const int key = keyAt(QPoint(pos.x(), std::max(pos.y(), keyboardTop())));
		playKey(key, velocityAt(key, pos.y()));
		return;
	}
	case Action::PressCard:
		if ((pos - m_pressPos).manhattanLength() < QApplication::startDragDistance()) { return; }
		releaseKey();
		m_action = Action::MoveCard;
		setCursor(Qt::ClosedHandCursor);
		[[fallthrough]];
	case Action::MoveCard:
		scrollAtEdges(pos.x());
		setTargetKey(rect().contains(pos) ? keyAt(pos) : -1);
		update();
		return;
	case Action::StretchLow:
		scrollAtEdges(pos.x());
		stretch(keyAt(QPoint(pos.x(), 0)), m_actionPad->high());
		return;
	case Action::StretchHigh:
		scrollAtEdges(pos.x());
		stretch(m_actionPad->low(), keyAt(QPoint(pos.x(), 0)));
		return;
	case Action::None:
		break;
	}

	Action end = Action::None;
	const int hovered = pos.y() >= keyboardTop() && pos.y() < height() - ScrollBarHeight ? keyAt(pos) : -1;
	setCursor(rangeEndAt(pos, end) ? Qt::SizeHorCursor
		: hovered < 0 && cardAt(pos) ? Qt::OpenHandCursor : Qt::ArrowCursor);
	if (hovered != m_hoveredKey)
	{
		m_hoveredKey = hovered;
		update();
	}
}

void GopherStage::mouseReleaseEvent(QMouseEvent* event)
{
	if (event->button() != Qt::LeftButton) { return; }
	releaseKey();
	if (m_action == Action::MoveCard)
	{
		const int key = m_targetKey;
		auto pad = m_actionPad;
		setTargetKey(-1);
		if (key >= 0 && key != pad->root())
		{
			m_gopher->beginEdit();
			m_gopher->movePad(pad, key);
		}
	}
	m_action = Action::None;
	m_actionPad = nullptr;
	setCursor(Qt::ArrowCursor);
	update();
}

void GopherStage::leaveEvent(QEvent*)
{
	if (m_hoveredKey >= 0)
	{
		m_hoveredKey = -1;
		update();
	}
}

void GopherStage::wheelEvent(QWheelEvent* event)
{
	// The keyboard only goes sideways, so use whichever direction is scrolled
	const auto pixels = event->pixelDelta();
	const auto angle = event->angleDelta();
	const int delta = !pixels.isNull()
		? (std::abs(pixels.x()) > std::abs(pixels.y()) ? pixels.x() : pixels.y())
		: (std::abs(angle.x()) > std::abs(angle.y()) ? angle.x() : angle.y()) / 2;
	m_scrollBar->setValue(m_scrollBar->value() - delta);
	event->accept();
}

void GopherStage::contextMenuEvent(QContextMenuEvent* event)
{
	const auto pos = event->pos();
	if (event->reason() == QContextMenuEvent::Mouse && pos.y() < groundTop())
	{
		auto pad = cardAt(pos);
		if (!pad) { return; }
		selectPad(pad);
		m_view->showKeyMenu(pad->root(), event->globalPos());
		return;
	}
	const int key = event->reason() == QContextMenuEvent::Mouse ? keyAt(pos)
		: m_selected ? m_selected->root() : Gopher::FirstKey;
	if (auto pad = m_gopher->padAt(key)) { selectPad(pad); }
	m_view->showKeyMenu(key, event->globalPos());
}

bool GopherStage::event(QEvent* event)
{
	if (event->type() == QEvent::ToolTip)
	{
		const auto help = static_cast<QHelpEvent*>(event);
		Action end = Action::None;
		auto pad = rangeEndAt(help->pos(), end);
		if (pad) { QToolTip::showText(help->globalPos(), tr("Drag to stretch the sample over more keys, which changes its pitch"), this); }
		else if ((pad = cardAt(help->pos())))
		{
			const auto& sample = *pad->sample();
			const auto keys = pad->low() == pad->high() ? Gopher::keyName(pad->root())
				: tr("%1 to %2, original pitch on %3").arg(Gopher::keyName(pad->low()), Gopher::keyName(pad->high()),
					Gopher::keyName(pad->root()));
			QToolTip::showText(help->globalPos(), QString("%1\n%2\n%3").arg(
				sample.file.isEmpty() ? sample.name : PathUtil::toAbsolute(sample.file), keys,
				tr("Click to play, double-click to edit, drag to another key,\nShift+click to move it to the next key you play")), this);
		}
		else { QToolTip::hideText(); }
		return true;
	}
	return QWidget::event(event);
}

void GopherStage::keyPressEvent(QKeyEvent* event)
{
	// Not while editing, where it is more likely meant for something in the editor
	if (m_selected && !m_view->isEditing() && (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace))
	{
		m_gopher->beginEdit();
		m_gopher->removePad(m_selected);
		return;
	}
	if (event->key() == Qt::Key_Escape && m_view->isWaitingForKey())
	{
		m_view->stopWaitingForKey();
		return;
	}
	if (event->key() == Qt::Key_Escape && m_view->isEditing())
	{
		m_view->editPad(nullptr);
		return;
	}
	// The hidden keyboard of the window knows which computer keys are which notes
	if (auto window = m_view->instrumentTrackWindow()) { window->pianoView()->keyPressEvent(event); }
	update();
}

void GopherStage::keyReleaseEvent(QKeyEvent* event)
{
	if (auto window = m_view->instrumentTrackWindow()) { window->pianoView()->keyReleaseEvent(event); }
	update();
}

void GopherStage::focusInEvent(QFocusEvent*)
{
	m_gopher->instrumentTrack()->autoAssignMidiDevice(true);
}

void GopherStage::focusOutEvent(QFocusEvent*)
{
	// Key releases don't arrive anymore, so let go of everything
	m_playedKey = -1;
	auto piano = m_gopher->instrumentTrack()->pianoModel();
	for (int key = 0; key < NumKeys; ++key)
	{
		if (piano->isKeyPressed(key)) { piano->handleKeyRelease(key); }
	}
	update();
}




// Dropping samples

void GopherStage::dragEnterEvent(QDragEnterEvent* event)
{
	if (!m_view->canDrop(event))
	{
		event->ignore();
		return;
	}
	setTargetKey(keyAt(position(event)));
	event->acceptProposedAction();
}

void GopherStage::dragMoveEvent(QDragMoveEvent* event)
{
	scrollAtEdges(position(event).x());
	setTargetKey(keyAt(position(event)));
	event->acceptProposedAction();
}

void GopherStage::dragLeaveEvent(QDragLeaveEvent*)
{
	setTargetKey(-1);
}

void GopherStage::dropEvent(QDropEvent* event)
{
	const int key = keyAt(position(event));
	setTargetKey(-1);
	if (m_view->drop(event, key)) { event->accept(); }
	else { event->ignore(); }
}

} // namespace lmms::gui
