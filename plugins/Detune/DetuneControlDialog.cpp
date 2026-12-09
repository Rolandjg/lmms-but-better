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

#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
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

//! A row of knobs under a flat modern section title
QWidget* makeGroup(QWidget* parent, const QString& title, std::initializer_list<QWidget*> widgets)
{
	auto group = new QWidget(parent);
	auto layout = new QVBoxLayout(group);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(4);
	layout->addWidget(new ModernHeader(title, group));
	auto row = new QHBoxLayout();
	row->setSpacing(6);
	for (auto w : widgets) { row->addWidget(w, 0, Qt::AlignBottom); }
	row->addStretch(1);
	layout->addLayout(row);
	return group;
}

//! Small vector prism/tuning-fork emblem drawn in the top-left of the display
void drawDetuneEmblem(QPainter& p, QPointF center, float radius, const QColor& accent, const QColor& secondary)
{
	p.save();
	p.setRenderHint(QPainter::Antialiasing, true);

	// Three fanned unison arcs radiating from a glowing stem
	const QPointF stemBottom(center.x(), center.y() + radius * 0.85f);
	const QPointF split(center.x(), center.y() + radius * 0.15f);

	p.setPen(QPen(withAlpha(accent, 0.9f), 1.5, Qt::SolidLine, Qt::RoundCap));
	p.drawLine(stemBottom, split);

	// Left, center, and right prongs
	QPainterPath leftProng;
	leftProng.moveTo(split);
	leftProng.quadTo(QPointF(center.x() - radius * 0.85f, center.y() - radius * 0.05f),
		QPointF(center.x() - radius * 0.72f, center.y() - radius * 0.85f));
	p.setPen(QPen(withAlpha(accent, 0.85f), 1.35, Qt::SolidLine, Qt::RoundCap));
	p.drawPath(leftProng);

	QPainterPath rightProng;
	rightProng.moveTo(split);
	rightProng.quadTo(QPointF(center.x() + radius * 0.85f, center.y() - radius * 0.05f),
		QPointF(center.x() + radius * 0.72f, center.y() - radius * 0.85f));
	p.setPen(QPen(withAlpha(secondary, 0.9f), 1.35, Qt::SolidLine, Qt::RoundCap));
	p.drawPath(rightProng);

	p.setPen(QPen(withAlpha(accent, 1.f), 1.5, Qt::SolidLine, Qt::RoundCap));
	p.drawLine(split, QPointF(center.x(), center.y() - radius * 0.92f));

	// Tiny bright crown dot
	p.setPen(Qt::NoPen);
	p.setBrush(accent);
	p.drawEllipse(QPointF(center.x(), center.y() - radius * 0.92f), 1.6, 1.6);
	p.restore();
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

	// Top bar: presets, unison curve/stack mode, and clean bass toggle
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

	// Unison core controls
	auto voicesWrap = new QWidget(this);
	auto voicesLayout = new QVBoxLayout(voicesWrap);
	voicesLayout->setContentsMargins(0, 0, 2, 5);
	voicesLayout->setSpacing(0);
	auto voicesBox = new LcdSpinBox(2, voicesWrap, "Voices");
	voicesBox->setModel(&c->m_voicesModel);
	voicesBox->setLabel(tr("VOICES"));
	voicesBox->setToolTip(tr("Number of stacked unison voices (1 to 16)"));
	voicesLayout->addWidget(voicesBox, 0, Qt::AlignCenter);

	auto detuneKnob = modern::makeKnob(this, &c->m_detuneModel, tr("DETUNE"), tr("Detune spread:"), " cents");
	detuneKnob->setToolTip(tr("Maximum pitch detune of the outermost voices (up to ±100 cents / ±1 semitone)"));

	auto blendKnob = modern::makeKnob(this, &c->m_blendModel, tr("BLEND"), tr("Voice blend:"), "%");
	blendKnob->setToolTip(tr("Balances center vs outer voices: 0% center only, 50% equal, 100% wide outer wings"));

	auto widthKnob = modern::makeKnob(this, &c->m_widthModel, tr("WIDTH"), tr("Stereo width:"), "%");
	widthKnob->setToolTip(tr("Stereo pan spread of the unison voices (0% mono stack, 100% full L-R fan)"));

	auto unisonGroup = makeGroup(this, tr("UNISON"), {voicesWrap, detuneKnob, blendKnob, widthKnob});

	// Motion & character controls
	auto scatterKnob = modern::makeKnob(this, &c->m_scatterModel, tr("SCATTER"), tr("Voice scatter:"), " ms");
	scatterKnob->setToolTip(tr("Staggers each voice's timing to prevent hollow comb-filtering and add depth"));

	auto driftKnob = modern::makeKnob(this, &c->m_driftModel, tr("DRIFT"), tr("Analog drift:"), "%");
	driftKnob->setToolTip(tr("Independent slow pitch wandering per voice for organic analog motion"));

	auto rateKnob = modern::makeKnob(this, &c->m_rateModel, tr("RATE"), tr("Drift rate:"), " Hz");
	rateKnob->setToolTip(tr("Speed of the per-voice organic pitch drift"));

	auto sizeKnob = modern::makeKnob(this, &c->m_sizeModel, tr("SIZE"), tr("Grain window:"), " ms");
	sizeKnob->setToolTip(tr("Pitch-shifter window length: shorter stays snappy on drums, longer is silkier on pads"));

	auto motionGroup = makeGroup(this, tr("CHARACTER"), {scatterKnob, driftKnob, rateKnob, sizeKnob});

	// Tone & output controls
	auto toneKnob = modern::makeKnob(this, &c->m_toneModel, tr("TONE"), tr("Tone:"), "%");
	toneKnob->setToolTip(tr("Shapes the detuned voices: negative warms/darkens like tape, positive adds airy shimmer"));

	auto mixKnob = modern::makeKnob(this, &c->m_mixModel, tr("MIX"), tr("Dry/wet mix:"), "%");
	mixKnob->setToolTip(tr("Blends the raw input with the detuned unison cloud"));

	auto gainKnob = modern::makeKnob(this, &c->m_gainModel, tr("GAIN"), tr("Output gain:"), " dB");
	gainKnob->setToolTip(tr("Output level trim"));

	auto outputGroup = makeGroup(this, tr("OUTPUT"), {toneKnob, mixKnob, gainKnob});

	auto sections = new QHBoxLayout();
	sections->setSpacing(12);
	sections->addWidget(unisonGroup);
	sections->addStretch(1);
	sections->addWidget(motionGroup);
	sections->addStretch(1);
	sections->addWidget(outputGroup);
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
	return QRectF(rect()).adjusted(10, 26, -10, -24);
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
		// When idle, gently relax correlation meter to reflect current stereo width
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
	const QColor text = modern::textColor();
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

	// Ambient center prism glow reactive to live signal energy
	{
		const QPointF glowCenter(plot.center().x(), plot.center().y() + plot.height() * 0.08);
		const float glowRadius = static_cast<float>(plot.width() * 0.42);
		QRadialGradient aura(glowCenter, glowRadius);
		aura.setColorAt(0.0, withAlpha(accent, 0.09f + 0.14f * m_smoothEnergy));
		aura.setColorAt(0.55, withAlpha(secondary, 0.03f + 0.05f * m_smoothEnergy));
		aura.setColorAt(1.0, Qt::transparent);
		p.setPen(Qt::NoPen);
		p.setBrush(aura);
		p.drawRect(area.adjusted(1, 1, -1, -1));
	}

	// Coordinate mapping inside plot:
	//   Horizontal: pan in [-1, +1] -> [plot.left() + padX, plot.right() - padX]
	//   Vertical: detune in [-115c, +115c] (and an upper harmonic shelf when Octave/Fifth is active)
	const float padX = 22.f;
	const float stackBandH = hasStack ? 36.f : 0.f;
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
			const float bandCenter = static_cast<float>(plot.top() + stackBandH * 0.46);
			return bandCenter - std::clamp(localCents / maxVisualCents, -1.f, 1.f) * (stackBandH * 0.34f);
		}
		return zeroY - std::clamp(cents / maxVisualCents, -1.f, 1.f) * static_cast<float>(mainBand.height() * 0.46);
	};

	// Subtle grid lines
	p.setFont(adjustedToPixelSize(font(), SMALL_FONT_SIZE));
	const QFontMetricsF fm(p.font());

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

	// Highlighted 0-cent center horizon line
	{
		QPen zeroPen(withAlpha(accent, 0.28f), 1, Qt::DashLine);
		p.setPen(zeroPen);
		p.drawLine(QPointF(plot.left(), zeroY), QPointF(plot.right(), zeroY));
	}

	// Harmonic stack shelf divider when Octave or Fifth mode is active
	if (hasStack)
	{
		const float dividerY = static_cast<float>(plot.top() + stackBandH - 2.f);
		p.setPen(QPen(withAlpha(warning, 0.26f), 1, Qt::DotLine));
		p.drawLine(QPointF(plot.left(), dividerY), QPointF(plot.right(), dividerY));

		p.setPen(withAlpha(warning, 0.8f));
		const QString shelfLabel = (mode == detune::Mode::Octave) ? tr("+12 st") : tr("+7 st");
		p.drawText(QPointF(plot.left() + 2, plot.top() + fm.capHeight() + 1), shelfLabel);
	}

	// Pitch axis tick labels on the left margin
	p.setPen(withAlpha(dimText, 0.72f));
	p.drawText(QPointF(plot.left() + 2, yForCents(100.f, 0.f) + fm.capHeight() * 0.35), QStringLiteral("+100c"));
	p.drawText(QPointF(plot.left() + 2, zeroY - 3), QStringLiteral("0c"));
	p.drawText(QPointF(plot.left() + 2, yForCents(-100.f, 0.f) + fm.capHeight() * 0.35), QStringLiteral("-100c"));

	// Live stereo output ribbon (or calm animated unison preview wave when no audio is playing)
	{
		const auto& scope = m_controls->m_scope;
		const std::size_t write = scope.writePosition();
		constexpr int RibbonPoints = 140;
		const bool liveSignal = m_smoothEnergy > 0.008f;

		QPainterPath pathL, pathR;
		const float amp = static_cast<float>(mainBand.height() * (liveSignal ? 0.36 : 0.14));
		for (int i = 0; i < RibbonPoints; ++i)
		{
			const float t = static_cast<float>(i) / (RibbonPoints - 1);
			const float x = static_cast<float>(plot.left()) + t * static_cast<float>(plot.width());
			float sL = 0.f;
			float sR = 0.f;

			if (liveSignal)
			{
				const std::size_t offset = static_cast<std::size_t>(t * 320.f);
				const std::size_t idx = (write + ScopeBuffer::Size - 320 + offset) % ScopeBuffer::Size;
				sL = std::clamp(scope.left(idx), -1.f, 1.f);
				sR = std::clamp(scope.right(idx), -1.f, 1.f);
			}
			else
			{
				// Subtle breathing unison wave preview reflecting current voices, detune & width
				const float env = std::sin(t * std::numbers::pi_v<float>);
				const float phaseBase = t * 14.f + static_cast<float>(m_animTime) * (1.2f + rate * 0.6f);
				const float detSpread = detune * 0.035f;
				sL = env * (0.55f * std::sin(phaseBase - detSpread * t)
					+ 0.45f * std::sin(phaseBase * (1.f + detSpread * 0.08f) + 0.7f));
				sR = env * (0.55f * std::sin(phaseBase + detSpread * t + width * 1.4f)
					+ 0.45f * std::sin(phaseBase * (1.f - detSpread * 0.08f) - 0.5f));
			}

			const QPointF pL(x, zeroY - sL * amp);
			const QPointF pR(x, zeroY - sR * amp);
			if (i == 0) { pathL.moveTo(pL); pathR.moveTo(pR); }
			else { pathL.lineTo(pL); pathR.lineTo(pR); }
		}

		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(withAlpha(secondary, liveSignal ? 0.28f : 0.14f), 1.2));
		p.drawPath(pathR);
		p.setPen(QPen(withAlpha(accent, liveSignal ? 0.34f : 0.18f), 1.3));
		p.drawPath(pathL);
	}

	// Build voice visual state: use live audio-thread telemetry when audio has run,
	// falling back to deterministic animated layout preview when idle
	const auto layout = detune::computeVoiceLayout(voices, detune, blend, width, mode);
	const bool useLive = m_controls->m_telemetryValid.load(std::memory_order_relaxed) && m_smoothEnergy > 0.004f;

	// Normalize visual prominence so the brightest active voice always looks crisp
	float maxGain = 0.01f;
	for (int v = 0; v < voices; ++v)
	{
		const float g = useLive ? m_controls->m_liveGain[v].load(std::memory_order_relaxed) : layout[v].gain;
		maxGain = std::max(maxGain, g);
	}

	const QPointF emitter(centerX, mainBand.bottom() + 4.0);
	const float scatterNorm = scatter / 25.f;
	const float nodeScale = voices > 10 ? 0.82f : (voices > 6 ? 0.92f : 1.0f);

	// Pass 1: Prism tether arcs + vertical voice beams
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

		// Voice color: LMMS emerald in center/left blending to cool cyan on the wings;
		// harmonic stacked voices (+7 / +12 st) shine in luminous warning gold-lime
		const QColor baseColor = (stackSt > 0.5f)
			? blendColor(accent, warning, 0.78f)
			: blendColor(accent, secondary, std::abs(pan) * 0.85f);

		// Cubic prism tether from bottom-center origin to the voice node
		QPainterPath arc;
		arc.moveTo(emitter);
		arc.cubicTo(
			QPointF(centerX, emitter.y() - (emitter.y() - vy) * 0.45),
			QPointF(vx, vy + (emitter.y() - vy) * 0.25),
			QPointF(vx, vy));
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(withAlpha(baseColor, 0.10f + 0.26f * weight), 1.1 + 0.5 * weight));
		p.drawPath(arc);

		// Vertical detune stem from 0c horizon (or stack shelf) to the voice orb
		const float stemBaseY = (hasStack && stackSt > 0.5f)
			? static_cast<float>(plot.top() + stackBandH * 0.46)
			: zeroY;
		QLinearGradient stemGrad(vx, stemBaseY, vx, vy);
		stemGrad.setColorAt(0.0, withAlpha(baseColor, 0.04f));
		stemGrad.setColorAt(1.0, withAlpha(baseColor, 0.42f * weight));
		p.setPen(QPen(QBrush(stemGrad), 1.6 + 1.2 * weight, Qt::SolidLine, Qt::RoundCap));
		p.drawLine(QPointF(vx, stemBaseY), QPointF(vx, vy));

		// Scatter trail dashes (visualize per-voice timing spread)
		const float trailLen = layout[v].scatterFrac * scatterNorm * 16.f;
		if (trailLen > 1.2f && weight > 0.05f)
		{
			const float dir = pan >= 0.f ? -1.f : 1.f;
			p.setPen(QPen(withAlpha(baseColor, 0.35f * weight), 1.4, Qt::SolidLine, Qt::RoundCap));
			p.drawLine(QPointF(vx + dir * 5.f, vy), QPointF(vx + dir * (5.f + trailLen), vy));
		}

		// Voice orb: outer luminous halo + crisp core
		const float coreR = (2.6f + 2.6f * weight + 1.2f * m_smoothEnergy * weight) * nodeScale;
		const float haloR = coreR * (2.6f + 0.8f * m_smoothEnergy);

		QRadialGradient halo(QPointF(vx, vy), haloR);
		halo.setColorAt(0.0, withAlpha(baseColor, 0.50f * weight + 0.10f));
		halo.setColorAt(0.5, withAlpha(baseColor, 0.16f * weight));
		halo.setColorAt(1.0, Qt::transparent);
		p.setPen(Qt::NoPen);
		p.setBrush(halo);
		p.drawEllipse(QPointF(vx, vy), haloR, haloR);

		p.setBrush(withAlpha(baseColor, 0.25f + 0.75f * weight));
		p.setPen(QPen(withAlpha(Qt::white, 0.35f + 0.55f * weight), 1.0));
		p.drawEllipse(QPointF(vx, vy), coreR, coreR);
	}

	// Small glowing prism anchor point at bottom center
	p.setPen(Qt::NoPen);
	p.setBrush(withAlpha(accent, 0.65f));
	p.drawEllipse(emitter, 2.5, 2.5);

	// Top header overlay inside the display: emblem + DETUNE character badge + live telemetry
	drawDetuneEmblem(p, QPointF(area.left() + 18, area.top() + 14), 6.5f, accent, secondary);

	QFont titleFont = adjustedToPixelSize(font(), SMALL_FONT_SIZE);
	titleFont.setBold(true);
	p.setFont(titleFont);
	p.setPen(accent);
	p.drawText(QPointF(area.left() + 30, area.top() + 17), QStringLiteral("DETUNE"));

	p.setFont(adjustedToPixelSize(font(), SMALL_FONT_SIZE));
	p.setPen(text);
	const QString voiceSummary = QStringLiteral("%1 %2  ·  ±%3c")
		.arg(voices)
		.arg(voices == 1 ? tr("VOICE") : tr("VOICES"))
		.arg(detune, 0, 'f', 1);
	p.drawText(QPointF(area.left() + 86, area.top() + 17), voiceSummary);

	// Right-side telemetry pill(s)
	static const char* const ModeNames[] = {"LINEAR", "SUPER", "EXP", "OCTAVE", "FIFTH"};
	const int modeIdx = std::clamp(m_controls->m_modeModel.value(), 0, 4);
	QString rightInfo = QStringLiteral("%1  ·  %2% WIDE")
		.arg(QLatin1String(ModeNames[modeIdx]))
		.arg(qRound(m_controls->m_widthModel.value()));
	if (keepBass) { rightInfo.prepend(tr("BASS SAFE  ·  ")); }
	p.setPen(keepBass ? accent : dimText);
	p.drawText(QPointF(area.right() - fm.horizontalAdvance(rightInfo) - 10, area.top() + 17), rightInfo);

	// Stereo L / C / R labels sitting cleanly inside the bottom corners of the plot grid
	p.setPen(withAlpha(dimText, 0.72f));
	const float stereoLabelY = static_cast<float>(plot.bottom() - 3.0);
	p.drawText(QPointF(xForPan(-1.f) + 4.f, stereoLabelY), QStringLiteral("L"));
	p.drawText(QPointF(centerX + 4.f, stereoLabelY), QStringLiteral("C"));
	p.drawText(QPointF(xForPan(1.f) - fm.horizontalAdvance("R") - 4.f, stereoLabelY), QStringLiteral("R"));

	// Dedicated footer strip: live stereo phase correlation meter (left) + interaction hint (right)
	const float footerY = static_cast<float>(area.bottom() - 6.0);
	const QRectF corrBar(area.left() + 10, area.bottom() - 12.5, 74, 5);
	p.setPen(Qt::NoPen);
	p.setBrush(QColor(255, 255, 255, 26));
	p.drawRoundedRect(corrBar, 2.5, 2.5);
	const float midCorrX = static_cast<float>(corrBar.center().x());
	// Subtle 0-center tick on correlation bar
	p.setPen(QPen(QColor(255, 255, 255, 65), 1));
	p.drawLine(QPointF(midCorrX, corrBar.top() - 1), QPointF(midCorrX, corrBar.bottom() + 1));
	const float corrFillX = midCorrX + m_correlation * static_cast<float>(corrBar.width() * 0.5);
	const QColor corrColor = m_correlation >= 0.f ? accent : warning;
	p.setPen(Qt::NoPen);
	p.setBrush(withAlpha(corrColor, 0.9f));
	p.drawRoundedRect(QRectF(std::min(midCorrX, corrFillX), corrBar.top(),
		std::max(2.f, std::abs(corrFillX - midCorrX)), corrBar.height()), 2.5, 2.5);
	p.setPen(dimText);
	p.drawText(QPointF(corrBar.right() + 6, footerY), tr("PHASE"));

	// Subtle interactive hint on bottom-right (brighter when hovered or dragging)
	{
		const QString hint = tr("Drag: detune / width · Scroll: voices");
		p.setPen(withAlpha(dimText, (m_hovered || m_dragging) ? 0.92f : 0.48f));
		p.drawText(QPointF(area.right() - fm.horizontalAdvance(hint) - 10, footerY), hint);
	}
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
