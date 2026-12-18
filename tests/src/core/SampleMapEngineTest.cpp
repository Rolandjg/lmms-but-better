/*
 * SampleMapEngineTest.cpp - unit tests for SampleMapEngine DSP, k-NN layout,
 *                           group color blending, and persistence
 */

#include "SampleMapEngine.h"
#include "DrumSynth.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <numbers>
#include <random>
#include <thread>
#include <vector>

using namespace lmms;

namespace
{

constexpr int kSampleRate = 44100;

std::vector<SampleFrame> makeKick(float startHz, float endHz, float decaySec)
{
	const int n = static_cast<int>(kSampleRate * 0.35f);
	std::vector<SampleFrame> out(n);
	double phase = 0.0;
	for (int i = 0; i < n; ++i)
	{
		const float t = static_cast<float>(i) / kSampleRate;
		const float freq = endHz + (startHz - endHz) * std::exp(-t / 0.025f);
		phase += 2.0 * std::numbers::pi * freq / kSampleRate;
		const float env = std::exp(-t / decaySec);
		const float s = static_cast<float>(std::sin(phase)) * env * 0.9f;
		out[i] = {s, s};
	}
	return out;
}

std::vector<SampleFrame> makeHiHat(float decaySec, std::uint32_t seed)
{
	const int n = static_cast<int>(kSampleRate * 0.25f);
	std::vector<SampleFrame> out(n);
	std::mt19937 rng(seed);
	std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
	float prev = 0.0f;
	float prev2 = 0.0f;
	for (int i = 0; i < n; ++i)
	{
		const float t = static_cast<float>(i) / kSampleRate;
		const float white = dist(rng);
		// Second-order differencing high-pass to concentrate energy > 6 kHz
		const float hp = white - 1.5f * prev + 0.6f * prev2;
		prev2 = prev;
		prev = white;
		const float env = std::exp(-t / decaySec);
		const float s = std::clamp(hp * env * 0.35f, -1.0f, 1.0f);
		out[i] = {s, s};
	}
	return out;
}

std::vector<SampleFrame> makeSnare(float bodyHz, float decaySec, std::uint32_t seed)
{
	const int n = static_cast<int>(kSampleRate * 0.30f);
	std::vector<SampleFrame> out(n);
	std::mt19937 rng(seed);
	std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
	float lp = 0.0f;
	for (int i = 0; i < n; ++i)
	{
		const float t = static_cast<float>(i) / kSampleRate;
		const float body = std::sin(2.0f * static_cast<float>(std::numbers::pi) * bodyHz * t)
			* std::exp(-t / 0.06f);
		const float white = dist(rng);
		lp = 0.65f * lp + 0.35f * white;
		const float noise = (white - lp * 0.5f) * std::exp(-t / decaySec);
		const float s = std::clamp((0.55f * body + 0.45f * noise) * 0.8f, -1.0f, 1.0f);
		out[i] = {s, s};
	}
	return out;
}

float dist2D(const SampleMapPoint& a, const SampleMapPoint& b)
{
	const float dx = a.x - b.x;
	const float dy = a.y - b.y;
	return std::sqrt(dx * dx + dy * dy);
}

} // namespace

class SampleMapEngineTest : public QObject
{
	Q_OBJECT

private slots:
	void testClusteringSeparatesKicksSnaresAndHats()
	{
		std::vector<SampleMapPoint> points;
		// 6 kicks, 6 snares, 6 hi-hats
		for (int i = 0; i < 6; ++i)
		{
			SampleMapPoint pt;
			pt.displayName = QString("kick_%1").arg(i);
			pt.features = SampleMapEngine::extractFeatures(
				makeKick(140.0f + i * 6.0f, 45.0f + i * 2.0f, 0.12f + i * 0.01f), kSampleRate);
			points.push_back(pt);
		}
		for (int i = 0; i < 6; ++i)
		{
			SampleMapPoint pt;
			pt.displayName = QString("snare_%1").arg(i);
			pt.features = SampleMapEngine::extractFeatures(
				makeSnare(190.0f + i * 8.0f, 0.09f + i * 0.008f, 100u + i), kSampleRate);
			points.push_back(pt);
		}
		for (int i = 0; i < 6; ++i)
		{
			SampleMapPoint pt;
			pt.displayName = QString("hat_%1").arg(i);
			pt.features = SampleMapEngine::extractFeatures(
				makeHiHat(0.03f + i * 0.006f, 200u + i), kSampleRate);
			points.push_back(pt);
		}

		SampleMapEngine::computeLayout(points, 5, 160);

		// Verify coordinates are finite and in [-1, 1]
		for (const auto& pt : points)
		{
			QVERIFY(std::isfinite(pt.x));
			QVERIFY(std::isfinite(pt.y));
			QVERIFY(pt.x >= -1.001f && pt.x <= 1.001f);
			QVERIFY(pt.y >= -1.001f && pt.y <= 1.001f);
		}

		// Verify intra-class average distance is significantly smaller than inter-class distance
		auto avgDistBetween = [&](int startA, int startB) {
			double sum = 0.0;
			int count = 0;
			for (int i = startA; i < startA + 6; ++i)
			{
				for (int j = startB; j < startB + 6; ++j)
				{
					if (i == j) { continue; }
					sum += dist2D(points[i], points[j]);
					++count;
				}
			}
			return sum / std::max(1, count);
		};

		const double intraKick = avgDistBetween(0, 0);
		const double intraHat = avgDistBetween(12, 12);
		const double kickToHat = avgDistBetween(0, 12);

		QVERIFY2(intraKick < kickToHat * 0.65,
			qPrintable(QString("Expected kicks to cluster closer than kicks-to-hats (%1 vs %2)")
				.arg(intraKick).arg(kickToHat)));
		QVERIFY2(intraHat < kickToHat * 0.65,
			qPrintable(QString("Expected hats to cluster closer than kicks-to-hats (%1 vs %2)")
				.arg(intraHat).arg(kickToHat)));
	}

