/*
 * DetuneControls.cpp - controls for the multi-voice unison detune effect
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

#include "DetuneControls.h"

#include <array>

#include <QDomElement>

#include "Detune.h"

namespace lmms
{

namespace
{

constexpr int Linear = static_cast<int>(detune::Mode::Linear);
constexpr int Super = static_cast<int>(detune::Mode::Super);
constexpr int Exp = static_cast<int>(detune::Mode::Exp);
constexpr int Octave = static_cast<int>(detune::Mode::Octave);
constexpr int Fifth = static_cast<int>(detune::Mode::Fifth);

struct Preset
{
	const char* name;
	int mode = Super;
	int voices = 7;
	float detune = 22.f;
	float blend = 65.f;
	float width = 85.f;
	float scatter = 8.f;
	float drift = 15.f;
	float rate = 0.6f;
	float size = 40.f;
	float tone = 0.f;
	bool keepBass = false;
	float mix = 100.f;
	float gain = 0.f;
};

const std::array Presets{
	Preset{.name = QT_TRANSLATE_NOOP("DetuneControls", "Init (Lush 7)")},
	Preset{.name = QT_TRANSLATE_NOOP("DetuneControls", "Subtle Doubler"),
		.mode = Linear, .voices = 2, .detune = 9.f, .blend = 50.f, .width = 80.f,
		.scatter = 12.f, .drift = 8.f, .rate = 0.4f, .size = 35.f, .mix = 65.f},
	Preset{.name = QT_TRANSLATE_NOOP("DetuneControls", "Hyper Supersaw"),
		.mode = Super, .voices = 9, .detune = 34.f, .blend = 72.f, .width = 100.f,
		.scatter = 9.f, .drift = 18.f, .rate = 0.8f, .size = 42.f, .tone = 15.f},
	Preset{.name = QT_TRANSLATE_NOOP("DetuneControls", "Swarm 16"),
		.mode = Super, .voices = 16, .detune = 42.f, .blend = 80.f, .width = 100.f,
		.scatter = 16.f, .drift = 22.f, .rate = 0.55f, .size = 55.f, .tone = -10.f},
	Preset{.name = QT_TRANSLATE_NOOP("DetuneControls", "Wide Bass Unison"),
		.mode = Super, .voices = 7, .detune = 26.f, .blend = 70.f, .width = 100.f,
		.scatter = 6.f, .drift = 10.f, .rate = 0.5f, .size = 32.f, .keepBass = true},
	Preset{.name = QT_TRANSLATE_NOOP("DetuneControls", "Micro Pitch"),
		.mode = Linear, .voices = 3, .detune = 11.f, .blend = 60.f, .width = 100.f,
		.scatter = 14.f, .drift = 0.f, .rate = 0.5f, .size = 36.f, .mix = 55.f},
	Preset{.name = QT_TRANSLATE_NOOP("DetuneControls", "Tape Warble"),
		.mode = Exp, .voices = 4, .detune = 14.f, .blend = 65.f, .width = 60.f,
		.scatter = 11.f, .drift = 65.f, .rate = 1.15f, .size = 48.f, .tone = -45.f},
	Preset{.name = QT_TRANSLATE_NOOP("DetuneControls", "Dreamy Choir"),
		.mode = Linear, .voices = 8, .detune = 18.f, .blend = 75.f, .width = 100.f,
		.scatter = 18.f, .drift = 28.f, .rate = 0.35f, .size = 65.f, .tone = 12.f},
	Preset{.name = QT_TRANSLATE_NOOP("DetuneControls", "Shimmer Octave"),
		.mode = Octave, .voices = 7, .detune = 20.f, .blend = 65.f, .width = 95.f,
		.scatter = 12.f, .drift = 18.f, .rate = 0.45f, .size = 55.f, .tone = 28.f, .mix = 60.f},
	Preset{.name = QT_TRANSLATE_NOOP("DetuneControls", "Power Fifths"),
		.mode = Fifth, .voices = 5, .detune = 16.f, .blend = 60.f, .width = 90.f,
		.scatter = 8.f, .drift = 12.f, .rate = 0.5f, .size = 45.f, .mix = 60.f},
	Preset{.name = QT_TRANSLATE_NOOP("DetuneControls", "Hollow Stereo Cloud"),
		.mode = Linear, .voices = 7, .detune = 28.f, .blend = 100.f, .width = 100.f,
		.scatter = 15.f, .drift = 24.f, .rate = 0.4f, .size = 58.f, .keepBass = true},
	Preset{.name = QT_TRANSLATE_NOOP("DetuneControls", "Detune Chaos"),
		.mode = Exp, .voices = 12, .detune = 85.f, .blend = 85.f, .width = 100.f,
		.scatter = 22.f, .drift = 75.f, .rate = 2.4f, .size = 38.f},
};

} // namespace


DetuneControls::DetuneControls(DetuneEffect* effect) :
	EffectControls(effect),
	m_effect(effect),
	m_presetModel(this, tr("Preset")),
	m_modeModel(this, tr("Mode")),
	m_voicesModel(7, 1, detune::MaxVoices, this, tr("Voices")),
	m_detuneModel(22.f, 0.f, 100.f, 0.1f, this, tr("Detune")),
	m_blendModel(65.f, 0.f, 100.f, 0.1f, this, tr("Blend")),
	m_widthModel(85.f, 0.f, 100.f, 0.1f, this, tr("Width")),
	m_scatterModel(8.f, 0.f, 25.f, 0.1f, this, tr("Scatter")),
	m_driftModel(15.f, 0.f, 100.f, 0.1f, this, tr("Drift")),
	m_rateModel(0.6f, 0.05f, 8.f, 0.01f, this, tr("Drift rate")),
	m_sizeModel(40.f, 15.f, 90.f, 0.5f, this, tr("Grain size")),
	m_toneModel(0.f, -100.f, 100.f, 0.5f, this, tr("Tone")),
	m_keepBassModel(false, this, tr("Keep bass")),
	m_mixModel(100.f, 0.f, 100.f, 0.1f, this, tr("Mix")),
	m_gainModel(0.f, -12.f, 12.f, 0.1f, this, tr("Output gain"))
{
	for (const auto& preset : Presets) { m_presetModel.addItem(tr(preset.name)); }
	for (const auto& mode : {tr("Linear"), tr("Super"), tr("Exp"), tr("Octave"), tr("Fifth")})
	{
		m_modeModel.addItem(mode);
	}
	m_modeModel.setValue(Super);

	m_rateModel.setScaleLogarithmic(true);
	m_toneModel.setCenterValue(0.f);
	m_gainModel.setCenterValue(0.f);

	connect(&m_presetModel, &Model::dataChanged, this, [this] {
		if (!m_loadingPreset) { applyPreset(m_presetModel.value()); }
	});
}


void DetuneControls::applyPreset(int index)
{
	if (index < 0 || index >= static_cast<int>(Presets.size())) { return; }
	const auto& p = Presets[index];
	m_modeModel.setValue(p.mode);
	m_voicesModel.setValue(p.voices);
	m_detuneModel.setValue(p.detune);
	m_blendModel.setValue(p.blend);
	m_widthModel.setValue(p.width);
	m_scatterModel.setValue(p.scatter);
	m_driftModel.setValue(p.drift);
	m_rateModel.setValue(p.rate);
	m_sizeModel.setValue(p.size);
	m_toneModel.setValue(p.tone);
	m_keepBassModel.setValue(p.keepBass);
	m_mixModel.setValue(p.mix);
	m_gainModel.setValue(p.gain);
}


void DetuneControls::loadSettings(const QDomElement& parent)
{
	// The preset index is only a label; the saved values below define the exact sound
	m_loadingPreset = true;
	m_presetModel.loadSettings(parent, "preset");
	m_loadingPreset = false;
	m_modeModel.loadSettings(parent, "mode");
	m_voicesModel.loadSettings(parent, "voices");
	m_detuneModel.loadSettings(parent, "detune");
	m_blendModel.loadSettings(parent, "blend");
	m_widthModel.loadSettings(parent, "width");
	m_scatterModel.loadSettings(parent, "scatter");
	m_driftModel.loadSettings(parent, "drift");
	m_rateModel.loadSettings(parent, "rate");
	m_sizeModel.loadSettings(parent, "size");
	m_toneModel.loadSettings(parent, "tone");
	m_keepBassModel.loadSettings(parent, "keep_bass");
	m_mixModel.loadSettings(parent, "mix");
	m_gainModel.loadSettings(parent, "gain");
}


void DetuneControls::saveSettings(QDomDocument& doc, QDomElement& parent)
{
	m_presetModel.saveSettings(doc, parent, "preset");
	m_modeModel.saveSettings(doc, parent, "mode");
	m_voicesModel.saveSettings(doc, parent, "voices");
	m_detuneModel.saveSettings(doc, parent, "detune");
	m_blendModel.saveSettings(doc, parent, "blend");
	m_widthModel.saveSettings(doc, parent, "width");
	m_scatterModel.saveSettings(doc, parent, "scatter");
	m_driftModel.saveSettings(doc, parent, "drift");
	m_rateModel.saveSettings(doc, parent, "rate");
	m_sizeModel.saveSettings(doc, parent, "size");
	m_toneModel.saveSettings(doc, parent, "tone");
	m_keepBassModel.saveSettings(doc, parent, "keep_bass");
	m_mixModel.saveSettings(doc, parent, "mix");
	m_gainModel.saveSettings(doc, parent, "gain");
}

} // namespace lmms
