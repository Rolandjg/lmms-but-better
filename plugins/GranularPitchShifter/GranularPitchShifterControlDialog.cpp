/*
 * GranularPitchShifterControlDialog.cpp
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

#include "GranularPitchShifterControlDialog.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include <QGridLayout>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include "ComboBox.h"
#include "DeprecationHelper.h"
#include "FontHelper.h"
#include "GranularPitchShifterControls.h"
#include "GranularPitchShifterEffect.h"
#include "GuiApplication.h"
#include "Knob.h"
#include "LeftRightNav.h"
#include "lmms_math.h"
#include "MainWindow.h"
#include "ModernWidgets.h"
#include "embed.h"

namespace lmms::gui
{

namespace
{

QColor withAlpha(QColor color, float alpha)
{
	color.setAlphaF(std::clamp(alpha, 0.f, 1.f));
	return color;
}

constexpr std::array QuickIntervals{-24, -12, -7, -5, 0, 5, 7, 12, 24};

} // namespace


GranularPitchShifterControlDialog::GranularPitchShifterControlDialog(GranularPitchShifterControls* controls) :
	EffectControlDialog(controls)
{
	modern::applyWindowStyle(this);
	auto c = controls;

	auto root = new QVBoxLayout(this);
	root->setContentsMargins(8, 8, 8, 8);
	root->setSpacing(6);
	root->setSizeConstraint(QLayout::SetFixedSize);

	// Top bar: presets, freeze, prefilter, ring buffer range, and help button
	auto top = new QHBoxLayout();
	top->setSpacing(6);

	auto preset = new ComboBox(this);
	preset->setModel(&c->m_presetModel);
	preset->setFixedWidth(174);
	preset->setToolTip(tr("Presets configure every control below; all parameters stay editable and automatable"));
	// activated fires on every user pick, including re-picking the current preset to reset to it
	connect(preset, &ComboBox::activated, this, [c](int index) { c->applyPreset(index); });
	top->addWidget(preset);

	auto nav = new LeftRightNav(this);
	nav->setToolTip(tr("Previous / next preset"));
	auto stepPreset = [c](int step) {
		const int n = c->m_presetModel.size();
		c->m_presetModel.setValue((c->m_presetModel.value() + step + n) % n);
		c->applyPreset(c->m_presetModel.value());
	};
	connect(nav, &LeftRightNav::onNavLeft, this, [stepPreset] { stepPreset(-1); });
	connect(nav, &LeftRightNav::onNavRight, this, [stepPreset] { stepPreset(+1); });
	top->addWidget(nav);

	top->addStretch(1);

	auto freezeBtn = new ModernToggle(tr("FREEZE"), this);
	freezeBtn->setModel(&c->m_freezeModel);
	freezeBtn->setToolTip(tr("Freezes the capture buffer so grains continuously play and pitch-shift the held audio"));
	top->addWidget(freezeBtn);

	auto prefilterBtn = new ModernToggle(tr("PREFILTER"), this);
	prefilterBtn->setModel(&c->m_prefilterModel);
	prefilterBtn->setToolTip(tr("Enables anti-aliasing 12 dB low-pass prefilter before upward pitch shifting"));
	top->addWidget(prefilterBtn);

	auto rangeBox = new ComboBox(this);
	rangeBox->setModel(&c->m_rangeModel);
	rangeBox->setFixedWidth(104);
	rangeBox->setToolTip(tr("Internal ring buffer length (higher values unlock wider pitch/spray/jitter ranges)"));
	top->addWidget(rangeBox);

	auto helpBtn = new QPushButton(tr("?"), this);
	helpBtn->setFixedSize(22, 22);
	helpBtn->setToolTip(tr("Open Granular Pitch Shifter guide"));
	helpBtn->setCursor(Qt::PointingHandCursor);
	connect(helpBtn, &QPushButton::clicked, this, &GranularPitchShifterControlDialog::showHelpWindow);
	top->addWidget(helpBtn);

	root->addLayout(top);

	// Centerpiece visualizer + stereo output meter
	auto displayRow = new QHBoxLayout();
	displayRow->setSpacing(6);
	displayRow->addWidget(new PitchShifterDisplay(c, this), 1);
	displayRow->addWidget(new ModernMeter(this, &c->m_outPeakL, &c->m_outPeakR));
	root->addLayout(displayRow);

	// Quick musical interval strip (-24 .. +24 st)
	auto intervalRow = new QHBoxLayout();
	intervalRow->setSpacing(4);
	std::vector<std::pair<int, QPushButton*>> intervalButtons;
	intervalButtons.reserve(QuickIntervals.size());

	for (int st : QuickIntervals)
	{
		const QString text = st > 0 ? QStringLiteral("+%1").arg(st) : QString::number(st);
		auto btn = new QPushButton(text, this);
		btn->setCheckable(true);
		btn->setFixedHeight(20);
		btn->setCursor(Qt::PointingHandCursor);
		btn->setToolTip(tr("Snap Pitch to %1 semitones (resets Fine to 0 cents)").arg(text));
		connect(btn, &QPushButton::clicked, this, [c, st, btn] {
			c->m_pitchModel.addJournalCheckPoint();
			c->m_fineModel.addJournalCheckPoint();
			c->m_pitchModel.setValue(static_cast<float>(st));
			c->m_fineModel.setValue(0.f);
			// Qt toggled the check state on click; if the values didn't change no dataChanged
			// fires, so re-sync this button from the models ourselves
			btn->setChecked(std::abs(c->m_pitchModel.value() - static_cast<float>(st)) < 0.02f
				&& std::abs(c->m_fineModel.value()) < 0.5f);
		});
		intervalRow->addWidget(btn, 1);
		intervalButtons.emplace_back(st, btn);
	}

	auto syncIntervalButtons = [c, intervalButtons = std::move(intervalButtons)] {
		const float p = c->m_pitchModel.value();
		const float f = c->m_fineModel.value();
		for (const auto& [st, btn] : intervalButtons)
		{
			const bool active = std::abs(p - static_cast<float>(st)) < 0.02f && std::abs(f) < 0.5f;
			btn->setChecked(active);
		}
	};
	syncIntervalButtons();
	connect(&c->m_pitchModel, &Model::dataChanged, this, syncIntervalButtons);
	connect(&c->m_fineModel, &Model::dataChanged, this, syncIntervalButtons);
	root->addLayout(intervalRow);

	// 2x2 ModernSection control racks
	auto row1 = new QHBoxLayout();
	row1->setSpacing(6);

	// --- Pitch ---
	auto pitchSec = new ModernSection(tr("Pitch"), this);
	auto pitchKnob = modern::makeKnob(pitchSec, &c->m_pitchModel, tr("PITCH"), tr("Pitch shift:"), " st");
	pitchKnob->setToolTip(tr("Coarse pitch shift in semitones"));
	auto fineKnob = modern::makeKnob(pitchSec, &c->m_fineModel, tr("FINE"), tr("Fine tune:"), " cents");
	fineKnob->setToolTip(tr("Fine pitch offset in cents (±1 semitone)"));
	auto pitchSpreadKnob = modern::makeKnob(pitchSec, &c->m_pitchSpreadModel, tr("SPREAD"), tr("Stereo pitch spread:"), " st");
	pitchSpreadKnob->setToolTip(tr("Offsets left and right channel pitch in opposite directions for wide stereo harmonies"));
	auto glideKnob = modern::makeKnob(pitchSec, &c->m_glideModel, tr("GLIDE"), tr("Pitch glide:"), " s");
	glideKnob->setToolTip(tr("Smooths rapid pitch changes to reduce artifacts and create portamento sweeps"));

	pitchSec->grid()->addWidget(pitchKnob, 0, 0, Qt::AlignBottom | Qt::AlignHCenter);
	pitchSec->grid()->addWidget(fineKnob, 0, 1, Qt::AlignBottom | Qt::AlignHCenter);
	pitchSec->grid()->addWidget(pitchSpreadKnob, 0, 2, Qt::AlignBottom | Qt::AlignHCenter);
	pitchSec->grid()->addWidget(glideKnob, 0, 3, Qt::AlignBottom | Qt::AlignHCenter);
	row1->addWidget(pitchSec, 4);

	// --- Grain ---
	auto grainSec = new ModernSection(tr("Grain"), this);
	auto sizeKnob = modern::makeKnob(grainSec, &c->m_sizeModel, tr("SIZE"), tr("Grain rate:"), " Hz");
	sizeKnob->setToolTip(tr("Grain frequency in Hz (higher = shorter, tighter grains; lower = longer, smoother grains)"));
	auto densityKnob = modern::makeKnob(grainSec, &c->m_densityModel, tr("DENSITY"), tr("Grain density:"), "x");
	densityKnob->setToolTip(tr("Overlap multiplier for simultaneous grains (1x = standard 50% overlap, higher = dense clouds)"));
	auto shapeKnob = modern::makeKnob(grainSec, &c->m_shapeModel, tr("SHAPE"), tr("Window shape:"), "");
	shapeKnob->setToolTip(tr("Grain crossfade curve: 1 = equal-gain (clean small shifts), 2 = equal-power (uncorrelated clouds)"));
	auto fadeKnob = modern::makeKnob(grainSec, &c->m_fadeLengthModel, tr("FADE"), tr("Fade length:"), "");
	fadeKnob->setToolTip(tr("Portion of each grain spent fading in/out (1.0 = smoothest, lower = sharper/choppier)"));
	auto revKnob = modern::makeKnob(grainSec, &c->m_reverseModel, tr("REVERSE"), tr("Reverse probability:"), "%");
	revKnob->setToolTip(tr("Probability that each spawned grain plays backwards through the buffer"));

	grainSec->grid()->addWidget(sizeKnob, 0, 0, Qt::AlignBottom | Qt::AlignHCenter);
	grainSec->grid()->addWidget(densityKnob, 0, 1, Qt::AlignBottom | Qt::AlignHCenter);
	grainSec->grid()->addWidget(shapeKnob, 0, 2, Qt::AlignBottom | Qt::AlignHCenter);
	grainSec->grid()->addWidget(fadeKnob, 0, 3, Qt::AlignBottom | Qt::AlignHCenter);
	grainSec->grid()->addWidget(revKnob, 0, 4, Qt::AlignBottom | Qt::AlignHCenter);
	row1->addWidget(grainSec, 5);

	root->addLayout(row1);

	auto row2 = new QHBoxLayout();
	row2->setSpacing(6);

	// --- Cloud & Random ---
	auto cloudSec = new ModernSection(tr("Cloud & Stereo"), this);
	auto sprayKnob = modern::makeKnob(cloudSec, &c->m_sprayModel, tr("SPRAY"), tr("Position spray:"), " s");
	sprayKnob->setToolTip(tr("Randomizes how far back in the buffer each grain reads — breaks up metallic periodicity"));
	auto spraySpreadKnob = modern::makeKnob(cloudSec, &c->m_spraySpreadModel, tr("ST. SPRAY"), tr("Stereo spray:"), "");
	spraySpreadKnob->setToolTip(tr("Decorrelates left and right channel grain read positions for spacious stereo texture"));
	auto jitterKnob = modern::makeKnob(cloudSec, &c->m_jitterModel, tr("JITTER"), tr("Pitch jitter:"), " oct");
	jitterKnob->setToolTip(tr("Per-grain pitch randomization in octaves"));
	auto twitchKnob = modern::makeKnob(cloudSec, &c->m_twitchModel, tr("TWITCH"), tr("Timing twitch:"), " oct");
	twitchKnob->setToolTip(tr("Randomizes the interval between newly spawned grains"));
	auto panKnob = modern::makeKnob(cloudSec, &c->m_panSpreadModel, tr("PAN"), tr("Grain pan spread:"), "%");
	panKnob->setToolTip(tr("Spreads individual grains randomly across the left-right stereo field"));

	cloudSec->grid()->addWidget(sprayKnob, 0, 0, Qt::AlignBottom | Qt::AlignHCenter);
	cloudSec->grid()->addWidget(spraySpreadKnob, 0, 1, Qt::AlignBottom | Qt::AlignHCenter);
	cloudSec->grid()->addWidget(jitterKnob, 0, 2, Qt::AlignBottom | Qt::AlignHCenter);
	cloudSec->grid()->addWidget(twitchKnob, 0, 3, Qt::AlignBottom | Qt::AlignHCenter);
	cloudSec->grid()->addWidget(panKnob, 0, 4, Qt::AlignBottom | Qt::AlignHCenter);
	row2->addWidget(cloudSec, 5);

	// --- Feedback & Output ---
	auto outSec = new ModernSection(tr("Feedback & Output"), this);
	auto fbKnob = modern::makeKnob(outSec, &c->m_feedbackModel, tr("FEEDBACK"), tr("Feedback:"), "");
	fbKnob->setToolTip(tr("Feeds shifted output back into the buffer for rising/falling shimmer cascades"));
	auto latKnob = modern::makeKnob(outSec, &c->m_minLatencyModel, tr("DELAY"), tr("Minimum latency / delay:"), " s");
	latKnob->setToolTip(tr("Minimum buffer latency and feedback delay time"));
	auto toneKnob = modern::makeKnob(outSec, &c->m_toneModel, tr("TONE"), tr("Tone:"), "%");
	toneKnob->setToolTip(tr("Shapes wet & feedback color: negative warms/darkens, positive adds crystalline air"));
	auto mixKnob = modern::makeKnob(outSec, &c->m_mixModel, tr("MIX"), tr("Dry/wet mix:"), "%");
	mixKnob->setToolTip(tr("Blends original dry audio with the pitch-shifted signal"));
	auto gainKnob = modern::makeKnob(outSec, &c->m_gainModel, tr("GAIN"), tr("Output gain:"), " dB");
	gainKnob->setToolTip(tr("Output level trim"));

	outSec->grid()->addWidget(fbKnob, 0, 0, Qt::AlignBottom | Qt::AlignHCenter);
	outSec->grid()->addWidget(latKnob, 0, 1, Qt::AlignBottom | Qt::AlignHCenter);
	outSec->grid()->addWidget(toneKnob, 0, 2, Qt::AlignBottom | Qt::AlignHCenter);
	outSec->grid()->addWidget(mixKnob, 0, 3, Qt::AlignBottom | Qt::AlignHCenter);
	outSec->grid()->addWidget(gainKnob, 0, 4, Qt::AlignBottom | Qt::AlignHCenter);
	row2->addWidget(outSec, 5);

	root->addLayout(row2);

	controls->updateRange();
}


void GranularPitchShifterControlDialog::showHelpWindow()
{
	GranularPitchShifterHelpView::getInstance()->close();
	GranularPitchShifterHelpView::getInstance()->show();
}


// ============================================================================
// PitchShifterDisplay
// ============================================================================

PitchShifterDisplay::PitchShifterDisplay(GranularPitchShifterControls* controls, QWidget* parent) :
	QWidget(parent),
	m_controls(controls)
{
	setMinimumSize(sizeHint());
	setMouseTracking(true);
	setCursor(Qt::SizeAllCursor);
	setToolTip(tr("Drag vertically to adjust Pitch (Shift-drag for Fine cents), horizontally for Spray. "
		"Scroll to step by semitones. Double-click to reset Pitch to 0 st."));

	for (Model* m : std::initializer_list<Model*>{
		&controls->m_pitchModel, &controls->m_fineModel, &controls->m_sizeModel,
		&controls->m_sprayModel, &controls->m_jitterModel, &controls->m_twitchModel,
		&controls->m_pitchSpreadModel, &controls->m_spraySpreadModel, &controls->m_panSpreadModel,
		&controls->m_shapeModel, &controls->m_fadeLengthModel, &controls->m_reverseModel,
		&controls->m_feedbackModel, &controls->m_minLatencyModel, &controls->m_toneModel,
		&controls->m_prefilterModel, &controls->m_freezeModel, &controls->m_densityModel,
		&controls->m_mixModel})
	{
		connect(m, &Model::dataChanged, this, qOverload<>(&QWidget::update));
	}

	auto timer = new QTimer(this);
	connect(timer, &QTimer::timeout, this, [this] { if (isVisible()) { tick(); } });
	timer->start(33);
}


QRectF PitchShifterDisplay::plotRect() const
{
	return QRectF(rect()).adjusted(38, 12, -12, -24);
}


void PitchShifterDisplay::tick()
{
	m_animTime += 0.033;

	// If the effect stopped processing (bypassed, asleep, chain disabled), the telemetry is no
	// longer being written: treat it as silent instead of showing frozen grains and a stuck meter.
	const unsigned serial = m_controls->m_liveSerial.load(std::memory_order_relaxed);
	if (serial != m_lastSerial)
	{
		m_lastSerial = serial;
		m_staleTicks = 0;
	}
	else if (m_staleTicks < StaleTickLimit)
	{
		++m_staleTicks;
	}
	m_liveStale = m_staleTicks >= StaleTickLimit;
	if (m_liveStale)
	{
		m_controls->m_outPeakL = 0.f;
		m_controls->m_outPeakR = 0.f;
	}

	const float energy = m_liveStale ? 0.f : m_controls->m_liveEnergy.load(std::memory_order_relaxed);
	m_smoothEnergy = m_smoothEnergy * 0.78f + std::min(energy * 2.4f, 1.f) * 0.22f;
	update();
}


void PitchShifterDisplay::paintEvent(QPaintEvent*)
{
	QPainter p(this);
	const QRectF area = QRectF(rect());
	modern::paintDisplay(p, area, 0, 0);
	p.setRenderHint(QPainter::Antialiasing, true);

	const QColor accent = modern::accentColor();
	const QColor secondary = modern::secondaryColor();
	const QColor warning = modern::warningColor();
	const QColor grid = modern::gridColor();
	const QColor dimText = modern::dimTextColor();
	const QColor textCol = modern::textColor();

	const QRectF plot = plotRect();
	const QFont smallFont = adjustedToPixelSize(font(), SMALL_FONT_SIZE);
	p.setFont(smallFont);

	const auto& c = *m_controls;
	const float pitchSt = c.m_pitchModel.value() + c.m_fineModel.value() * 0.01f;
	const float spreadSt = c.m_pitchSpreadModel.value();
	const float sizeHz = c.m_sizeModel.value();
	const float spray = c.m_sprayModel.value();
	const float jitter = c.m_jitterModel.value();
	const float shape = c.m_shapeModel.value();
	const float fadeLength = c.m_fadeLengthModel.value();
	const float reverseProb = c.m_reverseModel.value() * 0.01f;
	const float density = c.m_densityModel.value();
	const float feedback = c.m_feedbackModel.value();
	const bool freeze = c.m_freezeModel.value();

	// Adapt vertical pitch span cleanly between ±24 st and ±48 st
	const float maxAbsPitch = std::max(std::abs(pitchSt) + std::abs(spreadSt) * 0.5f, 12.f);
	const float pitchSpan = maxAbsPitch > 24.5f ? 48.f : 24.f;
	const float stepSt = pitchSpan > 24.f ? 24.f : 12.f;

	auto yForPitch = [&](float st) {
		const float norm = std::clamp(st / pitchSpan, -1.f, 1.f);
		return static_cast<float>(plot.center().y()) - norm * static_cast<float>(plot.height() * 0.44);
	};

	const float zeroY = yForPitch(0.f);

	// Hairline grid (pitch octaves horizontally, time/delay divisions vertically)
	p.setPen(QPen(grid, 1));
	for (int i = 1; i < 6; ++i)
	{
		const qreal x = plot.left() + plot.width() * i / 6.0;
		p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
	}
	for (float tickSt : {-stepSt, stepSt})
	{
		const float y = yForPitch(tickSt);
		p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
	}

	// 0 st dashed reference line
	p.setPen(QPen(QColor(255, 255, 255, 50), 1, Qt::DashLine));
	p.drawLine(QPointF(plot.left(), zeroY), QPointF(plot.right(), zeroY));

	// Left pitch axis labels
	p.setPen(dimText);
	const qreal labelW = plot.left() - area.left() - 6;
	for (float tickSt : {stepSt, 0.f, -stepSt})
	{
		const QString lbl = tickSt > 0 ? QStringLiteral("+%1").arg(static_cast<int>(tickSt))
			: (tickSt < 0 ? QString::number(static_cast<int>(tickSt)) : QStringLiteral("0st"));
		p.drawText(QRectF(area.left() + 2, yForPitch(tickSt) - 6, labelW, 12),
			Qt::AlignRight | Qt::AlignVCenter, lbl);
	}

	// Subtle live output waveform ribbon behind the grain cloud
	if (m_smoothEnergy > 0.006f)
	{
		const auto& scope = c.m_scope;
		const std::size_t write = scope.writePosition();
		constexpr int RibbonPoints = 140;
		QPainterPath pathL, pathR;
		const float amp = static_cast<float>(plot.height() * 0.34);
		for (int i = 0; i < RibbonPoints; ++i)
		{
			const float t = static_cast<float>(i) / (RibbonPoints - 1);
			const float x = static_cast<float>(plot.left()) + t * static_cast<float>(plot.width());
			const std::size_t offset = static_cast<std::size_t>(t * 320.f);
			const std::size_t idx = (write + ScopeBuffer::Size - 320 + offset) % ScopeBuffer::Size;
			const float sL = std::clamp(scope.left(idx), -1.f, 1.f);
			const float sR = std::clamp(scope.right(idx), -1.f, 1.f);
			const QPointF pL(x, zeroY - sL * amp);
			const QPointF pR(x, zeroY - sR * amp);
			if (i == 0) { pathL.moveTo(pL); pathR.moveTo(pR); }
			else { pathL.lineTo(pL); pathR.lineTo(pR); }
		}
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(withAlpha(secondary, 0.24f), 1.0));
		p.drawPath(pathR);
		p.setPen(QPen(withAlpha(accent, 0.30f), 1.1));
		p.drawPath(pathL);
	}

	// Shaded target pitch band (shows stereo pitch spread & jitter envelope)
	const float pitchL = pitchSt - spreadSt * 0.5f;
	const float pitchR = pitchSt + spreadSt * 0.5f;
	const float yL = yForPitch(pitchL);
	const float yR = yForPitch(pitchR);

	if (jitter > 0.001f)
	{
		const float jitSt = jitter * 12.f;
		const float yTop = yForPitch(std::max(pitchL, pitchR) + jitSt);
		const float yBot = yForPitch(std::min(pitchL, pitchR) - jitSt);
		p.setPen(Qt::NoPen);
		p.setBrush(withAlpha(accent, 0.07f));
		p.drawRect(QRectF(plot.left(), yTop, plot.width(), std::max(2.f, yBot - yTop)));
	}

	if (std::abs(spreadSt) > 0.02f)
	{
		const float yTop = std::min(yL, yR);
		const float yBot = std::max(yL, yR);
		p.setPen(Qt::NoPen);
		p.setBrush(withAlpha(secondary, 0.11f));
		p.drawRect(QRectF(plot.left(), yTop, plot.width(), std::max(2.f, yBot - yTop)));
	}

	// Draw live grains from audio telemetry, or a smooth deterministic preview cloud when idle
	const int liveCount = c.m_liveGrainCount.load(std::memory_order_relaxed);
	const bool showLive = !m_liveStale && liveCount > 0 && m_smoothEnergy > 0.003f;
	const QRectF cloudRect = plot.adjusted(4, 2, -104, -2); // leave top-right clear for window inset

	const float shapeK = GranularPitchShifterEffect::cosWindowApproxK(shape);
	const float invFade = 1.f / std::max(fadeLength, 0.001f);

	auto drawGrainCapsule = [&](float xNorm, float gPitchSt, float amp, float pan, bool reversed) {
		const float cx = static_cast<float>(cloudRect.left()) + std::clamp(xNorm, 0.02f, 0.98f) * static_cast<float>(cloudRect.width());
		const float cy = yForPitch(gPitchSt);
		const float w = std::clamp(48.f / std::sqrt(std::max(sizeHz, 2.f)), 8.f, 34.f);
		const float h = 3.f + amp * 7.f;

		QColor col = reversed ? warning : (pan >= 0.f ? secondary : accent);
		if (!reversed && std::abs(pan) < 0.08f) { col = accent; }

		p.setPen(Qt::NoPen);
		p.setBrush(withAlpha(col, 0.18f + amp * 0.55f));
		p.drawRoundedRect(QRectF(cx - w * 0.5f, cy - h * 0.5f, w, h), h * 0.5f, h * 0.5f);

		p.setBrush(withAlpha(col, 0.45f + amp * 0.55f));
		p.drawEllipse(QPointF(cx, cy), 1.8f + amp * 1.4f, 1.8f + amp * 1.4f);
	};

	if (showLive)
	{
		for (int i = 0; i < GranularPitchShifterControls::MaxVisualGrains; ++i)
		{
			const auto& vg = c.m_visualGrains[i];
			if (!vg.active.load(std::memory_order_relaxed)) { continue; }
			const float phase = vg.phase.load(std::memory_order_relaxed);
			const float delayNorm = vg.delayNorm.load(std::memory_order_relaxed);
			const float gPitch = vg.pitchSt.load(std::memory_order_relaxed);
			const float pan = vg.pan.load(std::memory_order_relaxed);
			const float amp = vg.amp.load(std::memory_order_relaxed);
			const bool rev = vg.reversed.load(std::memory_order_relaxed);
			const float xNorm = rev ? (1.f - delayNorm * 0.7f - phase * 0.28f) : (1.f - delayNorm * 0.7f + (phase - 0.5f) * 0.25f);
			drawGrainCapsule(xNorm, gPitch, amp, pan, rev);
		}
	}
	else
	{
		// Deterministic animated preview of the granular cloud based on current parameters
		const int previewGrains = std::clamp(static_cast<int>(std::round(density * 3.f)) + 2, 4, 20);
		const float sprayNorm = std::clamp(spray / 0.5f, 0.f, 1.f);
		for (int i = 0; i < previewGrains; ++i)
		{
			const float seed = static_cast<float>(i) * 0.61803399f;
			const float phase = std::fmod(static_cast<float>(m_animTime) * (0.35f + std::min(sizeHz, 60.f) * 0.012f) + seed, 1.f);
			const float fadePos = std::clamp((-std::abs(-2.f * phase + 1.f) + 0.5f) * invFade + 0.5f, 0.f, 1.f);
			const float amp = GranularPitchShifterEffect::cosHalfWindowApprox(fadePos, shapeK);
			const bool rev = (std::fmod(seed * 3.7f, 1.f) < reverseProb);
			const float randJitter = (std::sin(seed * 29.1f) * jitter * 12.f);
			const float chSide = (i % 2 == 0) ? -0.5f : 0.5f;
			const float gPitch = pitchSt + spreadSt * chSide + randJitter;
			const float delayOff = std::fmod(seed * 7.13f, 1.f) * (0.15f + sprayNorm * 0.75f);
			const float xNorm = rev ? (0.92f - delayOff - phase * 0.14f) : (0.92f - delayOff + (phase - 0.5f) * 0.14f);
			const float pan = chSide * (c.m_panSpreadModel.value() * 0.02f);
			drawGrainCapsule(xNorm, gPitch, amp * 0.75f, pan, rev);
		}
	}

	// Target pitch lines & stereo L/R handles
	p.setPen(QPen(withAlpha(accent, 0.85f), 1.6));
	p.drawLine(QPointF(plot.left(), yL), QPointF(cloudRect.right(), yL));
	if (std::abs(spreadSt) > 0.02f)
	{
		p.setPen(QPen(withAlpha(secondary, 0.85f), 1.4, Qt::DashLine));
		p.drawLine(QPointF(plot.left(), yR), QPointF(cloudRect.right(), yR));
	}

	// Feedback echo ghost line (shows harmonic trail direction when feedback > 0)
	if (feedback > 0.01f && std::abs(pitchSt) > 0.1f)
	{
		for (int step = 2; step <= 3; ++step)
		{
			const float echoPitch = pitchSt * static_cast<float>(step);
			if (std::abs(echoPitch) > pitchSpan) { break; }
			const float ey = yForPitch(echoPitch);
			p.setPen(QPen(withAlpha(accent, feedback * (step == 2 ? 0.35f : 0.18f)), 1.0, Qt::DotLine));
			p.drawLine(QPointF(plot.left(), ey), QPointF(cloudRect.right(), ey));
		}
	}

	// Draggable pitch handle on the target line
	const float sprayFrac = c.m_sprayModel.maxValue() > 0.f
		? std::clamp(spray / c.m_sprayModel.maxValue(), 0.f, 1.f) : 0.f;
	const float handleX = static_cast<float>(cloudRect.left() + 14.0 + sprayFrac * (cloudRect.width() - 28.0));
	const float handleY = yForPitch(pitchSt);
	p.setPen(QPen(QColor(10, 12, 14), 1.5));
	p.setBrush(freeze ? warning : accent);
	p.drawEllipse(QPointF(handleX, handleY), 6.0, 6.0);

	// Grain Window Envelope inset (top-right corner of the display)
	const QRectF inset(plot.right() - 96.0, plot.top() + 2.0, 94.0, 52.0);
	p.setPen(QPen(modern::sectionBorder(), 1));
	p.setBrush(withAlpha(modern::sectionColor(), 0.88f));
	p.drawRoundedRect(inset, 3.0, 3.0);

	const QRectF envPlot = inset.adjusted(6, 16, -6, -5);
	auto drawWindowCurve = [&](float xOffsetNorm, QColor color, float lineW) {
		QPainterPath path;
		constexpr int Steps = 32;
		bool started = false;
		for (int i = 0; i <= Steps; ++i)
		{
			const float ph = static_cast<float>(i) / Steps;
			const float xN = ph * 0.65f + xOffsetNorm;
			if (xN < 0.f || xN > 1.f) { continue; }
			const float fadePos = std::clamp((-std::abs(-2.f * ph + 1.f) + 0.5f) * invFade + 0.5f, 0.f, 1.f);
			const float wVal = GranularPitchShifterEffect::cosHalfWindowApprox(fadePos, shapeK);
			const QPointF pt(envPlot.left() + xN * envPlot.width(), envPlot.bottom() - wVal * envPlot.height());
			if (!started) { path.moveTo(pt); started = true; }
			else { path.lineTo(pt); }
		}
		p.setPen(QPen(color, lineW));
		p.setBrush(Qt::NoBrush);
		p.drawPath(path);
	};

	// Draw ghost overlap windows scaled by density, then primary window
	const float stepOff = std::clamp(0.32f / std::max(density, 1.f), 0.05f, 0.32f);
	drawWindowCurve(0.18f - stepOff, withAlpha(secondary, 0.40f), 1.0f);
	drawWindowCurve(0.18f + stepOff, withAlpha(secondary, 0.40f), 1.0f);
	drawWindowCurve(0.18f, accent, 1.6f);

	p.setPen(dimText);
	p.drawText(inset.adjusted(5, 1, -4, -34), Qt::AlignLeft | Qt::AlignVCenter, tr("WINDOW"));

	// Bottom technical readout strip
	const float ratio = std::exp2(pitchSt / 12.f);
	const float grainMs = 1000.f / std::max(sizeHz, 0.1f);
	const float latencyMs = c.m_liveLatencyMs.load(std::memory_order_relaxed);
	const QString pitchSign = pitchSt >= 0.f ? QStringLiteral("+") : QString();
	const QString leftReadout = QStringLiteral("%1%2 st (%3x)  •  %4 ms (%5 Hz)")
		.arg(pitchSign)
		.arg(pitchSt, 0, 'f', 2)
		.arg(ratio, 0, 'f', 2)
		.arg(grainMs, 0, 'f', grainMs >= 100.f ? 0 : 1)
		.arg(sizeHz, 0, 'f', 1);

	const QRectF footer(area.left() + 8, area.bottom() - 18, area.width() - 16, 15);
	p.setPen(textCol);
	p.drawText(footer, Qt::AlignLeft | Qt::AlignVCenter, leftReadout);

	QString rightReadout = tr("GRAINS %1  •  LAT %2 ms")
		.arg(showLive ? liveCount : static_cast<int>(std::round(density * 2.f)))
		.arg(latencyMs, 0, 'f', 1);
	if (freeze) { rightReadout = tr("FROZEN  •  ") + rightReadout; }
	p.setPen(freeze ? warning : dimText);
	p.drawText(footer, Qt::AlignRight | Qt::AlignVCenter, rightReadout);
}


void PitchShifterDisplay::mousePressEvent(QMouseEvent* event)
{
	if (event->button() != Qt::LeftButton) { return; }
	m_dragging = true;
	m_fineDrag = (event->modifiers() & Qt::ShiftModifier) != 0;
	m_dragStart = event->pos();
	m_startPitch = m_controls->m_pitchModel.value();
	m_startFine = m_controls->m_fineModel.value();
	m_startSpray = m_controls->m_sprayModel.value();
	// the drag axis (and the journal checkpoint for it) is decided once the mouse leaves the dead zone
	m_dragAxis = DragAxis::None;
}


void PitchShifterDisplay::mouseMoveEvent(QMouseEvent* event)
{
	if (!m_dragging) { return; }
	const QPoint delta = event->pos() - m_dragStart;
	const QRectF plot = plotRect();

	// Lock onto the dominant axis once the mouse leaves a small dead zone, so wobble on one axis
	// never nudges the other parameter (and a plain click changes nothing)
	if (m_dragAxis == DragAxis::None)
	{
		if (std::max(std::abs(delta.x()), std::abs(delta.y())) < DragDeadZonePx) { return; }
		m_dragAxis = std::abs(delta.y()) >= std::abs(delta.x()) ? DragAxis::Vertical : DragAxis::Horizontal;
		if (m_dragAxis == DragAxis::Horizontal) { m_controls->m_sprayModel.addJournalCheckPoint(); }
		else if (m_fineDrag) { m_controls->m_fineModel.addJournalCheckPoint(); }
		else { m_controls->m_pitchModel.addJournalCheckPoint(); }
	}

	if (m_dragAxis == DragAxis::Horizontal)
	{
		// move along Spray's logarithmic knob scale, like turning its knob
		auto& spray = m_controls->m_sprayModel;
		const float lo = spray.minValue();
		const float hi = spray.maxValue();
		const float startPos = (linearToLogScale(lo, hi, m_startSpray) - lo) / (hi - lo);
		const float pos = std::clamp(startPos
			+ static_cast<float>(delta.x()) / std::max(static_cast<float>(plot.width()), 120.f), 0.f, 1.f);
		spray.setValue(std::clamp(logToLinearScale(lo, hi, pos), lo, hi));
	}
	else if (m_fineDrag)
	{
		const float fineDelta = static_cast<float>(-delta.y()) * 0.75f;
		m_controls->m_fineModel.setValue(std::clamp(m_startFine + fineDelta,
			m_controls->m_fineModel.minValue(), m_controls->m_fineModel.maxValue()));
	}
	else
	{
		const float stPerPx = 48.f / std::max(static_cast<float>(plot.height()), 60.f);
		const float nextPitch = std::clamp(m_startPitch - static_cast<float>(delta.y()) * stPerPx,
			m_controls->m_pitchModel.minValue(), m_controls->m_pitchModel.maxValue());
		m_controls->m_pitchModel.setValue(nextPitch);
	}
}


void PitchShifterDisplay::mouseReleaseEvent(QMouseEvent*)
{
	m_dragging = false;
	m_dragAxis = DragAxis::None;
}


void PitchShifterDisplay::mouseDoubleClickEvent(QMouseEvent*)
{
	m_controls->m_pitchModel.addJournalCheckPoint();
	m_controls->m_fineModel.addJournalCheckPoint();
	m_controls->m_pitchModel.setValue(0.f);
	m_controls->m_fineModel.setValue(0.f);
}


void PitchShifterDisplay::wheelEvent(QWheelEvent* event)
{
	const int steps = m_wheelSteps.steps(event);
	if (steps == 0) { return; }
	if (event->modifiers() & Qt::ShiftModifier)
	{
		m_controls->m_fineModel.setValue(std::clamp(
			m_controls->m_fineModel.value() + static_cast<float>(steps) * 5.f,
			m_controls->m_fineModel.minValue(), m_controls->m_fineModel.maxValue()));
	}
	else
	{
		const float snapped = std::round(m_controls->m_pitchModel.value()) + static_cast<float>(steps);
		m_controls->m_pitchModel.setValue(std::clamp(snapped,
			m_controls->m_pitchModel.minValue(), m_controls->m_pitchModel.maxValue()));
	}
	event->accept();
}


// ============================================================================
// Help Window
// ============================================================================

QString GranularPitchShifterHelpView::s_helpText =
"<div style='text-align: center;'>"
"<b>Granular Pitch Shifter</b><br><br>"
"DSP by Lost Robot &amp; LMMS contributors<br>"
"</div>"
"<h3>Interactive Display:</h3>"
"Drag <b>vertically</b> to change Pitch (hold <b>Shift</b> for Fine cents), drag <b>horizontally</b> to adjust Spray, "
"<b>scroll</b> to step by semitones, or <b>double-click</b> to reset Pitch to 0 st.<br>"
"<h3>Pitch:</h3>"
"<b>Pitch</b> - Coarse pitch shifting in 12EDO semitones. Use the quick interval strip (-24 .. +24) for instant musical jumps.<br>"
"<b>Fine</b> - Fine tuning offset in cents (±100 cents).<br>"
"<b>Spread</b> - Opposite stereo pitch offset between Left and Right channels.<br>"
"<b>Glide</b> - Smooths pitch changes over time for portamento sweeps and fewer automation artifacts.<br>"
"<h3>Grain:</h3>"
"<b>Size</b> - Grain rate in Hz (higher Hz = shorter grains, lower Hz = longer grains).<br>"
"<b>Density</b> - Multiplier for how many overlapping grains are spawned simultaneously.<br>"
"<b>Shape</b> - Crossfade curve (1 = equal-gain for clean subtle shifts, 2 = equal-power for uncorrelated clouds).<br>"
"<b>Fade</b> - Portion of each grain spent fading in/out (1.0 = smoothest, lower = choppier).<br>"
"<b>Reverse</b> - Probability (0–100%) that each newly spawned grain plays backwards.<br>"
"<h3>Cloud &amp; Stereo:</h3>"
"<b>Spray</b> - Randomizes how far back in the buffer each grain reads to break up periodicity.<br>"
"<b>St. Spray</b> - Decorrelates Left and Right spray positions.<br>"
"<b>Jitter</b> - Randomizes each grain's pitch in octaves.<br>"
"<b>Twitch</b> - Randomizes grain spawn timing.<br>"
"<b>Pan</b> - Randomizes each grain's stereo pan across L/R.<br>"
"<h3>Feedback &amp; Output:</h3>"
"<b>Feedback</b> - Feeds pitch-shifted audio back into the buffer for shimmer cascades.<br>"
"<b>Delay</b> - Minimum buffer latency and feedback delay time.<br>"
"<b>Tone</b> - Shapes wet/feedback color (negative warms/darkens, positive adds crystalline air).<br>"
"<b>Freeze</b> - Holds the ring buffer in place so grains continuously re-synthesize the captured sound.<br>"
"<b>Prefilter</b> - Anti-aliasing 12 dB low-pass before upward pitch shifting.<br>"
"<b>Mix / Gain</b> - Internal dry/wet blend and output trim.<br>"
;

GranularPitchShifterHelpView::GranularPitchShifterHelpView() : QTextEdit(s_helpText)
{
	setWindowTitle("Granular Pitch Shifter Help");
	setTextInteractionFlags(Qt::TextSelectableByKeyboard | Qt::TextSelectableByMouse);
	getGUI()->mainWindow()->addWindowedWidget(this);
	parentWidget()->setAttribute(Qt::WA_DeleteOnClose, false);
	parentWidget()->setWindowIcon(embed::getIcon("help"));

	Qt::WindowFlags flags = parentWidget()->windowFlags();
	flags &= ~Qt::WindowMaximizeButtonHint;
	parentWidget()->setWindowFlags(flags);
}

} // namespace lmms::gui
