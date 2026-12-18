/*
 * GranularPitchShifterControlDialog.h
 *
 * Copyright (c) 2024 Lost Robot <r94231/at/gmail/dot/com>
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

#ifndef LMMS_GRANULAR_PITCH_SHIFTER_CONTROL_DIALOG_H
#define LMMS_GRANULAR_PITCH_SHIFTER_CONTROL_DIALOG_H

#include <QPointer>
#include <QTextEdit>
#include <QWidget>

#include "EffectControlDialog.h"
#include "WheelAccumulator.h"

namespace lmms
{

class GranularPitchShifterControls;

namespace gui
{

//! Live grain cloud, pitch shift, and window envelope visualizer with direct drag/scroll control
class PitchShifterDisplay : public QWidget
{
	Q_OBJECT
public:
	PitchShifterDisplay(GranularPitchShifterControls* controls, QWidget* parent);

	QSize sizeHint() const override { return QSize(560, 158); }

protected:
	void paintEvent(QPaintEvent*) override;
	void mousePressEvent(QMouseEvent* event) override;
	void mouseMoveEvent(QMouseEvent* event) override;
	void mouseReleaseEvent(QMouseEvent* event) override;
	void mouseDoubleClickEvent(QMouseEvent* event) override;
	void wheelEvent(QWheelEvent* event) override;

private:
	void tick();
	QRectF plotRect() const;

	GranularPitchShifterControls* m_controls;
	bool m_dragging = false;
	bool m_fineDrag = false;
	enum class DragAxis { None, Vertical, Horizontal };
	DragAxis m_dragAxis = DragAxis::None;
	static constexpr int DragDeadZonePx = 4;
	QPoint m_dragStart;
	float m_startPitch = 0.f;
	float m_startFine = 0.f;
	float m_startSpray = 0.f;
	double m_animTime = 0.0;
	float m_smoothEnergy = 0.f;
	static constexpr int StaleTickLimit = 8; // ~250 ms at the 33 ms tick
	unsigned m_lastSerial = 0;
	int m_staleTicks = 0;
	bool m_liveStale = true;
	WheelAccumulator m_wheelSteps;
};


class GranularPitchShifterControlDialog : public EffectControlDialog
{
	Q_OBJECT
public:
	GranularPitchShifterControlDialog(GranularPitchShifterControls* controls);
	~GranularPitchShifterControlDialog() override = default;

public slots:
	void showHelpWindow();
};


class GranularPitchShifterHelpView : public QTextEdit
{
	Q_OBJECT
public:
	static GranularPitchShifterHelpView* getInstance()
	{
		// Heap-allocated and tracked via QPointer: addWindowedWidget() reparents the
		// help view under MainWindow's MDI SubWindow, so Qt deletes it on shutdown.
		static QPointer<GranularPitchShifterHelpView> instance;
		if (!instance)
		{
			instance = new GranularPitchShifterHelpView();
		}
		return instance;
	}

private:
	GranularPitchShifterHelpView();
	static QString s_helpText;
};

} // namespace gui

} // namespace lmms

#endif // LMMS_GRANULAR_PITCH_SHIFTER_CONTROL_DIALOG_H
