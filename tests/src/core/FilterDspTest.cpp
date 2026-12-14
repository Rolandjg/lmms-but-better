/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>
#include <cmath>
#include <numbers>

#include "../../../plugins/Filter/FilterDsp.h"

using namespace lmms::singlefilter;

namespace
{

float measureSineRms(FilterType type, float testFreqHz, float cutoffHz, float res, float morph, float sr = 48000.f)
{
	FilterVoice voice;
	voice.setSampleRate(sr);
	constexpr int Warmup = 2048;
	constexpr int Measure = 4096;
	double sumSq = 0.0;
	for (int n = 0; n < Warmup + Measure; ++n)
	{
		const float in = 0.25f * std::sin(2.f * std::numbers::pi_v<float> * testFreqHz * static_cast<float>(n) / sr);
		const float out = voice.process(in, type, cutoffHz, res, morph);
		if (n >= Warmup) { sumSq += static_cast<double>(out) * static_cast<double>(out); }
	}
	return static_cast<float>(std::sqrt(sumSq / Measure));
}

} // namespace

class FilterDspTest : public QObject
{
	Q_OBJECT
private slots:
	void allFilterTypesStayFiniteAtExtremeResonance()
	{
		constexpr float Sr = 48000.f;
		for (int t = 0; t < NumFilterTypes; ++t)
		{
			const auto type = static_cast<FilterType>(t);
			FilterVoice voice;
			voice.setSampleRate(Sr);
			for (int n = 0; n < 2048; ++n)
			{
				const float in = (n < 64) ? 0.8f * std::sin(0.17f * n) : 0.f;
				const float cut = 80.f + (n % 512) * 20.f;
				const float out = voice.process(in, type, cut, 1.0f, 0.5f);
				QVERIFY2(std::isfinite(out), qPrintable(QString("Non-finite output for filter type %1").arg(t)));
				QVERIFY2(std::abs(out) < 50.f, qPrintable(QString("Unstable blowup for filter type %1: %2").arg(t).arg(out)));
			}
		}
	}

	void mgLowAndHighCutAttenuateExpectedBands()
	{
		// MG Low 24 at 600 Hz passes 120 Hz, strongly cuts 6000 Hz
		const float mgLowPass = measureSineRms(FilterType::MgLow24, 120.f, 600.f, 0.2f, 0.5f);
		const float mgLowStop = measureSineRms(FilterType::MgLow24, 6000.f, 600.f, 0.2f, 0.5f);
		QVERIFY(mgLowPass > 0.08f);
		QVERIFY(mgLowStop < mgLowPass * 0.05f);

		// MG High 24 & Low Cut 24 at 1200 Hz cut 120 Hz and pass 6000 Hz
		const float mgHiStop = measureSineRms(FilterType::MgHigh24, 120.f, 1200.f, 0.2f, 0.5f);
		const float mgHiPass = measureSineRms(FilterType::MgHigh24, 6000.f, 1200.f, 0.2f, 0.5f);
		QVERIFY(mgHiPass > 0.08f);
		QVERIFY(mgHiStop < mgHiPass * 0.05f);

		const float lcStop = measureSineRms(FilterType::LowCut24, 120.f, 1200.f, 0.15f, 0.5f);
		const float lcPass = measureSineRms(FilterType::LowCut24, 6000.f, 1200.f, 0.15f, 0.5f);
		QVERIFY(lcPass > 0.12f);
		QVERIFY(lcStop < lcPass * 0.05f);

		const float hcPass = measureSineRms(FilterType::HighCut24, 120.f, 600.f, 0.15f, 0.5f);
		const float hcStop = measureSineRms(FilterType::HighCut24, 6000.f, 600.f, 0.15f, 0.5f);
		QVERIFY(hcPass > 0.12f);
		QVERIFY(hcStop < hcPass * 0.05f);
	}

	void notchCutsCenterFrequency()
	{
		const float atNotch = measureSineRms(FilterType::Notch24, 1000.f, 1000.f, 0.5f, 0.5f);
		const float lowBand = measureSineRms(FilterType::Notch24, 120.f, 1000.f, 0.5f, 0.5f);
		const float highBand = measureSineRms(FilterType::Notch24, 6000.f, 1000.f, 0.5f, 0.5f);
		QVERIFY(lowBand > 0.12f);
		QVERIFY(highBand > 0.12f);
		QVERIFY(atNotch < lowBand * 0.1f);
	}

	void morphSweepsFromLowPassToHighPass()
	{
		const float lpAtLow = measureSineRms(FilterType::MorphLpBpHp, 120.f, 1000.f, 0.2f, 0.0f);
		const float lpAtHigh = measureSineRms(FilterType::MorphLpBpHp, 6000.f, 1000.f, 0.2f, 0.0f);
		QVERIFY(lpAtLow > lpAtHigh * 4.f);

		const float hpAtLow = measureSineRms(FilterType::MorphLpBpHp, 120.f, 1000.f, 0.2f, 1.0f);
		const float hpAtHigh = measureSineRms(FilterType::MorphLpBpHp, 6000.f, 1000.f, 0.2f, 1.0f);
		QVERIFY(hpAtHigh > hpAtLow * 4.f);
	}

	void formantsProduceDistinctVowelResponses()
	{
		const auto vowelA = measureResponseDb(FilterType::FormantI, 20.f, 0.6f, 0.5f, 48000.f, 64);
		const auto vowelI = measureResponseDb(FilterType::FormantI, 632.f, 0.6f, 0.5f, 48000.f, 64);
		double diffSum = 0.0;
		for (std::size_t i = 0; i < vowelA.size(); ++i)
		{
			QVERIFY(std::isfinite(vowelA[i]));
			QVERIFY(std::isfinite(vowelI[i]));
			diffSum += std::abs(vowelA[i] - vowelI[i]);
		}
		QVERIFY(diffSum / vowelA.size() > 2.5);
	}

	void combAndPhaserProduceExpectedSpectralRipple()
	{
		const auto comb = measureResponseDb(FilterType::CombPlus, 500.f, 0.75f, 0.1f, 48000.f, 128);
		const auto phaser = measureResponseDb(FilterType::Phaser8, 1000.f, 0.6f, 0.4f, 48000.f, 128);
		auto rangeOf = [](const std::vector<float>& v) {
			float mn = v[0], mx = v[0];
			for (float x : v) { mn = std::min(mn, x); mx = std::max(mx, x); }
			return mx - mn;
		};
		QVERIFY(rangeOf(comb) > 10.f);
		QVERIFY(rangeOf(phaser) > 8.f);
	}
};

QTEST_GUILESS_MAIN(FilterDspTest)
#include "FilterDspTest.moc"
