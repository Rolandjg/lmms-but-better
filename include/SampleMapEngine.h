/*
 * SampleMapEngine.h - audio feature extraction, k-NN 2D similarity layout,
 *                     and group color blending for the Sample Map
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

#ifndef LMMS_SAMPLE_MAP_ENGINE_H
#define LMMS_SAMPLE_MAP_ENGINE_H

#include "SampleFrame.h"
#include "lmms_export.h"

#include <QHash>
#include <QString>
#include <QStringList>

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace lmms
{

struct SampleMapColor
{
	std::uint8_t r = 130;
	std::uint8_t g = 148;
	std::uint8_t b = 166;
};

struct SampleMapGroup
{
	int id = 0;
	QString name;
	SampleMapColor color;
};

constexpr std::size_t kSampleMapFeatureDim = 24;
using SampleFeatureVector = std::array<float, kSampleMapFeatureDim>;

struct SampleMapPoint
{
	QString filePath;
	QString displayName;
	SampleFeatureVector features{};
	float x = 0.0f; // Normalized 2D coordinate in [-1, 1]
	float y = 0.0f; // Normalized 2D coordinate in [-1, 1]
	int groupId = -1; // -1 = unlabeled, >= 0 = explicitly labeled anchor
};

struct SampleFeatureCacheEntry
{
	std::int64_t fileSize = 0;
	std::int64_t mtimeMs = 0;
	SampleFeatureVector features{};
};

//! Uniform-grid spatial index over 2D map coordinates for fast radius queries
//! (hover hit-testing). Results match SampleMapEngine::findNearbyPoints ordering.
class LMMS_EXPORT SampleMapSpatialIndex
{
public:
	void build(const std::vector<SampleMapPoint>& points);
	void clear();

	//! Indices of points within maxRadius of (mapX, mapY) that pass the optional accept mask
	//! (mask[i] != 0), sorted by ascending distance then index, truncated to maxCount (if > 0).
	std::vector<int> query(
		float mapX,
		float mapY,
		float maxRadius,
		int maxCount = 24,
		const std::vector<char>* acceptMask = nullptr) const;

private:
	struct Entry
	{
		float x;
		float y;
		int index;
	};

	int cellCoord(float v, float origin) const;

	float m_minX = 0.0f;
	float m_minY = 0.0f;
	float m_cellSize = 1.0f;
	int m_cols = 0;
	int m_rows = 0;
	std::vector<int> m_cellStart; // size m_cols * m_rows + 1 (CSR layout)
	std::vector<Entry> m_entries;
};

class LMMS_EXPORT SampleMapEngine
{
public:
	//! Collect all supported audio sample files recursively from the given directories.
	static QStringList collectAudioFiles(const QStringList& directories, bool includeHidden = false);

	//! Check if a file path has a supported audio sample extension.
	static bool isSupportedAudioFile(const QString& filePath);

	//! Extract a fixed-dimension acoustic feature vector from decoded audio frames.
	static SampleFeatureVector extractFeatures(const std::vector<SampleFrame>& frames, int sampleRate);

	//! Decode an audio file and extract its acoustic feature vector.
	static std::optional<SampleFeatureVector> extractFeaturesFromFile(const QString& filePath);

	//! Compute a 2D k-NN similarity layout (PCA init + UMAP-style k-NN attractive/repulsive optimization).
	//! Populates x and y in [-1, 1] for every point.
	static void computeLayout(std::vector<SampleMapPoint>& points, int kNeighbors = 12, int iterations = 200);

	//! Compute blended colors for every point based on distance to labeled anchor points.
	//! Explicitly labeled anchors get their exact group color; unlabeled points smoothly blend
	//! between nearby labeled groups (e.g., yellow + green -> greenish-yellow).
	static std::vector<SampleMapColor> computePointColors(
		const std::vector<SampleMapPoint>& points,
		const std::vector<SampleMapGroup>& groups,
		SampleMapColor defaultColor = {120, 148, 170});

	//! Find indices of points within maxRadius of (mapX, mapY), sorted by ascending distance.
	static std::vector<int> findNearbyPoints(
		const std::vector<SampleMapPoint>& points,
		float mapX,
		float mapY,
		float maxRadius,
		int maxCount = 24);

	//! Feature cache persistence (keyed by canonical file path + size + mtime).
	static QHash<QString, SampleFeatureCacheEntry> loadFeatureCache(const QString& cachePath);
	static bool saveFeatureCache(
		const QString& cachePath,
		const QHash<QString, SampleFeatureCacheEntry>& cache);

	//! User groups and sample anchor labels persistence.
	static bool loadLabels(
		const QString& labelsPath,
		std::vector<SampleMapGroup>& outGroups,
		QHash<QString, int>& outFileGroupMap);
	static bool saveLabels(
		const QString& labelsPath,
		const std::vector<SampleMapGroup>& groups,
		const QHash<QString, int>& fileGroupMap);

	static QString defaultCachePath();
	static QString defaultLabelsPath();
};

} // namespace lmms

#endif // LMMS_SAMPLE_MAP_ENGINE_H
