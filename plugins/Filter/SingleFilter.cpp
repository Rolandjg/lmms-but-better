/*
 * SingleFilter.cpp - single multi-mode filter effect plugin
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

#include "SingleFilter.h"

#include <algorithm>
#include <cmath>

#include "AudioEngine.h"
#include "Engine.h"
#include "Song.h"
#include "embed.h"
#include "lmms_math.h"
#include "plugin_export.h"

namespace lmms
{

extern "C"
{

Plugin::Descriptor PLUGIN_EXPORT filter_plugin_descriptor =
{
	LMMS_STRINGIFY(PLUGIN_NAME),
	"Filter",
	QT_TRANSLATE_NOOP("PluginBrowser", "Multi-mode synth filter with MG ladder, surgical cuts, morph, formants, comb, phaser and modulation"),
	"LMMS but better",
	0x0100,
	Plugin::Type::Effect,
	new PixmapLoader("lmms-plugin-logo"),
	nullptr,
	nullptr,
};

}

namespace
{

//! Musical soft saturation with level compensation so drive adds warmth without huge volume jumps
inline float applyDrive(float x, float amount)
{
	if (amount <= 0.0001f) { return x; }
	const float g = 1.f + amount * amount * 14.f;
	return std::tanh(x * g) * 0.35f / std::tanh(g * 0.35f);
}

//! Deterministic hash for synced Sample & Hold LFO steps
inline float stepNoise(int64_t step)
{
	uint64_t x = static_cast<uint64_t>(step) * 0x9e3779b97f4a7c15ULL;
	x ^= x >> 30;
	x *= 0xbf58476d1ce4e5b9ULL;
	x ^= x >> 27;
	x *= 0x94d049bb133111ebULL;
	x ^= x >> 31;
	return static_cast<float>(static_cast<int32_t>(x >> 32)) / 2147483648.f;
}

} // namespace


SingleFilterEffect::SingleFilterEffect(Model* parent, const Descriptor::SubPluginFeatures::Key* key) :
	Effect(&filter_plugin_descriptor, parent, key),
	m_controls(this)
{
}


void SingleFilterEffect::resetState()
{
	for (auto& voice : m_voices) { voice.reset(); }
	m_follower.reset();
	m_smoothersPrimed = false;
}


void SingleFilterEffect::onEnabledChanged()
{
	// Defer DSP state reset to the audio thread so it never races with processImpl()
	m_resetPending.store(true, std::memory_order_release);
}


float SingleFilterEffect::sampleLfo(singlefilter::LfoShape shape, double phase)
{
	if (shape == singlefilter::LfoShape::SampleHold)
	{
		const auto step = static_cast<int64_t>(std::floor(phase));
		if (step != m_shStep)
		{
			m_shStep = step;
			m_shValue = stepNoise(step);
		}
		return m_shValue;
	}
	return singlefilter::lfoSample(shape, static_cast<float>(phase));
}


Effect::ProcessStatus SingleFilterEffect::processImpl(SampleFrame* buf, const f_cnt_t frames)
{
	using namespace singlefilter;
	auto& c = m_controls;

	const float sr = Engine::audioEngine()->outputSampleRate();
	if (sr != m_sampleRate)
	{
		m_sampleRate = sr;
		for (auto& voice : m_voices) { voice.setSampleRate(sr); }
		m_cutoffSmoothL.setTime(0.008f, sr);
		m_cutoffSmoothR.setTime(0.008f, sr);
		m_resSmooth.setTime(0.008f, sr);
		m_morphSmooth.setTime(0.008f, sr);
		m_resetPending.store(false, std::memory_order_relaxed);
		resetState();
	}
	else if (m_resetPending.exchange(false, std::memory_order_acquire))
	{
		resetState();
	}

	const int typeIdx = std::clamp(c.m_typeModel.value(), 0, NumFilterTypes - 1);
	if (typeIdx != m_lastType)
	{
		m_lastType = typeIdx;
		for (auto& voice : m_voices) { voice.reset(); }
	}
	const auto filterType = static_cast<FilterType>(typeIdx);

	const float d = dryLevel();
	const float w = wetLevel();
	const float mix = c.m_mixModel.value() * 0.01f;
	const float outGain = dbfsToAmp(c.m_gainModel.value());
	const float driveAmt = c.m_driveModel.value() * 0.01f;
	const bool postDrive = c.m_keyDrivePostModel.value();
	const float stereoOct = c.m_stereoModel.value() * 0.01f * 2.f; // up to ±2 octaves L/R spread
	const float lfoOct = c.m_lfoAmountModel.value() * 0.01f * 4.f; // up to ±4 octaves
	const float envOct = c.m_envAmountModel.value() * 0.01f * 5.f; // up to ±5 octaves

	m_follower.setTimes(c.m_envAttackModel.value() * 0.001f, c.m_envReleaseModel.value() * 0.001f, sr);

	const auto lfoShape = static_cast<LfoShape>(c.m_lfoShapeModel.value());
	const float syncTicks = c.lfoSyncTicks();
	const auto song = Engine::getSong();
	const double framesPerTick = Engine::framesPerTick();
	const double cyclesPerFrame = (syncTicks > 0.f && framesPerTick > 0.0)
		? 1.0 / (static_cast<double>(syncTicks) * framesPerTick)
		: static_cast<double>(c.m_lfoRateModel.value()) / static_cast<double>(sr);
	const bool locked = syncTicks > 0.f && song && (song->isPlaying() || song->isExporting());
	const double startPhase = locked ? static_cast<double>(song->periodStartTicks()) / static_cast<double>(syncTicks) : m_lfoPhase;

	const ValueBuffer* cutBuf = c.m_cutoffModel.valueBuffer();
	const ValueBuffer* resBuf = c.m_resonanceModel.valueBuffer();
	const ValueBuffer* morphBuf = c.m_morphModel.valueBuffer();

	SampleFrame peak;
	float lastCutL = c.m_cutoffModel.value();
	float lastCutR = lastCutL;

	for (f_cnt_t f = 0; f < frames; ++f)
	{
		const SampleFrame in = buf[f];
		const float envLin = m_follower.process(0.5f * (std::abs(in.left()) + std::abs(in.right())));
		const float envNorm = std::clamp((ampToDbfs(std::max(envLin, 1e-6f)) + 48.f) / 48.f, 0.f, 1.f);

		const float lfo = sampleLfo(lfoShape, startPhase + static_cast<double>(f) * cyclesPerFrame);
		const float baseCut = cutBuf ? cutBuf->value(f) : c.m_cutoffModel.value();
		const float baseRes = (resBuf ? resBuf->value(f) : c.m_resonanceModel.value()) * 0.01f;
		const float baseMorph = (morphBuf ? morphBuf->value(f) : c.m_morphModel.value()) * 0.01f;

		const float modOct = lfo * lfoOct + envNorm * envOct;
		const float targetCutL = std::clamp(baseCut * std::exp2(modOct - stereoOct * 0.5f), 20.f, 20000.f);
		const float targetCutR = std::clamp(baseCut * std::exp2(modOct + stereoOct * 0.5f), 20.f, 20000.f);

		if (!m_smoothersPrimed)
		{
			m_cutoffSmoothL.snap(targetCutL);
			m_cutoffSmoothR.snap(targetCutR);
			m_resSmooth.snap(baseRes);
			m_morphSmooth.snap(baseMorph);
			m_smoothersPrimed = true;
		}

		const float cutL = m_cutoffSmoothL.next(targetCutL);
		const float cutR = m_cutoffSmoothR.next(targetCutR);
		const float res = m_resSmooth.next(baseRes);
		const float morph = m_morphSmooth.next(baseMorph);
		lastCutL = cutL;
		lastCutR = cutR;

		float sigL = postDrive ? in.left() : applyDrive(in.left(), driveAmt);
		float sigR = postDrive ? in.right() : applyDrive(in.right(), driveAmt);

		sigL = m_voices[0].process(sigL, filterType, cutL, res, morph);
		sigR = m_voices[1].process(sigR, filterType, cutR, res, morph);

		if (postDrive)
		{
			sigL = applyDrive(sigL, driveAmt);
			sigR = applyDrive(sigR, driveAmt);
		}

		// Protect downstream audio against any unexpected extreme spike
		if (!std::isfinite(sigL)) { sigL = 0.f; m_voices[0].reset(); }
		if (!std::isfinite(sigR)) { sigR = 0.f; m_voices[1].reset(); }

		const float outL = (in.left() * (1.f - mix) + sigL * mix) * outGain;
		const float outR = (in.right() * (1.f - mix) + sigR * mix) * outGain;
		const SampleFrame out(outL, outR);

		peak = peak.absMax(out);
		c.m_scope.push(0.5f * (in.left() + in.right()), 0.5f * (outL + outR));
		buf[f] = in * d + out * w;
	}

	m_lfoPhase = std::fmod(startPhase + static_cast<double>(frames) * cyclesPerFrame, 1000000.0);
	c.m_liveCutoffL.store(lastCutL, std::memory_order_relaxed);
	c.m_liveCutoffR.store(lastCutR, std::memory_order_relaxed);
	c.m_liveEnv.store(m_follower.value(), std::memory_order_relaxed);
	c.m_outPeakL = peak.left();
	c.m_outPeakR = peak.right();

	return ProcessStatus::ContinueIfNotQuiet;
}


extern "C"
{

PLUGIN_EXPORT Plugin* lmms_plugin_main(Model* parent, void* data)
{
	return new SingleFilterEffect(parent, static_cast<const Plugin::Descriptor::SubPluginFeatures::Key*>(data));
}

}

} // namespace lmms
