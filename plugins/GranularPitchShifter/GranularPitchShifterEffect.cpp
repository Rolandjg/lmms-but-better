/*
 * GranularPitchShifterEffect.cpp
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

#include "GranularPitchShifterEffect.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "embed.h"
#include "lmms_math.h"
#include "plugin_export.h"


namespace lmms
{

extern "C"
{
Plugin::Descriptor PLUGIN_EXPORT granularpitchshifter_plugin_descriptor =
{
	LMMS_STRINGIFY(PLUGIN_NAME),
	"Granular Pitch Shifter",
	QT_TRANSLATE_NOOP("PluginBrowser", "Granular pitch shifter with reverse grains, freeze, stereo cloud and feedback"),
	"Lost Robot <r94231/at/gmail/dot/com>",
	0x0100,
	Plugin::Type::Effect,
	new PixmapLoader("lmms-plugin-logo"),
	nullptr,
	nullptr,
};
}


GranularPitchShifterEffect::GranularPitchShifterEffect(Model* parent, const Descriptor::SubPluginFeatures::Key* key) :
	Effect(&granularpitchshifter_plugin_descriptor, parent, key),
	m_granularpitchshifterControls(this),
	m_prefilter({PrefilterLowpass(), PrefilterLowpass()})
{
	autoQuitModel()->setValue(autoQuitModel()->maxValue());

	changeSampleRate();
}


Effect::ProcessStatus GranularPitchShifterEffect::processImpl(SampleFrame* buf, const f_cnt_t frames)
{
	auto& c = m_granularpitchshifterControls;

	const float d = dryLevel();
	const float w = wetLevel();

	const ValueBuffer* pitchBuf = c.m_pitchModel.valueBuffer();
	const ValueBuffer* fineBuf = c.m_fineModel.valueBuffer();
	const ValueBuffer* pitchSpreadBuf = c.m_pitchSpreadModel.valueBuffer();

	const float size = c.m_sizeModel.value();
	const float shape = c.m_shapeModel.value();
	const float jitter = c.m_jitterModel.value();
	const float twitch = c.m_twitchModel.value();
	const float spray = c.m_sprayModel.value();
	const float spraySpread = c.m_spraySpreadModel.value();
	const float panSpread = c.m_panSpreadModel.value() * 0.01f;
	const float density = c.m_densityModel.value();
	const float glide = c.m_glideModel.value();
	const int minLatency = static_cast<int>(c.m_minLatencyModel.value() * m_sampleRate);
	const float densityInvRoot = std::sqrt(1.f / density);
	const float feedback = c.m_feedbackModel.value();
	const float fadeLength = 1.f / c.m_fadeLengthModel.value();
	const float reverseProb = c.m_reverseModel.value();
	const float tone = c.m_toneModel.value() * 0.01f;
	const bool prefilter = c.m_prefilterModel.value();
	const bool freeze = c.m_freezeModel.value();
	const float internalMix = c.m_mixModel.value() * 0.01f;
	const float outGain = dbfsToAmp(c.m_gainModel.value());

	if (glide != m_oldGlide)
	{
		m_oldGlide = glide;
		m_glideCoef = glide > 0 ? std::exp(-1.0 / (glide * m_sampleRate)) : 0.0;
	}

	if (tone != m_lastTone)
	{
		m_lastTone = tone;
		const float lpCut = tone < 0.f ? 20000.f * std::pow(0.04f, -tone) : 20000.f;
		for (int ch = 0; ch < 2; ++ch)
		{
			m_toneLp[ch].setCutoff(lpCut, m_sampleRate);
			m_toneHp[ch].setCutoff(2400.f, m_sampleRate);
		}
	}

	const float shapeK = cosWindowApproxK(shape);
	const int sizeSamples = std::max(1, static_cast<int>(m_sampleRate / size));
	const float waitMult = static_cast<float>(sizeSamples) / (density * 2.f);
	const float maxVisualDelay = std::max(0.05f, spray + c.m_minLatencyModel.value() + static_cast<float>(sizeSamples) / m_sampleRate);

	SampleFrame peak;
	float rmsAccum = 0.f;
	float lastLatencyMs = static_cast<float>(minLatency) * 1000.f / m_sampleRate;

	for (f_cnt_t f = 0; f < frames; ++f)
	{
		const double pitchSt = (pitchBuf ? pitchBuf->value(f) : c.m_pitchModel.value())
			+ (fineBuf ? fineBuf->value(f) : c.m_fineModel.value()) * 0.01;
		const double pitch = pitchSt * (1.0 / 12.0);
		const double pitchSpread = (pitchSpreadBuf ? pitchSpreadBuf->value(f) : c.m_pitchSpreadModel.value()) * (1.0 / 24.0);

		// interpolate pitch depending on glide
		for (int i = 0; i < 2; ++i)
		{
			const double targetVal = pitch + pitchSpread * (i ? 1.0 : -1.0);

			if (targetVal == m_truePitch[i]) { continue; }
			m_updatePitches = true;

			m_truePitch[i] = m_glideCoef * m_truePitch[i] + (1.0 - m_glideCoef) * targetVal;
			// we crudely lock the pitch to the target value once it gets close enough, so we can save on CPU
			if (std::abs(targetVal - m_truePitch[i]) < GlideSnagRadius) { m_truePitch[i] = targetVal; }
		}

		// this stuff is computationally expensive, so we should only do it when necessary
		if (m_updatePitches)
		{
			m_updatePitches = false;

			const std::array<double, 2> speed = {
				std::exp2(m_truePitch[0]),
				std::exp2(m_truePitch[1])
			};
			const std::array<double, 2> ratio = {
				speed[0] / m_speed[0],
				speed[1] / m_speed[1]
			};

			for (int i = 0; i < m_grainCount; ++i)
			{
				for (int j = 0; j < 2; ++j)
				{
					m_grains[i].grainSpeed[j] *= ratio[j];

					// Ensure forward grains don't overtake the write index. While frozen the write index
					// stands still, so any forward grain closes in on it at its full speed.
					const double closingSpeed = m_grains[i].grainSpeed[j] - (freeze ? 0.0 : 1.0);
					if (closingSpeed > 0.0)
					{
						double distance = m_writePoint - m_grains[i].readPoint[j] - SafetyLatency;
						if (distance <= 0.0) { distance += m_ringBufLength; }
						const double grainSpeedRequired = (closingSpeed / distance) * (1.0 - m_grains[i].phase);
						m_grains[i].phaseSpeed[j] = std::max(m_grains[i].phaseSpeed[j], grainSpeedRequired);
					}
				}
			}
			m_speed[0] = speed[0];
			m_speed[1] = speed[1];

			// prevent aliasing by lowpassing frequencies that the pitch shifting would push above nyquist
			m_prefilter[0].setCoefs(m_sampleRate, std::min(m_nyquist / static_cast<float>(speed[0]), m_nyquist) * PrefilterBandwidth);
			m_prefilter[1].setCoefs(m_sampleRate, std::min(m_nyquist / static_cast<float>(speed[1]), m_nyquist) * PrefilterBandwidth);
		}

		std::array<float, 2> s = {0.f, 0.f};
		std::array<float, 2> filtered = {buf[f][0], buf[f][1]};

		// spawn a new grain if it's time
		if (++m_timeSinceLastGrain >= m_nextWaitRandomization * waitMult)
		{
			m_timeSinceLastGrain = 0;
			const auto randThing = fastRandInc<double>(-1.0, +1.0);
			m_nextWaitRandomization = static_cast<float>(std::exp2(randThing * twitch));
			const double grainSpeed = 1.0 / std::exp2(randThing * jitter);
			const bool isReversed = reverseProb > 0.f && (reverseProb >= 100.f || fastRand(100.f) < reverseProb);

			std::array<float, 2> sprayResult = {0.f, 0.f};
			if (spray > 0.f)
			{
				sprayResult[0] = fastRand(spray * m_sampleRate);
				sprayResult[1] = std::lerp(sprayResult[0], fastRand(spray * m_sampleRate), spraySpread);
			}

			// A forward grain travels sizeSamples * speed samples. Normally the write index moves
			// away at 1x, but while frozen it stands still, so the grain must start a full grain
			// length behind it or it would run into the oldest audio past the frozen seam.
			const double forwardTravel = sizeSamples * std::max(m_speed[0], m_speed[1]) * grainSpeed;
			const int dynamicLatency = isReversed
				? SafetyLatency
				: static_cast<int>(std::max(forwardTravel - (freeze ? 0.0 : sizeSamples), 0.0) + SafetyLatency);
			const int latency = std::min(std::max(dynamicLatency, minLatency), std::max(m_ringBufLength - 1, 0));
			lastLatencyMs = static_cast<float>(latency) * 1000.f / m_sampleRate;

			if (m_grainCount < MaxActiveGrains)
			{
				std::array<double, 2> readPoint;
				for (int i = 0; i < 2; ++i)
				{
					readPoint[i] = static_cast<double>(m_writePoint - latency) - sprayResult[i];
					while (readPoint[i] < 0.0) { readPoint[i] += m_ringBufLength; }
					while (readPoint[i] >= m_ringBufLength) { readPoint[i] -= m_ringBufLength; }
				}

				const float grainPan = panSpread > 0.f ? fastRandInc<float>(-panSpread, panSpread) : 0.f;
				const float panAngle = (grainPan + 1.f) * (std::numbers::pi_v<float> * 0.25f);
				const float gainL = std::cos(panAngle) * std::numbers::sqrt2_v<float>;
				const float gainR = std::sin(panAngle) * std::numbers::sqrt2_v<float>;

				const double dir = isReversed ? -1.0 : 1.0;
				const double phaseInc = 1.0 / static_cast<double>(sizeSamples);
				const float avgDelaySec = (static_cast<float>(latency) + 0.5f * (sprayResult[0] + sprayResult[1])) / m_sampleRate;
				const float delayNorm = std::clamp(avgDelaySec / maxVisualDelay, 0.f, 1.f);
				const float grainPitchSt = static_cast<float>(12.0 * (0.5 * (m_truePitch[0] + m_truePitch[1]) - randThing * jitter));

				m_grains.emplace_back(
					dir * grainSpeed * m_speed[0],
					dir * grainSpeed * m_speed[1],
					phaseInc, phaseInc,
					readPoint[0], readPoint[1],
					isReversed, grainPan, gainL, gainR, delayNorm, grainPitchSt);
				++m_grainCount;
			}
		}

		for (int i = 0; i < m_grainCount; ++i)
		{
			m_grains[i].phase += std::max(m_grains[i].phaseSpeed[0], m_grains[i].phaseSpeed[1]);
			if (m_grains[i].phase >= 1.0)
			{
				// grain is done, delete it
				std::swap(m_grains[i], m_grains[m_grainCount - 1]);
				m_grains.pop_back();
				--i;
				--m_grainCount;
				continue;
			}

			m_grains[i].readPoint[0] += m_grains[i].grainSpeed[0];
			m_grains[i].readPoint[1] += m_grains[i].grainSpeed[1];
			if (m_grains[i].readPoint[0] >= m_ringBufLength) { m_grains[i].readPoint[0] -= m_ringBufLength; }
			else if (m_grains[i].readPoint[0] < 0.0) { m_grains[i].readPoint[0] += m_ringBufLength; }
			if (m_grains[i].readPoint[1] >= m_ringBufLength) { m_grains[i].readPoint[1] -= m_ringBufLength; }
			else if (m_grains[i].readPoint[1] < 0.0) { m_grains[i].readPoint[1] += m_ringBufLength; }

			const float fadePos = std::clamp((-std::abs(-2.f * static_cast<float>(m_grains[i].phase) + 1.f) + 0.5f) * fadeLength + 0.5f, 0.f, 1.f);
			const float windowVal = cosHalfWindowApprox(fadePos, shapeK);
			m_grains[i].lastAmp = windowVal;
			s[0] += getHermiteSample(m_grains[i].readPoint[0], 0) * windowVal * m_grains[i].panGain[0];
			s[1] += getHermiteSample(m_grains[i].readPoint[1], 1) * windowVal * m_grains[i].panGain[1];
		}

		// note that adding two signals together, when uncorrelated, results in a signal power multiplication of sqrt(2), not 2
		s[0] *= densityInvRoot;
		s[1] *= densityInvRoot;

		// Optional tonal shaping (warm LP damping or bright air tilt)
		if (tone < 0.f)
		{
			s[0] = m_toneLp[0].lowpass(s[0]);
			s[1] = m_toneLp[1].lowpass(s[1]);
		}
		else if (tone > 0.f)
		{
			const float air = tone * 0.55f;
			s[0] += m_toneHp[0].highpass(s[0]) * air;
			s[1] += m_toneHp[1].highpass(s[1]) * air;
		}

		// 1-pole highpass for DC offset removal, to make feedback safer
		s[0] -= (m_dcVal[0] = (1.f - m_dcCoeff) * s[0] + m_dcCoeff * m_dcVal[0]);
		s[1] -= (m_dcVal[1] = (1.f - m_dcCoeff) * s[1] + m_dcCoeff * m_dcVal[1]);

		// cheap safety saturator to protect against infinite feedback
		if (feedback > 0.f)
		{
			s[0] = safetySaturate(s[0]);
			s[1] = safetySaturate(s[1]);
		}

		if (!freeze)
		{
			if (++m_writePoint >= m_ringBufLength)
			{
				m_writePoint = 0;
			}
			if (prefilter)
			{
				filtered[0] = m_prefilter[0].process(filtered[0]);
				filtered[1] = m_prefilter[1].process(filtered[1]);
			}

			m_ringBuf[m_writePoint][0] = filtered[0] + s[0] * feedback;
			m_ringBuf[m_writePoint][1] = filtered[1] + s[1] * feedback;
		}

		const float wetL = (buf[f][0] * (1.f - internalMix) + s[0] * internalMix) * outGain;
		const float wetR = (buf[f][1] * (1.f - internalMix) + s[1] * internalMix) * outGain;

		const SampleFrame out(wetL, wetR);
		peak = peak.absMax(out);
		rmsAccum += 0.5f * (wetL * wetL + wetR * wetR);
		c.m_scope.push(wetL, wetR);

		buf[f][0] = d * buf[f][0] + w * wetL;
		buf[f][1] = d * buf[f][1] + w * wetR;
	}

	// Publish lock-free telemetry snapshot for the editor grain visualizer & meter
	const int visCount = std::min(m_grainCount, GranularPitchShifterControls::MaxVisualGrains);
	for (int i = 0; i < GranularPitchShifterControls::MaxVisualGrains; ++i)
	{
		auto& vg = c.m_visualGrains[i];
		if (i < visCount)
		{
			const auto& g = m_grains[i];
			vg.phase.store(static_cast<float>(g.phase), std::memory_order_relaxed);
			vg.delayNorm.store(g.delayNorm, std::memory_order_relaxed);
			vg.pitchSt.store(g.pitchSt, std::memory_order_relaxed);
			vg.pan.store(g.pan, std::memory_order_relaxed);
			vg.amp.store(g.lastAmp, std::memory_order_relaxed);
			vg.reversed.store(g.reversed, std::memory_order_relaxed);
			vg.active.store(true, std::memory_order_relaxed);
		}
		else
		{
			vg.active.store(false, std::memory_order_relaxed);
		}
	}
	c.m_liveGrainCount.store(m_grainCount, std::memory_order_relaxed);
	c.m_liveLatencyMs.store(lastLatencyMs, std::memory_order_relaxed);
	c.m_livePitchL.store(static_cast<float>(m_truePitch[0] * 12.0), std::memory_order_relaxed);
	c.m_livePitchR.store(static_cast<float>(m_truePitch[1] * 12.0), std::memory_order_relaxed);
	const float blockRms = frames > 0 ? std::sqrt(rmsAccum / static_cast<float>(frames)) : 0.f;
	c.m_liveEnergy.store(blockRms, std::memory_order_relaxed);
	c.m_outPeakL = peak.left();
	c.m_outPeakR = peak.right();
	c.m_liveSerial.fetch_add(1, std::memory_order_relaxed);

	if (m_sampleRateNeedsUpdate.exchange(false, std::memory_order_acquire))
	{
		changeSampleRate();
	}

	return Effect::ProcessStatus::ContinueIfNotQuiet;
}

void GranularPitchShifterEffect::changeSampleRate()
{
	const int range = std::clamp(m_granularpitchshifterControls.m_rangeModel.value(), 0, 4);
	const float ringBufLength = RangeSeconds[range];

	m_sampleRate = Engine::audioEngine()->outputSampleRate();
	m_nyquist = m_sampleRate / 2.f;

	m_ringBufLength = std::max(64, static_cast<int>(m_sampleRate * ringBufLength));
	m_ringBuf.assign(static_cast<std::size_t>(m_ringBufLength), {0.f, 0.f});
	m_writePoint = 0;

	m_oldGlide = -1;
	m_lastTone = -999.f;
	m_updatePitches = true;

	for (int ch = 0; ch < 2; ++ch)
	{
		m_toneLp[ch].reset();
		m_toneHp[ch].reset();
		m_dcVal[ch] = 0.f;
	}

	m_grains.clear();
	m_grainCount = 0;
	m_grains.reserve(MaxActiveGrains);

	m_dcCoeff = std::exp(-2.f * std::numbers::pi_v<float> * DcRemovalHz / m_sampleRate);

	const double pitch = (m_granularpitchshifterControls.m_pitchModel.value()
		+ m_granularpitchshifterControls.m_fineModel.value() * 0.01) * (1.0 / 12.0);
	const double pitchSpread = m_granularpitchshifterControls.m_pitchSpreadModel.value() * (1.0 / 24.0);
	m_truePitch[0] = pitch - pitchSpread;
	m_truePitch[1] = pitch + pitchSpread;
	m_speed[0] = std::exp2(m_truePitch[0]);
	m_speed[1] = std::exp2(m_truePitch[1]);
}


extern "C"
{
// necessary for getting instance out of shared lib
PLUGIN_EXPORT Plugin* lmms_plugin_main(Model* parent, void* data)
{
	return new GranularPitchShifterEffect(parent, static_cast<const Plugin::Descriptor::SubPluginFeatures::Key*>(data));
}
}

} // namespace lmms
