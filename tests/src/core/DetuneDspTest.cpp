/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <cmath>
#include <numbers>
#include <vector>

#include "../../../plugins/Detune/DetuneDsp.h"

using namespace lmms::detune;

class DetuneDspTest : public QObject
{
	Q_OBJECT

	static constexpr float Rate = 48000.f;

	//! Hann-windowed DFT magnitude at a single frequency
	static double magnitudeAt(const std::vector<float>& x, std::size_t start, int length, double freqHz)
	{
		double re = 0.0, im = 0.0;
		for (int i = 0; i < length; ++i)
		{
			const double w = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * i / length);
			const double angle = 2.0 * std::numbers::pi * freqHz * i / Rate;
			re += x[start + i] * w * std::cos(angle);
			im += x[start + i] * w * std::sin(angle);
		}
		return std::hypot(re, im) / length;
	}

private slots:
	void singleVoiceZeroDetunePassesThroughCleanly()
	{
		DetuneEngine engine;
		engine.setSampleRate(Rate);

		EngineParams p;
		p.voices = 1;
		p.detuneCents = 0.f;
		p.drift = 0.f;
		p.scatterMs = 0.f;
		p.tone = 0.f;
		p.keepBass = false;

		for (int i = 0; i < 4096; ++i)
		{
			const float l = 0.5f * std::sin(2.f * std::numbers::pi_v<float> * 220.f * i / Rate);
			const float r = 0.4f * std::cos(2.f * std::numbers::pi_v<float> * 330.f * i / Rate);
			const auto [outL, outR] = engine.process(l, r, p);
			QVERIFY(std::abs(outL - l) < 1e-5f);
			QVERIFY(std::abs(outR - r) < 1e-5f);
		}
	}

	void voiceLayoutEqualPowerAndCurves()
	{
		for (int n = 1; n <= MaxVoices; ++n)
		{
			for (float blend : {0.f, 0.25f, 0.5f, 0.75f, 1.f})
			{
				for (Mode mode : {Mode::Linear, Mode::Super, Mode::Exp, Mode::Octave, Mode::Fifth})
				{
					const auto layout = computeVoiceLayout(n, 30.f, blend, 1.f, mode);
					float energy = 0.f;
					for (int i = 0; i < MaxVoices; ++i)
					{
						if (i < n)
						{
							QVERIFY(layout[i].active);
							energy += layout[i].gain * layout[i].gain;
						}
						else
						{
							QVERIFY(!layout[i].active);
							QCOMPARE(layout[i].gain, 0.f);
						}
					}
					QVERIFY(std::abs(energy - 1.f) < 1e-4f);
				}
			}
		}

		// Blend = 0 concentrates energy in the center voice; Blend = 1 silences the center voice
		const auto centerOnly = computeVoiceLayout(7, 25.f, 0.f, 1.f, Mode::Linear);
		QVERIFY(centerOnly[3].gain > 0.99f);
		QVERIFY(centerOnly[0].gain < 1e-5f);

		const auto outerOnly = computeVoiceLayout(7, 25.f, 1.f, 1.f, Mode::Linear);
		QVERIFY(outerOnly[3].gain < 1e-5f);
		QVERIFY(outerOnly[0].gain > 0.3f);

		// Super and Exp curves cluster inner voices tighter than Linear
		const auto lin = computeVoiceLayout(7, 40.f, 0.5f, 1.f, Mode::Linear);
		const auto sup = computeVoiceLayout(7, 40.f, 0.5f, 1.f, Mode::Super);
		const auto exp = computeVoiceLayout(7, 40.f, 0.5f, 1.f, Mode::Exp);
		QVERIFY(std::abs(sup[4].detuneCents) < std::abs(lin[4].detuneCents));
		QVERIFY(std::abs(exp[4].detuneCents) < std::abs(sup[4].detuneCents));

		// In Octave and Fifth modes, the center voice of any odd voice count stays anchored at root
		for (int n : {3, 5, 7, 9, 15})
		{
			const auto oct = computeVoiceLayout(n, 20.f, 0.6f, 1.f, Mode::Octave);
			const auto fif = computeVoiceLayout(n, 20.f, 0.6f, 1.f, Mode::Fifth);
			QCOMPARE(oct[n / 2].stackSemitones, 0.f);
			QCOMPARE(fif[n / 2].stackSemitones, 0.f);
		}
	}

	void widthCreatesStereoSpreadFromMonoInput()
	{
		DetuneEngine engineMono;
		DetuneEngine engineWide;
		engineMono.setSampleRate(Rate);
		engineWide.setSampleRate(Rate);

		EngineParams monoP;
		monoP.voices = 7;
		monoP.detuneCents = 30.f;
		monoP.width = 0.f;
		monoP.drift = 0.f;

		EngineParams wideP = monoP;
		wideP.width = 1.f;

		double monoSideEnergy = 0.0;
		double wideSideEnergy = 0.0;
		for (int i = 0; i < 12000; ++i)
		{
			const float s = 0.5f * std::sin(2.f * std::numbers::pi_v<float> * 300.f * i / Rate);
			const auto [ml, mr] = engineMono.process(s, s, monoP);
			const auto [wl, wr] = engineWide.process(s, s, wideP);
			if (i >= 4000)
			{
				monoSideEnergy += (ml - mr) * (ml - mr);
				wideSideEnergy += (wl - wr) * (wl - wr);
			}
		}
		QVERIFY(monoSideEnergy < 1e-6);
		QVERIFY(wideSideEnergy > 20.0);
	}

	void pitchShiftsVoicesToExpectedFrequencies()
	{
		DetuneEngine engine;
		engine.setSampleRate(Rate);

		EngineParams p;
		p.voices = 2;
		p.detuneCents = 100.f; // -100c on L, +100c on R
		p.width = 1.f;
		p.mode = Mode::Linear;
		p.scatterMs = 0.f;
		p.drift = 0.f;
		p.grainMs = 45.f;

		constexpr int N = 24000;
		std::vector<float> outL(N), outR(N);
		for (int i = 0; i < N; ++i)
		{
			const float s = 0.6f * std::sin(2.f * std::numbers::pi_v<float> * 440.f * i / Rate);
			const auto [l, r] = engine.process(s, s, p);
			outL[i] = l;
			outR[i] = r;
		}

		const double fDown = 440.0 * std::exp2(-100.0 / 1200.0); // ~415.30 Hz
		const double fUp = 440.0 * std::exp2(100.0 / 1200.0);    // ~466.16 Hz

		// Left channel should strongly peak at fDown, right channel at fUp
		QVERIFY(magnitudeAt(outL, 8000, 8192, fDown) > magnitudeAt(outL, 8000, 8192, 440.0) * 5.0);
		QVERIFY(magnitudeAt(outR, 8000, 8192, fUp) > magnitudeAt(outR, 8000, 8192, 440.0) * 5.0);
	}

	void octaveModeGeneratesUpperOctaveVoice()
	{
		DetuneEngine engine;
		engine.setSampleRate(Rate);

		EngineParams p;
		p.voices = 3;
		p.detuneCents = 0.f;
		p.blend = 0.5f;
		p.width = 0.f;
		p.mode = Mode::Octave;
		p.scatterMs = 0.f;
		p.drift = 0.f;

		constexpr int N = 24000;
		std::vector<float> outL(N);
		for (int i = 0; i < N; ++i)
		{
			const float s = 0.5f * std::sin(2.f * std::numbers::pi_v<float> * 220.f * i / Rate);
			outL[i] = engine.process(s, s, p).first;
		}

		// Expect strong energy at both 220 Hz (center root) and 440 Hz (outer +12 st pair)
		const double rootMag = magnitudeAt(outL, 8000, 8192, 220.0);
		const double octMag = magnitudeAt(outL, 8000, 8192, 440.0);
		const double noiseFloor = magnitudeAt(outL, 8000, 8192, 310.0);
		QVERIFY(rootMag > noiseFloor * 10.0);
		QVERIFY(octMag > noiseFloor * 10.0);
	}

	void keepBassPreservesSubBassMonoCoherence()
	{
		DetuneEngine engineOff;
		DetuneEngine engineOn;
		engineOff.setSampleRate(Rate);
		engineOn.setSampleRate(Rate);

		EngineParams pOff;
		pOff.voices = 9;
		pOff.detuneCents = 60.f;
		pOff.blend = 1.f;
		pOff.width = 1.f;
		pOff.scatterMs = 15.f;
		pOff.keepBass = false;

		EngineParams pOn = pOff;
		pOn.keepBass = true;

		double subCorrOff = 0.0, subCorrOn = 0.0;
		double energyOffL = 0.0, energyOffR = 0.0;
		double energyOnL = 0.0, energyOnR = 0.0;
		for (int i = 0; i < 16000; ++i)
		{
			const float sub = 0.6f * std::sin(2.f * std::numbers::pi_v<float> * 55.f * i / Rate);
			const auto [l0, r0] = engineOff.process(sub, sub, pOff);
			const auto [l1, r1] = engineOn.process(sub, sub, pOn);
			if (i >= 6000)
			{
				subCorrOff += l0 * r0;
				energyOffL += l0 * l0;
				energyOffR += r0 * r0;
				subCorrOn += l1 * r1;
				energyOnL += l1 * l1;
				energyOnR += r1 * r1;
			}
		}
		const double corrOff = subCorrOff / (std::sqrt(energyOffL * energyOffR) + 1e-9);
		const double corrOn = subCorrOn / (std::sqrt(energyOnL * energyOnR) + 1e-9);
		QVERIFY(corrOn > 0.85);
		QVERIFY(corrOn > corrOff + 0.15);
	}

	void extremeAutomationRemainsFiniteAndBounded()
	{
		DetuneEngine engine;
		engine.setSampleRate(Rate);

		for (int i = 0; i < 16000; ++i)
		{
			EngineParams p;
			p.voices = 1 + (i / 300) % MaxVoices;
			p.detuneCents = (i % 1000) * 0.1f;
			p.blend = ((i / 17) % 101) * 0.01f;
			p.width = ((i / 23) % 101) * 0.01f;
			p.mode = static_cast<Mode>((i / 500) % 5);
			p.scatterMs = ((i / 19) % 26);
			p.drift = ((i / 31) % 101) * 0.01f;
			p.driftRateHz = 0.1f + ((i / 41) % 70) * 0.1f;
			p.grainMs = 15.f + ((i / 53) % 75);
			p.tone = -1.f + 2.f * (((i / 29) % 101) * 0.01f);
			p.keepBass = ((i / 400) % 2) == 1;

			const float s = 0.5f * std::sin(2.f * std::numbers::pi_v<float> * 261.63f * i / Rate);
			const auto [l, r] = engine.process(s, -s * 0.5f, p);
			QVERIFY(std::isfinite(l) && std::isfinite(r));
			QVERIFY(std::abs(l) < 8.f && std::abs(r) < 8.f);
		}
	}
};

QTEST_GUILESS_MAIN(DetuneDspTest)
#include "DetuneDspTest.moc"