	void testGroupColorBlendingYellowAndGreen()
	{
		std::vector<SampleMapGroup> groups = {
			{1, QStringLiteral("Snares"), {240, 220, 40}}, // Yellow
			{2, QStringLiteral("Hats"), {30, 220, 110}}    // Green
		};

		std::vector<SampleMapPoint> points(3);
		points[0].x = -0.8f; points[0].y = 0.0f; points[0].groupId = 1; // Snare anchor
		points[1].x =  0.0f; points[1].y = 0.0f; points[1].groupId = -1; // Midpoint
		points[2].x =  0.8f; points[2].y = 0.0f; points[2].groupId = 2; // Hat anchor

		const auto colors = SampleMapEngine::computePointColors(points, groups);
		QCOMPARE(colors.size(), std::size_t{3});

		// Anchors keep exact group colors
		QCOMPARE(colors[0].r, std::uint8_t{240});
		QCOMPARE(colors[0].g, std::uint8_t{220});
		QCOMPARE(colors[0].b, std::uint8_t{40});

		QCOMPARE(colors[2].r, std::uint8_t{30});
		QCOMPARE(colors[2].g, std::uint8_t{220});
		QCOMPARE(colors[2].b, std::uint8_t{110});

		// Midpoint should be greenish-yellow (50/50 blend -> ~135, 220, 75)
		QVERIFY(std::abs(static_cast<int>(colors[1].r) - 135) <= 2);
		QVERIFY(std::abs(static_cast<int>(colors[1].g) - 220) <= 2);
		QVERIFY(std::abs(static_cast<int>(colors[1].b) - 75) <= 2);
	}

	void testFindNearbyPointsSortedByDistance()
	{
		std::vector<SampleMapPoint> points(4);
		points[0].x = 0.10f; points[0].y = 0.00f;
		points[1].x = 0.01f; points[1].y = 0.01f;
		points[2].x = 0.05f; points[2].y = 0.00f;
		points[3].x = 0.90f; points[3].y = 0.90f;

		const auto nearby = SampleMapEngine::findNearbyPoints(points, 0.0f, 0.0f, 0.2f, 10);
		QCOMPARE(nearby.size(), std::size_t{3});
		QCOMPARE(nearby[0], 1);
		QCOMPARE(nearby[1], 2);
		QCOMPARE(nearby[2], 0);
	}

