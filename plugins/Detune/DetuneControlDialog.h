/*
 * DetuneControlDialog.h - editor for the multi-voice unison detune effect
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

#ifndef LMMS_GUI_DETUNE_CONTROL_DIALOG_H
#define LMMS_GUI_DETUNE_CONTROL_DIALOG_H

#include <QPointF>

#include "EffectControlDialog.h"
#include "WheelAccumulator.h"

namespace lmms
{

class DetuneControls;

namespace gui
{

class DetuneControlDialog : public EffectControlDialog
{
	Q_OBJECT
public:
	DetuneControlDialog(DetuneControls* controls);
	~DetuneControlDialog() override = default;
};


//! Interactive unison constellation & voice fan visualizer.
//! Plots every active voice in stereo (horizontal) x detune (vertical) space with harmonic
//! prism arcs, live drift animation, scatter trails, a stereo scope ribbon and a phase
//! correlation bar. Drag to shape Detune (vertical) and Width (horizontal), scroll to change
//! Voices, double-click to reset.
class DetuneDisplay : public QWidget
{
	Q_OBJECT
public:
	DetuneDisplay(DetuneControls* controls, QWidget* parent);
	~DetuneDisplay() override = default;

	QSize sizeHint() const override { return QSize(560, 212); }

protected:
	void paintEvent(QPaintEvent*) override;
	void mousePressEvent(QMouseEvent*) override;
	void mouseMoveEvent(QMouseEvent*) override;
	void mouseReleaseEvent(QMouseEvent*) override;
	void mouseDoubleClickEvent(QMouseEvent*) override;
	void wheelEvent(QWheelEvent*) override;
#if (QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))
	void enterEvent(QEnterEvent*) override;
#else
	void enterEvent(QEvent*) override;
#endif
	void leaveEvent(QEvent*) override;

private:
	void tick();
	QRectF plotRect() const;

	DetuneControls* m_controls;
	double m_animTime = 0.0;
	float m_smoothEnergy = 0.f;
	float m_correlation = 1.f;
	bool m_hovered = false;
	bool m_dragging = false;
	QPointF m_dragStart;
	float m_detuneAtPress = 0.f;
	float m_widthAtPress = 0.f;

	WheelAccumulator m_wheelSteps;
};

} // namespace gui

} // namespace lmms

#endif // LMMS_GUI_DETUNE_CONTROL_DIALOG_H
