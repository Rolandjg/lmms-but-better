/*
 * GranularPitchShifterControls.cpp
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

#include "GranularPitchShifterControls.h"

#include <array>

#include <QDomElement>

#include "GranularPitchShifterEffect.h"

namespace lmms
{

namespace
{

struct PitchPreset
{
	const char* name;
	float pitch = 0.f;
	float fine = 0.f;
	float size = 10.f;
	float spray = 0.005f;
	float jitter = 0.f;
	float twitch = 0.f;
	float pitchSpread = 0.f;
	float spraySpread = 0.f;
	float panSpread = 0.f;
	float shape = 2.f;
	float fadeLength = 1.f;
	float reverse = 0.f;
	float feedback = 0.f;
	float minLatency = 0.01f;
	float tone = 0.f;
	bool prefilter = true;
	bool freeze = false;
	float density = 1.f;
	float glide = 0.01f;
	float mix = 100.f;
	float gain = 0.f;
};

const std::array Presets{
	PitchPreset{.name = QT_TRANSLATE_NOOP("GranularPitchShifterControls", "Init (Clean)")},
	PitchPreset{.name = QT_TRANSLATE_NOOP("GranularPitchShifterControls", "Octave Up (+12)"),
		.pitch = 12.f, .size = 14.f, .spray = 0.006f, .shape = 2.f, .fadeLength = 1.f, .density = 1.5f},
	PitchPreset{.name = QT_TRANSLATE_NOOP("GranularPitchShifterControls", "Sub Octave (-12)"),
		.pitch = -12.f, .size = 8.f, .spray = 0.008f, .shape = 2.f, .fadeLength = 1.f, .tone = -18.f, .density = 1.5f},
	PitchPreset{.name = QT_TRANSLATE_NOOP("GranularPitchShifterControls", "Fifth Harmony (+7)"),
		.pitch = 7.f, .size = 12.f, .spray = 0.012f, .pitchSpread = 0.14f, .panSpread = 35.f,
		.density = 1.5f, .mix = 48.f},
	PitchPreset{.name = QT_TRANSLATE_NOOP("GranularPitchShifterControls", "Crystal Shimmer"),
		.pitch = 12.f, .size = 6.f, .spray = 0.085f, .jitter = 0.015f, .twitch = 0.08f,
		.pitchSpread = 0.18f, .spraySpread = 0.65f, .panSpread = 75.f, .feedback = 0.52f,
		.minLatency = 0.08f, .tone = 38.f, .density = 3.f, .glide = 0.04f, .mix = 55.f},
	PitchPreset{.name = QT_TRANSLATE_NOOP("GranularPitchShifterControls", "Micro Stereo Doubler"),
		.pitch = 0.f, .size = 18.f, .spray = 0.014f, .pitchSpread = 0.22f, .spraySpread = 0.5f,
		.panSpread = 45.f, .minLatency = 0.012f, .density = 1.f, .mix = 60.f},
	PitchPreset{.name = QT_TRANSLATE_NOOP("GranularPitchShifterControls", "Reverse Cloud"),
		.pitch = 12.f, .size = 5.f, .spray = 0.16f, .jitter = 0.01f, .twitch = 0.12f,
		.spraySpread = 0.8f, .panSpread = 85.f, .reverse = 100.f, .feedback = 0.28f,
		.minLatency = 0.06f, .tone = 12.f, .density = 3.f, .mix = 65.f},
	PitchPreset{.name = QT_TRANSLATE_NOOP("GranularPitchShifterControls", "Warm Tape Drop (-5)"),
		.pitch = -5.f, .fine = -8.f, .size = 9.f, .spray = 0.015f, .jitter = 0.008f,
		.tone = -45.f, .density = 1.5f, .glide = 0.08f},
	PitchPreset{.name = QT_TRANSLATE_NOOP("GranularPitchShifterControls", "Spiral Cascade"),
		.pitch = 7.f, .size = 7.f, .spray = 0.04f, .pitchSpread = 0.12f, .panSpread = 65.f,
		.feedback = 0.68f, .minLatency = 0.18f, .tone = -22.f, .density = 2.f, .mix = 52.f},
	PitchPreset{.name = QT_TRANSLATE_NOOP("GranularPitchShifterControls", "Detuned Swarm"),
		.pitch = 0.f, .size = 8.f, .spray = 0.12f, .jitter = 0.045f, .twitch = 0.22f,
		.pitchSpread = 0.35f, .spraySpread = 0.9f, .panSpread = 100.f, .reverse = 25.f,
		.density = 5.f, .mix = 75.f},
	PitchPreset{.name = QT_TRANSLATE_NOOP("GranularPitchShifterControls", "Glitch Stutter"),
		.pitch = 5.f, .size = 24.f, .spray = 0.22f, .jitter = 0.28f, .twitch = 0.45f,
		.spraySpread = 0.7f, .panSpread = 80.f, .shape = 1.2f, .fadeLength = 0.25f,
		.reverse = 45.f, .feedback = 0.22f, .density = 2.f, .mix = 80.f},
};

} // namespace


GranularPitchShifterControls::GranularPitchShifterControls(GranularPitchShifterEffect* effect) :
	EffectControls(effect),
	m_effect(effect),
	m_presetModel(this, tr("Preset")),
	m_pitchModel(0.f, -48.f, 24.f, 0.01f, this, tr("Pitch")),
	m_fineModel(0.f, -100.f, 100.f, 0.1f, this, tr("Fine Tune")),
	m_sizeModel(10.f, 2.f, 1000.f, 0.001f, this, tr("Grain Size")),
	m_sprayModel(0.005f, 0.f, 0.5f, 0.0001f, this, tr("Spray")),
	m_jitterModel(0.f, 0.f, 1.f, 0.0001f, this, tr("Jitter")),
	m_twitchModel(0.f, 0.f, 1.f, 0.0001f, this, tr("Twitch")),
	m_pitchSpreadModel(0.f, -24.f, 24.f, 0.01f, this, tr("Pitch Stereo Spread")),
	m_spraySpreadModel(0.f, 0.f, 1.f, 0.0001f, this, tr("Spray Stereo")),
	m_panSpreadModel(0.f, 0.f, 100.f, 0.1f, this, tr("Grain Pan Spread")),
	m_shapeModel(2.f, 1.f, 2.f, 0.0001f, this, tr("Shape")),
	m_fadeLengthModel(1.f, 0.001f, 1.f, 0.00001f, this, tr("Fade Length")),
	m_reverseModel(0.f, 0.f, 100.f, 0.1f, this, tr("Reverse Probability")),
	m_feedbackModel(0.f, 0.f, 1.f, 0.00001f, this, tr("Feedback")),
	m_minLatencyModel(0.01f, 0.f, 1.f, 0.00001f, this, tr("Minimum Allowed Latency")),
	m_toneModel(0.f, -100.f, 100.f, 0.5f, this, tr("Tone")),
	m_prefilterModel(true, this, tr("Prefilter")),
	m_freezeModel(false, this, tr("Freeze")),
	m_densityModel(1.f, 1.f, 16.f, 0.0001f, this, tr("Density")),
	m_glideModel(0.01f, 0.f, 1.f, 0.0001f, this, tr("Glide")),
	m_rangeModel(this, tr("Ring Buffer Length")),
	m_mixModel(100.f, 0.f, 100.f, 0.1f, this, tr("Mix")),
	m_gainModel(0.f, -24.f, 12.f, 0.1f, this, tr("Output Gain"))
{
	for (const auto& preset : Presets) { m_presetModel.addItem(tr(preset.name)); }

	m_pitchModel.setCenterValue(0.f);
	m_fineModel.setCenterValue(0.f);
	m_pitchSpreadModel.setCenterValue(0.f);
	m_toneModel.setCenterValue(0.f);
	m_gainModel.setCenterValue(0.f);

	m_sizeModel.setScaleLogarithmic(true);
	m_sprayModel.setScaleLogarithmic(true);
	m_spraySpreadModel.setScaleLogarithmic(true);
	m_minLatencyModel.setScaleLogarithmic(true);
	m_densityModel.setScaleLogarithmic(true);
	m_glideModel.setScaleLogarithmic(true);

	m_rangeModel.addItem(tr("5 Seconds"));
	m_rangeModel.addItem(tr("10 Seconds (Size)"));
	m_rangeModel.addItem(tr("40 Seconds (Size and Pitch)"));
	m_rangeModel.addItem(tr("40 Seconds (Size and Spray and Jitter)"));
	m_rangeModel.addItem(tr("120 Seconds (All of the above)"));

	connect(&m_rangeModel, &ComboBoxModel::dataChanged, this, &GranularPitchShifterControls::updateRange);
}

void GranularPitchShifterControls::applyPreset(int index)
{
	if (index < 0 || index >= static_cast<int>(Presets.size())) { return; }
	const auto& p = Presets[index];
	m_pitchModel.setValue(p.pitch);
	m_fineModel.setValue(p.fine);
	m_sizeModel.setValue(p.size);
	m_sprayModel.setValue(p.spray);
	m_jitterModel.setValue(p.jitter);
	m_twitchModel.setValue(p.twitch);
	m_pitchSpreadModel.setValue(p.pitchSpread);
	m_spraySpreadModel.setValue(p.spraySpread);
	m_panSpreadModel.setValue(p.panSpread);
	m_shapeModel.setValue(p.shape);
	m_fadeLengthModel.setValue(p.fadeLength);
	m_reverseModel.setValue(p.reverse);
	m_feedbackModel.setValue(p.feedback);
	m_minLatencyModel.setValue(p.minLatency);
	m_toneModel.setValue(p.tone);
	m_prefilterModel.setValue(p.prefilter);
	m_freezeModel.setValue(p.freeze);
	m_densityModel.setValue(p.density);
	m_glideModel.setValue(p.glide);
	m_mixModel.setValue(p.mix);
	m_gainModel.setValue(p.gain);
}

void GranularPitchShifterControls::updateRange()
{
	switch (m_rangeModel.value())
	{
	case 0:// 5 seconds
		m_sizeModel.setRange(4.f, 1000.f, 0.001f);
		m_pitchModel.setRange(-48.f, 24.f, 0.01f);
		m_sprayModel.setRange(0.f, 0.5f, 0.0001f);
		m_jitterModel.setRange(0.f, 1.f, 0.0001f);
		break;
	case 1:// 10 seconds (size)
		m_sizeModel.setRange(2.f, 1000.f, 0.001f);
		m_pitchModel.setRange(-48.f, 24.f, 0.01f);
		m_sprayModel.setRange(0.f, 0.5f, 0.0001f);
		m_jitterModel.setRange(0.f, 1.f, 0.0001f);
		break;
	case 2:// 40 seconds (size and pitch)
		m_sizeModel.setRange(2.f, 1000.f, 0.001f);
		m_pitchModel.setRange(-48.f, 48.f, 0.01f);
		m_sprayModel.setRange(0.f, 0.5f, 0.0001f);
		m_jitterModel.setRange(0.f, 1.f, 0.0001f);
		break;
	case 3:// 40 seconds (size and spray and jitter)
		m_sizeModel.setRange(2.f, 1000.f, 0.001f);
		m_pitchModel.setRange(-48.f, 24.f, 0.01f);
		m_sprayModel.setRange(0.f, 20.f, 0.0001f);
		m_jitterModel.setRange(0.f, 2.f, 0.0001f);
		break;
	case 4:// 120 seconds (all of the above)
		m_sizeModel.setRange(2.f, 1000.f, 0.001f);
		m_pitchModel.setRange(-48.f, 48.f, 0.01f);
		m_sprayModel.setRange(0.f, 40.f, 0.0001f);
		m_jitterModel.setRange(0.f, 2.f, 0.0001f);
		break;
	default:
		break;
	}
	m_effect->sampleRateNeedsUpdate();
}

void GranularPitchShifterControls::loadSettings(const QDomElement& parent)
{
	m_presetModel.loadSettings(parent, "preset");

	// must be loaded first so the ranges are set properly
	m_rangeModel.loadSettings(parent, "range");

	auto loadOptional = [&parent](AutomatableModel& model, const QString& name, float fallback) {
		if (parent.hasAttribute(name) || !parent.firstChildElement(name).isNull())
		{
			model.loadSettings(parent, name);
		}
		else
		{
			model.setValue(fallback);
		}
	};

	m_pitchModel.loadSettings(parent, "pitch");
	loadOptional(m_fineModel, "fine", 0.f);
	m_sizeModel.loadSettings(parent, "size");
	m_sprayModel.loadSettings(parent, "spray");
	m_jitterModel.loadSettings(parent, "jitter");
	m_twitchModel.loadSettings(parent, "twitch");
	m_pitchSpreadModel.loadSettings(parent, "pitchSpread");
	m_spraySpreadModel.loadSettings(parent, "spraySpread");
	loadOptional(m_panSpreadModel, "panSpread", 0.f);
	m_shapeModel.loadSettings(parent, "shape");
	m_fadeLengthModel.loadSettings(parent, "fadeLength");
	loadOptional(m_reverseModel, "reverse", 0.f);
	m_feedbackModel.loadSettings(parent, "feedback");
	m_minLatencyModel.loadSettings(parent, "minLatency");
	loadOptional(m_toneModel, "tone", 0.f);
	m_prefilterModel.loadSettings(parent, "prefilter");
	loadOptional(m_freezeModel, "freeze", 0.f);
	m_densityModel.loadSettings(parent, "density");
	m_glideModel.loadSettings(parent, "glide");
	loadOptional(m_mixModel, "mix", 100.f);
	loadOptional(m_gainModel, "gain", 0.f);
}

void GranularPitchShifterControls::saveSettings(QDomDocument& doc, QDomElement& parent)
{
	m_presetModel.saveSettings(doc, parent, "preset");
	m_rangeModel.saveSettings(doc, parent, "range");
	m_pitchModel.saveSettings(doc, parent, "pitch");
	m_fineModel.saveSettings(doc, parent, "fine");
	m_sizeModel.saveSettings(doc, parent, "size");
	m_sprayModel.saveSettings(doc, parent, "spray");
	m_jitterModel.saveSettings(doc, parent, "jitter");
	m_twitchModel.saveSettings(doc, parent, "twitch");
	m_pitchSpreadModel.saveSettings(doc, parent, "pitchSpread");
	m_spraySpreadModel.saveSettings(doc, parent, "spraySpread");
	m_panSpreadModel.saveSettings(doc, parent, "panSpread");
	m_shapeModel.saveSettings(doc, parent, "shape");
	m_fadeLengthModel.saveSettings(doc, parent, "fadeLength");
	m_reverseModel.saveSettings(doc, parent, "reverse");
	m_feedbackModel.saveSettings(doc, parent, "feedback");
	m_minLatencyModel.saveSettings(doc, parent, "minLatency");
	m_toneModel.saveSettings(doc, parent, "tone");
	m_prefilterModel.saveSettings(doc, parent, "prefilter");
	m_freezeModel.saveSettings(doc, parent, "freeze");
	m_densityModel.saveSettings(doc, parent, "density");
	m_glideModel.saveSettings(doc, parent, "glide");
	m_mixModel.saveSettings(doc, parent, "mix");
	m_gainModel.saveSettings(doc, parent, "gain");
}


} // namespace lmms