	void testSpatialIndexMatchesBruteForce()
	{
		std::mt19937 rng(1234);
		std::uniform_real_distribution<float> coord(-1.0f, 1.0f);
		std::vector<SampleMapPoint> points(3000);
		for (auto& p : points) { p.x = coord(rng); p.y = coord(rng); }
		// A dense duplicate cluster, like overlapping one-shots
		for (int i = 0; i < 40; ++i) { points[i].x = 0.3f; points[i].y = -0.2f + (i % 3) * 1e-5f; }

		SampleMapSpatialIndex index;
		index.build(points);

		std::vector<char> mask(points.size());
		for (std::size_t i = 0; i < mask.size(); ++i) { mask[i] = (i % 3) != 0; }

		for (int q = 0; q < 300; ++q)
		{
			const float x = coord(rng) * 1.2f;
			const float y = coord(rng) * 1.2f;
			const float r = (q % 4 == 0) ? 0.6f : 0.02f + 0.001f * (q % 50);
			QCOMPARE(index.query(x, y, r, 32), SampleMapEngine::findNearbyPoints(points, x, y, r, 32));
			QCOMPARE(index.query(x, y, r, 0), SampleMapEngine::findNearbyPoints(points, x, y, r, 0));

			auto expected = SampleMapEngine::findNearbyPoints(points, x, y, r, 0);
			expected.erase(std::remove_if(expected.begin(), expected.end(), [&](int i) { return !mask[i]; }),
				expected.end());
			if (expected.size() > 32) { expected.resize(32); }
			QCOMPARE(index.query(x, y, r, 32, &mask), expected);
		}

		// Cluster query returns the stacked dots, and huge radii don't overflow
		QCOMPARE(index.query(0.3f, -0.2f, 0.001f, 0).size(), std::size_t{40});
		QCOMPARE(index.query(0.0f, 0.0f, 1e30f, 0).size(), points.size());

		SampleMapSpatialIndex empty;
		empty.build({});
		QVERIFY(empty.query(0.0f, 0.0f, 1.0f).empty());
	}

	void testCacheAndLabelsPersistence()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString cacheFile = tmp.filePath(QStringLiteral("cache.json"));
		QHash<QString, SampleFeatureCacheEntry> cache;
		SampleFeatureCacheEntry e;
		e.fileSize = 12345;
		e.mtimeMs = 987654321;
		e.features[0] = 1.25f;
		e.features[12] = 0.75f;
		cache.insert(QStringLiteral("/tmp/hat.wav"), e);

		QVERIFY(SampleMapEngine::saveFeatureCache(cacheFile, cache));
		const auto loadedCache = SampleMapEngine::loadFeatureCache(cacheFile);
		QVERIFY(loadedCache.contains(QStringLiteral("/tmp/hat.wav")));
		QCOMPARE(loadedCache.value(QStringLiteral("/tmp/hat.wav")).fileSize, std::int64_t{12345});
		QCOMPARE(loadedCache.value(QStringLiteral("/tmp/hat.wav")).features[0], 1.25f);

		const QString labelsFile = tmp.filePath(QStringLiteral("labels.json"));
		std::vector<SampleMapGroup> groups = {{1, QStringLiteral("Snares"), {242, 208, 61}}};
		QHash<QString, int> fileMap;
		fileMap.insert(QStringLiteral("/tmp/snare.wav"), 1);

		QVERIFY(SampleMapEngine::saveLabels(labelsFile, groups, fileMap));

		std::vector<SampleMapGroup> loadedGroups;
		QHash<QString, int> loadedMap;
		QVERIFY(SampleMapEngine::loadLabels(labelsFile, loadedGroups, loadedMap));
		QCOMPARE(loadedGroups.size(), std::size_t{1});
		QCOMPARE(loadedGroups[0].name, QStringLiteral("Snares"));
		QCOMPARE(loadedMap.value(QStringLiteral("/tmp/snare.wav")), 1);
	}

	void testConcurrentDrumSynthDecodeAndLongEnvelopeAreSafe()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString dsPath = tmp.filePath(QStringLiteral("stress.ds"));
		{
			QFile f(dsPath);
			QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
			// Envelope with >8-char float tokens AND >32 points to stress GetEnv bounds
			QByteArray env;
			for (int i = 0; i < 40; ++i)
			{
				if (i > 0) { env.append(' '); }
				env.append(QByteArray::number(i * 100.123456, 'f', 6));
				env.append(',');
				env.append(QByteArray::number(100 - i));
			}
			QByteArray content =
				"[General]\nVersion=DrumSynth v2.0\nComment=test\nStretch=100\nLevel=0\n"
				"[Tone]\nOn=1\nLevel=128\nF1=200\nF2=80\nDroop=20\nEnvelope=" + env + "\n";
			f.write(content);
		}

		std::atomic<int> successCount{0};
		std::vector<std::thread> workers;
		for (int t = 0; t < 4; ++t)
		{
			workers.emplace_back([&]() {
				for (int iter = 0; iter < 5; ++iter)
				{
					DrumSynth ds;
					int16_t* wave = nullptr;
					const int frames = ds.GetDSFileSamples(dsPath, wave, 2, 44100);
					delete[] wave;
					if (frames > 0) { ++successCount; }
				}
			});
		}
		for (auto& w : workers) { w.join(); }
		QCOMPARE(successCount.load(), 20);
	}
};

QTEST_GUILESS_MAIN(SampleMapEngineTest)
#include "SampleMapEngineTest.moc"
