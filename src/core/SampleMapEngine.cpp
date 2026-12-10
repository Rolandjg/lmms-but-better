/*
 * SampleMapEngine.cpp - audio feature extraction, k-NN 2D similarity layout,
 *                       and group color blending for the Sample Map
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

#include "SampleMapEngine.h"

#include "SampleDecoder.h"
#include "fft_helpers.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <mutex>
#include <numeric>
#include <random>

#include <fftw3.h>

namespace lmms
{

namespace
{

constexpr int kFftSize = 1024;
constexpr int kHopSize = 512;
constexpr int kNumBins = kFftSize / 2 + 1;
constexpr int kNumBands = 12;
constexpr float kMinFreq = 30.0f;
constexpr float kMaxFreq = 16000.0f;
constexpr float kEps = 1e-9f;

std::mutex& fftwPlannerMutex()
{
	static std::mutex mutex;
	return mutex;
}

const QSet<QString>& supportedExtensions()
{
	static const QSet<QString> exts = []() {
		QSet<QString> set;
		for (const auto& type : SampleDecoder::supportedAudioTypes())
		{
			set.insert(QString::fromStdString(type.extension).toLower());
		}
		// Ensure common audio extensions are always recognized
		set.insert(QStringLiteral("wav"));
		set.insert(QStringLiteral("ogg"));
		set.insert(QStringLiteral("flac"));
		set.insert(QStringLiteral("mp3"));
		set.insert(QStringLiteral("aif"));
		set.insert(QStringLiteral("aiff"));
		set.insert(QStringLiteral("ds"));
		set.insert(QStringLiteral("spx"));
		set.insert(QStringLiteral("voc"));
		set.insert(QStringLiteral("au"));
		return set;
	}();
	return exts;
}

float logFreqNorm(float hz)
{
	const float clamped = std::clamp(hz, kMinFreq, kMaxFreq);
	return (std::log2(clamped) - std::log2(kMinFreq)) / (std::log2(kMaxFreq) - std::log2(kMinFreq));
}

float squaredDistFeatures(const SampleFeatureVector& a, const SampleFeatureVector& b)
{
	float sum = 0.0f;
	for (std::size_t d = 0; d < kSampleMapFeatureDim; ++d)
	{
		const float diff = a[d] - b[d];
		sum += diff * diff;
	}
	return sum;
}

} // namespace

bool SampleMapEngine::isSupportedAudioFile(const QString& filePath)
{
	const QString ext = QFileInfo(filePath).suffix().toLower();
	return !ext.isEmpty() && supportedExtensions().contains(ext);
}

QStringList SampleMapEngine::collectAudioFiles(const QStringList& directories, bool includeHidden)
{
	QStringList result;
	QSet<QString> seen;

	QDir::Filters filters = QDir::Files | QDir::Readable | QDir::NoDotAndDotDot;
	if (includeHidden) { filters |= QDir::Hidden; }

	for (const QString& dirPath : directories)
	{
		if (dirPath.isEmpty()) { continue; }
		QFileInfo rootInfo(dirPath);
		if (!rootInfo.exists()) { continue; }

		if (rootInfo.isFile())
		{
			const QString canonical = rootInfo.canonicalFilePath();
			if (!canonical.isEmpty() && !seen.contains(canonical) && isSupportedAudioFile(canonical))
			{
				seen.insert(canonical);
				result.append(canonical);
			}
			continue;
		}

		QDirIterator it(dirPath, filters, QDirIterator::Subdirectories | QDirIterator::FollowSymlinks);
		while (it.hasNext())
		{
			const QString path = it.next();
			if (!isSupportedAudioFile(path)) { continue; }

			const QString canonical = QFileInfo(path).canonicalFilePath();
			const QString key = canonical.isEmpty() ? path : canonical;
			if (!seen.contains(key))
			{
				seen.insert(key);
				result.append(key);
			}
		}
	}

	result.sort(Qt::CaseInsensitive);
	return result;
}

SampleFeatureVector SampleMapEngine::extractFeatures(const std::vector<SampleFrame>& frames, int sampleRate)
{
	SampleFeatureVector feat{};
	if (frames.empty() || sampleRate <= 0)
	{
		return feat;
	}

	// Downmix to mono and trim leading silence, capping analysis window to 2.5 seconds after onset
	const std::size_t totalFrames = frames.size();
	std::vector<float> mono(totalFrames);
	float globalPeak = 0.0f;
	for (std::size_t i = 0; i < totalFrames; ++i)
	{
		const float s = 0.5f * (frames[i][0] + frames[i][1]);
		mono[i] = s;
		globalPeak = std::max(globalPeak, std::fabs(s));
	}

	if (globalPeak < 1e-6f)
	{
		return feat;
	}

	// Find onset (first sample > 1% of peak) and effective end (last sample > -35 dB of peak)
	const float onsetThresh = globalPeak * 0.01f;
	const float tailThresh = globalPeak * 0.01778f; // ~ -35 dB
	std::size_t onsetIdx = 0;
	while (onsetIdx < totalFrames && std::fabs(mono[onsetIdx]) < onsetThresh) { ++onsetIdx; }
	if (onsetIdx >= totalFrames) { onsetIdx = 0; }

	std::size_t tailIdx = totalFrames - 1;
	while (tailIdx > onsetIdx && std::fabs(mono[tailIdx]) < tailThresh) { --tailIdx; }

	const float effectiveDurationSec = std::max(1.0f, static_cast<float>(tailIdx - onsetIdx + 1))
		/ static_cast<float>(sampleRate);

	const std::size_t maxAnalyzeSamples = static_cast<std::size_t>(sampleRate) * 5 / 2; // 2.5 s
	const std::size_t analyzeLen = std::min(totalFrames - onsetIdx, maxAnalyzeSamples);
	const float* sig = mono.data() + onsetIdx;

	// Temporal statistics
	double totalEnergy = 0.0;
	double earlyEnergy = 0.0; // first 30 ms
	double lateEnergy = 0.0;  // after 120 ms
	std::size_t peakIdx = 0;
	float localPeak = 0.0f;
	std::size_t zeroCrossings = 0;

	const std::size_t earlySamples = static_cast<std::size_t>(sampleRate * 0.030f);
	const std::size_t lateStart = static_cast<std::size_t>(sampleRate * 0.120f);

	for (std::size_t i = 0; i < analyzeLen; ++i)
	{
		const float s = sig[i];
		const float absS = std::fabs(s);
		const double e = static_cast<double>(s) * static_cast<double>(s);
		totalEnergy += e;
		if (i < earlySamples) { earlyEnergy += e; }
		if (i >= lateStart) { lateEnergy += e; }
		if (absS > localPeak)
		{
			localPeak = absS;
			peakIdx = i;
		}
		if (i > 0 && ((sig[i - 1] >= 0.0f) != (s >= 0.0f)))
		{
			++zeroCrossings;
		}
	}

	const float rms = std::sqrt(static_cast<float>(totalEnergy / std::max<std::size_t>(1, analyzeLen)));
	const float zcr = static_cast<float>(zeroCrossings) / static_cast<float>(std::max<std::size_t>(1, analyzeLen));
	const float attackMs = (static_cast<float>(peakIdx) / static_cast<float>(sampleRate)) * 1000.0f;
	const float crestDb = 20.0f * std::log10((localPeak + kEps) / (rms + kEps));

	// Precompute Hann window
	std::array<float, kFftSize> window{};
	precomputeWindow(window.data(), kFftSize, FFTWindow::Hanning, false);

	// Precompute log-spaced band bin edges (12 bands from 30 Hz to 16 kHz)
	const float binHz = static_cast<float>(sampleRate) / static_cast<float>(kFftSize);
	std::array<int, kNumBands + 1> bandBins{};
	const float logMin = std::log2(kMinFreq);
	const float logMax = std::log2(std::min(kMaxFreq, 0.5f * static_cast<float>(sampleRate)));
	for (int b = 0; b <= kNumBands; ++b)
	{
		const float frac = static_cast<float>(b) / static_cast<float>(kNumBands);
		const float hz = std::pow(2.0f, logMin + frac * (logMax - logMin));
		bandBins[b] = std::clamp(static_cast<int>(std::round(hz / binHz)), 1, kNumBins - 1);
	}

	// Allocate FFTW buffers and plan
	std::vector<float> fftIn(kFftSize, 0.0f);
	std::vector<std::complex<float>> fftOut(kNumBins);
	auto* fftOutPtr = reinterpret_cast<fftwf_complex*>(fftOut.data());
	fftwf_plan plan = nullptr;
	{
		std::lock_guard<std::mutex> lock(fftwPlannerMutex());
		plan = fftwf_plan_dft_r2c_1d(kFftSize, fftIn.data(), fftOutPtr, FFTW_ESTIMATE);
	}

	std::array<double, kNumBands> bandEnergy{};
	double weightedCentroid = 0.0;
	double weightedSpread = 0.0;
	double weightedRolloff = 0.0;
	double weightedFlatness = 0.0;
	double lowEnergy = 0.0;  // < 250 Hz
	double midEnergy = 0.0;  // 250 Hz .. 4000 Hz
	double highEnergy = 0.0; // > 4000 Hz
	double totalFrameWeight = 0.0;

	const std::size_t numFrames = analyzeLen <= kFftSize
		? 1
		: 1 + (analyzeLen - kFftSize) / kHopSize;
	// Cap STFT frames so long files stay fast
	const std::size_t frameStep = std::max<std::size_t>(1, numFrames / 48);

	std::array<float, kNumBins> mag{};
	std::array<float, kNumBins> power{};

	for (std::size_t f = 0; f < numFrames; f += frameStep)
	{
		const std::size_t offset = f * kHopSize;
		for (int i = 0; i < kFftSize; ++i)
		{
			const float sample = (offset + i < analyzeLen) ? sig[offset + i] : 0.0f;
			fftIn[i] = sample * window[i];
		}

		fftwf_execute_dft_r2c(plan, fftIn.data(), fftOutPtr);

		double framePower = 0.0;
		double logGeoSum = 0.0;
		double magSum = 0.0;
		double centroidNum = 0.0;

		for (int bin = 1; bin < kNumBins; ++bin)
		{
			const float re = fftOut[bin].real();
			const float im = fftOut[bin].imag();
			const float p = re * re + im * im;
			const float m = std::sqrt(p);
			power[bin] = p;
			mag[bin] = m;
			framePower += p;
			magSum += m;
			logGeoSum += std::log(static_cast<double>(m) + 1e-12);
			const float hz = static_cast<float>(bin) * binHz;
			centroidNum += static_cast<double>(hz) * static_cast<double>(m);

			if (hz < 250.0f) { lowEnergy += p; }
			else if (hz < 4000.0f) { midEnergy += p; }
			else { highEnergy += p; }
		}

		if (framePower < 1e-12 || magSum < 1e-9) { continue; }

		// Weight spectral statistics by frame RMS so attack/body dominates over quiet tail
		const double w = std::sqrt(framePower);
		totalFrameWeight += w;

		const float centroidHz = static_cast<float>(centroidNum / magSum);
		weightedCentroid += w * static_cast<double>(logFreqNorm(centroidHz));

		// Spectral spread in log-Hz
		const float logCentroid = std::log2(std::max(kMinFreq, centroidHz));
		double spreadNum = 0.0;
		for (int bin = 1; bin < kNumBins; ++bin)
		{
			const float hz = std::max(kMinFreq, static_cast<float>(bin) * binHz);
			const float diff = std::log2(hz) - logCentroid;
			spreadNum += static_cast<double>(diff * diff) * static_cast<double>(mag[bin]);
		}
		weightedSpread += w * std::sqrt(spreadNum / magSum);

		// Spectral rolloff (85% of power)
		const double rolloffTarget = 0.85 * framePower;
		double cumPower = 0.0;
		float rolloffHz = kMinFreq;
		for (int bin = 1; bin < kNumBins; ++bin)
		{
			cumPower += power[bin];
			if (cumPower >= rolloffTarget)
			{
				rolloffHz = static_cast<float>(bin) * binHz;
				break;
			}
		}
		weightedRolloff += w * static_cast<double>(logFreqNorm(rolloffHz));

		// Spectral flatness (geometric mean / arithmetic mean)
		const double arithMean = magSum / static_cast<double>(kNumBins - 1);
		const double geoMean = std::exp(logGeoSum / static_cast<double>(kNumBins - 1));
		weightedFlatness += w * std::clamp(geoMean / (arithMean + 1e-12), 0.0, 1.0);

		// 12 log-spaced spectral bands
		for (int b = 0; b < kNumBands; ++b)
		{
			const int startBin = bandBins[b];
			const int endBin = std::max(startBin + 1, bandBins[b + 1]);
			double bPow = 0.0;
			for (int bin = startBin; bin < endBin && bin < kNumBins; ++bin)
			{
				bPow += power[bin];
			}
			bandEnergy[b] += bPow / static_cast<double>(endBin - startBin);
		}
	}

	{
		std::lock_guard<std::mutex> lock(fftwPlannerMutex());
		fftwf_destroy_plan(plan);
	}

	// Normalize 12 band energies in log domain so spectral shape is level-invariant
	double bandMean = 0.0;
	std::array<float, kNumBands> logBands{};
	for (int b = 0; b < kNumBands; ++b)
	{
		logBands[b] = static_cast<float>(std::log10(bandEnergy[b] + 1e-12));
		bandMean += logBands[b];
	}
	bandMean /= static_cast<double>(kNumBands);

	double bandVar = 0.0;
	for (int b = 0; b < kNumBands; ++b)
	{
		const double d = static_cast<double>(logBands[b]) - bandMean;
		bandVar += d * d;
	}
	const float bandStd = static_cast<float>(std::sqrt(bandVar / static_cast<double>(kNumBands))) + 1e-4f;
	for (int b = 0; b < kNumBands; ++b)
	{
		feat[b] = (logBands[b] - static_cast<float>(bandMean)) / bandStd;
	}

	const double invW = totalFrameWeight > 0.0 ? (1.0 / totalFrameWeight) : 0.0;
	feat[12] = static_cast<float>(weightedCentroid * invW);
	feat[13] = static_cast<float>(weightedSpread * invW);
	feat[14] = static_cast<float>(weightedRolloff * invW);
	feat[15] = static_cast<float>(weightedFlatness * invW);
	feat[16] = zcr;
	feat[17] = static_cast<float>(std::log10((highEnergy + 1e-12) / (lowEnergy + 1e-12)));
	feat[18] = static_cast<float>(std::log10((midEnergy + 1e-12) / (lowEnergy + 1e-12)));
	feat[19] = std::log10(std::max(0.005f, effectiveDurationSec));
	feat[20] = std::log10(std::max(0.1f, attackMs));
	feat[21] = crestDb;
	feat[22] = static_cast<float>(earlyEnergy / (totalEnergy + 1e-12));
	feat[23] = static_cast<float>(lateEnergy / (totalEnergy + 1e-12));

	return feat;
}

std::optional<SampleFeatureVector> SampleMapEngine::extractFeaturesFromFile(const QString& filePath)
{
	auto decoded = SampleDecoder::decode(filePath);
	if (!decoded || decoded->data.empty() || decoded->sampleRate <= 0)
	{
		return std::nullopt;
	}
	return extractFeatures(decoded->data, decoded->sampleRate);
}

void SampleMapEngine::computeLayout(std::vector<SampleMapPoint>& points, int kNeighbors, int iterations)
{
	const int n = static_cast<int>(points.size());
	if (n == 0) { return; }
	if (n == 1)
	{
		points[0].x = 0.0f;
		points[0].y = 0.0f;
		return;
	}
	if (n == 2)
	{
		points[0].x = -0.5f;
		points[0].y = 0.0f;
		points[1].x = 0.5f;
		points[1].y = 0.0f;
		return;
	}

	// 1. Z-score standardize features across dataset
	std::vector<SampleFeatureVector> norm(n);
	for (std::size_t d = 0; d < kSampleMapFeatureDim; ++d)
	{
		double mean = 0.0;
		for (int i = 0; i < n; ++i) { mean += points[i].features[d]; }
		mean /= static_cast<double>(n);

		double var = 0.0;
		for (int i = 0; i < n; ++i)
		{
			const double diff = static_cast<double>(points[i].features[d]) - mean;
			var += diff * diff;
		}
		const double stdDev = std::sqrt(var / static_cast<double>(n));
		const double invStd = stdDev > 1e-6 ? (1.0 / stdDev) : 0.0;

		for (int i = 0; i < n; ++i)
		{
			const float z = static_cast<float>((static_cast<double>(points[i].features[d]) - mean) * invStd);
			norm[i][d] = std::clamp(z, -4.0f, 4.0f);
		}
	}

	// 2. 2D PCA initialization via covariance matrix + power iteration (deterministic & globally coherent)
	std::array<std::array<double, kSampleMapFeatureDim>, kSampleMapFeatureDim> cov{};
	for (int i = 0; i < n; ++i)
	{
		for (std::size_t a = 0; a < kSampleMapFeatureDim; ++a)
		{
			const double va = norm[i][a];
			for (std::size_t b = a; b < kSampleMapFeatureDim; ++b)
			{
				cov[a][b] += va * norm[i][b];
			}
		}
	}
	for (std::size_t a = 0; a < kSampleMapFeatureDim; ++a)
	{
		for (std::size_t b = a; b < kSampleMapFeatureDim; ++b)
		{
			cov[a][b] /= static_cast<double>(n);
			cov[b][a] = cov[a][b];
		}
	}

	auto powerIterate = [&](const std::array<double, kSampleMapFeatureDim>* orthoTo) {
		std::array<double, kSampleMapFeatureDim> v{};
		for (std::size_t d = 0; d < kSampleMapFeatureDim; ++d)
		{
			v[d] = (orthoTo == nullptr) ? (1.0 + 0.1 * static_cast<double>(d))
				: ((d % 2 == 0) ? 1.0 : -1.0) * (1.0 + 0.07 * static_cast<double>(d));
		}

		auto normalizeVec = [&](std::array<double, kSampleMapFeatureDim>& vec) {
			if (orthoTo)
			{
				double dot = 0.0;
				for (std::size_t d = 0; d < kSampleMapFeatureDim; ++d) { dot += vec[d] * (*orthoTo)[d]; }
				for (std::size_t d = 0; d < kSampleMapFeatureDim; ++d) { vec[d] -= dot * (*orthoTo)[d]; }
			}
			double len = 0.0;
			for (double x : vec) { len += x * x; }
			len = std::sqrt(len);
			if (len > 1e-12)
			{
				for (double& x : vec) { x /= len; }
			}
		};

		normalizeVec(v);
		for (int iter = 0; iter < 40; ++iter)
		{
			std::array<double, kSampleMapFeatureDim> next{};
			for (std::size_t a = 0; a < kSampleMapFeatureDim; ++a)
			{
				double s = 0.0;
				for (std::size_t b = 0; b < kSampleMapFeatureDim; ++b) { s += cov[a][b] * v[b]; }
				next[a] = s;
			}
			v = next;
			normalizeVec(v);
		}
		return v;
	};

	const auto pc1 = powerIterate(nullptr);
	const auto pc2 = powerIterate(&pc1);

	std::vector<float> px(n, 0.0f);
	std::vector<float> py(n, 0.0f);
	float maxInitAbs = 1e-5f;
	for (int i = 0; i < n; ++i)
	{
		double x = 0.0;
		double y = 0.0;
		for (std::size_t d = 0; d < kSampleMapFeatureDim; ++d)
		{
			x += norm[i][d] * pc1[d];
			y += norm[i][d] * pc2[d];
		}
		px[i] = static_cast<float>(x);
		py[i] = static_cast<float>(y);
		maxInitAbs = std::max({maxInitAbs, std::fabs(px[i]), std::fabs(py[i])});
	}
	// Scale initial layout to [-5, 5] for stable UMAP-style optimization
	const float initScale = 5.0f / maxInitAbs;
	for (int i = 0; i < n; ++i)
	{
		px[i] *= initScale;
		py[i] *= initScale;
	}

	// 3. Build k-NN graph with local Gaussian affinities (UMAP-style fuzzy simplicial set)
	const int k = std::clamp(kNeighbors, 2, std::min(25, n - 1));
	struct Edge
	{
		int src;
		int dst;
		float weight;
	};
	std::vector<Edge> edges;
	edges.reserve(static_cast<std::size_t>(n) * static_cast<std::size_t>(k));

	std::vector<std::pair<float, int>> dists(n);
	for (int i = 0; i < n; ++i)
	{
		for (int j = 0; j < n; ++j)
		{
			const float d2 = (i == j) ? std::numeric_limits<float>::max()
				: squaredDistFeatures(norm[i], norm[j]);
			dists[j] = {d2, j};
		}
		std::nth_element(dists.begin(), dists.begin() + k, dists.end());
		std::sort(dists.begin(), dists.begin() + k);

		const float rho = std::sqrt(std::max(0.0f, dists[0].first));
		const float dk = std::sqrt(std::max(0.0f, dists[k - 1].first));
		const float sigma = std::max(0.15f, (dk - rho) * 0.5f);

		for (int m = 0; m < k; ++m)
		{
			const int j = dists[m].second;
			const float d = std::sqrt(std::max(0.0f, dists[m].first));
			const float w = std::exp(-std::max(0.0f, d - rho) / sigma);
			edges.push_back({i, j, std::clamp(w, 0.05f, 1.0f)});
		}
	}

	// 4. UMAP-like attractive / negative-sampling repulsive layout optimization
	// Deterministic seed so the same directory always produces the same map
	std::mt19937 rng(0x5A191E42u);
	std::uniform_int_distribution<int> randNode(0, n - 1);

	const int numIters = std::clamp(iterations, 20, 400);
	constexpr float aParam = 1.6f;
	constexpr float bParam = 0.9f;
	constexpr int negSamples = 4;

	for (int iter = 0; iter < numIters; ++iter)
	{
		const float lr = 0.85f * (1.0f - static_cast<float>(iter) / static_cast<float>(numIters + 1));

		for (const auto& edge : edges)
		{
			const int i = edge.src;
			const int j = edge.dst;

			// Attractive force between k-NN neighbors
			const float dx = px[i] - px[j];
			const float dy = py[i] - py[j];
			const float distSq = dx * dx + dy * dy + 1e-4f;
			const float gradAttr = (-2.0f * aParam * bParam * std::pow(distSq, bParam - 1.0f))
				/ (1.0f + aParam * std::pow(distSq, bParam));

			const float stepX = std::clamp(gradAttr * dx * edge.weight, -4.0f, 4.0f) * lr;
			const float stepY = std::clamp(gradAttr * dy * edge.weight, -4.0f, 4.0f) * lr;
			px[i] += stepX;
			py[i] += stepY;
			px[j] -= stepX;
			py[j] -= stepY;

			// Negative-sampling repulsive forces against random nodes
			for (int s = 0; s < negSamples; ++s)
			{
				const int r = randNode(rng);
				if (r == i) { continue; }

				const float rx = px[i] - px[r];
				const float ry = py[i] - py[r];
				const float rDistSq = rx * rx + ry * ry + 1e-4f;
				const float gradRep = (2.0f * bParam)
					/ ((0.01f + rDistSq) * (1.0f + aParam * std::pow(rDistSq, bParam)));

				const float repX = std::clamp(gradRep * rx, -4.0f, 4.0f) * lr;
				const float repY = std::clamp(gradRep * ry, -4.0f, 4.0f) * lr;
				px[i] += repX;
				py[i] += repY;
			}
		}
	}

	// 5. Center and normalize final coordinates to [-1, 1] preserving aspect ratio
	float minX = px[0], maxX = px[0], minY = py[0], maxY = py[0];
	for (int i = 1; i < n; ++i)
	{
		minX = std::min(minX, px[i]);
		maxX = std::max(maxX, px[i]);
		minY = std::min(minY, py[i]);
		maxY = std::max(maxY, py[i]);
	}

	const float cx = 0.5f * (minX + maxX);
	const float cy = 0.5f * (minY + maxY);
	const float halfSpan = std::max({0.5f * (maxX - minX), 0.5f * (maxY - minY), 1e-4f});

	for (int i = 0; i < n; ++i)
	{
		points[i].x = std::clamp((px[i] - cx) / halfSpan, -1.0f, 1.0f);
		points[i].y = std::clamp((py[i] - cy) / halfSpan, -1.0f, 1.0f);
	}
}

std::vector<SampleMapColor> SampleMapEngine::computePointColors(
	const std::vector<SampleMapPoint>& points,
	const std::vector<SampleMapGroup>& groups,
	SampleMapColor defaultColor)
{
	const std::size_t n = points.size();
	std::vector<SampleMapColor> colors(n, defaultColor);
	if (n == 0 || groups.empty())
	{
		return colors;
	}

	// Map groupId -> index in groups vector
	QHash<int, int> groupIndex;
	for (int gi = 0; gi < static_cast<int>(groups.size()); ++gi)
	{
		groupIndex.insert(groups[gi].id, gi);
	}

	// Collect labeled anchor indices
	struct Anchor
	{
		int pointIdx;
		int groupIdx;
	};
	std::vector<Anchor> anchors;
	for (int i = 0; i < static_cast<int>(n); ++i)
	{
		auto it = groupIndex.constFind(points[i].groupId);
		if (it != groupIndex.constEnd())
		{
			anchors.push_back({i, it.value()});
		}
	}

	if (anchors.empty())
	{
		return colors;
	}

	// Estimate a characteristic inter-anchor scale sigma so blending transitions smoothly
	float baseSigma = 0.35f;
	if (anchors.size() >= 2)
	{
		std::vector<float> pairDists;
		for (std::size_t a = 0; a < anchors.size(); ++a)
		{
			for (std::size_t b = a + 1; b < anchors.size(); ++b)
			{
				if (anchors[a].groupIdx == anchors[b].groupIdx) { continue; }
				const float dx = points[anchors[a].pointIdx].x - points[anchors[b].pointIdx].x;
				const float dy = points[anchors[a].pointIdx].y - points[anchors[b].pointIdx].y;
				pairDists.push_back(std::sqrt(dx * dx + dy * dy));
			}
		}
		if (!pairDists.empty())
		{
			std::sort(pairDists.begin(), pairDists.end());
			const float medianDist = pairDists[pairDists.size() / 2];
			baseSigma = std::clamp(medianDist * 0.45f, 0.12f, 0.75f);
		}
	}

	std::vector<double> groupWeights(groups.size(), 0.0);

	for (int i = 0; i < static_cast<int>(n); ++i)
	{
		// Explicitly labeled anchors get their exact group color
		auto directIt = groupIndex.constFind(points[i].groupId);
		if (directIt != groupIndex.constEnd())
		{
			colors[i] = groups[directIt.value()].color;
			continue;
		}

		// Find nearest anchor distance so even distant points blend smoothly without underflow
		float minDist = std::numeric_limits<float>::max();
		for (const auto& anchor : anchors)
		{
			const float dx = points[i].x - points[anchor.pointIdx].x;
			const float dy = points[i].y - points[anchor.pointIdx].y;
			minDist = std::min(minDist, std::sqrt(dx * dx + dy * dy));
		}

		const float sigma = std::max(baseSigma, minDist * 1.15f);
		const double invTwoSigmaSq = 1.0 / (2.0 * static_cast<double>(sigma) * static_cast<double>(sigma));

		std::fill(groupWeights.begin(), groupWeights.end(), 0.0);
		double totalW = 0.0;

		for (const auto& anchor : anchors)
		{
			const float dx = points[i].x - points[anchor.pointIdx].x;
			const float dy = points[i].y - points[anchor.pointIdx].y;
			const double d2 = static_cast<double>(dx * dx + dy * dy);
			const double w = std::exp(-d2 * invTwoSigmaSq);
			groupWeights[anchor.groupIdx] += w;
			totalW += w;
		}

		if (totalW <= 1e-12)
		{
			colors[i] = defaultColor;
			continue;
		}

		double r = 0.0, g = 0.0, b = 0.0;
		for (std::size_t gi = 0; gi < groups.size(); ++gi)
		{
			const double p = groupWeights[gi] / totalW;
			r += p * static_cast<double>(groups[gi].color.r);
			g += p * static_cast<double>(groups[gi].color.g);
			b += p * static_cast<double>(groups[gi].color.b);
		}

		colors[i] = {
			static_cast<std::uint8_t>(std::clamp(std::lround(r), 0l, 255l)),
			static_cast<std::uint8_t>(std::clamp(std::lround(g), 0l, 255l)),
			static_cast<std::uint8_t>(std::clamp(std::lround(b), 0l, 255l))
		};
	}

	return colors;
}

std::vector<int> SampleMapEngine::findNearbyPoints(
	const std::vector<SampleMapPoint>& points,
	float mapX,
	float mapY,
	float maxRadius,
	int maxCount)
{
	const float maxR2 = maxRadius * maxRadius;
	std::vector<std::pair<float, int>> hits;
	for (int i = 0; i < static_cast<int>(points.size()); ++i)
	{
		const float dx = points[i].x - mapX;
		const float dy = points[i].y - mapY;
		const float d2 = dx * dx + dy * dy;
		if (d2 <= maxR2)
		{
			hits.push_back({d2, i});
		}
	}

	std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) {
		if (a.first != b.first) { return a.first < b.first; }
		return a.second < b.second;
	});

	if (maxCount > 0 && static_cast<int>(hits.size()) > maxCount)
	{
		hits.resize(maxCount);
	}

	std::vector<int> result;
	result.reserve(hits.size());
	for (const auto& hit : hits) { result.push_back(hit.second); }
	return result;
}

void SampleMapSpatialIndex::clear()
{
	m_cols = m_rows = 0;
	m_cellStart.clear();
	m_entries.clear();
}

int SampleMapSpatialIndex::cellCoord(float v, float origin) const
{
	// Clamp before the int cast so huge query radii (zoomed far out) can't overflow
	const double c = std::floor((static_cast<double>(v) - origin) / m_cellSize);
	return static_cast<int>(std::clamp(c, -1.0, 1048576.0));
}

void SampleMapSpatialIndex::build(const std::vector<SampleMapPoint>& points)
{
	clear();
	const int n = static_cast<int>(points.size());
	if (n == 0) { return; }

	float minX = points[0].x, maxX = points[0].x;
	float minY = points[0].y, maxY = points[0].y;
	for (const auto& p : points)
	{
		minX = std::min(minX, p.x); maxX = std::max(maxX, p.x);
		minY = std::min(minY, p.y); maxY = std::max(maxY, p.y);
	}

	// Aim for roughly 2 points per cell on average
	const float extent = std::max({maxX - minX, maxY - minY, 1e-3f});
	const int side = std::clamp(static_cast<int>(std::sqrt(n / 2.0)), 1, 512);
	m_cellSize = extent / side;
	m_minX = minX;
	m_minY = minY;
	m_cols = std::clamp(cellCoord(maxX, minX) + 1, 1, 1024);
	m_rows = std::clamp(cellCoord(maxY, minY) + 1, 1, 1024);

	const auto cellOf = [this](float x, float y) {
		const int cx = std::clamp(cellCoord(x, m_minX), 0, m_cols - 1);
		const int cy = std::clamp(cellCoord(y, m_minY), 0, m_rows - 1);
		return cy * m_cols + cx;
	};

	// Counting sort into CSR buckets
	m_cellStart.assign(static_cast<std::size_t>(m_cols) * m_rows + 1, 0);
	for (const auto& p : points) { ++m_cellStart[cellOf(p.x, p.y) + 1]; }
	for (std::size_t c = 1; c < m_cellStart.size(); ++c) { m_cellStart[c] += m_cellStart[c - 1]; }

	m_entries.resize(n);
	std::vector<int> fill(m_cellStart.begin(), m_cellStart.end() - 1);
	for (int i = 0; i < n; ++i)
	{
		m_entries[fill[cellOf(points[i].x, points[i].y)]++] = {points[i].x, points[i].y, i};
	}
}

std::vector<int> SampleMapSpatialIndex::query(
	float mapX,
	float mapY,
	float maxRadius,
	int maxCount,
	const std::vector<char>* acceptMask) const
{
	std::vector<int> result;
	if (m_entries.empty() || !(maxRadius >= 0.0f)) { return result; }

	const float maxR2 = maxRadius * maxRadius;
	const int cx0 = std::max(0, cellCoord(mapX - maxRadius, m_minX));
	const int cx1 = std::min(m_cols - 1, cellCoord(mapX + maxRadius, m_minX));
	const int cy0 = std::max(0, cellCoord(mapY - maxRadius, m_minY));
	const int cy1 = std::min(m_rows - 1, cellCoord(mapY + maxRadius, m_minY));
	if (cx0 > cx1 || cy0 > cy1) { return result; }

	std::vector<std::pair<float, int>> hits;
	for (int cy = cy0; cy <= cy1; ++cy)
	{
		for (int cx = cx0; cx <= cx1; ++cx)
		{
			const int cell = cy * m_cols + cx;
			for (int e = m_cellStart[cell]; e < m_cellStart[cell + 1]; ++e)
			{
				const Entry& entry = m_entries[e];
				const float dx = entry.x - mapX;
				const float dy = entry.y - mapY;
				const float d2 = dx * dx + dy * dy;
				if (d2 > maxR2) { continue; }
				if (acceptMask && (entry.index >= static_cast<int>(acceptMask->size()) || !(*acceptMask)[entry.index]))
				{
					continue;
				}
				hits.emplace_back(d2, entry.index);
			}
		}
	}

	const auto cmp = [](const auto& a, const auto& b) {
		if (a.first != b.first) { return a.first < b.first; }
		return a.second < b.second;
	};
	if (maxCount > 0 && static_cast<int>(hits.size()) > maxCount)
	{
		std::partial_sort(hits.begin(), hits.begin() + maxCount, hits.end(), cmp);
		hits.resize(maxCount);
	}
	else
	{
		std::sort(hits.begin(), hits.end(), cmp);
	}

	result.reserve(hits.size());
	for (const auto& hit : hits) { result.push_back(hit.second); }
	return result;
}

QString SampleMapEngine::defaultCachePath()
{
	const QString dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
	return QDir(dir).filePath(QStringLiteral("sample_map_features.json"));
}

QString SampleMapEngine::defaultLabelsPath()
{
	const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation);
	return QDir(dir).filePath(QStringLiteral("sample_map_labels.json"));
}

QHash<QString, SampleFeatureCacheEntry> SampleMapEngine::loadFeatureCache(const QString& cachePath)
{
	QHash<QString, SampleFeatureCacheEntry> cache;
	QFile file(cachePath);
	if (!file.open(QIODevice::ReadOnly)) { return cache; }

	const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
	if (!doc.isObject()) { return cache; }

	const QJsonObject root = doc.object();
	if (root.value(QStringLiteral("version")).toInt() != 1) { return cache; }

	const QJsonObject entries = root.value(QStringLiteral("entries")).toObject();
	for (auto it = entries.constBegin(); it != entries.constEnd(); ++it)
	{
		const QJsonObject obj = it.value().toObject();
		const QJsonArray arr = obj.value(QStringLiteral("f")).toArray();
		if (arr.size() != static_cast<int>(kSampleMapFeatureDim)) { continue; }

		SampleFeatureCacheEntry entry;
		entry.fileSize = static_cast<std::int64_t>(obj.value(QStringLiteral("s")).toDouble());
		entry.mtimeMs = static_cast<std::int64_t>(obj.value(QStringLiteral("m")).toDouble());
		for (std::size_t d = 0; d < kSampleMapFeatureDim; ++d)
		{
			entry.features[d] = static_cast<float>(arr.at(static_cast<int>(d)).toDouble());
		}
		cache.insert(it.key(), entry);
	}

	return cache;
}

bool SampleMapEngine::saveFeatureCache(
	const QString& cachePath,
	const QHash<QString, SampleFeatureCacheEntry>& cache)
{
	QFileInfo fi(cachePath);
	QDir().mkpath(fi.absolutePath());

	QJsonObject entries;
	for (auto it = cache.constBegin(); it != cache.constEnd(); ++it)
	{
		QJsonObject obj;
		obj.insert(QStringLiteral("s"), static_cast<double>(it.value().fileSize));
		obj.insert(QStringLiteral("m"), static_cast<double>(it.value().mtimeMs));
		QJsonArray arr;
		for (float v : it.value().features) { arr.append(static_cast<double>(v)); }
		obj.insert(QStringLiteral("f"), arr);
		entries.insert(it.key(), obj);
	}

	QJsonObject root;
	root.insert(QStringLiteral("version"), 1);
	root.insert(QStringLiteral("entries"), entries);

	QSaveFile file(cachePath);
	if (!file.open(QIODevice::WriteOnly)) { return false; }
	file.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
	return file.commit();
}

bool SampleMapEngine::loadLabels(
	const QString& labelsPath,
	std::vector<SampleMapGroup>& outGroups,
	QHash<QString, int>& outFileGroupMap)
{
	outGroups.clear();
	outFileGroupMap.clear();

	QFile file(labelsPath);
	if (!file.open(QIODevice::ReadOnly)) { return false; }

	const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
	if (!doc.isObject()) { return false; }

	const QJsonObject root = doc.object();
	const QJsonArray groupsArr = root.value(QStringLiteral("groups")).toArray();
	for (const QJsonValue& val : groupsArr)
	{
		const QJsonObject g = val.toObject();
		SampleMapGroup group;
		group.id = g.value(QStringLiteral("id")).toInt();
		group.name = g.value(QStringLiteral("name")).toString();
		group.color.r = static_cast<std::uint8_t>(std::clamp(g.value(QStringLiteral("r")).toInt(), 0, 255));
		group.color.g = static_cast<std::uint8_t>(std::clamp(g.value(QStringLiteral("g")).toInt(), 0, 255));
		group.color.b = static_cast<std::uint8_t>(std::clamp(g.value(QStringLiteral("b")).toInt(), 0, 255));
		if (!group.name.isEmpty())
		{
			outGroups.push_back(std::move(group));
		}
	}

	const QJsonObject labelsObj = root.value(QStringLiteral("labels")).toObject();
	for (auto it = labelsObj.constBegin(); it != labelsObj.constEnd(); ++it)
	{
		outFileGroupMap.insert(it.key(), it.value().toInt(-1));
	}

	return true;
}

bool SampleMapEngine::saveLabels(
	const QString& labelsPath,
	const std::vector<SampleMapGroup>& groups,
	const QHash<QString, int>& fileGroupMap)
{
	QFileInfo fi(labelsPath);
	QDir().mkpath(fi.absolutePath());

	QJsonArray groupsArr;
	for (const auto& group : groups)
	{
		QJsonObject g;
		g.insert(QStringLiteral("id"), group.id);
		g.insert(QStringLiteral("name"), group.name);
		g.insert(QStringLiteral("r"), static_cast<int>(group.color.r));
		g.insert(QStringLiteral("g"), static_cast<int>(group.color.g));
		g.insert(QStringLiteral("b"), static_cast<int>(group.color.b));
		groupsArr.append(g);
	}

	QJsonObject labelsObj;
	for (auto it = fileGroupMap.constBegin(); it != fileGroupMap.constEnd(); ++it)
	{
		if (it.value() >= 0)
		{
			labelsObj.insert(it.key(), it.value());
		}
	}

	QJsonObject root;
	root.insert(QStringLiteral("version"), 1);
	root.insert(QStringLiteral("groups"), groupsArr);
	root.insert(QStringLiteral("labels"), labelsObj);

	QSaveFile file(labelsPath);
	if (!file.open(QIODevice::WriteOnly)) { return false; }
	file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
	return file.commit();
}

} // namespace lmms
