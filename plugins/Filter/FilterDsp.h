/*
 * FilterDsp.h - Serum/Vital-inspired multi-topology filter engine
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

#ifndef LMMS_SINGLE_FILTER_DSP_H
#define LMMS_SINGLE_FILTER_DSP_H

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <utility>
#include <vector>

#include "ModernDsp.h"

namespace lmms::singlefilter
{

enum class FilterCategory : int
{
	Analog = 0,  //!< MG ladder & dirty analog filters
	Clean = 1,   //!< Surgical Low Cut / High Cut / BP / Notch / Peak / AP
	Morph = 2,   //!< Continuous morph & dual-band spread filters
	Formant = 3, //!< Vocal vowel formant filters
	Fx = 4,      //!< Tuned Comb & Allpass Phaser
	Count = 5
};

enum class FilterType : int
{
	// Analog / MG
	MgLow12 = 0,
	MgLow18,
	MgLow24,
	MgHigh12,
	MgHigh24,
	MgBand12,
	DirtyLow12,
	DirtyLow24,

	// Clean / Surgical
	LowCut12,
	LowCut24,
	HighCut12,
	HighCut24,
	BandPass12,
	BandPass24,
	Notch12,
	Notch24,
	Peak,
	AllPass,

	// Morph / Multi
	MorphLpBpHp,
	MorphLpNotchHp,
	Morph24,
	BandSpread,

	// Formant
	FormantI,
	FormantII,

	// Comb & Phaser
	CombPlus,
	CombMinus,
	Phaser4,
	Phaser8,

	Count
};

constexpr int NumFilterTypes = static_cast<int>(FilterType::Count);

inline FilterCategory categoryOf(FilterType type)
{
	const int idx = static_cast<int>(type);
	if (idx <= static_cast<int>(FilterType::DirtyLow24)) { return FilterCategory::Analog; }
	if (idx <= static_cast<int>(FilterType::AllPass)) { return FilterCategory::Clean; }
	if (idx <= static_cast<int>(FilterType::BandSpread)) { return FilterCategory::Morph; }
	if (idx <= static_cast<int>(FilterType::FormantII)) { return FilterCategory::Formant; }
	return FilterCategory::Fx;
}

inline FilterType firstFilterInCategory(FilterCategory cat)
{
	switch (cat)
	{
	case FilterCategory::Analog: return FilterType::MgLow24;
	case FilterCategory::Clean: return FilterType::LowCut24;
	case FilterCategory::Morph: return FilterType::MorphLpBpHp;
	case FilterCategory::Formant: return FilterType::FormantI;
	case FilterCategory::Fx: return FilterType::CombPlus;
	default: return FilterType::MgLow24;
	}
}

enum class LfoShape : int
{
	Sine = 0,
	Triangle,
	SawUp,
	SawDown,
	Square,
	SampleHold,
	Count
};

inline float lfoSample(LfoShape shape, float phase)
{
	phase = phase - std::floor(phase);
	switch (shape)
	{
	case LfoShape::Sine:
		return std::sin(2.f * std::numbers::pi_v<float> * phase);
	case LfoShape::Triangle:
		return phase < 0.25f ? phase * 4.f
			: (phase < 0.75f ? 2.f - phase * 4.f : phase * 4.f - 4.f);
	case LfoShape::SawUp:
		return 2.f * phase - 1.f;
	case LfoShape::SawDown:
		return 1.f - 2.f * phase;
	case LfoShape::Square:
		return phase < 0.5f ? 1.f : -1.f;
	default:
		return 0.f;
	}
}

//! Cytomic / Andy Simper TPT zero-delay-feedback state-variable filter stage
class SvfStage
{
public:
	struct Output
	{
		float lp = 0.f;
		float bp = 0.f;
		float hp = 0.f;
		float notch = 0.f;
		float allpass = 0.f;
	};

	void reset() { m_ic1 = 0.f; m_ic2 = 0.f; }

	void setCoeffs(float freq, float k, float sampleRate)
	{
		const float fc = std::clamp(freq, 10.f, sampleRate * 0.475f);
		m_g = std::tan(std::numbers::pi_v<float> * fc / sampleRate);
		m_k = std::clamp(k, 0.035f, 4.f);
		m_a1 = 1.f / (1.f + m_g * (m_g + m_k));
		m_a2 = m_g * m_a1;
		m_a3 = m_g * m_a2;
	}

	Output process(float x, bool dirty = false)
	{
		const float v3 = x - m_ic2;
		const float v1 = m_a1 * m_ic1 + m_a2 * v3;
		const float v2 = m_ic2 + m_a2 * m_ic1 + m_a3 * v3;
		float next1 = 2.f * v1 - m_ic1;
		float next2 = 2.f * v2 - m_ic2;
		if (dirty)
		{
			// Soft asymmetric saturation in the integrator states for Vital-like dirty grit
			next1 = std::tanh(next1 * 1.15f + 0.04f * next1 * next1) / 1.15f;
			next2 = std::tanh(next2 * 1.05f) / 1.05f;
		}
		m_ic1 = std::clamp(next1, -16.f, 16.f);
		m_ic2 = std::clamp(next2, -16.f, 16.f);

		const float hp = x - m_k * v1 - v2;
		const float notch = x - m_k * v1;
		const float allpass = x - 2.f * m_k * v1;
		return {v2, v1, hp, notch, allpass};
	}

	float k() const { return m_k; }

private:
	float m_g = 0.f;
	float m_k = 1.414f;
	float m_a1 = 1.f;
	float m_a2 = 0.f;
	float m_a3 = 0.f;
	float m_ic1 = 0.f;
	float m_ic2 = 0.f;
};


//! 2x oversampled ZDF 4-pole Transistor Ladder with Oberheim/Xpander pole mixing
class LadderFilter
{
public:
	void reset()
	{
		m_s.fill(0.f);
		m_prevIn = 0.f;
	}

	float process(float x, FilterType type, float freq, float res, float morph, float sampleRate)
	{
		const float osRate = sampleRate * 2.f;
		const float fc = std::clamp(freq, 10.f, sampleRate * 0.46f);
		const float g = std::tan(std::numbers::pi_v<float> * fc / osRate);
		const float G = g / (1.f + g);
		const float G2 = G * G;
		const float G3 = G2 * G;
		const float G4 = G2 * G2;

		// Resonance feedback approaches self-oscillation smoothly at res = 1.0
		const float k = std::clamp(res, 0.f, 1.f) * 3.92f;
		// Morph acts as bass-compensation / analog fatness on MG filters
		const float bassComp = 0.45f * std::clamp(morph, 0.f, 1.f);

		float outSum = 0.f;
		for (int os = 0; os < 2; ++os)
		{
			const float in = (os == 0) ? 0.5f * (m_prevIn + x) : x;
			const float S = G3 * m_s[0] + G2 * m_s[1] + G * m_s[2] + m_s[3];
			float u = (in * (1.f + k * bassComp) - k * S) / (1.f + k * G4);
			// Soft transistor-pair clipping keeps high resonance warm and musical
			u = std::tanh(u);

			float y[5];
			y[0] = u;
			for (int i = 0; i < 4; ++i)
			{
				const float v = (y[i] - m_s[i]) * G;
				const float lp = v + m_s[i];
				m_s[i] = std::clamp(lp + v, -12.f, 12.f);
				y[i + 1] = lp;
			}

			switch (type)
			{
			case FilterType::MgLow12:
				outSum += y[2];
				break;
			case FilterType::MgLow18:
				outSum += y[3];
				break;
			case FilterType::MgLow24:
				outSum += y[4];
				break;
			case FilterType::MgHigh12:
				outSum += y[0] - 2.f * y[1] + y[2];
				break;
			case FilterType::MgHigh24:
				outSum += y[0] - 4.f * y[1] + 6.f * y[2] - 4.f * y[3] + y[4];
				break;
			case FilterType::MgBand12:
				outSum += 2.f * (y[1] - y[2]);
				break;
			default:
				outSum += y[4];
				break;
			}
		}
		m_prevIn = x;
		return outSum * 0.5f;
	}

private:
	std::array<float, 4> m_s{};
	float m_prevIn = 0.f;
};


//! Parallel ZDF vocal formant filter bank (3-band Formant I, 4-band Formant II)
class FormantBank
{
public:
	void reset()
	{
		for (auto& s : m_bands) { s.reset(); }
	}

	float process(float x, bool fourBand, float cutoffHz, float res, float morph, float sampleRate)
	{
		// Classic sung vowel formant table: A, E, I, O, U
		static constexpr float Freqs[5][4] = {
			{730.f, 1090.f, 2440.f, 3400.f}, // A
			{530.f, 1840.f, 2480.f, 3520.f}, // E
			{270.f, 2290.f, 3010.f, 3700.f}, // I
			{570.f,  840.f, 2410.f, 3300.f}, // O
			{300.f,  870.f, 2240.f, 3200.f}  // U
		};
		static constexpr float Gains[5][4] = {
			{1.00f, 0.72f, 0.36f, 0.22f},
			{1.00f, 0.80f, 0.45f, 0.26f},
			{1.00f, 0.68f, 0.42f, 0.24f},
			{1.00f, 0.74f, 0.28f, 0.18f},
			{1.00f, 0.58f, 0.22f, 0.16f}
		};

		// Map log cutoff [20..20000 Hz] across vowels A -> E -> I -> O -> U
		const float norm = std::clamp(std::log(std::clamp(cutoffHz, 20.f, 20000.f) / 20.f) / std::log(1000.f), 0.f, 1.f);
		const float pos = norm * 4.f;
		const int idx0 = std::min(static_cast<int>(pos), 3);
		const int idx1 = idx0 + 1;
		const float frac = pos - static_cast<float>(idx0);

		// Morph shifts vocal tract size (±1 octave)
		const float tractScale = std::exp2((std::clamp(morph, 0.f, 1.f) - 0.5f) * 2.f);
		const float baseQ = 3.5f + std::clamp(res, 0.f, 1.f) * 16.5f;
		const int numBands = fourBand ? 4 : 3;

		float sum = 0.f;
		for (int b = 0; b < numBands; ++b)
		{
			const float f = std::lerp(Freqs[idx0][b], Freqs[idx1][b], frac) * tractScale;
			const float g = std::lerp(Gains[idx0][b], Gains[idx1][b], frac);
			const float q = baseQ * (b == 0 ? 0.85f : (b == 1 ? 1.0f : 1.15f));
			const float k = 1.f / q;
			m_bands[b].setCoeffs(f, k, sampleRate);
			const auto out = m_bands[b].process(x);
			// Multiply by k for constant peak gain independent of Q
			sum += out.bp * k * g;
		}
		return sum * (fourBand ? 0.9f : 1.05f);
	}

private:
	std::array<SvfStage, 4> m_bands;
};


//! Tuned Comb filter (+ and - polarity) with feedback damping
class CombFilter
{
public:
	void setSampleRate(float sampleRate)
	{
		m_sampleRate = sampleRate;
		// Enough for down to 16 Hz
		m_delay.resize(static_cast<std::size_t>(std::ceil(sampleRate / 16.f)) + 16);
		reset();
	}

	void reset()
	{
		m_delay.clear();
		m_damp.reset();
	}

	float process(float x, bool negative, float freq, float res, float morph)
	{
		if (m_delay.capacity() < 8) { setSampleRate(m_sampleRate); }
		const float fc = std::clamp(freq, 20.f, m_sampleRate * 0.45f);
		const float delaySamples = std::clamp(m_sampleRate / fc, 2.f, static_cast<float>(m_delay.capacity()));

		// Morph damps high frequencies in the comb feedback loop (20 kHz -> 600 Hz)
		const float dampFreq = 20000.f * std::pow(0.03f, std::clamp(morph, 0.f, 1.f));
		m_damp.setCutoff(dampFreq, m_sampleRate);

		const float delayed = m_damp.lowpass(m_delay.read(delaySamples));
		const float fb = (negative ? -1.f : 1.f) * std::clamp(res, 0.f, 1.f) * 0.93f;
		const float fed = std::tanh(x + delayed * fb);
		m_delay.write(fed);
		// Normalize slightly at high feedback so output remains balanced
		return (x + delayed * (negative ? -0.85f : 0.85f)) * (1.f / (1.f + std::abs(fb) * 0.45f));
	}

private:
	float m_sampleRate = 44100.f;
	dsp::DelayLine m_delay;
	dsp::OnePole m_damp;
};


//! Multi-stage TPT allpass phaser (4-stage and 8-stage)
class PhaserFilter
{
public:
	void reset()
	{
		m_z.fill(0.f);
		m_fbState = 0.f;
	}

	float process(float x, int stages, float freq, float res, float morph, float sampleRate)
	{
		const float fb = std::clamp(res, 0.f, 1.f) * 0.86f;
		// Morph spreads the allpass pole frequencies apart for wider vocal/phaser sweeps
		const float spread = std::clamp(morph, 0.f, 1.f) * 1.5f;
		float sig = std::tanh(x + m_fbState * fb);

		const int n = std::clamp(stages, 2, 8);
		for (int i = 0; i < n; ++i)
		{
			const float offset = (static_cast<float>(i) / static_cast<float>(n - 1) - 0.5f) * spread;
			const float f = std::clamp(freq * std::exp2(offset), 15.f, sampleRate * 0.47f);
			const float g = std::tan(std::numbers::pi_v<float> * f / sampleRate);
			const float G = g / (1.f + g);

			const float v = (sig - m_z[i]) * G;
			const float lp = v + m_z[i];
			m_z[i] = std::clamp(lp + v, -12.f, 12.f);
			// First-order allpass: 2*LP - in
			sig = 2.f * lp - sig;
		}
		m_fbState = sig;
		return 0.5f * (x + sig);
	}

private:
	std::array<float, 8> m_z{};
	float m_fbState = 0.f;
};


//! Single-channel filter voice supporting every FilterType
class FilterVoice
{
public:
	void setSampleRate(float sampleRate)
	{
		m_sampleRate = std::max(sampleRate, 8000.f);
		m_comb.setSampleRate(m_sampleRate);
		reset();
	}

	void reset()
	{
		m_svf1.reset();
		m_svf2.reset();
		m_ladder.reset();
		m_formant.reset();
		m_comb.reset();
		m_phaser.reset();
	}

	float process(float x, FilterType type, float cutoffHz, float res, float morph)
	{
		res = std::clamp(res, 0.f, 1.f);
		morph = std::clamp(morph, 0.f, 1.f);
		// Map normalized resonance [0..1] to SVF damping k [2.0 .. 0.05]
		const float svfK = std::clamp(2.f - res * 1.95f, 0.05f, 2.f);
		// Gentler per-stage k for 24 dB cascaded SVF stages
		const float svfK24 = std::clamp(1.65f - res * 1.56f, 0.09f, 1.65f);

		switch (type)
		{
		case FilterType::MgLow12:
		case FilterType::MgLow18:
		case FilterType::MgLow24:
		case FilterType::MgHigh12:
		case FilterType::MgHigh24:
		case FilterType::MgBand12:
			return m_ladder.process(x, type, cutoffHz, res, morph, m_sampleRate);

		case FilterType::DirtyLow12:
			m_svf1.setCoeffs(cutoffHz, svfK, m_sampleRate);
			return m_svf1.process(x, true).lp;

		case FilterType::DirtyLow24:
			m_svf1.setCoeffs(cutoffHz, svfK24, m_sampleRate);
			m_svf2.setCoeffs(cutoffHz, svfK24, m_sampleRate);
			return m_svf2.process(m_svf1.process(x, true).lp, true).lp;

		case FilterType::LowCut12:
			m_svf1.setCoeffs(cutoffHz, svfK, m_sampleRate);
			return m_svf1.process(x).hp;

		case FilterType::LowCut24:
			m_svf1.setCoeffs(cutoffHz, svfK24, m_sampleRate);
			m_svf2.setCoeffs(cutoffHz, svfK24, m_sampleRate);
			return m_svf2.process(m_svf1.process(x).hp).hp;

		case FilterType::HighCut12:
			m_svf1.setCoeffs(cutoffHz, svfK, m_sampleRate);
			return m_svf1.process(x).lp;

		case FilterType::HighCut24:
			m_svf1.setCoeffs(cutoffHz, svfK24, m_sampleRate);
			m_svf2.setCoeffs(cutoffHz, svfK24, m_sampleRate);
			return m_svf2.process(m_svf1.process(x).lp).lp;

		case FilterType::BandPass12:
		{
			m_svf1.setCoeffs(cutoffHz, svfK, m_sampleRate);
			const auto o = m_svf1.process(x);
			return o.bp * svfK;
		}

		case FilterType::BandPass24:
		{
			m_svf1.setCoeffs(cutoffHz, svfK24, m_sampleRate);
			m_svf2.setCoeffs(cutoffHz, svfK24, m_sampleRate);
			const float s1 = m_svf1.process(x).bp * svfK24;
			return m_svf2.process(s1).bp * svfK24;
		}

		case FilterType::Notch12:
			m_svf1.setCoeffs(cutoffHz, svfK, m_sampleRate);
			return m_svf1.process(x).notch;

		case FilterType::Notch24:
			m_svf1.setCoeffs(cutoffHz, svfK24, m_sampleRate);
			m_svf2.setCoeffs(cutoffHz, svfK24, m_sampleRate);
			return m_svf2.process(m_svf1.process(x).notch).notch;

		case FilterType::Peak:
		{
			// Peaking bell: resonance boosts up to +18 dB (or cuts when morph < 0.5)
			const float bellK = std::clamp(1.8f - res * 1.6f, 0.16f, 1.8f);
			m_svf1.setCoeffs(cutoffHz, bellK, m_sampleRate);
			const auto o = m_svf1.process(x);
			const float gainAmt = (morph - 0.5f) * 2.f; // -1..+1
			const float boost = (0.35f + res * 2.65f) * (std::abs(gainAmt) < 0.02f ? 1.f : (gainAmt >= 0.f ? 1.f + gainAmt : -0.7f * (-gainAmt)));
			return x + o.bp * bellK * boost;
		}

		case FilterType::AllPass:
			m_svf1.setCoeffs(cutoffHz, svfK, m_sampleRate);
			return m_svf1.process(x).allpass;

		case FilterType::MorphLpBpHp:
		{
			m_svf1.setCoeffs(cutoffHz, svfK, m_sampleRate);
			const auto o = m_svf1.process(x);
			const float bpNorm = o.bp * svfK;
			if (morph < 0.5f)
			{
				const float t = morph * 2.f;
				return std::lerp(o.lp, bpNorm, t);
			}
			const float t = (morph - 0.5f) * 2.f;
			return std::lerp(bpNorm, o.hp, t);
		}

		case FilterType::MorphLpNotchHp:
		{
			m_svf1.setCoeffs(cutoffHz, svfK, m_sampleRate);
			const auto o = m_svf1.process(x);
			if (morph < 0.5f)
			{
				const float t = morph * 2.f;
				return std::lerp(o.lp, o.notch, t);
			}
			const float t = (morph - 0.5f) * 2.f;
			return std::lerp(o.notch, o.hp, t);
		}

		case FilterType::Morph24:
		{
			m_svf1.setCoeffs(cutoffHz, svfK24, m_sampleRate);
			m_svf2.setCoeffs(cutoffHz, svfK24, m_sampleRate);
			const auto o1 = m_svf1.process(x);
			float s1 = 0.f;
			if (morph < 0.5f)
			{
				s1 = std::lerp(o1.lp, o1.bp * svfK24, morph * 2.f);
			}
			else
			{
				s1 = std::lerp(o1.bp * svfK24, o1.hp, (morph - 0.5f) * 2.f);
			}
			const auto o2 = m_svf2.process(s1);
			if (morph < 0.5f)
			{
				return std::lerp(o2.lp, o2.bp * svfK24, morph * 2.f);
			}
			return std::lerp(o2.bp * svfK24, o2.hp, (morph - 0.5f) * 2.f);
		}

		case FilterType::BandSpread:
		{
			// Two parallel resonant bandpasses spread symmetrically around cutoffHz
			const float octSpread = morph * 2.0f;
			const float fLow = std::clamp(cutoffHz * std::exp2(-octSpread), 20.f, m_sampleRate * 0.46f);
			const float fHigh = std::clamp(cutoffHz * std::exp2(octSpread), 20.f, m_sampleRate * 0.46f);
			const float k = std::clamp(1.2f - res * 1.12f, 0.06f, 1.2f);
			m_svf1.setCoeffs(fLow, k, m_sampleRate);
			m_svf2.setCoeffs(fHigh, k, m_sampleRate);
			return 0.65f * (m_svf1.process(x).bp * k + m_svf2.process(x).bp * k);
		}

		case FilterType::FormantI:
			return m_formant.process(x, false, cutoffHz, res, morph, m_sampleRate);

		case FilterType::FormantII:
			return m_formant.process(x, true, cutoffHz, res, morph, m_sampleRate);

		case FilterType::CombPlus:
			return m_comb.process(x, false, cutoffHz, res, morph);

		case FilterType::CombMinus:
			return m_comb.process(x, true, cutoffHz, res, morph);

		case FilterType::Phaser4:
			return m_phaser.process(x, 4, cutoffHz, res, morph, m_sampleRate);

		case FilterType::Phaser8:
			return m_phaser.process(x, 8, cutoffHz, res, morph, m_sampleRate);

		default:
			return x;
		}
	}

private:
	float m_sampleRate = 44100.f;
	SvfStage m_svf1;
	SvfStage m_svf2;
	LadderFilter m_ladder;
	FormantBank m_formant;
	CombFilter m_comb;
	PhaserFilter m_phaser;
};


//! Measure exact linear-regime magnitude response (dB) at log-spaced frequencies for UI plotting & tests
inline std::vector<float> measureResponseDb(
	FilterType type, float cutoffHz, float res, float morph, float sampleRate,
	int points = 160, double minFreq = 20.0, double maxFreq = 20000.0)
{
	constexpr int IrLength = 2048;
	constexpr float Impulse = 0.005f; // small enough to stay in linear regime of tanh/ladder

	FilterVoice voice;
	voice.setSampleRate(sampleRate);

	std::array<float, IrLength> ir{};
	for (int n = 0; n < IrLength; ++n)
	{
		ir[n] = voice.process(n == 0 ? Impulse : 0.f, type, cutoffHz, res, morph) / Impulse;
	}

	std::vector<float> responseDb(static_cast<std::size_t>(points));
	for (int i = 0; i < points; ++i)
	{
		const double freq = minFreq * std::pow(maxFreq / minFreq, static_cast<double>(i) / std::max(points - 1, 1));
		const auto step = std::polar(1.0, -2.0 * std::numbers::pi * freq / static_cast<double>(sampleRate));
		std::complex<double> phasor = 1.0;
		std::complex<double> sum = 0.0;
		for (int n = 0; n < IrLength; ++n)
		{
			sum += static_cast<double>(ir[n]) * phasor;
			phasor *= step;
		}
		responseDb[static_cast<std::size_t>(i)] = static_cast<float>(20.0 * std::log10(std::max(std::abs(sum), 1e-6)));
	}
	return responseDb;
}

} // namespace lmms::singlefilter

#endif // LMMS_SINGLE_FILTER_DSP_H
