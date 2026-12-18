/*
 * SingleFilterControlDialog.cpp - editor for the single multi-mode filter effect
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

#include "SingleFilterControlDialog.h"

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

#include "AudioEngine.h"
#include "ComboBox.h"
#include "DeprecationHelper.h"
#include "Engine.h"
#include "fft_helpers.h"
#include "FilterDsp.h"
#include "FontHelper.h"
#include "Knob.h"
#include "LeftRightNav.h"
#include "ModernWidgets.h"
#include "SingleFilterControls.h"

namespace lmms::gui
{

namespace
{

constexpr double MinFreq = 20.0;
constexpr double MaxFreq = 20000.0;
constexpr double MinDb = -36.0;
constexpr double MaxDb = 24.0;
constexpr int CurvePoints = 160;
constexpr int FftSize = static_cast<int>(ScopeBuffer::Size);
constexpr float SpecMinDb = -78.f;
constexpr float SpecMaxDb = 0.f;

QColor withAlpha(QColor color, float alpha)
{
	color.setAlphaF(std::clamp(alpha, 0.f, 1.f));
	return color;
}

QString formatFreq(float hz)
{
	if (hz >= 1000.f) { return QStringLiteral("%1 kHz").arg(hz / 1000.f, 0, 'f', hz >= 10000.f ? 1 : 2); }
	return QStringLiteral("%1 Hz").arg(hz, 0, 'f', hz >= 100.f ? 0 : 1);
}

void paintLfoGlyph(QPainter& p, const QRectF& r, int index, const QColor& color)
{
	QPainterPath path;
	constexpr int Steps = 40;
	for (int i = 0; i <= Steps; ++i)
	{
		const float t = static_cast<float>(i) / Steps;
		float v = 0.f;
		if (index == static_cast<int>(singlefilter::LfoShape::SampleHold))
		{
			constexpr float Steps4[] = {0.65f, -0.45f, 0.9f, -0.8f};
			v = Steps4[std::min(static_cast<int>(t * 4.f), 3)];
		}
		else
		{
			v = singlefilter::lfoSample(static_cast<singlefilter::LfoShape>(index), t);
		}
		const QPointF pt(r.left() + t * r.width(), r.center().y() - v * r.height() * 0.45);
		if (i == 0) { path.moveTo(pt); } else { path.lineTo(pt); }
	}
	p.setRenderHint(QPainter::Antialiasing, true);
	p.setPen(QPen(color, 1.3));
	p.setBrush(Qt::NoBrush);
	p.drawPath(path);
}

} // namespace


SingleFilterControlDialog::SingleFilterControlDialog(SingleFilterControls* controls) :
	EffectControlDialog(controls)
{
	modern::applyWindowStyle(this);
	auto c = controls;

	auto root = new QVBoxLayout(this);
	root->setContentsMargins(8, 8, 8, 8);
	root->setSpacing(6);
	root->setSizeConstraint(QLayout::SetFixedSize);

	// Top bar: presets + category quick-bar + filter model selector
	auto top = new QHBoxLayout();
	top->setSpacing(6);

	auto preset = new ComboBox(this);
	preset->setModel(&c->m_presetModel);
	preset->setFixedWidth(158);
	preset->setToolTip(tr("Presets set every control below; all parameters stay editable and automatable"));
	top->addWidget(preset);

	auto presetNav = new LeftRightNav(this);
	presetNav->setToolTip(tr("Previous / next preset"));
	connect(presetNav, &LeftRightNav::onNavLeft, this, [c] {
		const int n = c->m_presetModel.size();
		c->m_presetModel.setValue((c->m_presetModel.value() + n - 1) % n);
	});
	connect(presetNav, &LeftRightNav::onNavRight, this, [c] {
		c->m_presetModel.setValue((c->m_presetModel.value() + 1) % c->m_presetModel.size());
	});
	top->addWidget(presetNav);

	top->addStretch(1);

	auto catBar = new ModernSegmented(this);
	catBar->setModel(&c->m_categoryModel);
	catBar->setLabels({tr("MG"), tr("CLEAN"), tr("MORPH"), tr("FORMANT"), tr("FX")});
	catBar->setToolTips({
		tr("MG / Analog: Moog-style ladder LP/HP/BP and dirty overdriven filters"),
		tr("Clean / Surgical: ZDF Low Cut, High Cut, Band Pass, Notch, Peak, All Pass"),
		tr("Morph: Continuous LP <-> BP/Notch <-> HP and dual Band Spread"),
		tr("Formant: Vocal vowel filters (Formant I & II)"),
		tr("FX: Tuned Comb +/- and 4/8-stage Phaser")
	});
	top->addWidget(catBar);

	auto typeCombo = new ComboBox(this);
	typeCombo->setModel(&c->m_typeModel);
	typeCombo->setFixedWidth(176);
	typeCombo->setToolTip(tr("Select filter topology"));
	top->addWidget(typeCombo);

	auto typeNav = new LeftRightNav(this);
	typeNav->setToolTip(tr("Previous / next filter type"));
	connect(typeNav, &LeftRightNav::onNavLeft, this, [c] {
		const int n = c->m_typeModel.size();
		c->m_typeModel.setValue((c->m_typeModel.value() + n - 1) % n);
	});
	connect(typeNav, &LeftRightNav::onNavRight, this, [c] {
		c->m_typeModel.setValue((c->m_typeModel.value() + 1) % c->m_typeModel.size());
	});
	top->addWidget(typeNav);

	root->addLayout(top);

	// Centerpiece frequency response + live spectrum display + stereo meter
	auto displayRow = new QHBoxLayout();
	displayRow->setSpacing(6);
	displayRow->addWidget(new SingleFilterDisplay(c, this), 1);
	displayRow->addWidget(new ModernMeter(this, &c->m_outPeakL, &c->m_outPeakR));
	root->addLayout(displayRow);

	// Row 1: Core Filter + Output
	auto row1 = new QHBoxLayout();
	row1->setSpacing(6);

	auto filterSec = new ModernSection(tr("Filter"), this);
	auto cutKnob = modern::makeKnob(filterSec, &c->m_cutoffModel, tr("CUTOFF"), tr("Cutoff frequency:"), " Hz");
	cutKnob->setToolTip(tr("Primary filter frequency (or vowel position in Formant modes)"));
	auto resKnob = modern::makeKnob(filterSec, &c->m_resonanceModel, tr("RESO"), tr("Resonance:"), "%");
	resKnob->setToolTip(tr("Filter resonance / Q / feedback"));
	auto driveKnob = modern::makeKnob(filterSec, &c->m_driveModel, tr("DRIVE"), tr("Drive:"), "%");
	driveKnob->setToolTip(tr("Warm analog-style soft saturation with automatic gain compensation"));
	auto morphKnob = modern::makeKnob(filterSec, &c->m_morphModel,
		SingleFilterControls::morphLabelFor(static_cast<singlefilter::FilterType>(c->m_typeModel.value())),
		tr("Morph:"), "%");
	auto stereoKnob = modern::makeKnob(filterSec, &c->m_stereoModel, tr("STEREO"), tr("Stereo cutoff offset:"), "%");
	stereoKnob->setToolTip(tr("Offsets Left and Right cutoff in opposite directions for instant stereo width"));
	auto postDriveToggle = new ModernToggle(tr("POST DRV"), filterSec);
	postDriveToggle->setModel(&c->m_keyDrivePostModel);
	postDriveToggle->setToolTip(tr("Off: saturate before the filter (classic analog). On: saturate after the filter (gritty resonant bite)"));

	auto updateMorphMeta = [c, morphKnob] {
		const auto t = static_cast<singlefilter::FilterType>(c->m_typeModel.value());
		morphKnob->setLabel(SingleFilterControls::morphLabelFor(t));
		morphKnob->setToolTip(SingleFilterControls::morphTooltipFor(t));
		morphKnob->setHintText(SingleFilterControls::morphLabelFor(t) + ":", "%");
	};
	updateMorphMeta();
	connect(&c->m_typeModel, &Model::dataChanged, this, updateMorphMeta);

	filterSec->grid()->addWidget(cutKnob, 0, 0, Qt::AlignBottom | Qt::AlignHCenter);
	filterSec->grid()->addWidget(resKnob, 0, 1, Qt::AlignBottom | Qt::AlignHCenter);
	filterSec->grid()->addWidget(driveKnob, 0, 2, Qt::AlignBottom | Qt::AlignHCenter);
	filterSec->grid()->addWidget(morphKnob, 0, 3, Qt::AlignBottom | Qt::AlignHCenter);
	filterSec->grid()->addWidget(stereoKnob, 0, 4, Qt::AlignBottom | Qt::AlignHCenter);
	filterSec->grid()->addWidget(postDriveToggle, 0, 5, Qt::AlignVCenter | Qt::AlignHCenter);
	row1->addWidget(filterSec, 3);

	auto outSec = new ModernSection(tr("Output"), this);
	auto mixKnob = modern::makeKnob(outSec, &c->m_mixModel, tr("MIX"), tr("Dry/wet mix:"), "%");
	mixKnob->setToolTip(tr("Blends the dry input with the filtered output"));
	auto gainKnob = modern::makeKnob(outSec, &c->m_gainModel, tr("GAIN"), tr("Output gain:"), " dB");
	gainKnob->setToolTip(tr("Output level trim"));

	outSec->grid()->addWidget(mixKnob, 0, 0, Qt::AlignBottom | Qt::AlignHCenter);
	outSec->grid()->addWidget(gainKnob, 0, 1, Qt::AlignBottom | Qt::AlignHCenter);
	row1->addWidget(outSec, 1);

	root->addLayout(row1);

	// Row 2: Modulation (LFO + Envelope Follower)
	auto row2 = new QHBoxLayout();
	row2->setSpacing(6);

	auto lfoSec = new ModernSection(tr("LFO Modulation"), this);
	auto lfoShapeWidget = new QWidget(lfoSec);
	auto lfoShapeCol = new QVBoxLayout(lfoShapeWidget);
	lfoShapeCol->setContentsMargins(0, 0, 0, 0);
	lfoShapeCol->setSpacing(4);

	auto lfoShape = new ModernSegmented(lfoShapeWidget);
	lfoShape->setModel(&c->m_lfoShapeModel);
	lfoShape->setItemPainter(paintLfoGlyph, 24);
	lfoShape->setToolTips({tr("Sine"), tr("Triangle"), tr("Saw Up"), tr("Saw Down"), tr("Square"), tr("Sample & Hold")});
	lfoShapeCol->addWidget(lfoShape);

	auto lfoSync = new ComboBox(lfoShapeWidget);
	lfoSync->setModel(&c->m_lfoSyncModel);
	lfoSync->setFixedWidth(84);
	lfoSync->setToolTip(tr("Free Hz or tempo-synced to song position"));
	lfoShapeCol->addWidget(lfoSync, 0, Qt::AlignLeft);

	auto lfoRateKnob = modern::makeKnob(lfoSec, &c->m_lfoRateModel, tr("RATE"), tr("LFO rate:"), " Hz");
	lfoRateKnob->setToolTip(tr("LFO speed in Hz when Sync is set to Free"));
	auto lfoAmtKnob = modern::makeKnob(lfoSec, &c->m_lfoAmountModel, tr("DEPTH"), tr("LFO cutoff depth:"), "%");
	lfoAmtKnob->setToolTip(tr("Bipolar cutoff modulation depth (±4 octaves)"));

	auto updateRateEnabled = [c, lfoRateKnob] {
		lfoRateKnob->setEnabled(c->m_lfoSyncModel.value() == 0);
	};
	updateRateEnabled();
	connect(&c->m_lfoSyncModel, &Model::dataChanged, this, updateRateEnabled);

	lfoSec->grid()->addWidget(lfoShapeWidget, 0, 0, Qt::AlignVCenter | Qt::AlignLeft);
	lfoSec->grid()->addWidget(lfoRateKnob, 0, 1, Qt::AlignBottom | Qt::AlignHCenter);
	lfoSec->grid()->addWidget(lfoAmtKnob, 0, 2, Qt::AlignBottom | Qt::AlignHCenter);
	row2->addWidget(lfoSec, 3);

	auto envSec = new ModernSection(tr("Envelope Follower"), this);
	auto envAmtKnob = modern::makeKnob(envSec, &c->m_envAmountModel, tr("DEPTH"), tr("Envelope cutoff depth:"), "%");
	envAmtKnob->setToolTip(tr("Input loudness modulates cutoff: positive for auto-wah opening, negative for ducking"));
	auto envAtkKnob = modern::makeKnob(envSec, &c->m_envAttackModel, tr("ATTACK"), tr("Envelope attack:"), " ms");
	envAtkKnob->setToolTip(tr("How quickly the envelope follower reacts to transients"));
	auto envRelKnob = modern::makeKnob(envSec, &c->m_envReleaseModel, tr("RELEASE"), tr("Envelope release:"), " ms");
	envRelKnob->setToolTip(tr("How slowly the envelope follower decays back down"));

	envSec->grid()->addWidget(envAmtKnob, 0, 0, Qt::AlignBottom | Qt::AlignHCenter);
	envSec->grid()->addWidget(envAtkKnob, 0, 1, Qt::AlignBottom | Qt::AlignHCenter);
	envSec->grid()->addWidget(envRelKnob, 0, 2, Qt::AlignBottom | Qt::AlignHCenter);
	row2->addWidget(envSec, 2);

	root->addLayout(row2);
}


// ============================================================================
// SingleFilterDisplay
// ============================================================================

SingleFilterDisplay::SingleFilterDisplay(SingleFilterControls* controls, QWidget* parent) :
	QWidget(parent),
	m_controls(controls),
	m_window(FftSize, 0.f),
	m_smoothSpecIn(FftSize / 2 + 1, SpecMinDb),
	m_smoothSpecOut(FftSize / 2 + 1, SpecMinDb)
{
	setMinimumSize(sizeHint());
	setMouseTracking(true);
	setToolTip(tr("Drag handle horizontally for Cutoff, vertically for Resonance. "
		"Scroll for Morph/Fat/Damp (Shift+scroll for Drive). Double-click to reset."));

	for (int i = 0; i < FftSize; ++i)
	{
		m_window[static_cast<std::size_t>(i)] = 0.5f * (1.f - std::cos(2.f * std::numbers::pi_v<float> * i / (FftSize - 1)));
	}
	m_fftIn = fftwf_alloc_real(FftSize);
	m_fftOut = fftwf_alloc_complex(FftSize / 2 + 1);
	if (m_fftIn && m_fftOut)
	{
		std::lock_guard<std::mutex> fftwLock(fftwPlannerMutex());
		m_fftPlan = fftwf_plan_dft_r2c_1d(FftSize, m_fftIn, m_fftOut, FFTW_ESTIMATE);
	}

	for (Model* m : std::initializer_list<Model*>{
		&controls->m_typeModel, &controls->m_cutoffModel, &controls->m_resonanceModel,
		&controls->m_driveModel, &controls->m_morphModel, &controls->m_stereoModel,
		&controls->m_keyDrivePostModel, &controls->m_mixModel})
	{
		connect(m, &Model::dataChanged, this, [this] {
			m_curveDirty = true;
			update();
		});
	}

	auto timer = new QTimer(this);
	connect(timer, &QTimer::timeout, this, [this] { if (isVisible()) { tick(); } });
	timer->start(33);
}


SingleFilterDisplay::~SingleFilterDisplay()
{
	if (m_fftPlan)
	{
		std::lock_guard<std::mutex> fftwLock(fftwPlannerMutex());
		fftwf_destroy_plan(m_fftPlan);
	}
	if (m_fftIn) { fftwf_free(m_fftIn); }
	if (m_fftOut) { fftwf_free(m_fftOut); }
}


QRectF SingleFilterDisplay::plotRect() const
{
	return QRectF(rect()).adjusted(30, 12, -10, -24);
}


double SingleFilterDisplay::freqToX(double freq) const
{
	const QRectF p = plotRect();
	const double norm = std::clamp(std::log(std::max(freq, MinFreq) / MinFreq) / std::log(MaxFreq / MinFreq), 0.0, 1.0);
	return p.left() + norm * p.width();
}


double SingleFilterDisplay::xToFreq(double x) const
{
	const QRectF p = plotRect();
	const double norm = std::clamp((x - p.left()) / std::max(p.width(), 1.0), 0.0, 1.0);
	return MinFreq * std::pow(MaxFreq / MinFreq, norm);
}


double SingleFilterDisplay::dbToY(double db) const
{
	const QRectF p = plotRect();
	const double norm = (std::clamp(db, MinDb, MaxDb) - MinDb) / (MaxDb - MinDb);
	return p.bottom() - norm * p.height();
}


QPointF SingleFilterDisplay::handlePosition() const
{
	const QRectF p = plotRect();
	const float cut = m_controls->m_cutoffModel.value();
	const float resNorm = m_controls->m_resonanceModel.value() * 0.01f;
	return QPointF(freqToX(cut), p.bottom() - 8.0 - resNorm * (p.height() - 16.0));
}


void SingleFilterDisplay::rebuildCurvesIfNeeded()
{
	const auto& c = *m_controls;
	const float sr = Engine::audioEngine()->outputSampleRate();
	const int type = c.m_typeModel.value();
	const float cut = c.m_cutoffModel.value();
	const float res = c.m_resonanceModel.value() * 0.01f;
	const float morph = c.m_morphModel.value() * 0.01f;
	const float stereo = c.m_stereoModel.value();

	if (!m_curveDirty && type == m_cachedType && cut == m_cachedCutoff
		&& res == m_cachedRes && morph == m_cachedMorph && stereo == m_cachedStereo && sr == m_cachedSr)
	{
		return;
	}

	m_cachedType = type;
	m_cachedCutoff = cut;
	m_cachedRes = res;
	m_cachedMorph = morph;
	m_cachedStereo = stereo;
	m_cachedSr = sr;
	m_curveDirty = false;

	const auto ft = static_cast<singlefilter::FilterType>(std::clamp(type, 0, singlefilter::NumFilterTypes - 1));
	m_mainCurveDb = singlefilter::measureResponseDb(ft, cut, res, morph, sr, CurvePoints, MinFreq, MaxFreq);

	if (std::abs(stereo) > 0.5f)
	{
		const float stereoOct = stereo * 0.01f * 2.f;
		const float cutL = std::clamp(cut * std::exp2(-stereoOct * 0.5f), 20.f, 20000.f);
		const float cutR = std::clamp(cut * std::exp2(stereoOct * 0.5f), 20.f, 20000.f);
		m_leftCurveDb = singlefilter::measureResponseDb(ft, cutL, res, morph, sr, CurvePoints, MinFreq, MaxFreq);
		m_rightCurveDb = singlefilter::measureResponseDb(ft, cutR, res, morph, sr, CurvePoints, MinFreq, MaxFreq);
	}
	else
	{
		m_leftCurveDb.clear();
		m_rightCurveDb.clear();
	}
}


void SingleFilterDisplay::tick()
{
	if (!m_fftPlan) { update(); return; }

	const auto& scope = m_controls->m_scope;
	const std::size_t write = scope.writePosition();
	const float normScale = 2.f / static_cast<float>(FftSize);

	auto computeSpectrum = [&](bool outputChannel, std::vector<float>& smooth) {
		for (int i = 0; i < FftSize; ++i)
		{
			const std::size_t idx = (write + static_cast<std::size_t>(i)) % ScopeBuffer::Size;
			const float sample = outputChannel ? scope.right(idx) : scope.left(idx);
			m_fftIn[i] = sample * m_window[static_cast<std::size_t>(i)];
		}
		fftwf_execute(m_fftPlan);
		for (int bin = 0; bin <= FftSize / 2; ++bin)
		{
			const float re = m_fftOut[bin][0];
			const float im = m_fftOut[bin][1];
			const float mag = std::sqrt(re * re + im * im) * normScale;
			const float db = std::clamp(20.f * std::log10(std::max(mag, 1e-6f)), SpecMinDb, SpecMaxDb);
			float& s = smooth[static_cast<std::size_t>(bin)];
			s = db > s ? (s * 0.35f + db * 0.65f) : (s * 0.84f + db * 0.16f);
		}
	};

	computeSpectrum(false, m_smoothSpecIn);
	computeSpectrum(true, m_smoothSpecOut);
	update();
}


void SingleFilterDisplay::paintEvent(QPaintEvent*)
{
	rebuildCurvesIfNeeded();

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

	// Frequency grid (log decades + mid markers) and dB grid
	p.setPen(QPen(grid, 1));
	for (double f : {50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0})
	{
		const double x = freqToX(f);
		p.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
	}
	for (double db : {-24.0, -12.0, 12.0})
	{
		const double y = dbToY(db);
		p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
	}

	// 0 dB dashed horizon
	p.setPen(QPen(QColor(255, 255, 255, 50), 1, Qt::DashLine));
	p.drawLine(QPointF(plot.left(), dbToY(0.0)), QPointF(plot.right(), dbToY(0.0)));

	// Left dB labels
	p.setPen(dimText);
	const qreal lblW = plot.left() - area.left() - 4;
	for (double db : {12.0, 0.0, -12.0, -24.0})
	{
		const QString s = db > 0 ? QStringLiteral("+%1").arg(static_cast<int>(db)) : QString::number(static_cast<int>(db));
		p.drawText(QRectF(area.left() + 1, dbToY(db) - 6, lblW, 12), Qt::AlignRight | Qt::AlignVCenter, s);
	}

	// Subtle frequency labels at top-right of major decades
	for (const auto& [freq, lbl] : std::array<std::pair<double, const char*>, 3>{{{100.0, "100"}, {1000.0, "1k"}, {10000.0, "10k"}}})
	{
		p.drawText(QRectF(freqToX(freq) + 2, plot.bottom() - 12, 28, 12), Qt::AlignLeft | Qt::AlignVCenter, lbl);
	}

	// Live pre & post FFT spectrum behind the filter curve
	const float sr = Engine::audioEngine()->outputSampleRate();
	auto drawSpectrum = [&](const std::vector<float>& spec, const QColor& fillColor, const QColor& strokeColor) {
		QPainterPath path;
		bool anySignal = false;
		const double binHz = static_cast<double>(sr) / static_cast<double>(FftSize);
		for (int i = 0; i < CurvePoints; ++i)
		{
			const double freq = MinFreq * std::pow(MaxFreq / MinFreq, static_cast<double>(i) / (CurvePoints - 1));
			const double binF = std::clamp(freq / binHz, 1.0, static_cast<double>(FftSize / 2 - 1));
			const int b0 = static_cast<int>(binF);
			const float frac = static_cast<float>(binF - b0);
			const float db = std::lerp(spec[static_cast<std::size_t>(b0)], spec[static_cast<std::size_t>(b0 + 1)], frac);
			if (db > SpecMinDb + 2.f) { anySignal = true; }
			const double norm = (db - SpecMinDb) / (SpecMaxDb - SpecMinDb);
			const QPointF pt(freqToX(freq), plot.bottom() - norm * plot.height());
			if (i == 0) { path.moveTo(pt); } else { path.lineTo(pt); }
		}
		if (!anySignal) { return; }
		QPainterPath fill = path;
		fill.lineTo(plot.right(), plot.bottom());
		fill.lineTo(plot.left(), plot.bottom());
		fill.closeSubpath();
		p.setPen(Qt::NoPen);
		p.setBrush(fillColor);
		p.drawPath(fill);
		p.setPen(QPen(strokeColor, 1.0));
		p.setBrush(Qt::NoBrush);
		p.drawPath(path);
	};

	drawSpectrum(m_smoothSpecIn, QColor(255, 255, 255, 12), QColor(255, 255, 255, 32));
	drawSpectrum(m_smoothSpecOut, withAlpha(accent, 0.14f), withAlpha(accent, 0.38f));

	// Formant vowel landmarks along the top edge when in Formant I or II
	const auto filterType = static_cast<singlefilter::FilterType>(m_controls->m_typeModel.value());
	if (filterType == singlefilter::FilterType::FormantI || filterType == singlefilter::FilterType::FormantII)
	{
		static constexpr const char* Vowels[5] = {"A", "E", "I", "O", "U"};
		p.setPen(withAlpha(secondary, 0.75f));
		for (int v = 0; v < 5; ++v)
		{
			const double x = plot.left() + (static_cast<double>(v) / 4.0) * plot.width();
			p.drawText(QRectF(x - 10, plot.top(), 20, 12), Qt::AlignCenter, Vowels[v]);
		}
	}

	auto buildCurvePath = [&](const std::vector<float>& dbVec) {
		QPainterPath path;
		for (int i = 0; i < static_cast<int>(dbVec.size()); ++i)
		{
			const double freq = MinFreq * std::pow(MaxFreq / MinFreq, static_cast<double>(i) / std::max(static_cast<int>(dbVec.size()) - 1, 1));
			const QPointF pt(freqToX(freq), dbToY(dbVec[static_cast<std::size_t>(i)]));
			if (i == 0) { path.moveTo(pt); } else { path.lineTo(pt); }
		}
		return path;
	};

	// Optional L/R dashed stereo offset curves
	if (!m_leftCurveDb.empty() && !m_rightCurveDb.empty())
	{
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(withAlpha(accent, 0.55f), 1.2, Qt::DashLine));
		p.drawPath(buildCurvePath(m_leftCurveDb));
		p.setPen(QPen(withAlpha(secondary, 0.65f), 1.2, Qt::DashLine));
		p.drawPath(buildCurvePath(m_rightCurveDb));
	}

	// Main filter response fill & crisp stroke
	if (!m_mainCurveDb.empty())
	{
		const QPainterPath curve = buildCurvePath(m_mainCurveDb);
		QPainterPath fill = curve;
		fill.lineTo(plot.right(), plot.bottom());
		fill.lineTo(plot.left(), plot.bottom());
		fill.closeSubpath();

		QLinearGradient grad(0, plot.top(), 0, plot.bottom());
		grad.setColorAt(0.0, withAlpha(accent, 0.24f));
		grad.setColorAt(1.0, withAlpha(accent, 0.02f));
		p.setPen(Qt::NoPen);
		p.setBrush(grad);
		p.drawPath(fill);

		p.setPen(QPen(accent, 2.0));
		p.setBrush(Qt::NoBrush);
		p.drawPath(curve);
	}

	// Live modulated cutoff cursor (when LFO or Envelope modulation moves cutoff away from base)
	const float baseCut = m_controls->m_cutoffModel.value();
	const float liveCutL = m_controls->m_liveCutoffL.load(std::memory_order_relaxed);
	const bool modActive = std::abs(m_controls->m_lfoAmountModel.value()) > 0.1f
		|| std::abs(m_controls->m_envAmountModel.value()) > 0.1f;
	if (modActive && std::abs(liveCutL - baseCut) > 0.5f)
	{
		const double modX = freqToX(liveCutL);
		p.setPen(QPen(withAlpha(warning, 0.65f), 1.2, Qt::DashLine));
		p.drawLine(QPointF(modX, plot.top()), QPointF(modX, plot.bottom()));
		p.setPen(Qt::NoPen);
		p.setBrush(warning);
		p.drawEllipse(QPointF(modX, handlePosition().y()), 3.5, 3.5);
	}

	// Interactive cutoff / resonance handle
	const QPointF handle = handlePosition();
	p.setPen(QPen(withAlpha(accent, 0.35f), 1.0));
	p.drawLine(QPointF(handle.x(), plot.top()), QPointF(handle.x(), plot.bottom()));

	p.setPen(QPen(QColor(10, 12, 14), 1.6));
	p.setBrush(accent);
	p.drawEllipse(handle, 6.5, 6.5);

	// Bottom technical readout bar
	const QRectF footer(area.left() + 8, area.bottom() - 18, area.width() - 16, 15);
	const QString filterName = m_controls->m_typeModel.currentText();
	const QString morphLbl = SingleFilterControls::morphLabelFor(filterType);
	const QString leftInfo = QStringLiteral("%1  •  %2  •  RES %3%")
		.arg(filterName)
		.arg(formatFreq(baseCut))
		.arg(m_controls->m_resonanceModel.value(), 0, 'f', 0);
	p.setPen(textCol);
	p.drawText(footer, Qt::AlignLeft | Qt::AlignVCenter, leftInfo);

	const QString rightInfo = QStringLiteral("%1 %2%  •  DRV %3% (%4)")
		.arg(morphLbl)
		.arg(m_controls->m_morphModel.value(), 0, 'f', 0)
		.arg(m_controls->m_driveModel.value(), 0, 'f', 0)
		.arg(m_controls->m_keyDrivePostModel.value() ? tr("POST") : tr("PRE"));
	p.setPen(dimText);
	p.drawText(footer, Qt::AlignRight | Qt::AlignVCenter, rightInfo);
}


void SingleFilterDisplay::mousePressEvent(QMouseEvent* event)
{
	if (event->button() != Qt::LeftButton) { return; }
	m_dragging = true;
	m_controls->m_cutoffModel.addJournalCheckPoint();
	m_controls->m_resonanceModel.addJournalCheckPoint();
	mouseMoveEvent(event);
}


void SingleFilterDisplay::mouseMoveEvent(QMouseEvent* event)
{
	if (!m_dragging)
	{
		const bool near = QLineF(handlePosition(), event->pos()).length() < 16.0;
		setCursor(near ? Qt::SizeAllCursor : Qt::CrossCursor);
		return;
	}
	const QRectF p = plotRect();
	m_controls->m_cutoffModel.setValue(static_cast<float>(xToFreq(event->pos().x())));
	const double resNorm = std::clamp((p.bottom() - 8.0 - event->pos().y()) / std::max(p.height() - 16.0, 1.0), 0.0, 1.0);
	m_controls->m_resonanceModel.setValue(static_cast<float>(resNorm * 100.0));
}


void SingleFilterDisplay::mouseReleaseEvent(QMouseEvent*)
{
	m_dragging = false;
}


void SingleFilterDisplay::mouseDoubleClickEvent(QMouseEvent*)
{
	m_controls->m_cutoffModel.addJournalCheckPoint();
	m_controls->m_resonanceModel.addJournalCheckPoint();
	m_controls->m_cutoffModel.setValue(1800.f);
	m_controls->m_resonanceModel.setValue(25.f);
}


void SingleFilterDisplay::wheelEvent(QWheelEvent* event)
{
	const int steps = m_wheelSteps.steps(event);
	if (steps == 0) { return; }
	if (event->modifiers() & Qt::ShiftModifier)
	{
		m_controls->m_driveModel.setValue(std::clamp(
			m_controls->m_driveModel.value() + static_cast<float>(steps) * 4.f, 0.f, 100.f));
	}
	else
	{
		m_controls->m_morphModel.setValue(std::clamp(
			m_controls->m_morphModel.value() + static_cast<float>(steps) * 4.f, 0.f, 100.f));
	}
	event->accept();
}

} // namespace lmms::gui
