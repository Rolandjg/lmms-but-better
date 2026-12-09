/*
 * Detune.cpp - multi-voice unison detune effect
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

#include "Detune.h"

#include <algorithm>
#include <cmath>

#include "AudioEngine.h"
#include "Engine.h"
#include "embed.h"
#include "lmms_math.h"
#include "plugin_export.h"

namespace lmms
{

extern "C"
{

Plugin::Descriptor PLUGIN_EXPORT detune_plugin_descriptor =
{
	LMMS_STRINGIFY(PLUGIN_NAME),
	"Detune",
	QT_TRANSLATE_NOOP("PluginBrowser", "Multi-voice unison detune effect with stereo spread, drift and stack modes"),
	"LMMS but better",
	0x0100,
	Plugin::Type::Effect,
	new PixmapLoader("lmms-plugin-logo"),
	nullptr,
	nullptr,
};

}


DetuneEffect::DetuneEffect(Model* parent, const Descriptor::SubPluginFeatures::Key* key) :
	Effect(&detune_plugin_descriptor, parent, key),
	m_controls(this)
{
}


Effect::ProcessStatus DetuneEffect::processImpl(SampleFrame* buf, const f_cnt_t frames)
{
	auto& c = m_controls;

	const float sr = Engine::audioEngine()->outputSampleRate();
	if (sr != m_sampleRate)
	{
		m_sampleRate = sr;
		m_engine.setSampleRate(sr);
	}

	const float d = dryLevel();
	const float w = wetLevel();
	const float mix = c.m_mixModel.value() * 0.01f;
	const float outGain = dbfsToAmp(c.m_gainModel.value());

	detune::EngineParams params;
	params.voices = c.m_voicesModel.value();
	params.detuneCents = c.m_detuneModel.value();
	params.blend = c.m_blendModel.value() * 0.01f;
	params.width = c.m_widthModel.value() * 0.01f;
	params.mode = static_cast<detune::Mode>(c.m_modeModel.value());
	params.scatterMs = c.m_scatterModel.value();
	params.drift = c.m_driftModel.value() * 0.01f;
	params.driftRateHz = c.m_rateModel.value();
	params.grainMs = c.m_sizeModel.value();
	params.tone = c.m_toneModel.value() * 0.01f;
	params.keepBass = c.m_keepBassModel.value();

	SampleFrame peak;
	float rmsAccum = 0.f;
	for (f_cnt_t f = 0; f < frames; ++f)
	{
		const SampleFrame in = buf[f];
		const auto [wetL, wetR] = m_engine.process(in.left(), in.right(), params);

		const float outL = (in.left() * (1.f - mix) + wetL * mix) * outGain;
		const float outR = (in.right() * (1.f - mix) + wetR * mix) * outGain;
		const SampleFrame out(outL, outR);

		peak = peak.absMax(out);
		rmsAccum += 0.5f * (outL * outL + outR * outR);
		c.m_scope.push(outL, outR);
		buf[f] = in * d + out * w;
	}

	// Publish live per-voice detune/pan/weight and output energy for the editor visualizer
	const auto& tel = m_engine.telemetry();
	for (int v = 0; v < detune::MaxVoices; ++v)
	{
		c.m_liveCents[v].store(tel[v].cents, std::memory_order_relaxed);
		c.m_livePan[v].store(tel[v].pan, std::memory_order_relaxed);
		c.m_liveGain[v].store(tel[v].gain, std::memory_order_relaxed);
		c.m_liveStack[v].store(tel[v].stackSemitones, std::memory_order_relaxed);
	}
	const float blockRms = frames > 0 ? std::sqrt(rmsAccum / static_cast<float>(frames)) : 0.f;
	c.m_liveEnergy.store(blockRms, std::memory_order_relaxed);
	c.m_telemetryValid.store(true, std::memory_order_relaxed);

	c.m_outPeakL = peak.left();
	c.m_outPeakR = peak.right();

	return ProcessStatus::ContinueIfNotQuiet;
}


extern "C"
{

PLUGIN_EXPORT Plugin* lmms_plugin_main(Model* parent, void* data)
{
	return new DetuneEffect(parent, static_cast<const Plugin::Descriptor::SubPluginFeatures::Key*>(data));
}

}

} // namespace lmms
