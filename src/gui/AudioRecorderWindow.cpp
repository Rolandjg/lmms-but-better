/*
 * AudioRecorderWindow.cpp - LMMS-themed audio recording window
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

#include "AudioRecorderWindow.h"

#include <algorithm>
#include <cmath>
#include <deque>

#include <QCloseEvent>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QShowEvent>
#include <QStackedWidget>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include "AudioEngine.h"
#include "AutomatableModel.h"
#include "ComboBoxModel.h"
#include "Engine.h"
#include "FileRevealer.h"
#include "FontHelper.h"
#include "Knob.h"
#include "LcdWidget.h"
#include "ModernWidgets.h"
#include "SampleBuffer.h"
#include "SamplePlayHandle.h"
#include "SampleTrack.h"
#include "Song.h"
#include "Track.h"
#include "embed.h"
#include "lmms_math.h"

namespace lmms::gui
{

namespace
{

constexpr float MeterMinDb = -60.0f;
constexpr float MeterMaxDb = 0.0f;

// LMMS recording/clipping crimson (matches PositionLine::recordingColor & Fader::peakClip in style.css)
const QColor kRecordRed{255, 82, 92};
const QColor kRecordRedFill{229, 72, 77};
const QColor kMeterWarn{230, 228, 90};

constexpr int kCountInBarsOptions[] = {0, 1, 2, 4};

int countInBarsToIndex(int bars)
{
	for (int i = 0; i < 4; ++i)
	{
		if (kCountInBarsOptions[i] == bars) { return i; }
	}
	return 1;
}

float linearToMeterNorm(float lin)
{
	if (lin <= 1e-6f) { return 0.0f; }
	const float db = ampToDbfs(lin);
	return std::clamp((db - MeterMinDb) / (MeterMaxDb - MeterMinDb), 0.0f, 1.0f);
}

QString formatDb(float lin)
{
	if (lin <= 1e-5f) { return QStringLiteral("-inf"); }
	const float db = ampToDbfs(lin);
	return QStringLiteral("%1 dB").arg(db, 0, 'f', 1);
}

QString formatDuration(double seconds)
{
	const double clamped = std::max(0.0, seconds);
	const int totalMs = static_cast<int>(std::llround(clamped * 1000.0));
	const int mins = totalMs / 60000;
	const int secs = (totalMs % 60000) / 1000;
	const int hundredths = (totalMs % 1000) / 10;
	return QStringLiteral("%1:%2.%3")
		.arg(mins, 2, 10, QChar('0'))
		.arg(secs, 2, 10, QChar('0'))
		.arg(hundredths, 2, 10, QChar('0'));
}

QString bitDepthLabel(AudioRecorder::BitDepth depth)
{
	switch (depth)
	{
	case AudioRecorder::BitDepth::Int16: return QObject::tr("16-bit");
	case AudioRecorder::BitDepth::Int24: return QObject::tr("24-bit");
	case AudioRecorder::BitDepth::Float32: return QObject::tr("32f");
	}
	return {};
}

QLabel* makeFieldLabel(const QString& text, QWidget* parent)
{
	auto* lbl = new QLabel(text, parent);
	lbl->setObjectName(QStringLiteral("recorderFieldLabel"));
	lbl->setFont(adjustedToPixelSize(lbl->font(), SMALL_FONT_SIZE));
	lbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
	return lbl;
}

QFrame* makeToolbarSeparator(QWidget* parent)
{
	auto* sep = new QFrame(parent);
	sep->setObjectName(QStringLiteral("recorderToolbarSep"));
	sep->setFixedSize(1, 20);
	return sep;
}

QToolButton* makeCompactIconButton(const QIcon& icon, const QString& tooltip, QWidget* parent)
{
	auto* btn = new QToolButton(parent);
	btn->setObjectName(QStringLiteral("recorderIconButton"));
	btn->setIcon(icon);
	btn->setIconSize(QSize(14, 14));
	btn->setFixedSize(22, 22);
	btn->setToolTip(tooltip);
	btn->setFocusPolicy(Qt::NoFocus);
	return btn;
}

void repolish(QWidget* w)
{
	if (!w || !w->style()) { return; }
	w->style()->unpolish(w);
	w->style()->polish(w);
	w->update();
}

} // namespace

//! High-DPI live oscilloscope & recording waveform monitor painted in LMMS display style.
class LiveWaveformDisplay : public QWidget
{
public:
	explicit LiveWaveformDisplay(AudioRecorder* recorder, QWidget* parent = nullptr)
		: QWidget(parent)
		, m_recorder(recorder)
	{
		setMinimumHeight(124);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	}

	void sampleRollingHistory()
	{
		if (!m_recorder) { return; }
		const float peak = std::max(m_recorder->peakLeft(), m_recorder->peakRight());
		m_rollingPeaks.push_back(peak);
		while (m_rollingPeaks.size() > MaxRollingPoints)
		{
			m_rollingPeaks.pop_front();
		}
	}

	void setCountIn(int remaining, int total)
	{
		m_countInRemaining = remaining;
		m_countInTotal = total;
		update();
	}

protected:
	void paintEvent(QPaintEvent*) override
	{
		QPainter p(this);
		const QRectF r(rect());
		modern::paintDisplay(p, r, 8, 4);
		p.setRenderHint(QPainter::Antialiasing, true);

		const float midY = static_cast<float>(r.center().y());
		const float halfH = static_cast<float>(r.height()) * 0.43f;

		// Center 0-crossing axis
		p.setPen(QPen(QColor(255, 255, 255, 36), 1.0));
		p.drawLine(QPointF(r.left() + 2, midY), QPointF(r.right() - 2, midY));

		if (!m_recorder) { return; }

		const auto state = m_recorder->state();
		const bool isRec = (state == AudioRecorder::State::Recording || state == AudioRecorder::State::Paused);
		const QFont smallFont = adjustedToPixelSize(p.font(), SMALL_FONT_SIZE);

		// Threshold guide overlays (Noise Gate & Auto-Start Trigger)
		auto drawThresholdGuide = [&](float db, QColor color, const QString& label) {
			const float lin = std::clamp(dbfsToAmp(db), 0.0f, 1.0f);
			const float dy = lin * halfH;
			color.setAlpha(170);
			p.setPen(QPen(color, 1.0, Qt::DashLine));
			p.drawLine(QPointF(r.left() + 3, midY - dy), QPointF(r.right() - 3, midY - dy));
			p.drawLine(QPointF(r.left() + 3, midY + dy), QPointF(r.right() - 3, midY + dy));
			p.setFont(smallFont);
			p.drawText(QPointF(r.left() + 6, std::max<float>(r.top() + 12.0f, midY - dy - 2.0f)), label);
		};

		if (m_recorder->noiseGateEnabled())
		{
			drawThresholdGuide(m_recorder->noiseGateThresholdDb(), modern::secondaryColor(),
				QStringLiteral("GATE %1 dB").arg(m_recorder->noiseGateThresholdDb(), 0, 'f', 0));
		}
		if (m_recorder->thresholdStartEnabled() && !isRec)
		{
			drawThresholdGuide(m_recorder->thresholdStartDb(), modern::warningColor(),
				QStringLiteral("TRIG %1 dB").arg(m_recorder->thresholdStartDb(), 0, 'f', 0));
		}

		if (isRec)
		{
			const auto& peaks = m_recorder->liveWaveformPeaks();
			const int w = std::max(1, static_cast<int>(r.width()) - 6);
			const float leftX = static_cast<float>(r.left()) + 3.0f;

			// Subtle recording tint inside display
			QColor wash = kRecordRedFill;
			wash.setAlpha(20);
			p.fillRect(r.adjusted(1, 1, -1, -1), wash);

			if (!peaks.empty())
			{
				const std::size_t n = peaks.size();
				const int drawW = std::max(2, std::min(w, static_cast<int>(n * 2)));
				p.setPen(QPen(kRecordRed, 1.25));

				for (int x = 0; x < drawW; ++x)
				{
					const std::size_t i0 = static_cast<std::size_t>((static_cast<double>(x) / drawW) * n);
					const std::size_t i1 = std::min(n,
						std::max(i0 + 1, static_cast<std::size_t>((static_cast<double>(x + 1) / drawW) * n)));
					float lo = 0.0f;
					float hi = 0.0f;
					for (std::size_t k = i0; k < i1; ++k)
					{
						lo = std::min(lo, peaks[k].min);
						hi = std::max(hi, peaks[k].max);
					}
					const float y1 = midY - std::clamp(hi, -1.0f, 1.0f) * halfH;
					const float y2 = midY - std::clamp(lo, -1.0f, 1.0f) * halfH;
					p.drawLine(QPointF(leftX + x, y1), QPointF(leftX + x, std::max(y1 + 1.0f, y2)));
				}

				const float headX = leftX + drawW;
				p.setPen(QPen(modern::textColor(), 1.2));
				p.drawLine(QPointF(headX, r.top() + 3), QPointF(headX, r.bottom() - 3));
			}

			// Corner recording status readout
			QFont badgeFont = smallFont;
			badgeFont.setBold(true);
			p.setFont(badgeFont);
			const QString info = (state == AudioRecorder::State::Paused)
				? tr("PAUSED  %1").arg(formatDuration(m_recorder->recordedSeconds()))
				: tr("REC  %1").arg(formatDuration(m_recorder->recordedSeconds()));
			const QRectF textRect = r.adjusted(8, 5, -8, -5);
			p.setPen(state == AudioRecorder::State::Paused ? modern::warningColor() : kRecordRed);
			p.drawText(textRect, Qt::AlignTop | Qt::AlignRight, info);
			if (state == AudioRecorder::State::Recording)
			{
				const int tw = QFontMetrics(badgeFont).horizontalAdvance(info);
				p.setPen(Qt::NoPen);
				p.setBrush(kRecordRed);
				p.drawEllipse(QPointF(textRect.right() - tw - 7.0, textRect.top() + 6.0), 3.0, 3.0);
			}
		}
		else
		{
			// Live input rolling envelope + oscilloscope trace in LMMS green
			const float leftX = static_cast<float>(r.left()) + 3.0f;
			const float drawW = static_cast<float>(r.width()) - 6.0f;

			if (m_rollingPeaks.size() >= 2)
			{
				const float stepX = drawW / static_cast<float>(MaxRollingPoints - 1);
				const float startX = leftX + drawW - stepX * static_cast<float>(m_rollingPeaks.size() - 1);
				QPainterPath fillPath;
				fillPath.moveTo(startX, midY);
				for (std::size_t i = 0; i < m_rollingPeaks.size(); ++i)
				{
					const float x = startX + stepX * static_cast<float>(i);
					const float y = midY - std::clamp(m_rollingPeaks[i], 0.0f, 1.0f) * halfH;
					fillPath.lineTo(x, y);
				}
				for (int i = static_cast<int>(m_rollingPeaks.size()) - 1; i >= 0; --i)
				{
					const float x = startX + stepX * static_cast<float>(i);
					const float y = midY + std::clamp(m_rollingPeaks[static_cast<std::size_t>(i)], 0.0f, 1.0f) * halfH;
					fillPath.lineTo(x, y);
				}
				fillPath.closeSubpath();
				QColor envFill = modern::accentColor();
				envFill.setAlpha(36);
				p.fillPath(fillPath, envFill);
			}

			const auto& scope = m_recorder->scopeBuffer();
			const std::size_t wp = scope.writePosition();
			constexpr std::size_t TraceSamples = 512;
			QPainterPath traceL;
			for (std::size_t i = 0; i < TraceSamples; ++i)
			{
				const std::size_t idx = (wp + ScopeBuffer::Size - TraceSamples + i) % ScopeBuffer::Size;
				const float s = std::clamp(scope.left(idx), -1.0f, 1.0f);
				const float x = leftX + (static_cast<float>(i) / (TraceSamples - 1)) * drawW;
				const float y = midY - s * halfH;
				if (i == 0) { traceL.moveTo(x, y); }
				else { traceL.lineTo(x, y); }
			}
			p.setPen(QPen(modern::accentColor(), 1.4));
			p.drawPath(traceL);

			p.setFont(smallFont);
			p.setPen(modern::dimTextColor());
			const QString hint = m_recorder->isInputStreamOpen()
				? tr("INPUT MONITOR")
				: tr("INPUT IDLE");
			p.drawText(r.adjusted(8, 5, -8, -5), Qt::AlignTop | Qt::AlignRight, hint);
		}

		// Count-In / Waiting-For-Signal HUD overlay
		if (state == AudioRecorder::State::CountIn && m_countInRemaining > 0)
		{
			QColor veil = modern::displayColor();
			veil.setAlpha(185);
			p.fillRect(r.adjusted(1, 1, -1, -1), veil);

			QFont bigFont = adjustedToPixelSize(p.font(), 40);
			bigFont.setBold(true);
			p.setFont(bigFont);
			p.setPen(modern::warningColor());
			p.drawText(r.adjusted(0, -8, 0, -8), Qt::AlignCenter, QString::number(m_countInRemaining));

			QFont subFont = adjustedToPixelSize(p.font(), DEFAULT_FONT_SIZE);
			subFont.setBold(true);
			p.setFont(subFont);
			p.setPen(modern::textColor());
			p.drawText(r.adjusted(0, 0, 0, -10), Qt::AlignBottom | Qt::AlignHCenter, tr("COUNT-IN"));
		}
		else if (state == AudioRecorder::State::WaitingForSignal)
		{
			QColor veil = modern::displayColor();
			veil.setAlpha(140);
			p.fillRect(r.adjusted(1, 1, -1, -1), veil);

			QFont subFont = adjustedToPixelSize(p.font(), DEFAULT_FONT_SIZE);
			subFont.setBold(true);
			p.setFont(subFont);
			p.setPen(modern::warningColor());
			const QString waitText = (m_recorder->recordingMode() == AudioRecorder::RecordingMode::PunchInOutLoop)
				? tr("WAITING FOR PUNCH-IN LOOP MARKER")
				: tr("ARMED — SIGNAL ABOVE %1 dB STARTS RECORDING")
					.arg(m_recorder->thresholdStartDb(), 0, 'f', 0);
			p.drawText(r, Qt::AlignCenter, waitText);
		}
	}

private:
	static constexpr std::size_t MaxRollingPoints = 180;
	AudioRecorder* m_recorder = nullptr;
	std::deque<float> m_rollingPeaks;
	int m_countInRemaining = 0;
	int m_countInTotal = 0;
};

//! Dual vertical stereo dBFS Peak + RMS level meter matching LMMS Mixer / ModernMeter palette.
class StereoLevelMeterWidget : public QWidget
{
public:
	explicit StereoLevelMeterWidget(AudioRecorder* recorder, QWidget* parent = nullptr)
		: QWidget(parent)
		, m_recorder(recorder)
	{
		setFixedWidth(72);
		setMinimumHeight(124);
		setCursor(Qt::PointingHandCursor);
		setToolTip(tr("Input level meter (L / R). Click to reset CLIP indicator."));
	}

	void tick()
	{
		if (!m_recorder) { return; }
		const float pL = m_recorder->peakLeft();
		const float pR = m_recorder->peakRight();
		const float rL = m_recorder->rmsLeft();
		const float rR = m_recorder->rmsRight();

		m_dispPeakL = std::max(pL, m_dispPeakL * 0.86f);
		m_dispPeakR = std::max(pR, m_dispPeakR * 0.86f);
		m_dispRmsL = std::max(rL, m_dispRmsL * 0.88f);
		m_dispRmsR = std::max(rR, m_dispRmsR * 0.88f);

		if (pL >= m_holdL) { m_holdL = pL; m_holdTimerL = 35; }
		else if (m_holdTimerL > 0) { --m_holdTimerL; }
		else { m_holdL *= 0.92f; }

		if (pR >= m_holdR) { m_holdR = pR; m_holdTimerR = 35; }
		else if (m_holdTimerR > 0) { --m_holdTimerR; }
		else { m_holdR *= 0.92f; }

		update();
	}

protected:
	void mousePressEvent(QMouseEvent* event) override
	{
		if (m_recorder)
		{
			m_recorder->resetClipIndicator();
			m_holdL = 0.0f;
			m_holdR = 0.0f;
			update();
		}
		QWidget::mousePressEvent(event);
	}

	void paintEvent(QPaintEvent*) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing, true);

		const QRectF bg = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
		p.setPen(QPen(QColor(0, 0, 0, 200), 1.0));
		p.setBrush(modern::displayColor());
		p.drawRoundedRect(bg, 2, 2);

		const bool clipped = m_recorder && m_recorder->clipped();
		const QRectF clipRect(bg.left() + 5, bg.top() + 4, bg.width() - 10, 13);
		p.setPen(QPen(modern::sectionBorder(), 1.0));
		p.setBrush(clipped ? kRecordRedFill : modern::sectionColor());
		p.drawRoundedRect(clipRect, 2, 2);

		QFont smallFont = adjustedToPixelSize(p.font(), SMALL_FONT_SIZE);
		smallFont.setBold(true);
		p.setFont(smallFont);
		p.setPen(clipped ? Qt::white : modern::dimTextColor());
		p.drawText(clipRect, Qt::AlignCenter, QStringLiteral("CLIP"));

		const float meterTop = static_cast<float>(clipRect.bottom()) + 5.0f;
		const float meterBottom = static_cast<float>(bg.bottom()) - 17.0f;
		const float meterH = std::max(20.0f, meterBottom - meterTop);

		const float barW = 13.0f;
		const QRectF leftBar(bg.left() + 6, meterTop, barW, meterH);
		const QRectF rightBar(leftBar.right() + 3, meterTop, barW, meterH);

		// Matches LMMS Fader peakOk / peakWarn / peakClip colors in style.css
		QLinearGradient grad(0, meterBottom, 0, meterTop);
		grad.setColorAt(0.00, modern::accentColor().darker(125));
		grad.setColorAt(0.75, modern::accentColor());
		grad.setColorAt(0.88, kMeterWarn);
		grad.setColorAt(0.95, kRecordRed);
		grad.setColorAt(1.00, kRecordRed);

		auto drawBar = [&](const QRectF& bar, float peakLin, float rmsLin, float holdLin) {
			p.setPen(Qt::NoPen);
			p.setBrush(modern::sectionColor());
			p.drawRoundedRect(bar, 1, 1);

			const float peakNorm = linearToMeterNorm(peakLin);
			const float rmsNorm = linearToMeterNorm(rmsLin);
			const float holdNorm = linearToMeterNorm(holdLin);

			if (peakNorm > 0.005f)
			{
				const float h = peakNorm * meterH;
				p.setOpacity(0.45);
				p.fillRect(QRectF(bar.left(), bar.bottom() - h, bar.width(), h), grad);
				p.setOpacity(1.0);
			}
			if (rmsNorm > 0.005f)
			{
				const float h = rmsNorm * meterH;
				p.fillRect(QRectF(bar.left(), bar.bottom() - h, bar.width(), h), grad);
			}
			if (holdNorm > 0.01f)
			{
				const float y = bar.bottom() - holdNorm * meterH;
				p.setPen(QPen(holdNorm > 0.94f ? kRecordRed : modern::textColor(), 1.5));
				p.drawLine(QPointF(bar.left() + 1, y), QPointF(bar.right() - 1, y));
			}
		};

		drawBar(leftBar, m_dispPeakL, m_dispRmsL, m_holdL);
		drawBar(rightBar, m_dispPeakR, m_dispRmsR, m_holdR);

		// dB tick labels
		QFont tickFont = adjustedToPixelSize(p.font(), SMALL_FONT_SIZE - 1);
		p.setFont(tickFont);
		p.setPen(modern::dimTextColor());
		for (int db : {0, -6, -12, -24, -48})
		{
			const float norm = (static_cast<float>(db) - MeterMinDb) / (MeterMaxDb - MeterMinDb);
			const float y = meterBottom - norm * meterH;
			p.drawText(QRectF(rightBar.right() + 2, y - 5, bg.right() - rightBar.right() - 4, 10),
				Qt::AlignRight | Qt::AlignVCenter, QString::number(db));
		}

		// Numeric peak readout at bottom (like MixerChannelView PeakIndicator)
		const float maxPeak = std::max(m_holdL, m_holdR);
		p.setFont(adjustedToPixelSize(p.font(), SMALL_FONT_SIZE));
		p.setPen(clipped ? kRecordRed : modern::textColor());
		p.drawText(QRectF(bg.left() + 2, meterBottom + 2, bg.width() - 4, 14),
			Qt::AlignCenter, formatDb(maxPeak));
	}

private:
	AudioRecorder* m_recorder = nullptr;
	float m_dispPeakL = 0.0f;
	float m_dispPeakR = 0.0f;
	float m_dispRmsL = 0.0f;
	float m_dispRmsR = 0.0f;
	float m_holdL = 0.0f;
	float m_holdR = 0.0f;
	int m_holdTimerL = 0;
	int m_holdTimerR = 0;
};

AudioRecorderWindow::AudioRecorderWindow(AudioRecorder* recorder, QWidget* parent)
	: QWidget(parent)
	, m_recorder(recorder)
{
	setWindowTitle(tr("Audio Recorder"));
	setWindowIcon(embed::getIcon("record"));
	setMinimumSize(720, 520);
	modern::applyWindowStyle(this);

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(0, 0, 0, 0);
	rootLayout->setSpacing(0);

	// -------------------------------------------------------------------------
	// 1. Top LMMS Editor Toolbar (Transport + 7-Segment LCD + Status)
	// -------------------------------------------------------------------------
	auto* toolBar = new QWidget(this);
	toolBar->setObjectName(QStringLiteral("recorderToolBar"));
	auto* tbLayout = new QHBoxLayout(toolBar);
	tbLayout->setContentsMargins(6, 4, 8, 4);
	tbLayout->setSpacing(4);

	m_recordBtn = new QToolButton(toolBar);
	m_recordBtn->setObjectName(QStringLiteral("recorderRecordButton"));
	m_recordBtn->setIcon(embed::getIcon("record"));
	m_recordBtn->setIconSize(QSize(16, 16));
	m_recordBtn->setText(tr("Record"));
	m_recordBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	m_recordBtn->setMinimumHeight(28);
	m_recordBtn->setCursor(Qt::PointingHandCursor);
	m_recordBtn->setFocusPolicy(Qt::NoFocus);
	connect(m_recordBtn, &QToolButton::clicked, this, &AudioRecorderWindow::onRecordStopClicked);

	m_pauseBtn = new QToolButton(toolBar);
	m_pauseBtn->setIcon(embed::getIcon("pause"));
	m_pauseBtn->setIconSize(QSize(16, 16));
	m_pauseBtn->setText(tr("Pause"));
	m_pauseBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	m_pauseBtn->setMinimumHeight(28);
	m_pauseBtn->setEnabled(false);
	m_pauseBtn->setFocusPolicy(Qt::NoFocus);
	connect(m_pauseBtn, &QToolButton::clicked, this, &AudioRecorderWindow::onPauseResumeClicked);

	m_undoBtn = new QToolButton(toolBar);
	m_undoBtn->setIcon(embed::getIcon("edit_undo"));
	m_undoBtn->setIconSize(QSize(16, 16));
	m_undoBtn->setText(tr("Undo"));
	m_undoBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	m_undoBtn->setMinimumHeight(28);
	m_undoBtn->setToolTip(tr("Remove the most recently recorded take from the track"));
	m_undoBtn->setEnabled(false);
	m_undoBtn->setFocusPolicy(Qt::NoFocus);
	connect(m_undoBtn, &QToolButton::clicked, this, &AudioRecorderWindow::onUndoTakeClicked);

	m_metronomeBtn = new QToolButton(toolBar);
	m_metronomeBtn->setIcon(embed::getIcon("metronome"));
	m_metronomeBtn->setIconSize(QSize(16, 16));
	m_metronomeBtn->setText(tr("Click"));
	m_metronomeBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	m_metronomeBtn->setCheckable(true);
	m_metronomeBtn->setMinimumHeight(28);
	m_metronomeBtn->setToolTip(tr("Enable metronome click during recording"));
	m_metronomeBtn->setFocusPolicy(Qt::NoFocus);
	connect(m_metronomeBtn, &QToolButton::toggled, this, [this](bool on) {
		if (!m_syncing && m_recorder) { m_recorder->setMetronomeDuringRecord(on); }
	});

	// Native LMMS 7-segment LCD timecode deck (green idle, red recording)
	auto makeLcdGroup = [](const QString& lcdStyle, LcdWidget*& minOut, LcdWidget*& secOut, LcdWidget*& csOut, QWidget* p) {
		auto* box = new QWidget(p);
		auto* l = new QHBoxLayout(box);
		l->setContentsMargins(0, 0, 0, 0);
		l->setSpacing(0);
		minOut = new LcdWidget(2, lcdStyle, box, tr("Minutes"), true);
		secOut = new LcdWidget(2, lcdStyle, box, tr("Seconds"), true);
		csOut = new LcdWidget(2, lcdStyle, box, tr("Hundredths"), true);
		minOut->setLabel(tr("MIN"));
		secOut->setLabel(tr("SEC"));
		csOut->setLabel(tr("CS"));
		minOut->setMarginWidth(3);
		secOut->setMarginWidth(3);
		csOut->setMarginWidth(3);
		minOut->setValue(0);
		secOut->setValue(0);
		csOut->setValue(0);
		l->addWidget(minOut);
		l->addWidget(secOut);
		l->addWidget(csOut);
		return box;
	};

	m_lcdStack = new QStackedWidget(toolBar);
	m_lcdStack->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	m_lcdStack->addWidget(makeLcdGroup(QStringLiteral("19green"), m_minLcdIdle, m_secLcdIdle, m_csecLcdIdle, m_lcdStack));
	m_lcdStack->addWidget(makeLcdGroup(QStringLiteral("19red"), m_minLcdRec, m_secLcdRec, m_csecLcdRec, m_lcdStack));

	auto* posCol = new QVBoxLayout();
	posCol->setContentsMargins(2, 0, 0, 0);
	posCol->setSpacing(1);
	m_barBeatLabel = new QLabel(tr("Bar 1 : Beat 1"), toolBar);
	m_barBeatLabel->setObjectName(QStringLiteral("recorderMetaLabel"));
	m_barBeatLabel->setFont(adjustedToPixelSize(m_barBeatLabel->font(), SMALL_FONT_SIZE));
	m_streamInfoLabel = new QLabel(tr("Input ready"), toolBar);
	m_streamInfoLabel->setObjectName(QStringLiteral("recorderDimLabel"));
	m_streamInfoLabel->setFont(adjustedToPixelSize(m_streamInfoLabel->font(), SMALL_FONT_SIZE));
	posCol->addWidget(m_barBeatLabel);
	posCol->addWidget(m_streamInfoLabel);

	m_statusBadge = new QLabel(tr("READY"), toolBar);
	m_statusBadge->setObjectName(QStringLiteral("recorderStatusLabel"));
	m_statusBadge->setAlignment(Qt::AlignCenter);
	m_statusBadge->setMinimumWidth(84);
	QFont statusFont = adjustedToPixelSize(m_statusBadge->font(), SMALL_FONT_SIZE);
	statusFont.setBold(true);
	m_statusBadge->setFont(statusFont);

	tbLayout->addWidget(m_recordBtn);
	tbLayout->addWidget(m_pauseBtn);
	tbLayout->addWidget(m_undoBtn);
	tbLayout->addWidget(makeToolbarSeparator(toolBar));
	tbLayout->addWidget(m_metronomeBtn);
	tbLayout->addWidget(makeToolbarSeparator(toolBar));
	tbLayout->addWidget(m_lcdStack);
	tbLayout->addLayout(posCol);
	tbLayout->addStretch(1);
	tbLayout->addWidget(m_statusBadge);

	rootLayout->addWidget(toolBar);

	// -------------------------------------------------------------------------
	// Body Container
	// -------------------------------------------------------------------------
	auto* bodyLayout = new QVBoxLayout();
	bodyLayout->setContentsMargins(8, 8, 8, 8);
	bodyLayout->setSpacing(6);
	rootLayout->addLayout(bodyLayout, 1);

	// -------------------------------------------------------------------------
	// 2. Live Waveform Visualizer + Stereo dBFS Level Meter
	// -------------------------------------------------------------------------
	auto* meterRow = new QHBoxLayout();
	meterRow->setSpacing(6);
	m_waveformDisplay = new LiveWaveformDisplay(m_recorder, this);
	m_levelMeter = new StereoLevelMeterWidget(m_recorder, this);
	meterRow->addWidget(m_waveformDisplay, 1);
	meterRow->addWidget(m_levelMeter, 0);
	bodyLayout->addLayout(meterRow);

	// -------------------------------------------------------------------------
	// 3. Three LMMS ModernSection Racks (Input | Preamp | Session)
	// -------------------------------------------------------------------------
	auto* racksRow = new QHBoxLayout();
	racksRow->setSpacing(6);

	// --- Section 1: Input & Monitoring ---
	auto* inputSection = new ModernSection(tr("Input"), this);
	auto* inGrid = inputSection->grid();
	inGrid->setColumnStretch(1, 1);

	auto* devRow = new QHBoxLayout();
	devRow->setSpacing(4);
	m_deviceCombo = new QComboBox(inputSection);
	m_deviceCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	m_deviceCombo->setMinimumContentsLength(12);
	m_refreshDevicesBtn = makeCompactIconButton(
		embed::getIcon("reload"), tr("Refresh microphone / audio input device list"), inputSection);
	connect(m_refreshDevicesBtn, &QToolButton::clicked, this, &AudioRecorderWindow::refreshDevices);
	connect(m_deviceCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
		if (m_syncing || !m_recorder || idx < 0) { return; }
		m_recorder->setInputDeviceId(m_deviceCombo->itemData(idx).toString());
	});
	devRow->addWidget(m_deviceCombo, 1);
	devRow->addWidget(m_refreshDevicesBtn, 0);
	inGrid->addWidget(makeFieldLabel(tr("DEVICE"), inputSection), 0, 0);
	inGrid->addLayout(devRow, 0, 1);

	m_channelModeModel = new ComboBoxModel(nullptr, tr("Channel mode"), true);
	m_channelModeModel->setJournalling(false);
	m_channelModeModel->addItem(tr("L"));
	m_channelModeModel->addItem(tr("R"));
	m_channelModeModel->addItem(tr("L+R"));
	m_channelModeModel->addItem(tr("ST"));
	m_channelModeSeg = new ModernSegmented(inputSection);
	m_channelModeSeg->setModel(m_channelModeModel);
	m_channelModeSeg->setToolTips({
		tr("Mono (Left / Ch 1)"),
		tr("Mono (Right / Ch 2)"),
		tr("Mono (Sum L+R)"),
		tr("Stereo (Ch 1+2)")
	});
	connect(m_channelModeModel, &Model::dataChanged, this, [this]() {
		if (m_syncing || !m_recorder) { return; }
		m_recorder->setChannelMode(static_cast<AudioRecorder::ChannelMode>(m_channelModeModel->value()));
	});
	inGrid->addWidget(makeFieldLabel(tr("CH"), inputSection), 1, 0);
	inGrid->addWidget(m_channelModeSeg, 1, 1);

	auto* fmtRow = new QHBoxLayout();
	fmtRow->setSpacing(4);
	m_sampleRateCombo = new QComboBox(inputSection);
	m_sampleRateCombo->addItem(tr("Project"), 0);
	m_sampleRateCombo->addItem(tr("44.1 kHz"), 44100);
	m_sampleRateCombo->addItem(tr("48 kHz"), 48000);
	m_sampleRateCombo->addItem(tr("88.2 kHz"), 88200);
	m_sampleRateCombo->addItem(tr("96 kHz"), 96000);
	connect(m_sampleRateCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
		if (m_syncing || !m_recorder || idx < 0) { return; }
		m_recorder->setRequestedSampleRate(static_cast<sample_rate_t>(m_sampleRateCombo->itemData(idx).toInt()));
	});

	m_bitDepthModel = new ComboBoxModel(nullptr, tr("Bit depth"), true);
	m_bitDepthModel->setJournalling(false);
	m_bitDepthModel->addItem(tr("16b"));
	m_bitDepthModel->addItem(tr("24b"));
	m_bitDepthModel->addItem(tr("32f"));
	m_bitDepthSeg = new ModernSegmented(inputSection);
	m_bitDepthSeg->setModel(m_bitDepthModel);
	m_bitDepthSeg->setToolTips({
		tr("16-bit PCM WAV"),
		tr("24-bit PCM WAV"),
		tr("32-bit Float WAV")
	});
	connect(m_bitDepthModel, &Model::dataChanged, this, [this]() {
		if (m_syncing || !m_recorder) { return; }
		m_recorder->setBitDepth(static_cast<AudioRecorder::BitDepth>(m_bitDepthModel->value()));
	});
	fmtRow->addWidget(m_sampleRateCombo, 1);
	fmtRow->addWidget(m_bitDepthSeg, 1);
	inGrid->addWidget(makeFieldLabel(tr("FMT"), inputSection), 2, 0);
	inGrid->addLayout(fmtRow, 2, 1);

	auto* monRow = new QHBoxLayout();
	monRow->setSpacing(8);
	m_monitorModeModel = new ComboBoxModel(nullptr, tr("Monitoring"), true);
	m_monitorModeModel->setJournalling(false);
	m_monitorModeModel->addItem(tr("OFF"));
	m_monitorModeModel->addItem(tr("REC"));
	m_monitorModeModel->addItem(tr("ARM"));
	m_monitorModeSeg = new ModernSegmented(inputSection);
	m_monitorModeSeg->setModel(m_monitorModeModel);
	m_monitorModeSeg->setToolTips({
		tr("Monitoring off (prevents speaker feedback)"),
		tr("Monitor live input while recording (use headphones)"),
		tr("Always monitor live input while window is open")
	});
	connect(m_monitorModeModel, &Model::dataChanged, this, [this]() {
		if (m_syncing || !m_recorder) { return; }
		m_recorder->setMonitorMode(static_cast<AudioRecorder::MonitorMode>(m_monitorModeModel->value()));
	});

	m_monitorVolModel = new FloatModel(70.0f, 0.0f, 150.0f, 1.0f, nullptr, tr("Monitor volume"), true);
	m_monitorVolModel->setJournalling(false);
	m_monitorVolKnob = new VolumeKnob(KnobType::Modern, tr("MON"), inputSection);
	m_monitorVolKnob->setModel(m_monitorVolModel);
	m_monitorVolKnob->setHintText(tr("Monitor volume:"), "%");
	connect(m_monitorVolModel, &Model::dataChanged, this, [this]() {
		if (m_syncing || !m_recorder) { return; }
		m_recorder->setMonitorVolume(m_monitorVolModel->value() / 100.0f);
	});
	monRow->addWidget(m_monitorModeSeg, 1, Qt::AlignVCenter);
	monRow->addWidget(m_monitorVolKnob, 0, Qt::AlignVCenter);
	inGrid->addWidget(makeFieldLabel(tr("MON"), inputSection), 3, 0);
	inGrid->addLayout(monRow, 3, 1);
	inGrid->setRowStretch(4, 1);

	// --- Section 2: Preamp & Conditioning (Rotary LMMS Knobs + ModernToggles) ---
	auto* preampSection = new ModernSection(tr("Preamp"), this);
	auto* preGrid = preampSection->grid();

	m_inputGainModel = new FloatModel(0.0f, -24.0f, 24.0f, 0.1f, nullptr, tr("Input gain"), true);
	m_inputGainModel->setJournalling(false);
	m_inputGainModel->setCenterValue(0.0f);
	m_inputGainKnob = modern::makeKnob(preampSection, m_inputGainModel, tr("GAIN"), tr("Input gain:"), " dB");
	connect(m_inputGainModel, &Model::dataChanged, this, [this]() {
		if (m_syncing || !m_recorder) { return; }
		m_recorder->setInputGainDb(m_inputGainModel->value());
	});

	m_hpfCutoffModel = new FloatModel(80.0f, 20.0f, 250.0f, 1.0f, nullptr, tr("HPF cutoff"), true);
	m_hpfCutoffModel->setJournalling(false);
	m_hpfCutoffKnob = modern::makeKnob(preampSection, m_hpfCutoffModel, tr("HPF"), tr("Low-cut frequency:"), " Hz");
	connect(m_hpfCutoffModel, &Model::dataChanged, this, [this]() {
		if (m_syncing || !m_recorder) { return; }
		m_recorder->setHighPassCutoffHz(m_hpfCutoffModel->value());
	});

	m_gateThreshModel = new FloatModel(-45.0f, -60.0f, -10.0f, 1.0f, nullptr, tr("Gate threshold"), true);
	m_gateThreshModel->setJournalling(false);
	m_gateThreshKnob = modern::makeKnob(preampSection, m_gateThreshModel, tr("GATE"), tr("Noise gate threshold:"), " dB");
	connect(m_gateThreshModel, &Model::dataChanged, this, [this]() {
		if (m_syncing || !m_recorder) { return; }
		m_recorder->setNoiseGateThresholdDb(m_gateThreshModel->value());
	});

	preGrid->addWidget(m_inputGainKnob, 0, 0, Qt::AlignHCenter);
	preGrid->addWidget(m_hpfCutoffKnob, 0, 1, Qt::AlignHCenter);
	preGrid->addWidget(m_gateThreshKnob, 0, 2, Qt::AlignHCenter);

	m_hpfModel = new BoolModel(true, nullptr, tr("Low-Cut HPF"), true);
	m_hpfModel->setJournalling(false);
	m_hpfToggle = new ModernToggle(tr("HPF"), preampSection);
	m_hpfToggle->setModel(m_hpfModel);
	m_hpfToggle->setToolTip(tr("2nd-order Butterworth high-pass filter to cut mic rumble and plosives"));
	connect(m_hpfModel, &Model::dataChanged, this, [this]() {
		const bool on = m_hpfModel->value();
		m_hpfCutoffKnob->setEnabled(on);
		if (!m_syncing && m_recorder) { m_recorder->setHighPassEnabled(on); }
	});

	m_gateModel = new BoolModel(false, nullptr, tr("Noise Gate"), true);
	m_gateModel->setJournalling(false);
	m_gateToggle = new ModernToggle(tr("GATE"), preampSection);
	m_gateToggle->setModel(m_gateModel);
	m_gateToggle->setToolTip(tr("Attenuate room noise when input falls below threshold"));
	connect(m_gateModel, &Model::dataChanged, this, [this]() {
		const bool on = m_gateModel->value();
		m_gateThreshKnob->setEnabled(on);
		if (!m_syncing && m_recorder) { m_recorder->setNoiseGateEnabled(on); }
	});

	m_limiterModel = new BoolModel(true, nullptr, tr("Soft Limiter"), true);
	m_limiterModel->setJournalling(false);
	m_limiterToggle = new ModernToggle(tr("LIMIT"), preampSection);
	m_limiterToggle->setModel(m_limiterModel);
	m_limiterToggle->setToolTip(tr("Smoothly limits peaks near -0.3 dBFS to prevent digital clipping"));
	connect(m_limiterModel, &Model::dataChanged, this, [this]() {
		if (!m_syncing && m_recorder) { m_recorder->setSoftLimiterEnabled(m_limiterModel->value()); }
	});

	preGrid->addWidget(m_hpfToggle, 1, 0);
	preGrid->addWidget(m_gateToggle, 1, 1);
	preGrid->addWidget(m_limiterToggle, 1, 2);

	preGrid->addWidget(new ModernHeader(tr("POST-PROCESS"), preampSection), 2, 0, 1, 3);

	auto* postRow = new QHBoxLayout();
	postRow->setSpacing(6);
	m_autoNormalizeModel = new BoolModel(false, nullptr, tr("Auto-Normalize"), true);
	m_autoNormalizeModel->setJournalling(false);
	m_autoNormalizeToggle = new ModernToggle(tr("NORMALIZE"), preampSection);
	m_autoNormalizeToggle->setModel(m_autoNormalizeModel);
	m_autoNormalizeToggle->setToolTip(tr("Normalize finished takes to -0.5 dBFS"));
	connect(m_autoNormalizeModel, &Model::dataChanged, this, [this]() {
		if (!m_syncing && m_recorder) { m_recorder->setAutoNormalize(m_autoNormalizeModel->value()); }
	});

	m_autoTrimModel = new BoolModel(false, nullptr, tr("Trim Silence"), true);
	m_autoTrimModel->setJournalling(false);
	m_autoTrimToggle = new ModernToggle(tr("TRIM SILENCE"), preampSection);
	m_autoTrimToggle->setModel(m_autoTrimModel);
	m_autoTrimToggle->setToolTip(tr("Trim leading and trailing silence from finished takes"));
	connect(m_autoTrimModel, &Model::dataChanged, this, [this]() {
		if (!m_syncing && m_recorder) { m_recorder->setAutoTrimSilence(m_autoTrimModel->value()); }
	});

	postRow->addWidget(m_autoNormalizeToggle, 1);
	postRow->addWidget(m_autoTrimToggle, 1);
	preGrid->addLayout(postRow, 3, 0, 1, 3);
	preGrid->setRowStretch(4, 1);

	// --- Section 3: Session & Timing ---
	auto* sessionSection = new ModernSection(tr("Session"), this);
	auto* sesGrid = sessionSection->grid();
	sesGrid->setColumnStretch(1, 1);

	auto* trackRow = new QHBoxLayout();
	trackRow->setSpacing(4);
	m_targetTrackCombo = new QComboBox(sessionSection);
	m_targetTrackCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	m_targetTrackCombo->setMinimumContentsLength(12);
	m_newTrackBtn = makeCompactIconButton(
		embed::getIcon("add_sample_track"), tr("Create a new armed Sample Track"), sessionSection);
	connect(m_newTrackBtn, &QToolButton::clicked, this, &AudioRecorderWindow::onCreateNewSampleTrack);
	connect(m_targetTrackCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
		if (m_syncing || !m_recorder || idx < 0) { return; }
		auto* track = reinterpret_cast<SampleTrack*>(m_targetTrackCombo->itemData(idx).value<quintptr>());
		m_recorder->setSelectedTargetTrack(track);
	});
	trackRow->addWidget(m_targetTrackCombo, 1);
	trackRow->addWidget(m_newTrackBtn, 0);
	sesGrid->addWidget(makeFieldLabel(tr("TRACK"), sessionSection), 0, 0);
	sesGrid->addLayout(trackRow, 0, 1);

	m_recordModeModel = new ComboBoxModel(nullptr, tr("Recording mode"), true);
	m_recordModeModel->setJournalling(false);
	m_recordModeModel->addItem(tr("OVERDUB"));
	m_recordModeModel->addItem(tr("FREE"));
	m_recordModeModel->addItem(tr("PUNCH"));
	m_recordModeSeg = new ModernSegmented(sessionSection);
	m_recordModeSeg->setModel(m_recordModeModel);
	m_recordModeSeg->setToolTips({
		tr("Overdub with Song (plays timeline while recording)"),
		tr("Standalone free recording without starting song playback"),
		tr("Punch In/Out automatically using song loop points")
	});
	connect(m_recordModeModel, &Model::dataChanged, this, [this]() {
		if (m_syncing || !m_recorder) { return; }
		m_recorder->setRecordingMode(static_cast<AudioRecorder::RecordingMode>(m_recordModeModel->value()));
	});
	sesGrid->addWidget(makeFieldLabel(tr("MODE"), sessionSection), 1, 0);
	sesGrid->addWidget(m_recordModeSeg, 1, 1);

	m_countInModel = new ComboBoxModel(nullptr, tr("Count-in"), true);
	m_countInModel->setJournalling(false);
	m_countInModel->addItem(tr("OFF"));
	m_countInModel->addItem(tr("1 BAR"));
	m_countInModel->addItem(tr("2"));
	m_countInModel->addItem(tr("4"));
	m_countInSeg = new ModernSegmented(sessionSection);
	m_countInSeg->setModel(m_countInModel);
	m_countInSeg->setToolTips({
		tr("No count-in"),
		tr("1 bar metronome count-in"),
		tr("2 bars metronome count-in"),
		tr("4 bars metronome count-in")
	});
	connect(m_countInModel, &Model::dataChanged, this, [this]() {
		if (m_syncing || !m_recorder) { return; }
		const int idx = std::clamp(m_countInModel->value(), 0, 3);
		m_recorder->setCountInBars(kCountInBarsOptions[idx]);
	});
	sesGrid->addWidget(makeFieldLabel(tr("COUNT"), sessionSection), 2, 0);
	sesGrid->addWidget(m_countInSeg, 2, 1);

	// Auto-trigger + latency compensation row
	auto* timingRow = new QHBoxLayout();
	timingRow->setSpacing(6);
	m_threshStartModel = new BoolModel(false, nullptr, tr("Auto-start trigger"), true);
	m_threshStartModel->setJournalling(false);
	m_threshStartToggle = new ModernToggle(tr("AUTO"), sessionSection);
	m_threshStartToggle->setModel(m_threshStartModel);
	m_threshStartToggle->setToolTip(tr("Wait until mic signal exceeds threshold before starting recording"));
	connect(m_threshStartModel, &Model::dataChanged, this, [this]() {
		const bool on = m_threshStartModel->value();
		m_threshStartKnob->setEnabled(on);
		if (!m_syncing && m_recorder) { m_recorder->setThresholdStartEnabled(on); }
	});

	m_threshStartDbModel = new FloatModel(-36.0f, -54.0f, -6.0f, 1.0f, nullptr, tr("Trigger threshold"), true);
	m_threshStartDbModel->setJournalling(false);
	m_threshStartKnob = new Knob(KnobType::ModernSmall, tr("TRIG"), sessionSection);
	m_threshStartKnob->setModel(m_threshStartDbModel);
	m_threshStartKnob->setHintText(tr("Trigger threshold:"), " dB");
	connect(m_threshStartDbModel, &Model::dataChanged, this, [this]() {
		if (!m_syncing && m_recorder) { m_recorder->setThresholdStartDb(m_threshStartDbModel->value()); }
	});

	auto* latCol = new QVBoxLayout();
	latCol->setContentsMargins(0, 0, 0, 0);
	latCol->setSpacing(2);
	auto* latCap = makeFieldLabel(tr("LATENCY"), sessionSection);
	latCap->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
	m_latencyCompSpin = new QDoubleSpinBox(sessionSection);
	m_latencyCompSpin->setRange(0.0, 250.0);
	m_latencyCompSpin->setDecimals(1);
	m_latencyCompSpin->setSingleStep(2.0);
	m_latencyCompSpin->setSuffix(tr(" ms"));
	m_latencyCompSpin->setToolTip(tr("Trim round-trip audio interface latency from the start of each take"));
	connect(m_latencyCompSpin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double ms) {
		if (!m_syncing && m_recorder) { m_recorder->setLatencyCompensationMs(ms); }
	});
	latCol->addWidget(latCap);
	latCol->addWidget(m_latencyCompSpin);

	timingRow->addWidget(m_threshStartToggle, 0, Qt::AlignVCenter);
	timingRow->addWidget(m_threshStartKnob, 0, Qt::AlignVCenter);
	timingRow->addLayout(latCol, 1);
	sesGrid->addWidget(makeFieldLabel(tr("SYNC"), sessionSection), 3, 0);
	sesGrid->addLayout(timingRow, 3, 1);

	auto* saveRow = new QHBoxLayout();
	saveRow->setSpacing(4);
	m_takePrefixEdit = new QLineEdit(sessionSection);
	m_takePrefixEdit->setPlaceholderText(tr("Rec"));
	m_takePrefixEdit->setMaximumWidth(86);
	m_takePrefixEdit->setToolTip(tr("Filename prefix for recorded WAV takes"));
	connect(m_takePrefixEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
		if (!m_syncing && m_recorder) { m_recorder->setTakeNamePrefix(text); }
	});
	auto* browseBtn = makeCompactIconButton(
		embed::getIcon("folder_opened"), tr("Choose where recorded WAV files are saved"), sessionSection);
	connect(browseBtn, &QToolButton::clicked, this, &AudioRecorderWindow::onBrowseRecordingsDir);
	auto* resetDirBtn = makeCompactIconButton(
		embed::getIcon("cancel"), tr("Use default project recordings folder"), sessionSection);
	connect(resetDirBtn, &QToolButton::clicked, this, &AudioRecorderWindow::onResetRecordingsDir);
	m_dirLabel = new QLabel(sessionSection);
	m_dirLabel->setObjectName(QStringLiteral("recorderDimLabel"));
	m_dirLabel->setFont(adjustedToPixelSize(m_dirLabel->font(), SMALL_FONT_SIZE));
	m_dirLabel->setWordWrap(false);
	saveRow->addWidget(m_takePrefixEdit, 0);
	saveRow->addWidget(browseBtn, 0);
	saveRow->addWidget(resetDirBtn, 0);
	saveRow->addWidget(m_dirLabel, 1);
	sesGrid->addWidget(makeFieldLabel(tr("FILE"), sessionSection), 4, 0);
	sesGrid->addLayout(saveRow, 4, 1);
	sesGrid->setRowStretch(5, 1);

	racksRow->addWidget(inputSection, 1);
	racksRow->addWidget(preampSection, 0);
	racksRow->addWidget(sessionSection, 1);
	bodyLayout->addLayout(racksRow);

	// -------------------------------------------------------------------------
	// 4. Session Takes History Bin (ModernSection)
	// -------------------------------------------------------------------------
	auto* takesSection = new ModernSection(tr("Recorded Takes"), this);
	auto* takesGrid = takesSection->grid();

	m_takesList = new QListWidget(takesSection);
	m_takesList->setObjectName(QStringLiteral("recorderTakesList"));
	m_takesList->setAlternatingRowColors(true);
	m_takesList->setIconSize(QSize(14, 14));
	m_takesList->setMinimumHeight(88);
	connect(m_takesList, &QListWidget::currentRowChanged, this, [this]() { updateTakeActionButtons(); });
	connect(m_takesList, &QListWidget::itemDoubleClicked, this, [this]() { onAuditionSelectedTake(); });

	auto* takesBtnRow = new QHBoxLayout();
	takesBtnRow->setSpacing(5);
	m_auditionBtn = new QPushButton(embed::getIcon("play"), tr("Audition"), takesSection);
	m_insertBtn = new QPushButton(embed::getIcon("add"), tr("Insert at Playhead"), takesSection);
	m_normalizeBtn = new QPushButton(tr("Normalize"), takesSection);
	m_revealBtn = new QPushButton(embed::getIcon("folder_opened"), tr("Reveal File"), takesSection);
	m_deleteTakeBtn = new QPushButton(embed::getIcon("cancel"), tr("Delete Take"), takesSection);

	for (auto* b : {m_auditionBtn, m_insertBtn, m_normalizeBtn, m_revealBtn, m_deleteTakeBtn})
	{
		b->setIconSize(QSize(13, 13));
		b->setFocusPolicy(Qt::NoFocus);
	}

	connect(m_auditionBtn, &QPushButton::clicked, this, &AudioRecorderWindow::onAuditionSelectedTake);
	connect(m_insertBtn, &QPushButton::clicked, this, &AudioRecorderWindow::onInsertSelectedTake);
	connect(m_normalizeBtn, &QPushButton::clicked, this, &AudioRecorderWindow::onNormalizeSelectedTake);
	connect(m_revealBtn, &QPushButton::clicked, this, &AudioRecorderWindow::onRevealSelectedTake);
	connect(m_deleteTakeBtn, &QPushButton::clicked, this, &AudioRecorderWindow::onDeleteSelectedTake);

	takesBtnRow->addWidget(m_auditionBtn);
	takesBtnRow->addWidget(m_insertBtn);
	takesBtnRow->addWidget(m_normalizeBtn);
	takesBtnRow->addWidget(m_revealBtn);
	takesBtnRow->addStretch(1);
	takesBtnRow->addWidget(m_deleteTakeBtn);

	takesGrid->addWidget(m_takesList, 0, 0);
	takesGrid->addLayout(takesBtnRow, 1, 0);
	bodyLayout->addWidget(takesSection, 1);

	// -------------------------------------------------------------------------
	// Wire signals & timers
	// -------------------------------------------------------------------------
	if (m_recorder)
	{
		connect(m_recorder, &AudioRecorder::stateChanged, this, &AudioRecorderWindow::onRecorderStateChanged);
		connect(m_recorder, &AudioRecorder::countInUpdated, this, &AudioRecorderWindow::onCountInUpdated);
		connect(m_recorder, &AudioRecorder::streamStateChanged, this, &AudioRecorderWindow::onStreamStateChanged);
		connect(m_recorder, &AudioRecorder::takesChanged, this, &AudioRecorderWindow::onTakesChanged);
	}

	if (auto* song = Engine::getSong())
	{
		connect(song, &TrackContainer::trackAdded, this, &AudioRecorderWindow::onTrackAddedOrRemoved);
		connect(song, &Song::projectLoaded, this, [this]() { refreshTargetTracks(); syncControlsFromRecorder(); });
	}

	m_uiTimer.setInterval(33); // ~30 fps smooth metering & live scope
	connect(&m_uiTimer, &QTimer::timeout, this, &AudioRecorderWindow::onMeterTick);

	refreshDevices();
	refreshTargetTracks();
	syncControlsFromRecorder();
	updateTransportUi();
	onTakesChanged();
}

AudioRecorderWindow::~AudioRecorderWindow()
{
	stopAudition();
	m_uiTimer.stop();
	if (m_recorder && !m_recorder->isActive())
	{
		m_recorder->closeInputStream();
	}
}

void AudioRecorderWindow::showEvent(QShowEvent* event)
{
	QWidget::showEvent(event);
	refreshDevices();
	refreshTargetTracks();
	syncControlsFromRecorder();
	if (m_recorder && !m_recorder->isInputStreamOpen())
	{
		m_recorder->openInputStream();
	}
	m_uiTimer.start();
}

void AudioRecorderWindow::hideEvent(QHideEvent* event)
{
	stopAudition();
	m_uiTimer.stop();
	if (m_recorder && !m_recorder->isActive())
	{
		m_recorder->closeInputStream();
	}
	QWidget::hideEvent(event);
}

void AudioRecorderWindow::closeEvent(QCloseEvent* event)
{
	stopAudition();
	QWidget::closeEvent(event);
}

void AudioRecorderWindow::refreshDevices()
{
	m_syncing = true;
	m_deviceCombo->clear();
	const auto devices = AudioRecorder::enumerateInputDevices();
	for (const auto& dev : devices)
	{
		m_deviceCombo->addItem(dev.name, dev.id);
	}
	if (m_recorder)
	{
		const int idx = m_deviceCombo->findData(m_recorder->inputDeviceId());
		m_deviceCombo->setCurrentIndex(idx >= 0 ? idx : 0);
	}
	m_syncing = false;
}

void AudioRecorderWindow::refreshTargetTracks()
{
	m_syncing = true;
	m_targetTrackCombo->clear();
	m_targetTrackCombo->addItem(tr("Auto (Armed / New)"), QVariant::fromValue<quintptr>(0));

	if (auto* song = Engine::getSong())
	{
		for (auto* track : song->tracks())
		{
			if (auto* st = dynamic_cast<SampleTrack*>(track))
			{
				const QString label = st->isRecordArmed()
					? tr("%1 [ARMED]").arg(st->name())
					: st->name();
				m_targetTrackCombo->addItem(
					embed::getIcon("sample_track"), label,
					QVariant::fromValue<quintptr>(reinterpret_cast<quintptr>(st)));
			}
		}
	}

	if (m_recorder && m_recorder->selectedTargetTrack())
	{
		const auto ptrVal = QVariant::fromValue<quintptr>(reinterpret_cast<quintptr>(m_recorder->selectedTargetTrack()));
		const int idx = m_targetTrackCombo->findData(ptrVal);
		m_targetTrackCombo->setCurrentIndex(idx >= 0 ? idx : 0);
	}
	else
	{
		m_targetTrackCombo->setCurrentIndex(0);
	}
	m_syncing = false;
}

void AudioRecorderWindow::syncControlsFromRecorder()
{
	if (!m_recorder) { return; }
	m_syncing = true;

	auto selectByData = [](QComboBox* combo, const QVariant& data) {
		const int idx = combo->findData(data);
		combo->setCurrentIndex(idx >= 0 ? idx : 0);
	};

	selectByData(m_deviceCombo, m_recorder->inputDeviceId());
	selectByData(m_sampleRateCombo, static_cast<int>(m_recorder->requestedSampleRate()));

	m_channelModeModel->setValue(static_cast<int>(m_recorder->channelMode()));
	m_bitDepthModel->setValue(static_cast<int>(m_recorder->bitDepth()));
	m_monitorModeModel->setValue(static_cast<int>(m_recorder->monitorMode()));
	m_monitorVolModel->setValue(m_recorder->monitorVolume() * 100.0f);

	m_inputGainModel->setValue(m_recorder->inputGainDb());
	m_hpfModel->setValue(m_recorder->highPassEnabled());
	m_hpfCutoffModel->setValue(m_recorder->highPassCutoffHz());
	m_hpfCutoffKnob->setEnabled(m_recorder->highPassEnabled());

	m_gateModel->setValue(m_recorder->noiseGateEnabled());
	m_gateThreshModel->setValue(m_recorder->noiseGateThresholdDb());
	m_gateThreshKnob->setEnabled(m_recorder->noiseGateEnabled());

	m_limiterModel->setValue(m_recorder->softLimiterEnabled());
	m_autoNormalizeModel->setValue(m_recorder->autoNormalize());
	m_autoTrimModel->setValue(m_recorder->autoTrimSilence());
	m_metronomeBtn->setChecked(m_recorder->metronomeDuringRecord());

	m_recordModeModel->setValue(static_cast<int>(m_recorder->recordingMode()));
	m_countInModel->setValue(countInBarsToIndex(m_recorder->countInBars()));

	m_threshStartModel->setValue(m_recorder->thresholdStartEnabled());
	m_threshStartDbModel->setValue(m_recorder->thresholdStartDb());
	m_threshStartKnob->setEnabled(m_recorder->thresholdStartEnabled());

	m_latencyCompSpin->setValue(m_recorder->latencyCompensationMs());
	m_takePrefixEdit->setText(m_recorder->takeNamePrefix());

	const QString dirPath = m_recorder->resolvedRecordingsDirectory();
	const QString leaf = QFileInfo(dirPath).fileName();
	m_dirLabel->setText(leaf.isEmpty() ? dirPath : QStringLiteral("…/%1").arg(leaf));
	m_dirLabel->setToolTip(dirPath);

	m_syncing = false;
}

void AudioRecorderWindow::updateTimecodeLcd(double seconds, bool recordingColor)
{
	const double clamped = std::max(0.0, seconds);
	const int totalCs = static_cast<int>(std::llround(clamped * 100.0));
	const int mins = std::min(99, totalCs / 6000);
	const int secs = (totalCs / 100) % 60;
	const int cs = totalCs % 100;

	m_lcdStack->setCurrentIndex(recordingColor ? 1 : 0);
	if (recordingColor)
	{
		m_minLcdRec->setValue(mins);
		m_secLcdRec->setValue(secs);
		m_csecLcdRec->setValue(cs);
	}
	else
	{
		m_minLcdIdle->setValue(mins);
		m_secLcdIdle->setValue(secs);
		m_csecLcdIdle->setValue(cs);
	}
}

void AudioRecorderWindow::updateTransportUi()
{
	if (!m_recorder) { return; }
	const auto st = m_recorder->state();

	QString recBtnState = QStringLiteral("idle");
	QString badgeState = QStringLiteral("ready");

	switch (st)
	{
	case AudioRecorder::State::Idle:
		m_recordBtn->setIcon(embed::getIcon("record"));
		m_recordBtn->setText(tr("Record"));
		m_pauseBtn->setEnabled(false);
		m_pauseBtn->setIcon(embed::getIcon("pause"));
		m_pauseBtn->setText(tr("Pause"));
		m_statusBadge->setText(m_recorder->isInputStreamOpen() ? tr("READY") : tr("NO INPUT"));
		badgeState = m_recorder->isInputStreamOpen() ? QStringLiteral("ready") : QStringLiteral("noinput");
		break;

	case AudioRecorder::State::CountIn:
		m_recordBtn->setIcon(embed::getIcon("stop"));
		m_recordBtn->setText(tr("Cancel"));
		recBtnState = QStringLiteral("armed");
		m_pauseBtn->setEnabled(false);
		m_statusBadge->setText(tr("COUNT %1").arg(m_recorder->countInBeatsRemaining()));
		badgeState = QStringLiteral("armed");
		break;

	case AudioRecorder::State::WaitingForSignal:
		m_recordBtn->setIcon(embed::getIcon("stop"));
		m_recordBtn->setText(tr("Cancel"));
		recBtnState = QStringLiteral("armed");
		m_pauseBtn->setEnabled(false);
		m_statusBadge->setText(tr("WAITING"));
		badgeState = QStringLiteral("armed");
		break;

	case AudioRecorder::State::Recording:
		m_recordBtn->setIcon(embed::getIcon("stop"));
		m_recordBtn->setText(tr("Stop"));
		recBtnState = QStringLiteral("recording");
		m_pauseBtn->setEnabled(m_recorder->recordingMode() == AudioRecorder::RecordingMode::Standalone);
		m_pauseBtn->setIcon(embed::getIcon("pause"));
		m_pauseBtn->setText(tr("Pause"));
		m_statusBadge->setText(tr("RECORDING"));
		badgeState = QStringLiteral("recording");
		break;

	case AudioRecorder::State::Paused:
		m_recordBtn->setIcon(embed::getIcon("stop"));
		m_recordBtn->setText(tr("Finish"));
		recBtnState = QStringLiteral("recording");
		m_pauseBtn->setEnabled(true);
		m_pauseBtn->setIcon(embed::getIcon("play"));
		m_pauseBtn->setText(tr("Resume"));
		m_statusBadge->setText(tr("PAUSED"));
		badgeState = QStringLiteral("armed");
		break;
	}

	m_recordBtn->setProperty("recState", recBtnState);
	repolish(m_recordBtn);
	m_statusBadge->setProperty("recState", badgeState);
	repolish(m_statusBadge);

	// Lock device/format selectors while actively recording
	const bool idle = (st == AudioRecorder::State::Idle);
	m_deviceCombo->setEnabled(idle);
	m_refreshDevicesBtn->setEnabled(idle);
	m_sampleRateCombo->setEnabled(idle);
	m_bitDepthSeg->setEnabled(idle);
	m_targetTrackCombo->setEnabled(idle);
	m_recordModeSeg->setEnabled(idle);
	m_countInSeg->setEnabled(idle);
	m_undoBtn->setEnabled(idle && !m_recorder->takes().empty());
}

void AudioRecorderWindow::onMeterTick()
{
	if (!m_recorder) { return; }

	m_waveformDisplay->sampleRollingHistory();
	m_waveformDisplay->update();
	m_levelMeter->tick();

	if (m_recorder->isRecording())
	{
		updateTimecodeLcd(m_recorder->recordedSeconds(), true);
	}
	else
	{
		updateTimecodeLcd(0.0, false);
	}

	if (auto* song = Engine::getSong())
	{
		const auto pos = song->getPlayPos(Song::PlayMode::Song);
		const int bar = pos.getBar() + 1;
		const int beat = pos.getBeatWithinBar(song->getTimeSigModel()) + 1;
		m_barBeatLabel->setText(tr("Bar %1 : Beat %2  ·  %3 BPM").arg(bar).arg(beat).arg(song->getTempo()));
	}
}

void AudioRecorderWindow::onRecordStopClicked()
{
	if (!m_recorder) { return; }
	stopAudition();
	if (m_recorder->isActive())
	{
		const bool cancelPending = (m_recorder->state() == AudioRecorder::State::CountIn
			|| m_recorder->state() == AudioRecorder::State::WaitingForSignal);
		m_recorder->stopRecording(cancelPending);
	}
	else
	{
		m_recorder->startRecording();
	}
}

void AudioRecorderWindow::onPauseResumeClicked()
{
	if (m_recorder) { m_recorder->togglePauseRecording(); }
}

void AudioRecorderWindow::onUndoTakeClicked()
{
	if (!m_recorder) { return; }
	stopAudition();
	m_recorder->undoLastTake();
}

void AudioRecorderWindow::onRecorderStateChanged(AudioRecorder::State)
{
	updateTransportUi();
	refreshTargetTracks();
	m_waveformDisplay->update();
}

void AudioRecorderWindow::onCountInUpdated(int beatsRemaining, int totalBeats)
{
	m_waveformDisplay->setCountIn(beatsRemaining, totalBeats);
	updateTransportUi();
}

void AudioRecorderWindow::onStreamStateChanged(bool open, const QString& error)
{
	if (open && m_recorder)
	{
		m_streamInfoLabel->setText(tr("%1 Hz · %2 ch")
			.arg(m_recorder->capturedSampleRate())
			.arg(m_recorder->capturedChannels()));
		m_streamInfoLabel->setToolTip(QString{});
	}
	else if (!error.isEmpty())
	{
		m_streamInfoLabel->setText(tr("Mic error (check permissions)"));
		m_streamInfoLabel->setToolTip(error);
	}
	else
	{
		m_streamInfoLabel->setText(tr("Input closed"));
		m_streamInfoLabel->setToolTip(QString{});
	}
	updateTransportUi();
}

void AudioRecorderWindow::onTakesChanged()
{
	m_takesList->clear();
	if (!m_recorder) { return; }

	const auto& takes = m_recorder->takes();
	const QIcon sampleIcon = embed::getIcon("sample_file");
	// Newest take at the top for fast studio comping
	for (auto it = takes.rbegin(); it != takes.rend(); ++it)
	{
		const auto& take = *it;
		const double dur = take.sampleRate > 0 ? static_cast<double>(take.frameCount) / take.sampleRate : 0.0;
		const QString trackName = take.track ? take.track->name() : tr("Track");
		const QString line = QStringLiteral("%1   ·   %2   ·   %3 kHz %4   ·   Peak %5   ·   %6")
			.arg(take.name,
				formatDuration(dur),
				QString::number(take.sampleRate / 1000.0, 'f', 1),
				bitDepthLabel(take.bitDepth),
				formatDb(take.peakLinear),
				trackName);
		auto* item = new QListWidgetItem(sampleIcon, line, m_takesList);
		item->setData(Qt::UserRole, take.id);
		item->setToolTip(take.filePath.isEmpty() ? take.name : take.filePath);
	}

	if (m_takesList->count() > 0)
	{
		m_takesList->setCurrentRow(0);
	}
	updateTakeActionButtons();
	updateTransportUi();
}

void AudioRecorderWindow::onTrackAddedOrRemoved(Track* track)
{
	if (auto* st = dynamic_cast<SampleTrack*>(track))
	{
		connect(st, &SampleTrack::recordArmedChanged, this, &AudioRecorderWindow::refreshTargetTracks, Qt::UniqueConnection);
		connect(st, &Track::nameChanged, this, &AudioRecorderWindow::refreshTargetTracks, Qt::UniqueConnection);
		connect(st, &QObject::destroyed, this, &AudioRecorderWindow::refreshTargetTracks, Qt::UniqueConnection);
		refreshTargetTracks();
	}
}

void AudioRecorderWindow::onBrowseRecordingsDir()
{
	if (!m_recorder) { return; }
	const QString chosen = QFileDialog::getExistingDirectory(
		this, tr("Select Recordings Folder"), m_recorder->resolvedRecordingsDirectory());
	if (!chosen.isEmpty())
	{
		m_recorder->setRecordingsDirectory(chosen);
		syncControlsFromRecorder();
	}
}

void AudioRecorderWindow::onResetRecordingsDir()
{
	if (!m_recorder) { return; }
	m_recorder->setRecordingsDirectory(QString{});
	syncControlsFromRecorder();
}

void AudioRecorderWindow::onCreateNewSampleTrack()
{
	auto* song = Engine::getSong();
	if (!song || !m_recorder) { return; }
	auto* track = dynamic_cast<SampleTrack*>(Track::create(Track::Type::Sample, song));
	if (!track) { return; }

	int idx = 1;
	for (auto* t : song->tracks())
	{
		if (dynamic_cast<SampleTrack*>(t)) { ++idx; }
	}
	track->setName(tr("Audio %1").arg(idx - 1));
	track->setRecordArmed(true);
	m_recorder->setSelectedTargetTrack(track);
	refreshTargetTracks();
}

QString AudioRecorderWindow::selectedTakeId() const
{
	if (auto* item = m_takesList->currentItem())
	{
		return item->data(Qt::UserRole).toString();
	}
	return {};
}

void AudioRecorderWindow::updateTakeActionButtons()
{
	const bool hasSelection = !selectedTakeId().isEmpty();
	m_auditionBtn->setEnabled(hasSelection);
	m_insertBtn->setEnabled(hasSelection);
	m_normalizeBtn->setEnabled(hasSelection);
	m_revealBtn->setEnabled(hasSelection);
	m_deleteTakeBtn->setEnabled(hasSelection);
}

void AudioRecorderWindow::stopAudition()
{
	if (m_previewHandle && Engine::audioEngine())
	{
		Engine::audioEngine()->removePlayHandle(m_previewHandle);
	}
	m_previewHandle = nullptr;
	m_previewingTakeId.clear();
	if (m_auditionBtn)
	{
		m_auditionBtn->setIcon(embed::getIcon("play"));
		m_auditionBtn->setText(tr("Audition"));
	}
}

void AudioRecorderWindow::onAuditionSelectedTake()
{
	if (!m_recorder || !Engine::audioEngine()) { return; }
	const QString id = selectedTakeId();
	if (id.isEmpty()) { return; }

	if (m_previewHandle && m_previewingTakeId == id)
	{
		stopAudition();
		return;
	}
	stopAudition();

	for (const auto& take : m_recorder->takes())
	{
		if (take.id == id && !take.filePath.isEmpty() && QFileInfo::exists(take.filePath))
		{
			auto* handle = new SamplePlayHandle(take.filePath);
			handle->setDoneMayReturnTrue(false);
			// addPlayHandle() takes ownership and deletes handle on failure
			if (Engine::audioEngine()->addPlayHandle(handle))
			{
				m_previewHandle = handle;
				m_previewingTakeId = id;
				m_auditionBtn->setIcon(embed::getIcon("stop"));
				m_auditionBtn->setText(tr("Stop"));
			}
			break;
		}
	}
}

void AudioRecorderWindow::onInsertSelectedTake()
{
	if (!m_recorder) { return; }
	const QString id = selectedTakeId();
	if (!id.isEmpty())
	{
		m_recorder->reinsertTakeAtPlayhead(id);
	}
}

void AudioRecorderWindow::onNormalizeSelectedTake()
{
	if (!m_recorder) { return; }
	const QString id = selectedTakeId();
	if (!id.isEmpty())
	{
		m_recorder->normalizeTake(id);
	}
}

void AudioRecorderWindow::onRevealSelectedTake()
{
	if (!m_recorder) { return; }
	const QString id = selectedTakeId();
	for (const auto& take : m_recorder->takes())
	{
		if (take.id == id && !take.filePath.isEmpty() && QFileInfo::exists(take.filePath))
		{
			FileRevealer::reveal(take.filePath);
			break;
		}
	}
}

void AudioRecorderWindow::onDeleteSelectedTake()
{
	if (!m_recorder) { return; }
	const QString id = selectedTakeId();
	if (id.isEmpty()) { return; }
	if (m_previewingTakeId == id) { stopAudition(); }
	m_recorder->deleteTake(id, false);
}

} // namespace lmms::gui
