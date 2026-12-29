/*
 * GopherStage.h - keyboard of the Gopher with the samples floating above it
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

#ifndef LMMS_GUI_GOPHER_STAGE_H
#define LMMS_GUI_GOPHER_STAGE_H

#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>
#include <array>
#include <unordered_map>
#include <vector>

#include "Gopher.h"
#include "GopherArt.h"

class QScrollBar;

namespace lmms::gui
{

class GopherView;

//! The keyboard, the ground above it where samples are stretched over keys, and the sample cards
//! floating on strings above their root keys
class GopherStage : public QWidget
{
	Q_OBJECT
public:
	GopherStage(Gopher* gopher, GopherView* view);

	GopherPad* selectedPad() const { return m_selected; }
	void selectPad(GopherPad* pad);
	void scrollToKey(int key);

	//! Geometry in widget coordinates, also used by the tests
	QRect keyRect(int key) const;
	QRect cardRect(const GopherPad* pad) const;
	QRect rangeRect(const GopherPad* pad) const;
	int keyAt(const QPoint& pos) const;
	//! Top of the ground and the keyboard, which stay visible while a sample is edited
	int groundTop() const;

signals:
	void padSelected(lmms::GopherPad* pad);

protected:
	bool event(QEvent* event) override;
	void paintEvent(QPaintEvent* event) override;
	void resizeEvent(QResizeEvent* event) override;
	void showEvent(QShowEvent* event) override;
	void hideEvent(QHideEvent* event) override;
	void mousePressEvent(QMouseEvent* event) override;
	void mouseDoubleClickEvent(QMouseEvent* event) override;
	void mouseMoveEvent(QMouseEvent* event) override;
	void mouseReleaseEvent(QMouseEvent* event) override;
	void leaveEvent(QEvent* event) override;
	void wheelEvent(QWheelEvent* event) override;
	void contextMenuEvent(QContextMenuEvent* event) override;
	void keyPressEvent(QKeyEvent* event) override;
	void keyReleaseEvent(QKeyEvent* event) override;
	void focusInEvent(QFocusEvent* event) override;
	void focusOutEvent(QFocusEvent* event) override;
	void dragEnterEvent(QDragEnterEvent* event) override;
	void dragMoveEvent(QDragMoveEvent* event) override;
	void dragLeaveEvent(QDragLeaveEvent* event) override;
	void dropEvent(QDropEvent* event) override;

private:
	enum class Action { None, PlayKey, PressCard, MoveCard, StretchLow, StretchHigh };

	//! Animation state of a card
	struct Card
	{
		int lane = 0;
		unsigned hits = 0;
		float bounce = 0.f; //!< 1 right after a hit, falling to 0
		float position = -1.f;
	};

	int keyboardTop() const;
	void updateScrollRange();
	void kitChanged();
	//! Spread the cards over lanes, so that cards on neighboring keys don't cover each other
	void layoutCards();
	void animate();
	void playKey(int key, int velocity);
	void releaseKey();
	void stretch(int low, int high);
	int velocityAt(int key, int y) const;
	GopherPad* cardAt(const QPoint& pos) const;
	//! The pad whose end is at @p pos on the ground, and which end
	GopherPad* rangeEndAt(const QPoint& pos, Action& end) const;
	//! Show where a sample would go (-1 for nowhere)
	void setTargetKey(int key);
	void scrollAtEdges(int x);

	void paintKeyboard(QPainter& p) const;
	void paintGround(QPainter& p) const;
	void paintCard(QPainter& p, const GopherPad* pad, const Card& card) const;

	Gopher* m_gopher;
	GopherView* m_view;
	QScrollBar* m_scrollBar;
	bool m_placed = false; //!< whether the initial scroll position has been set

	std::vector<GopherPad*> m_pads;
	std::unordered_map<const GopherPad*, Card> m_cards;
	int m_laneCount = 1;
	GopherPad* m_selected = nullptr;

	Action m_action = Action::None;
	GopherPad* m_actionPad = nullptr;
	bool m_stretched = false; //!< whether the undo step of stretching has been added
	QPoint m_pressPos;
	QPoint m_mousePos;
	int m_playedKey = -1;
	int m_hoveredKey = -1;
	int m_targetKey = -1;

	QTimer m_timer;
	QElapsedTimer m_clock;
	std::array<unsigned, NumKeys> m_keyHits = {};
	std::array<float, NumKeys> m_keyGlow = {};

	// The gopher peeks out at the key that was played last, or where a sample is about to go
	int m_gopherKey = -1;
	float m_gopherRise = 0.f;
	float m_gopherStay = 0.f; //!< seconds until it goes back down
	GopherMood m_gopherMood = GopherMood::Happy;
};

} // namespace lmms::gui

#endif // LMMS_GUI_GOPHER_STAGE_H
