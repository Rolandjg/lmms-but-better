/*
 * SingleFilterControlDialog.h - editor for the single multi-mode filter effect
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

#ifndef LMMS_SINGLE_FILTER_CONTROL_DIALOG_H
#define LMMS_SINGLE_FILTER_CONTROL_DIALOG_H

#include <QWidget>
#include <vector>

#include <fftw3.h>

#include "EffectControlDialog.h"
#include "WheelAccumulator.h"

namespace lmms
{

class SingleFilterControls;

namespace gui
{

//! Interactive frequency response curve, live pre/post FFT spectrum, and modulated cutoff indicator
class SingleFilterDisplay : public QWidget
{
	Q_OBJECT
public:
	SingleFilterDisplay(SingleFilterControls* controls, QWidget* parent);
	~SingleFilterDisplay() override;

	QSize sizeHint() const override { return QSize(560, 162); }

protected:
	void paintEvent(QPaintEvent*) override;
	void mousePressEvent(QMouseEvent* event) override;
	void mouseMoveEvent(QMouseEvent* event) override;
	void mouseReleaseEvent(QMouseEvent* event) override;
	void mouseDoubleClickEvent(QMouseEvent* event) override;
	void wheelEvent(QWheelEvent* event) override;

private:
	void tick();
	void rebuildCurvesIfNeeded();
	QRectF plotRect() const;
	double freqToX(double freq) const;
	double xToFreq(double x) const;
	double dbToY(double db) const;
	QPointF handlePosition() const;

	SingleFilterControls* m_controls;

	// Cached frequency responses (only recomputed when filter params change)
	bool m_curveDirty = true;
	int m_cachedType = -1;
	float m_cachedCutoff = -1.f;
	float m_cachedRes = -1.f;
	float m_cachedMorph = -1.f;
	float m_cachedStereo = -999.f;
	float m_cachedSr = 0.f;
	std::vector<float> m_mainCurveDb;
	std::vector<float> m_leftCurveDb;
	std::vector<float> m_rightCurveDb;

	// FFT spectrum analysis state (pre & post)
	fftwf_plan m_fftPlan = nullptr;
	float* m_fftIn = nullptr;
	fftwf_complex* m_fftOut = nullptr;
	std::vector<float> m_window;
	std::vector<float> m_smoothSpecIn;
	std::vector<float> m_smoothSpecOut;

	bool m_dragging = false;
	WheelAccumulator m_wheelSteps;
};


class SingleFilterControlDialog : public EffectControlDialog
{
	Q_OBJECT
public:
	SingleFilterControlDialog(SingleFilterControls* controls);
	~SingleFilterControlDialog() override = default;
};

} // namespace gui

} // namespace lmms

#endif // LMMS_SINGLE_FILTER_CONTROL_DIALOG_H
