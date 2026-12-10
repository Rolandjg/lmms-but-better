/*
 * DetuneControlDialog.cpp - editor for the multi-voice unison detune effect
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

#include "DetuneControlDialog.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include <QGridLayout>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include "ComboBox.h"
#include "DeprecationHelper.h"
#include "DetuneControls.h"
#include "DetuneDsp.h"
#include "FontHelper.h"
#include "Knob.h"
#include "LcdSpinBox.h"
#include "LeftRightNav.h"
#include "ModernWidgets.h"

namespace lmms::gui
{

namespace
{

QColor withAlpha(QColor color, float alpha)
{
	color.setAlphaF(std::clamp(alpha, 0.f, 1.f));
	return color;
}

QColor blendColor(const QColor& a, const QColor& b, float t)
{
	t = std::clamp(t, 0.f, 1.f);
	return QColor::fromRgbF(
		a.redF() + (b.redF() - a.redF()) * t,
		a.greenF() + (b.greenF() - a.greenF()) * t,
		a.blueF() + (b.blueF() - a.blueF()) * t,
		a.alphaF() + (b.alphaF() - a.alphaF()) * t);
}

} // namespace


DetuneControlDialog::DetuneControlDialog(DetuneControls* controls) :
	EffectControlDialog(controls)
{
	modern::applyWindowStyle(this);
	auto c = controls;

	auto root = new QVBoxLayout(this);
	root->setContentsMargins(8, 8, 8, 8);
	root->setSpacing(6);
	root->setSizeConstraint(QLayout::SetFixedSize);

	// Top bar: preset selector, unison spread mode, and low-end preserve toggle
	auto top = new QHBoxLayout();
	top->setSpacing(6);

	auto preset = new ComboBox(this);
	preset->setModel(&c->m_presetModel);
	preset->setFixedWidth(166);
	preset->setToolTip(tr("Presets set every control below; all parameters remain editable and automatable"));
	top->addWidget(preset);

	auto nav = new LeftRightNav(this);
	nav->setToolTip(tr("Previous / next preset"));
	connect(nav, &LeftRightNav::onNavLeft, this, [c] {
		const int n = c->m_presetModel.size();
		c->m_presetModel.setValue((c->m_presetModel.value() + n - 1) % n);
	});
	connect(nav, &LeftRightNav::onNavRight, this, [c] {
		c->m_presetModel.setValue((c->m_presetModel.value() + 1) % c->m_presetModel.size());
	});
	top->addWidget(nav);

	top->addStretch(1);

	auto mode = new ModernSegmented(this);
	mode->setModel(&c->m_modeModel);
	mode->setLabels({tr("LINEAR"), tr("SUPER"), tr("EXP"), tr("OCTAVE"), tr("FIFTH")});
	mode->setToolTips({
		tr("Linear: evenly spaced detuned voices across the pitch range"),
		tr("Super: tighter center cluster with wider outer edges (classic supersaw feel)"),
		tr("Exp: focused core with dramatic outer detuning"),
		tr("Octave: alternating outer voice pairs stacked +1 octave (+12 semitones)"),
		tr("Fifth: alternating outer voice pairs stacked a musical fifth (+7 semitones)")
	});
	top->addWidget(mode);

	auto keepBass = new ModernToggle(tr("KEEP BASS"), this);
	keepBass->setModel(&c->m_keepBassModel);
	keepBass->setToolTip(tr("Keeps sub-bass below 140 Hz clean and undetuned so low-end stays punchy"));
	top->addWidget(keepBass);

	root->addLayout(top);

	// Centerpiece display + output stereo peak meter
	auto displayRow = new QHBoxLayout();
	displayRow->setSpacing(6);
	displayRow->addWidget(new DetuneDisplay(c, this), 1);
	displayRow->addWidget(new ModernMeter(this, &c->m_outPeakL, &c->m_outPeakR));
	root->addLayout(displayRow);

	// Three recessed LMMS ModernSection racks (Unison | Character | Output)
	auto sections = new QHBoxLayout();
	sections->setSpacing(6);

	// --- Unison ---
	auto unison = new ModernSection(tr("Unison"), this);
	auto voicesWrap = new QWidget(unison);
	auto voicesLayout = new QVBoxLayout(voicesWrap);
	voicesLayout->setContentsMargins(0, 0, 2, 2);
	voicesLayout->setSpacing(0);
	auto voicesBox = new LcdSpinBox(2, voicesWrap, "Voices");
	voicesBox->setModel(&c->m_voicesModel);
	voicesBox->setLabel(tr("VOICES"));
	voicesBox->setMarginWidth(3);
	voicesBox->setToolTip(tr("Number of stacked unison voices (1 to 16)"));
	voicesLayout->addWidget(voicesBox, 0, Qt::AlignCenter);

	auto detuneKnob = modern::makeKnob(unison, &c->m_detuneModel, tr("DETUNE"), tr("Detune spread:"), " cents");
	detuneKnob->setToolTip(tr("Maximum pitch detune of the outermost voices (up to ±100 cents / ±1 semitone)"));

	auto blendKnob = modern::makeKnob(unison, &c->m_blendModel, tr("BLEND"), tr("Voice blend:"), "%");
	blendKnob->setToolTip(tr("Balances center vs outer voices: 0% center only, 50% equal, 100% wide outer wings"));

	auto widthKnob = modern::makeKnob(unison, &c->m_widthModel, tr("WIDTH"), tr("Stereo width:"), "%");
	widthKnob->setToolTip(tr("Stereo pan spread of the unison voices (0% mono stack, 100% full L-R fan)"));

	unison->grid()->addWidget(voicesWrap, 0, 0, Qt::AlignBottom | Qt::AlignHCenter);
	unison->grid()->addWidget(detuneKnob, 0, 1, Qt::AlignBottom | Qt::AlignHCenter);
	unison->grid()->addWidget(blendKnob, 0, 2, Qt::AlignBottom | Qt::AlignHCenter);
	unison->grid()->addWidget(widthKnob, 0, 3, Qt::AlignBottom | Qt::AlignHCenter);
	sections->addWidget(unison);

	// --- Character ---
	auto character = new ModernSection(tr("Character"), this);
	auto scatterKnob = modern::makeKnob(character, &c->m_scatterModel, tr("SCATTER"), tr("Voice scatter:"), " ms");
	scatterKnob->setToolTip(tr("Staggers each voice's timing to prevent hollow comb-filtering and add depth"));

	auto driftKnob = modern::makeKnob(character, &c->m_driftModel, tr("DRIFT"), tr("Analog drift:"), "%");
	driftKnob->setToolTip(tr("Independent slow pitch wandering per voice for organic analog motion"));

	auto rateKnob = modern::makeKnob(character, &c->m_rateModel, tr("RATE"), tr("Drift rate:"), " Hz");
	rateKnob->setToolTip(tr("Speed of the per-voice organic pitch drift"));

	auto sizeKnob = modern::makeKnob(character, &c->m_sizeModel, tr("SIZE"), tr("Grain window:"), " ms");
	sizeKnob->setToolTip(tr("Pitch-shifter window length: shorter stays snappy on drums, longer is silkier on pads"));

	character->grid()->addWidget(scatterKnob, 0, 0, Qt::AlignBottom | Qt::AlignHCenter);
	character->grid()->addWidget(driftKnob, 0, 1, Qt::AlignBottom | Qt::AlignHCenter);
	character->grid()->addWidget(rateKnob, 0, 2, Qt::AlignBottom | Qt::AlignHCenter);
	character->grid()->addWidget(sizeKnob, 0, 3, Qt::AlignBottom | Qt::AlignHCenter);
	sections->addWidget(character);

	// --- Output ---
	auto output = new ModernSection(tr("Output"), this);
	auto toneKnob = modern::makeKnob(output, &c->m_toneModel, tr("TONE"), tr("Tone:"), "%");
	toneKnob->setToolTip(tr("Shapes the detuned voices: negative warms/darkens like tape, positive adds airy shimmer"));

	auto mixKnob = modern::makeKnob(output, &c->m_mixModel, tr("MIX"), tr("Dry/wet mix:"), "%");
	mixKnob->setToolTip(tr("Blends the raw input with the detuned unison cloud"));

	auto gainKnob = modern::makeKnob(output, &c->m_gainModel, tr("GAIN"), tr("Output gain:"), " dB");
	gainKnob->setToolTip(tr("Output level trim"));

	output->grid()->addWidget(toneKnob, 0, 0, Qt::AlignBottom | Qt::AlignHCenter);
	output->grid()->addWidget(mixKnob, 0, 1, Qt::AlignBottom | Qt::AlignHCenter);
	output->grid()->addWidget(gainKnob, 0, 2, Qt::AlignBottom | Qt::AlignHCenter);
	sections->addWidget(output);

	root->addLayout(sections);
}


DetuneDisplay::DetuneDisplay(DetuneControls* controls, QWidget* parent) :
	QWidget(parent),
	m_controls(controls)
{
	setMinimumSize(sizeHint());
	setMouseTracking(true);
	setCursor(Qt::SizeAllCursor);
	setToolTip(tr("Drag vertically to adjust Detune, horizontally to adjust Width. "
		"Scroll to add/remove Voices. Double-click to reset Detune and Width."));

	// Redraw immediately when any relevant control moves
	for (Model* m : std::initializer_list<Model*>{
		&controls->m_modeModel, &controls->m_voicesModel, &controls->m_detuneModel,
		&controls->m_blendModel, &controls->m_widthModel, &controls->m_scatterModel,
		&controls->m_driftModel, &controls->m_rateModel, &controls->m_toneModel,
		&controls->m_keepBassModel, &controls->m_mixModel})
	{
		connect(m, &Model::dataChanged, this, qOverload<>(&QWidget::update));
	}

	auto timer = new QTimer(this);
	connect(timer, &QTimer::timeout, this, [this] { if (isVisible()) { tick(); } });
	timer->start(33);
}


QRectF DetuneDisplay::plotRect() const
{
	// Left gutter for pitch labels (+100c / 0c / -100c), bottom room for L/C/R axis + footer bar
	return QRectF(rect()).adjusted(42, 20, -14, -34);
}


void DetuneDisplay::tick()
{
	m_animTime += 0.033;

	const float energy = m_controls->m_liveEnergy.load(std::memory_order_relaxed);
	m_smoothEnergy = m_smoothEnergy * 0.78f + std::min(energy * 2.2f, 1.f) * 0.22f;

	// Compute live stereo phase correlation from the output scope buffer
	const auto& scope = m_controls->m_scope;
	const std::size_t write = scope.writePosition();
	constexpr std::size_t Window = 256;
	double ll = 0.0, rr = 0.0, lr = 0.0;
	for (std::size_t i = 0; i < Window; ++i)
	{
		const std::size_t idx = (write + ScopeBuffer::Size - Window + i) % ScopeBuffer::Size;
		const double l = scope.left(idx);
		const double r = scope.right(idx);
		ll += l * l;
		rr += r * r;
		lr += l * r;
	}
	if (ll + rr > 1e-6)
	{
		const float corr = static_cast<float>(lr / (std::sqrt(ll * rr) + 1e-9));
		m_correlation = m_correlation * 0.75f + std::clamp(corr, -1.f, 1.f) * 0.25f;
	}
	else
	{
		const float width = m_controls->m_widthModel.value() * 0.01f;
		const float voices = static_cast<float>(m_controls->m_voicesModel.value());
		const float idleCorr = voices <= 1.f ? 1.f : (1.f - 0.65f * width);
		m_correlation = m_correlation * 0.9f + idleCorr * 0.1f;
	}

	update();
}


void DetuneDisplay::paintEvent(QPaintEvent*)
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

	const QRectF plot = plotRect();
	const int voices = m_controls->m_voicesModel.value();
	const float detune = m_controls->m_detuneModel.value();
	const float blend = m_controls->m_blendModel.value() * 0.01f;
	const float width = m_controls->m_widthModel.value() * 0.01f;
	const float scatter = m_controls->m_scatterModel.value();
	const float drift = m_controls->m_driftModel.value() * 0.01f;
	const float rate = m_controls->m_rateModel.value();
	const auto mode = static_cast<detune::Mode>(m_controls->m_modeModel.value());
	const bool keepBass = m_controls->m_keepBassModel.value();
	const bool hasStack = (mode == detune::Mode::Octave || mode == detune::Mode::Fifth) && voices >= 2;

	// Coordinate mapping inside plot:
	//   Horizontal: pan in [-1, +1] -> [plot.left() + padX, plot.right() - padX]
	//   Vertical: detune in [-112c, +112c] (plus upper harmonic shelf for Octave/Fifth modes)
	const float padX = 12.f;
	const float stackBandH = hasStack ? 32.f : 0.f;
	const QRectF mainBand(plot.left() + padX, plot.top() + stackBandH,
		plot.width() - 2.f * padX, plot.height() - stackBandH);
	const float centerX = static_cast<float>(mainBand.center().x());
	const float zeroY = static_cast<float>(mainBand.center().y());
	const float maxVisualCents = 112.f;

	auto xForPan = [&](float pan) {
		return centerX + std::clamp(pan, -1.f, 1.f) * static_cast<float>(mainBand.width() * 0.5);
	};
	auto yForCents = [&](float cents, float stackSt) {
		if (hasStack && stackSt > 0.5f)
		{
			const float localCents = cents - stackSt * 100.f;
			const float bandCenter = static_cast<float>(plot.top() + stackBandH * 0.45);
			return bandCenter - std::clamp(localCents / maxVisualCents, -1.f, 1.f) * (stackBandH * 0.34f);
		}
		return zeroY - std::clamp(cents / maxVisualCents, -1.f, 1.f) * static_cast<float>(mainBand.height() * 0.46);
	};

	const QFont smallFont = adjustedToPixelSize(font(), SMALL_FONT_SIZE);
	p.setFont(smallFont);
	const QFontMetricsF fm(smallFont);

	// Crisp hairline grid matching LMMS's DualFilter / Flanger / Limiter displays
	p.setPen(QPen(grid, 1));
	for (float panTick : {-1.f, -0.5f, 0.f, 0.5f, 1.f})
	{
		const float x = xForPan(panTick);
		p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
	}
	for (float cTick : {-100.f, -50.f, 50.f, 100.f})
	{
		const float y = yForCents(cTick, 0.f);
		p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
	}

	// 0c center reference line (matches DualFilter / Flanger 0 dB dashed line)
	p.setPen(QPen(QColor(255, 255, 255, 50), 1, Qt::DashLine));
	p.drawLine(QPointF(plot.left(), zeroY), QPointF(plot.right(), zeroY));

	// Harmonic stack shelf divider when Octave or Fifth mode is active
	if (hasStack)
	{
		const float dividerY = static_cast<float>(plot.top() + stackBandH - 2.f);
		p.setPen(QPen(withAlpha(warning, 0.35f), 1, Qt::DashLine));
		p.drawLine(QPointF(plot.left(), dividerY), QPointF(plot.right(), dividerY));

		p.setPen(warning);
		const QString shelfLabel = (mode == detune::Mode::Octave) ? tr("+12st") : tr("+7st");
		p.drawText(QRectF(area.left() + 4, plot.top() + 2, plot.left() - area.left() - 8, 12),
			Qt::AlignRight | Qt::AlignVCenter, shelfLabel);
	}

	// Pitch axis labels cleanly aligned in the dedicated left gutter
	p.setPen(dimText);
	const qreal labelW = plot.left() - area.left() - 8;
	p.drawText(QRectF(area.left() + 4, yForCents(100.f, 0.f) - 6, labelW, 12),
		Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("+100c"));
	p.drawText(QRectF(area.left() + 4, zeroY - 6, labelW, 12),
		Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("0c"));
	p.drawText(QRectF(area.left() + 4, yForCents(-100.f, 0.f) - 6, labelW, 12),
		Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("-100c"));

	// Subtle live stereo oscilloscope trace along the center horizon
	{
		const auto& scope = m_controls->m_scope;
		const std::size_t write = scope.writePosition();
		constexpr int RibbonPoints = 140;
		const bool liveSignal = m_smoothEnergy > 0.008f;

		if (liveSignal)
		{
			QPainterPath pathL, pathR;
			const float amp = static_cast<float>(mainBand.height() * 0.36);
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
			p.setPen(QPen(withAlpha(secondary, 0.30f), 1.1));
			p.drawPath(pathR);
			p.setPen(QPen(withAlpha(accent, 0.38f), 1.2));
			p.drawPath(pathL);
		}
	}

	// Build voice positions: live audio-thread telemetry when audio runs, deterministic preview when idle
	const auto layout = detune::computeVoiceLayout(voices, detune, blend, width, mode);
	const bool useLive = m_controls->m_telemetryValid.load(std::memory_order_relaxed) && m_smoothEnergy > 0.004f;

	float maxGain = 0.01f;
	for (int v = 0; v < voices; ++v)
	{
		const float g = useLive ? m_controls->m_liveGain[v].load(std::memory_order_relaxed) : layout[v].gain;
		maxGain = std::max(maxGain, g);
	}

	const float scatterNorm = scatter / 25.f;
	const float nodeScale = voices > 10 ? 0.84f : (voices > 6 ? 0.92f : 1.0f);

	// Voice detune stems, scatter bars, and crisp LMMS vector voice nodes (matches DualFilter handles)
	for (int v = 0; v < voices; ++v)
	{
		float cents = layout[v].detuneCents;
		float pan = layout[v].pan;
		float gain = layout[v].gain;
		float stackSt = layout[v].stackSemitones;

		if (useLive)
		{
			cents = m_controls->m_liveCents[v].load(std::memory_order_relaxed);
			pan = m_controls->m_livePan[v].load(std::memory_order_relaxed);
			gain = m_controls->m_liveGain[v].load(std::memory_order_relaxed);
			stackSt = m_controls->m_liveStack[v].load(std::memory_order_relaxed);
		}
		else if (drift > 0.001f)
		{
			const float rateMult = 0.76f + 0.50f * std::fmod(static_cast<float>(v) * 0.7548776662f + 0.19f, 1.f);
			const float a = static_cast<float>(m_animTime * rate * rateMult * 2.0 * std::numbers::pi)
				+ static_cast<float>(v) * 2.39996f;
			const float lfo = 0.72f * std::sin(a) + 0.28f * std::sin(a * 1.618034f + static_cast<float>(v));
			cents += lfo * drift * detune::DetuneEngine::MaxDriftCents;
		}

		const float weight = std::clamp(gain / maxGain, 0.f, 1.f);
		const float vx = xForPan(pan);
		const float vy = yForCents(cents, stackSt);

		const QColor voiceColor = (stackSt > 0.5f)
			? warning
			: blendColor(accent, secondary, std::abs(pan) * 0.85f);

		// Clean vertical stem from 0c centerline (or stack shelf centerline) to voice node
		const float stemBaseY = (hasStack && stackSt > 0.5f)
			? static_cast<float>(plot.top() + stackBandH * 0.45)
			: zeroY;
		p.setPen(QPen(withAlpha(voiceColor, 0.25f + 0.55f * weight), 2.0, Qt::SolidLine, Qt::RoundCap));
		p.drawLine(QPointF(vx, stemBaseY), QPointF(vx, vy));

		// Horizontal timing-scatter indicator bar
		const float trailLen = layout[v].scatterFrac * scatterNorm * 14.f;
		if (trailLen > 1.2f && weight > 0.05f)
		{
			const float dir = pan >= 0.f ? -1.f : 1.f;
			p.setPen(QPen(withAlpha(voiceColor, 0.45f * weight), 1.4, Qt::SolidLine, Qt::RoundCap));
			p.drawLine(QPointF(vx + dir * 5.f, vy), QPointF(vx + dir * (5.f + trailLen), vy));
		}

		// Crisp flat voice node with dark outline (identical style to DualFilterControlDialog handles)
		const float r = (3.0f + 2.4f * weight + 0.6f * m_smoothEnergy * weight) * nodeScale;
		p.setPen(QPen(QColor(10, 12, 14), 1.5));
		p.setBrush(withAlpha(voiceColor, 0.35f + 0.65f * weight));
		p.drawEllipse(QPointF(vx, vy), r, r);
	}

	// Quiet top status line (matches DelayTapDisplay / FlangerResponseDisplay / DualFilter)
	static const char* const ModeNames[] = {"linear", "super", "exp", "octave", "fifth"};
	const int modeIdx = std::clamp(m_controls->m_modeModel.value(), 0, 4);
	const QString summary = tr("%1 %2  ·  ±%3 c  ·  %4  ·  %5% width")
		.arg(voices)
		.arg(voices == 1 ? tr("voice") : tr("voices"))
		.arg(detune, 0, 'f', 1)
		.arg(QLatin1String(ModeNames[modeIdx]))
		.arg(qRound(m_controls->m_widthModel.value()));
	p.setPen(dimText);
	p.drawText(QRectF(plot.left(), area.top() + 3, plot.width() - 80, 14),
		Qt::AlignLeft | Qt::AlignVCenter, summary);

	if (keepBass)
	{
		QFont tagFont = smallFont;
		tagFont.setBold(true);
		p.setFont(tagFont);
		p.setPen(accent);
		p.drawText(QRectF(plot.right() - 80, area.top() + 3, 80, 14),
			Qt::AlignRight | Qt::AlignVCenter, tr("BASS SAFE"));
		p.setFont(smallFont);
	}

	// Row 1 under plot: L / C / R axis labels directly under the stereo grid lines
	p.setPen(dimText);
	const qreal axisY = plot.bottom() + 2.0;
	p.drawText(QRectF(xForPan(-1.f) - 8, axisY, 16, 11), Qt::AlignCenter, QStringLiteral("L"));
	p.drawText(QRectF(centerX - 8, axisY, 16, 11), Qt::AlignCenter, QStringLiteral("C"));
	p.drawText(QRectF(xForPan(1.f) - 8, axisY, 16, 11), Qt::AlignCenter, QStringLiteral("R"));

	// Row 2 footer: phase correlation indicator (left, ModernStereoScope style) + interaction hint (right)
	const qreal footerTop = area.bottom() - 15.0;
	const QRectF corrBar(area.left() + 8, footerTop + 4.0, 52, 4);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(255, 255, 255, 30));
	p.drawRoundedRect(corrBar, 2, 2);
	const double corrPos = corrBar.left() + corrBar.width() * (m_correlation + 1.f) * 0.5f;
	p.setBrush(m_correlation < 0.f ? QColor(193, 32, 56) : accent);
	p.drawEllipse(QPointF(corrPos, corrBar.center().y()), 3.0, 3.0);
	p.setPen(dimText);
	p.drawText(QRectF(corrBar.right() + 6, footerTop, 48, 12), Qt::AlignLeft | Qt::AlignVCenter, tr("PHASE"));

	const QString hint = tr("Drag: detune / width · Scroll: voices");
	p.setPen(withAlpha(dimText, (m_hovered || m_dragging) ? 0.90f : 0.45f));
	p.drawText(QRectF(corrBar.right() + 56, footerTop, area.right() - corrBar.right() - 66, 12),
		Qt::AlignRight | Qt::AlignVCenter, hint);
}


void DetuneDisplay::mousePressEvent(QMouseEvent* event)
{
	if (event->button() != Qt::LeftButton) { return; }
	m_dragging = true;
	m_dragStart = position(event);
	m_detuneAtPress = m_controls->m_detuneModel.value();
	m_widthAtPress = m_controls->m_widthModel.value();
	update();
}


void DetuneDisplay::mouseMoveEvent(QMouseEvent* event)
{
	if (!m_dragging || !(event->buttons() & Qt::LeftButton)) { return; }
	const QPointF delta = position(event) - m_dragStart;
	// Drag up -> increase detune; drag right -> increase stereo width
	const float newDetune = std::clamp(m_detuneAtPress - static_cast<float>(delta.y()) * 0.65f, 0.f, 100.f);
	const float newWidth = std::clamp(m_widthAtPress + static_cast<float>(delta.x()) * 0.55f, 0.f, 100.f);
	m_controls->m_detuneModel.setValue(newDetune);
	m_controls->m_widthModel.setValue(newWidth);
}


void DetuneDisplay::mouseReleaseEvent(QMouseEvent* event)
{
	if (event->button() == Qt::LeftButton)
	{
		m_dragging = false;
		update();
	}
}


void DetuneDisplay::mouseDoubleClickEvent(QMouseEvent* event)
{
	if (event->button() != Qt::LeftButton) { return; }
	m_controls->m_detuneModel.setValue(22.f);
	m_controls->m_widthModel.setValue(85.f);
}


void DetuneDisplay::wheelEvent(QWheelEvent* event)
{
	const int steps = m_wheelSteps.steps(event);
	if (steps != 0)
	{
		const int current = m_controls->m_voicesModel.value();
		m_controls->m_voicesModel.setValue(std::clamp(current + steps, 1, detune::MaxVoices));
	}
	event->accept();
}


#if (QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))
void DetuneDisplay::enterEvent(QEnterEvent*)
#else
void DetuneDisplay::enterEvent(QEvent*)
#endif
{
	m_hovered = true;
	update();
}


void DetuneDisplay::leaveEvent(QEvent*)
{
	m_hovered = false;
	update();
}

} // namespace lmms::gui
