/*
 * DetuneDsp.h - multi-voice unison detune DSP engine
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

#ifndef LMMS_DETUNE_DSP_H
#define LMMS_DETUNE_DSP_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <utility>
#include <vector>

#include "ModernDsp.h"

namespace lmms::detune
{

constexpr int MaxVoices = 16;

//! Voice pitch distribution & harmonic stacking modes (inspired by classic unison synths)
enum class Mode
{
	Linear = 0, //!< Evenly spaced voices from -detune to +detune
	Super  = 1, //!< Dense core with wider outer voices (classic supersaw curve)
	Exp    = 2, //!< Tightly clustered center with dramatic detuned edges
	Octave = 3, //!< Alternating outer pairs stacked +1 octave (+12 semitones)
	Fifth  = 4  //!< Alternating outer pairs stacked a musical fifth (+7 semitones)
};

//! Static placement of one unison voice before live drift modulation
struct VoiceSpec
{
	float detuneCents = 0.f;  //!< base pitch offset in cents (includes octave/fifth stack)
	float stackSemitones = 0.f; //!< harmonic stack offset (0, 7, or 12) for display/telemetry
	float pan = 0.f;          //!< stereo position in [-1, +1]
	float gain = 0.f;         //!< equal-power normalized amplitude weight
	float scatterFrac = 0.f;  //!< deterministic timing offset fraction in [0, 1]
	bool active = false;
};

//! Deterministic low-discrepancy timing offsets so layered voices never share identical comb delays
inline float voiceScatterFraction(int index, int count)
{
	if (count <= 1) { return 0.f; }
	// Keep the exact center voice (for odd voice counts) anchored at zero scatter so attacks stay tight
	if ((count & 1) && index == count / 2) { return 0.f; }
	// Distance from center in [0, 1], combined with a golden-ratio permutation
	const float pos = 2.f * static_cast<float>(index) / static_cast<float>(count - 1) - 1.f;
	const float dist = std::abs(pos);
	const float golden = std::fmod(static_cast<float>(index + 1) * 0.61803398875f, 1.f);
	return std::clamp(0.35f * dist + 0.65f * golden, 0.05f, 1.f);
}

//! Compute pitch, pan, gain, and scatter layout for all voices
inline std::array<VoiceSpec, MaxVoices> computeVoiceLayout(
	int voiceCount, float detuneCents, float blend, float width, Mode mode)
{
	std::array<VoiceSpec, MaxVoices> specs{};
	voiceCount = std::clamp(voiceCount, 1, MaxVoices);
	detuneCents = std::max(detuneCents, 0.f);
	blend = std::clamp(blend, 0.f, 1.f);
	width = std::clamp(width, 0.f, 1.f);

	if (voiceCount == 1)
	{
		specs[0].active = true;
		specs[0].gain = 1.f;
		return specs;
	}

	// Serum-like Blend:
	//   0.0 -> center voice(s) only
	//   0.5 -> equal level across center and outer voices
	//   1.0 -> outer voices only (wide hollow center)
	constexpr float Pi = std::numbers::pi_v<float>;
	const float centerWeight = (blend <= 0.5f) ? 1.f : std::cos((blend - 0.5f) * Pi);
	const float sideWeight = (blend <= 0.5f) ? std::sin(blend * Pi) : 1.f;

	const bool isOdd = (voiceCount & 1) != 0;
	const int centerIdx = voiceCount / 2;

	float energySum = 0.f;
	for (int i = 0; i < voiceCount; ++i)
	{
		const float linearPos = 2.f * static_cast<float>(i) / static_cast<float>(voiceCount - 1) - 1.f;
		const float sign = linearPos < 0.f ? -1.f : (linearPos > 0.f ? 1.f : 0.f);
		const float mag = std::abs(linearPos);

		float curved = linearPos;
		float stackSt = 0.f;

		switch (mode)
		{
		case Mode::Linear:
			curved = linearPos;
			break;
		case Mode::Super:
			curved = sign * (0.35f * mag + 0.65f * std::pow(mag, 1.85f));
			break;
		case Mode::Exp:
			curved = sign * std::pow(mag, 2.4f);
			break;
		case Mode::Octave:
		case Mode::Fifth:
		{
			curved = sign * (0.45f * mag + 0.55f * std::pow(mag, 1.6f));
			const float interval = (mode == Mode::Octave) ? 12.f : 7.f;
			if (voiceCount == 2)
			{
				// With 2 voices, keep voice 0 at root and stack voice 1
				stackSt = (i == 1) ? interval : 0.f;
			}
			else if (isOdd)
			{
				// Center voice (pairRank == 0) always stays anchored at the root pitch.
				// Symmetric pairs outward from center alternate: for N=3 stack pair 1;
				// for N>=5 keep inner pair 1 at root and stack pairs 2, 4, 6...
				const int pairRank = std::abs(i - centerIdx);
				const int totalPairs = voiceCount / 2;
				const bool stacked = pairRank > 0
					&& ((totalPairs == 1) ? (pairRank == 1) : ((pairRank % 2) == 0));
				stackSt = stacked ? interval : 0.f;
			}
			else
			{
				// Even N >= 4: inner pair (rank 0) stays at root, alternating outer pairs stack symmetrically
				const int pairRank = (i < centerIdx) ? (centerIdx - 1 - i) : (i - centerIdx);
				stackSt = ((pairRank % 2) == 1) ? interval : 0.f;
			}
			break;
		}
		}

		// Determine whether this voice belongs to the center anchor group or the outer wings
		bool isCenterGroup = false;
		if (voiceCount == 2)
		{
			// Never silence a 2-voice stack at extreme Blend settings
			isCenterGroup = false;
		}
		else if (isOdd)
		{
			isCenterGroup = (i == centerIdx);
		}
		else
		{
			isCenterGroup = (i == centerIdx - 1 || i == centerIdx);
		}

		const float rawWeight = (voiceCount == 2) ? 1.f : (isCenterGroup ? centerWeight : sideWeight);

		// Alternate L/R panning slightly for stacked modes or map smoothly across stereo field
		float pan = linearPos * width;
		// For 2-voice stack mode, keep stereo balanced by pulling pan slightly inward if needed
		if (voiceCount == 2 && (mode == Mode::Octave || mode == Mode::Fifth))
		{
			pan = linearPos * width * 0.7f;
		}

		specs[i].active = true;
		specs[i].detuneCents = curved * detuneCents + stackSt * 100.f;
		specs[i].stackSemitones = stackSt;
		specs[i].pan = std::clamp(pan, -1.f, 1.f);
		specs[i].gain = rawWeight;
		specs[i].scatterFrac = voiceScatterFraction(i, voiceCount);
		energySum += rawWeight * rawWeight;
	}

	const float norm = energySum > 1e-6f ? 1.f / std::sqrt(energySum) : 1.f;
	for (int i = 0; i < voiceCount; ++i)
	{
		specs[i].gain *= norm;
	}
	return specs;
}

//! Stereo ring buffer with 4-point Hermite cubic fractional reads and mono copy for WSOLA correlation
class StereoRingBuffer
{
public:
	void resize(std::size_t minLength)
	{
		std::size_t size = 1;
		while (size < minLength + 8) { size <<= 1; }
		m_left.assign(size, 0.f);
		m_right.assign(size, 0.f);
		m_mono.assign(size, 0.f);
		m_mask = size - 1;
		m_write = 0;
	}

	void clear()
	{
		std::fill(m_left.begin(), m_left.end(), 0.f);
		std::fill(m_right.begin(), m_right.end(), 0.f);
		std::fill(m_mono.begin(), m_mono.end(), 0.f);
		m_write = 0;
	}

	std::size_t capacity() const { return m_left.empty() ? 0 : m_left.size() - 8; }

	void write(float l, float r)
	{
		m_left[m_write] = l;
		m_right[m_write] = r;
		m_mono[m_write] = 0.5f * (l + r);
		m_write = (m_write + 1) & m_mask;
	}

	//! Integer mono tap @p delay samples behind the most recent write
	float readMonoInt(std::int64_t delay) const
	{
		const auto idx = static_cast<std::size_t>(static_cast<std::int64_t>(m_write) - 1 - delay) & m_mask;
		return m_mono[idx];
	}

	//! Fractional stereo read with 4-point cubic Hermite interpolation (supports delay down to 0)
	std::pair<float, float> readHermite(double delay) const
	{
		if (delay <= 0.0)
		{
			const auto i = (m_write - 1) & m_mask;
			return {m_left[i], m_right[i]};
		}
		const double maxDelay = static_cast<double>(capacity());
		delay = std::clamp(delay, 0.0, maxDelay);
		// m_write was incremented after write(), so the most recent sample sits at m_write - 1
		const double pos = static_cast<double>(m_write) - 1.0 - delay;
		if (delay < 2.0)
		{
			// Linear interpolation near zero delay so we never touch unwritten samples ahead of m_write - 1
			const auto base = static_cast<std::int64_t>(std::floor(pos));
			const float f = static_cast<float>(pos - static_cast<double>(base));
			const auto i0 = static_cast<std::size_t>(base) & m_mask;
			const auto i1 = static_cast<std::size_t>(base + 1) & m_mask;
			return {
				m_left[i0] + (m_left[i1] - m_left[i0]) * f,
				m_right[i0] + (m_right[i1] - m_right[i0]) * f
			};
		}

		const auto base = static_cast<std::int64_t>(std::floor(pos));
		const float f = static_cast<float>(pos - static_cast<double>(base));

		const auto i0 = static_cast<std::size_t>(base - 1) & m_mask;
		const auto i1 = static_cast<std::size_t>(base) & m_mask;
		const auto i2 = static_cast<std::size_t>(base + 1) & m_mask;
		const auto i3 = static_cast<std::size_t>(base + 2) & m_mask;

		auto interp = [f](float xm1, float x0, float x1, float x2) {
			const float c1 = 0.5f * (x1 - xm1);
			const float c2 = xm1 - 2.5f * x0 + 2.f * x1 - 0.5f * x2;
			const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
			return ((c3 * f + c2) * f + c1) * f + x0;
		};

		return {
			interp(m_left[i0], m_left[i1], m_left[i2], m_left[i3]),
			interp(m_right[i0], m_right[i1], m_right[i2], m_right[i3])
		};
	}

private:
	std::vector<float> m_left;
	std::vector<float> m_right;
	std::vector<float> m_mono;
	std::size_t m_mask = 0;
	std::size_t m_write = 0;
};

//! Parameters passed into the DetuneEngine
struct EngineParams
{
	int voices = 7;
	float detuneCents = 22.f;
	float blend = 0.65f;
	float width = 0.85f;
	Mode mode = Mode::Super;
	float scatterMs = 8.f;
	float drift = 0.15f;     //!< 0..1 organic per-voice pitch wander depth
	float driftRateHz = 0.6f;
	float grainMs = 40.f;    //!< pitch-shifter window length in ms
	float tone = 0.f;        //!< -1..+1 (warm lowpass to airy high-shelf)
	bool keepBass = false;   //!< keep <140 Hz clean & undetuned
};

//! Snapshot of live per-voice state exported for the GUI visualizer
struct LiveVoiceTelemetry
{
	float cents = 0.f;
	float pan = 0.f;
	float gain = 0.f;
	float stackSemitones = 0.f;
	bool active = false;
};

//! Multi-voice phase-aligned delay-line unison detune processor
class DetuneEngine
{
public:
	static constexpr float MaxGrainMs = 95.f;
	static constexpr float MaxScatterMs = 25.f;
	static constexpr float MaxSearchMs = 6.f;
	static constexpr float MaxDriftCents = 18.f;
	static constexpr float SafetySamples = 6.f;
	static constexpr float BassCrossoverHz = 140.f;

	DetuneEngine()
	{
		setSampleRate(48000.f);
	}

	void setSampleRate(float sampleRate)
	{
		m_sampleRate = std::max(sampleRate, 8000.f);
		const auto minBuffer = static_cast<std::size_t>(
			std::ceil((MaxGrainMs + MaxScatterMs + 2.f * MaxSearchMs + 10.f) * 0.001f * m_sampleRate));
		m_ring.resize(minBuffer);
		m_searchSamples = std::max(8, static_cast<int>(std::round(MaxSearchMs * 0.001f * m_sampleRate)));
		m_corrStride = std::max(1, static_cast<int>(std::round(m_sampleRate / 24000.f)));

		for (auto& f : m_bassSplit) { f.setCutoff(BassCrossoverHz, m_sampleRate); }
		m_toneLowpass[0].setCutoff(20000.f, m_sampleRate);
		m_toneLowpass[1].setCutoff(20000.f, m_sampleRate);
		m_toneShelf[0].setCutoff(2200.f, m_sampleRate);
		m_toneShelf[1].setCutoff(2200.f, m_sampleRate);

		m_grainSmoother.setTime(0.035f, m_sampleRate);
		m_keepBassSmoother.setTime(0.015f, m_sampleRate);
		m_toneSmoother.setTime(0.015f, m_sampleRate);

		for (int v = 0; v < MaxVoices; ++v)
		{
			m_voices[v].gainSmoother.setTime(0.015f, m_sampleRate);
			m_voices[v].panSmoother.setTime(0.015f, m_sampleRate);
			m_voices[v].scatterSmoother.setTime(0.025f, m_sampleRate);
			m_voices[v].centsSmoother.setTime(0.012f, m_sampleRate);
			m_voices[v].shifterMixSmoother.setTime(0.018f, m_sampleRate);
		}
		reset();
	}

	void reset()
	{
		m_ring.clear();
		for (auto& f : m_bassSplit) { f.reset(); }
		for (auto& f : m_toneLowpass) { f.reset(); }
		for (auto& f : m_toneShelf) { f.reset(); }

		// Stagger initial phases and drift oscillators deterministically with golden-ratio spacing
		// so voices never splice simultaneously and never drift in lockstep
		for (int v = 0; v < MaxVoices; ++v)
		{
			auto& st = m_voices[v];
			st.phase = std::fmod(static_cast<double>(v) * 0.61803398875 + 0.13, 1.0);
			st.alignOffset[0] = 0.0;
			st.alignOffset[1] = 0.0;
			st.samplesSinceAlign[0] = 0;
			st.samplesSinceAlign[1] = 0;
			st.lfoPhase = std::fmod(static_cast<double>(v) * 0.38196601125 + 0.07, 1.0);
			// Unique irrational-spaced rate multiplier in [0.76, 1.26]
			st.lfoRateMult = 0.76f + 0.50f * std::fmod(static_cast<float>(v) * 0.7548776662f + 0.19f, 1.f);
			st.gainSmoother.snap(0.f);
			st.panSmoother.snap(0.f);
			st.scatterSmoother.snap(0.f);
			st.centsSmoother.snap(0.f);
			st.shifterMixSmoother.snap(0.f);
		}
		m_grainSmoother.snap(40.f * 0.001f * m_sampleRate);
		m_keepBassSmoother.snap(0.f);
		m_toneSmoother.snap(0.f);
		m_layoutDirty = true;
		m_lastLowpassCutoff = 20000.f;
		m_primed = false;
	}

	//! Process one stereo frame and return the wet detuned stereo pair
	std::pair<float, float> process(float inL, float inR, const EngineParams& params)
	{
		if (m_layoutDirty || params.voices != m_cachedVoices || params.detuneCents != m_cachedDetune
			|| params.blend != m_cachedBlend || params.width != m_cachedWidth || params.mode != m_cachedMode)
		{
			m_cachedVoices = params.voices;
			m_cachedDetune = params.detuneCents;
			m_cachedBlend = params.blend;
			m_cachedWidth = params.width;
			m_cachedMode = params.mode;
			m_layout = computeVoiceLayout(params.voices, params.detuneCents, params.blend, params.width, params.mode);
			m_layoutDirty = false;
		}
		const auto& layout = m_layout;

		const float targetGrainSamples = std::clamp(params.grainMs, 15.f, MaxGrainMs) * 0.001f * m_sampleRate;
		const float targetScatterSamples = std::clamp(params.scatterMs, 0.f, MaxScatterMs) * 0.001f * m_sampleRate;
		const float targetKeepBass = params.keepBass ? 1.f : 0.f;
		const float targetTone = std::clamp(params.tone, -1.f, 1.f);
		const float driftDepthCents = std::clamp(params.drift, 0.f, 1.f) * MaxDriftCents;

		if (!m_primed)
		{
			m_grainSmoother.snap(targetGrainSamples);
			m_keepBassSmoother.snap(targetKeepBass);
			m_toneSmoother.snap(targetTone);
			for (int v = 0; v < MaxVoices; ++v)
			{
				m_voices[v].gainSmoother.snap(layout[v].gain);
				m_voices[v].panSmoother.snap(layout[v].pan);
				m_voices[v].scatterSmoother.snap(layout[v].scatterFrac * targetScatterSamples);
				m_voices[v].centsSmoother.snap(layout[v].detuneCents);
				const bool shifted = (std::abs(layout[v].detuneCents) > 0.02f) || (driftDepthCents > 0.02f);
				m_voices[v].shifterMixSmoother.snap(shifted ? 1.f : 0.f);
				if (!shifted)
				{
					m_voices[v].phase = 0.5;
					m_voices[v].alignOffset[0] = 0.0;
					m_voices[v].alignOffset[1] = 0.0;
				}
			}
			m_primed = true;
		}

		const double grainSamples = static_cast<double>(m_grainSmoother.next(targetGrainSamples));
		const float keepBassMix = m_keepBassSmoother.next(targetKeepBass);
		const float tone = m_toneSmoother.next(targetTone);

		// Optional clean bass split (<140 Hz stays untouched and is re-added after detuning)
		const float lowL = m_bassSplit[0].lowpass(inL);
		const float lowR = m_bassSplit[1].lowpass(inR);
		const float feedL = inL - lowL * keepBassMix;
		const float feedR = inR - lowR * keepBassMix;
		m_ring.write(feedL, feedR);

		const double baseDelay = static_cast<double>(SafetySamples + m_searchSamples);
		const double invSr = 1.0 / static_cast<double>(m_sampleRate);
		const double driftRate = static_cast<double>(std::max(params.driftRateHz, 0.01f));

		float sumL = 0.f;
		float sumR = 0.f;

		for (int v = 0; v < MaxVoices; ++v)
		{
			auto& st = m_voices[v];
			const auto& spec = layout[v];

			const float gain = st.gainSmoother.next(spec.gain);
			const float pan = st.panSmoother.next(spec.pan);
			const float scatter = st.scatterSmoother.next(spec.scatterFrac * targetScatterSamples);
			const float baseCents = st.centsSmoother.next(spec.detuneCents);

			// Advance each voice's independent organic drift oscillator
			st.lfoPhase += driftRate * static_cast<double>(st.lfoRateMult) * invSr;
			if (st.lfoPhase >= 1.0) { st.lfoPhase -= std::floor(st.lfoPhase); }
			const float lfoAngle = static_cast<float>(st.lfoPhase * 2.0 * std::numbers::pi);
			const float lfo = 0.72f * std::sin(lfoAngle)
				+ 0.28f * std::sin(lfoAngle * 1.618034f + static_cast<float>(v) * 1.1f);

			const float liveCents = baseCents + lfo * driftDepthCents;

			m_telemetry[v].cents = liveCents;
			m_telemetry[v].pan = pan;
			m_telemetry[v].gain = gain;
			m_telemetry[v].stackSemitones = spec.stackSemitones;
			m_telemetry[v].active = spec.active;

			if (gain < 1e-5f && spec.gain < 1e-5f) { continue; }

			// Smoothly bypass the dual-head shifter for exact unity-pitch voices (e.g. center voice
			// with drift == 0, or 1-voice bypass) so there is zero comb filtering or latency on dry center.
			const bool needsShifter = (std::abs(baseCents) > 0.02f) || (driftDepthCents > 0.02f);
			const float shifterMix = st.shifterMixSmoother.next(needsShifter ? 1.f : 0.f);

			float cleanL = 0.f;
			float cleanR = 0.f;
			if (shifterMix < 0.9999f)
			{
				if (scatter < 1e-4f)
				{
					cleanL = feedL;
					cleanR = feedR;
				}
				else
				{
					const auto [cl, cr] = m_ring.readHermite(static_cast<double>(scatter));
					cleanL = cl;
					cleanR = cr;
				}
				if (shifterMix < 1e-4f)
				{
					// Park phase cleanly at single-head peak so re-engaging shifter starts click-free
					st.phase = 0.5;
					st.alignOffset[0] = 0.0;
					st.alignOffset[1] = 0.0;
				}
			}

			float shiftL = 0.f;
			float shiftR = 0.f;
			if (shifterMix > 1e-4f)
			{
				// Pitch shift ratio & continuous signed phase advance
				const double ratio = std::exp2(static_cast<double>(liveCents) / 1200.0);
				const double prevPhase0 = st.phase;

				const double deltaPhase = (1.0 - ratio) / grainSamples;
				double phase0 = prevPhase0 + deltaPhase;
				bool wrapped0 = false;
				if (phase0 >= 1.0) { phase0 -= std::floor(phase0); wrapped0 = true; }
				else if (phase0 < 0.0) { phase0 -= std::floor(phase0); wrapped0 = true; }

				double phase1 = phase0 + 0.5;
				if (phase1 >= 1.0) { phase1 -= 1.0; }
				const bool wrapped1 = !wrapped0
					&& ((prevPhase0 < 0.5 && phase0 >= 0.5) || (prevPhase0 >= 0.5 && phase0 < 0.5));
				st.phase = phase0;

				st.samplesSinceAlign[0]++;
				st.samplesSinceAlign[1]++;
				const int alignCooldown = std::max(16, static_cast<int>(grainSamples * 0.25));

				const double voiceBaseDelay = baseDelay + static_cast<double>(scatter);

				// Phase-align whichever head just wrapped (its Hann window weight is ~0 -> click-free!)
				if (wrapped0 && st.samplesSinceAlign[0] >= alignCooldown)
				{
					const double otherDelay = voiceBaseDelay + st.alignOffset[1] + phase1 * grainSamples;
					const double nomDelay = voiceBaseDelay + phase0 * grainSamples;
					st.alignOffset[0] = findBestAlignment(otherDelay, nomDelay);
					st.samplesSinceAlign[0] = 0;
				}
				if (wrapped1 && st.samplesSinceAlign[1] >= alignCooldown)
				{
					const double otherDelay = voiceBaseDelay + st.alignOffset[0] + phase0 * grainSamples;
					const double nomDelay = voiceBaseDelay + phase1 * grainSamples;
					st.alignOffset[1] = findBestAlignment(otherDelay, nomDelay);
					st.samplesSinceAlign[1] = 0;
				}

				// Exact complementary Hann windows: sin^2(pi * u0) + sin^2(pi * (u0 + 0.5)) == 1.0
				const float s0 = std::sin(static_cast<float>(phase0 * std::numbers::pi));
				const float w0 = s0 * s0;
				const float w1 = 1.f - w0;

				if (w0 > 1e-6f)
				{
					const double d0 = voiceBaseDelay + st.alignOffset[0] + phase0 * grainSamples;
					const auto [l0, r0] = m_ring.readHermite(d0);
					shiftL += l0 * w0;
					shiftR += r0 * w0;
				}
				if (w1 > 1e-6f)
				{
					const double d1 = voiceBaseDelay + st.alignOffset[1] + phase1 * grainSamples;
					const auto [l1, r1] = m_ring.readHermite(d1);
					shiftL += l1 * w1;
					shiftR += r1 * w1;
				}
			}

			const float vL = cleanL + (shiftL - cleanL) * shifterMix;
			const float vR = cleanR + (shiftR - cleanR) * shifterMix;

			// Stereo-preserving equal-power panner:
			// At pan == 0, preserves full input stereo image (vL, vR).
			// As |pan| -> 1, collapses side smoothly and pans mid with constant power so no channel is lost.
			const float mid = 0.5f * (vL + vR);
			const float side = 0.5f * (vL - vR) * (1.f - std::abs(pan));
			const float angle = (pan + 1.f) * (std::numbers::pi_v<float> * 0.25f);
			const float panL = std::cos(angle) * std::numbers::sqrt2_v<float>;
			const float panR = std::sin(angle) * std::numbers::sqrt2_v<float>;

			sumL += (mid * panL + side) * gain;
			sumR += (mid * panR - side) * gain;
		}

		// Tone shaping on the wet unison cloud:
		//   tone < 0 -> smooth warm lowpass rolloff (20 kHz down to 1.1 kHz)
		//   tone > 0 -> gentle high-shelf air shimmer (+0 to +6 dB above 2.2 kHz)
		if (tone < -1e-3f)
		{
			const float darkness = -tone;
			const float cutoff = 20000.f * std::pow(1100.f / 20000.f, darkness);
			if (std::abs(cutoff - m_lastLowpassCutoff) > 0.5f)
			{
				m_toneLowpass[0].setCutoff(cutoff, m_sampleRate);
				m_toneLowpass[1].setCutoff(cutoff, m_sampleRate);
				m_lastLowpassCutoff = cutoff;
			}
			sumL = m_toneLowpass[0].lowpass(sumL);
			sumR = m_toneLowpass[1].lowpass(sumR);
		}
		else if (tone > 1e-3f)
		{
			const float airGain = tone * 0.85f;
			sumL += m_toneShelf[0].highpass(sumL) * airGain;
			sumR += m_toneShelf[1].highpass(sumR) * airGain;
		}
		else
		{
			// Keep filter states warm so sweeping through 0 is smooth
			m_toneLowpass[0].lowpass(sumL);
			m_toneLowpass[1].lowpass(sumR);
			m_toneShelf[0].highpass(sumL);
			m_toneShelf[1].highpass(sumR);
		}

		// Re-inject clean low end if Keep Bass is active
		sumL += lowL * keepBassMix;
		sumR += lowR * keepBassMix;

		return {sumL, sumR};
	}

	const std::array<LiveVoiceTelemetry, MaxVoices>& telemetry() const { return m_telemetry; }
	float sampleRate() const { return m_sampleRate; }

private:
	struct VoiceState
	{
		double phase = 0.0;
		double alignOffset[2] = {0.0, 0.0};
		int samplesSinceAlign[2] = {0, 0};
		double lfoPhase = 0.0;
		float lfoRateMult = 1.f;
		dsp::Smoother gainSmoother;
		dsp::Smoother panSmoother;
		dsp::Smoother scatterSmoother;
		dsp::Smoother centsSmoother;
		dsp::Smoother shifterMixSmoother;
	};

	//! WSOLA cross-correlation search: find offset in [-m_searchSamples, +m_searchSamples]
	//! so the wrapping head enters in-phase with the currently active head.
	double findBestAlignment(double refDelay, double nomDelay) const
	{
		const auto refInt = static_cast<std::int64_t>(std::llround(refDelay));
		const auto nomInt = static_cast<std::int64_t>(std::llround(nomDelay));
		const int stride = m_corrStride;
		constexpr int Taps = 24;

		// Ensure template window doesn't touch future samples
		const std::int64_t minValidDelay = static_cast<std::int64_t>(SafetySamples) + Taps * stride;
		const std::int64_t maxValidDelay = static_cast<std::int64_t>(m_ring.capacity()) - Taps * stride;
		if (refInt < minValidDelay || refInt > maxValidDelay) { return 0.0; }

		float refEnergy = 0.f;
		std::array<float, Taps> refBuf{};
		for (int k = 0; k < Taps; ++k)
		{
			const float s = m_ring.readMonoInt(refInt + k * stride);
			refBuf[k] = s;
			refEnergy += s * s;
		}
		if (refEnergy < 1e-7f) { return 0.0; }

		const int step = std::max(2, stride * 2);
		int bestDelta = 0;
		float bestScore = -2.f;

		for (int delta = -m_searchSamples; delta <= m_searchSamples; delta += step)
		{
			const std::int64_t cand = nomInt + delta;
			if (cand < minValidDelay || cand > maxValidDelay) { continue; }

			float dot = 0.f;
			float candEnergy = 0.f;
			for (int k = 0; k < Taps; ++k)
			{
				const float c = m_ring.readMonoInt(cand + k * stride);
				dot += refBuf[k] * c;
				candEnergy += c * c;
			}
			const float denom = std::sqrt(refEnergy * candEnergy) + 1e-9f;
			const float score = dot / denom;
			if (score > bestScore)
			{
				bestScore = score;
				bestDelta = delta;
			}
		}

		// Fine 1-sample refinement around the coarse winner
		int refined = bestDelta;
		for (int delta = bestDelta - step + 1; delta <= bestDelta + step - 1; ++delta)
		{
			if (delta < -m_searchSamples || delta > m_searchSamples || delta == bestDelta) { continue; }
			const std::int64_t cand = nomInt + delta;
			if (cand < minValidDelay || cand > maxValidDelay) { continue; }

			float dot = 0.f;
			float candEnergy = 0.f;
			for (int k = 0; k < Taps; ++k)
			{
				const float c = m_ring.readMonoInt(cand + k * stride);
				dot += refBuf[k] * c;
				candEnergy += c * c;
			}
			const float score = dot / (std::sqrt(refEnergy * candEnergy) + 1e-9f);
			if (score > bestScore)
			{
				bestScore = score;
				refined = delta;
			}
		}

		return static_cast<double>(refined);
	}

	float m_sampleRate = 48000.f;
	int m_searchSamples = 288;
	int m_corrStride = 2;
	bool m_primed = false;

	bool m_layoutDirty = true;
	int m_cachedVoices = 0;
	float m_cachedDetune = -1.f;
	float m_cachedBlend = -1.f;
	float m_cachedWidth = -1.f;
	Mode m_cachedMode = Mode::Super;
	std::array<VoiceSpec, MaxVoices> m_layout{};
	float m_lastLowpassCutoff = 20000.f;

	StereoRingBuffer m_ring;
	std::array<VoiceState, MaxVoices> m_voices{};
	std::array<LiveVoiceTelemetry, MaxVoices> m_telemetry{};

	std::array<dsp::OnePole, 2> m_bassSplit{};
	std::array<dsp::OnePole, 2> m_toneLowpass{};
	std::array<dsp::OnePole, 2> m_toneShelf{};

	dsp::Smoother m_grainSmoother;
	dsp::Smoother m_keepBassSmoother;
	dsp::Smoother m_toneSmoother;
};

} // namespace lmms::detune

#endif // LMMS_DETUNE_DSP_H
