/*
 * SampleMapWindow.cpp - 2D k-NN audio sample similarity map window & canvas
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

#include "SampleMapWindow.h"

#include "AudioEngine.h"
#include "DeprecationHelper.h"
#include "Engine.h"
#include "FileRevealer.h"
#include "GuiApplication.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "MainWindow.h"
#include "PatternStore.h"
#include "Sample.h"
#include "SampleBuffer.h"
#include "SampleClip.h"
#include "SampleDecoder.h"
#include "SamplePlayHandle.h"
#include "SampleTrack.h"
#include "Song.h"
#include "StringPairDrag.h"
#include "SubWindow.h"
#include "Track.h"
#include "embed.h"

#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QListWidget>
#include <QMenu>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QScrollBar>
#include <QSplitter>
#include <QVariantAnimation>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <list>
#include <mutex>
#include <unordered_map>

namespace lmms::gui
{

namespace
{

constexpr float kMinZoom = 0.35f;
constexpr float kMaxZoom = 30.0f;
constexpr float kHoverRadiusPx = 18.0f;
constexpr float kClusterLockRadiusPx = 14.0f;

QColor toQColor(const SampleMapColor& c)
{
	return QColor(c.r, c.g, c.b);
}

SampleMapColor toMapColor(const QColor& c)
{
	return {
		static_cast<std::uint8_t>(c.red()),
		static_cast<std::uint8_t>(c.green()),
		static_cast<std::uint8_t>(c.blue())
	};
}

QPointF wheelEventPos(const QWheelEvent* event)
{
#if (QT_VERSION >= QT_VERSION_CHECK(5, 14, 0))
	return event->position();
#else
	return event->posF();
#endif
}

QPixmap makeColorSwatchIcon(const QColor& color, int size = 10)
{
	QPixmap pm(size, size);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing, true);
	p.setPen(QPen(QColor(0, 0, 0, 140), 1.0));
	p.setBrush(color);
	p.drawEllipse(QRectF(1.0, 1.0, size - 2.0, size - 2.0));
	return pm;
}

//! History list that lets entries be dragged onto tracks / instruments like file browser items.
class SampleHistoryList : public QListWidget
{
public:
	using QListWidget::QListWidget;

protected:
	void startDrag(Qt::DropActions /*supportedActions*/) override
	{
		QListWidgetItem* item = currentItem();
		if (!item) { return; }
		const QString path = item->data(Qt::UserRole).toString();
		if (path.isEmpty()) { return; }
		new StringPairDrag(QStringLiteral("samplefile"), path, embed::getIconPixmap("sample_file"), this);
	}
};

QIcon colorSwatchIcon(const QColor& color)
{
	// Swatches are requested for every history update; reuse them per color
	static QHash<QRgb, QIcon> cache;
	auto it = cache.constFind(color.rgba());
	if (it != cache.constEnd()) { return *it; }
	if (cache.size() > 512) { cache.clear(); }
	return *cache.insert(color.rgba(), QIcon(makeColorSwatchIcon(color)));
}

} // namespace

// ============================================================================
// SamplePreviewLoader - decodes audition samples on a worker thread, keeps an
// LRU cache of decoded buffers, and prefetches the samples around the cursor
// so clicking / scroll-cycling through a cluster plays without a GUI stall.
// ============================================================================

class SamplePreviewLoader
{
public:
	//! Called on the worker thread after every decode attempt (buffer is null on failure).
	using LoadedCallback = std::function<void(const QString&, std::shared_ptr<const SampleBuffer>)>;

	static constexpr std::size_t MaxCacheBytes = 256u * 1024u * 1024u;
	static constexpr std::size_t MaxCacheEntries = 96;
	static constexpr qint64 MaxPrefetchFileBytes = 24 * 1024 * 1024;

	explicit SamplePreviewLoader(LoadedCallback onLoaded)
		: m_onLoaded(std::move(onLoaded))
		, m_worker([this] { run(); })
	{
	}

	~SamplePreviewLoader()
	{
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_stop = true;
		}
		m_cv.notify_all();
		m_worker.join();
	}

	//! Cached buffer for path (marks it recently used), or null.
	std::shared_ptr<const SampleBuffer> cached(const QString& path)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_cache.find(path);
		if (it == m_cache.end()) { return nullptr; }
		m_lru.splice(m_lru.begin(), m_lru, it->second.lruPos);
		return it->second.buffer;
	}

	//! Decode path as soon as possible (ahead of any prefetch work).
	void request(const QString& path)
	{
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_urgent.clear(); // only the latest audition matters
			m_urgent.push_back(path);
		}
		m_cv.notify_one();
	}

	//! Replace the prefetch queue (stale cursor positions are dropped).
	void prefetch(const QStringList& paths)
	{
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_prefetch.clear();
			for (const QString& path : paths)
			{
				if (m_cache.find(path) == m_cache.end() && !m_failed.contains(path)) { m_prefetch.push_back(path); }
			}
		}
		m_cv.notify_one();
	}

private:
	struct CacheEntry
	{
		std::shared_ptr<const SampleBuffer> buffer;
		std::size_t bytes;
		std::list<QString>::iterator lruPos;
	};

	struct QStringHash
	{
		std::size_t operator()(const QString& s) const { return qHash(s); }
	};

	void run()
	{
		for (;;)
		{
			QString path;
			bool urgent = false;
			{
				std::unique_lock<std::mutex> lock(m_mutex);
				m_cv.wait(lock, [this] { return m_stop || !m_urgent.empty() || !m_prefetch.empty(); });
				if (m_stop) { return; }
				urgent = !m_urgent.empty();
				auto& queue = urgent ? m_urgent : m_prefetch;
				path = queue.front();
				queue.pop_front();

				const auto cachedIt = m_cache.find(path);
				if (cachedIt != m_cache.end())
				{
					// Finished by an earlier prefetch: report it so the pending audition starts
					if (urgent)
					{
						auto buffer = cachedIt->second.buffer;
						lock.unlock();
						m_onLoaded(path, std::move(buffer));
					}
					continue;
				}
				if (!urgent && m_failed.contains(path)) { continue; }
			}

			// Long loops are only decoded when actually auditioned
			if (!urgent && QFileInfo(path).size() > MaxPrefetchFileBytes) { continue; }

			std::shared_ptr<const SampleBuffer> buffer;
			if (auto result = SampleDecoder::decode(path))
			{
				buffer = std::make_shared<SampleBuffer>(std::move(result->data), result->sampleRate, path);
			}

			{
				std::lock_guard<std::mutex> lock(m_mutex);
				if (buffer) { insertLocked(path, buffer); }
				else { m_failed.insert(path); }
			}
			if (urgent) { m_onLoaded(path, buffer); }
		}
	}

	void insertLocked(const QString& path, const std::shared_ptr<const SampleBuffer>& buffer)
	{
		const std::size_t bytes = buffer->size() * sizeof(SampleFrame);
		m_lru.push_front(path);
		m_cache[path] = CacheEntry{buffer, bytes, m_lru.begin()};
		m_cacheBytes += bytes;

		// Evict least recently used, but always keep the newest entry
		while (m_lru.size() > 1 && (m_cacheBytes > MaxCacheBytes || m_lru.size() > MaxCacheEntries))
		{
			auto it = m_cache.find(m_lru.back());
			m_cacheBytes -= it->second.bytes;
			m_cache.erase(it);
			m_lru.pop_back();
		}
	}

	LoadedCallback m_onLoaded;
	std::mutex m_mutex;
	std::condition_variable m_cv;
	bool m_stop = false;
	std::deque<QString> m_urgent;
	std::deque<QString> m_prefetch;
	std::list<QString> m_lru; // most recently used first
	std::unordered_map<QString, CacheEntry, QStringHash> m_cache;
	std::size_t m_cacheBytes = 0;
	QSet<QString> m_failed;
	std::thread m_worker; // last: starts after every other member is constructed
};

// ============================================================================
// SampleMapCanvas
// ============================================================================

SampleMapCanvas::SampleMapCanvas(QWidget* parent)
	: QWidget(parent)
{
	setMouseTracking(true);
	setFocusPolicy(Qt::StrongFocus);
	setMinimumSize(360, 260);
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

	m_flyAnim = new QVariantAnimation(this);
	m_flyAnim->setStartValue(0.0);
	m_flyAnim->setEndValue(1.0);
	m_flyAnim->setDuration(420);
	m_flyAnim->setEasingCurve(QEasingCurve::InOutCubic);

	m_pulseAnim = new QVariantAnimation(this);
	m_pulseAnim->setStartValue(0.0);
	m_pulseAnim->setEndValue(1.0);
	m_pulseAnim->setDuration(650);
	m_pulseAnim->setEasingCurve(QEasingCurve::OutCubic);
	connect(m_pulseAnim, &QVariantAnimation::valueChanged, this, [this](const QVariant& v) {
		m_pulseT = v.toFloat();
		update();
	});
	connect(m_pulseAnim, &QVariantAnimation::finished, this, [this] {
		m_pulseT = -1.0f;
		m_pulseIndex = -1;
		update();
	});
}

void SampleMapCanvas::flyToPoint(int pointIndex)
{
	if (pointIndex < 0 || pointIndex >= static_cast<int>(m_points.size())) { return; }

	m_selectedIndex = pointIndex;
	m_hoveredIndex = -1;
	m_nearbyIndices.clear();
	m_nearbyCycleIndex = 0;
	emit selectedPointChanged(pointIndex);

	m_flyAnim->stop();
	m_pulseAnim->stop();
	m_pulseT = -1.0f;
	m_pulseIndex = pointIndex;

	const float z0 = m_zoom;
	const float zT = std::clamp(std::max(m_zoom, 6.0f), kMinZoom, kMaxZoom);
	const float px0 = m_panX;
	const float py0 = m_panY;
	const float pxT = m_points[pointIndex].x;
	const float pyT = m_points[pointIndex].y;

	// Rebind the per-flight interpolation; zoom is interpolated in log space so it feels uniform
	m_flyAnim->disconnect(this);
	connect(m_flyAnim, &QVariantAnimation::valueChanged, this, [this, z0, zT, px0, py0, pxT, pyT](const QVariant& v) {
		const float t = v.toFloat();
		m_zoom = std::exp(std::log(z0) + (std::log(zT) - std::log(z0)) * t);
		m_panX = px0 + (pxT - px0) * t;
		m_panY = py0 + (pyT - py0) * t;
		update();
	});
	connect(m_flyAnim, &QVariantAnimation::finished, this, [this] {
		m_pulseAnim->start();
	});
	m_flyAnim->start();
}

void SampleMapCanvas::setData(
	std::vector<SampleMapPoint> points,
	std::vector<SampleMapGroup> groups)
{
	m_points = std::move(points);
	m_groups = std::move(groups);
	m_pathIndex.clear();
	for (int i = 0; i < static_cast<int>(m_points.size()); ++i)
	{
		m_pathIndex.insert(m_points[i].filePath, i);
	}
	m_spatialIndex.build(m_points);
	rebuildFilterMask();
	m_groupCentroidsValid = false;
	if (m_flyAnim) { m_flyAnim->stop(); }
	if (m_pulseAnim) { m_pulseAnim->stop(); }
	m_pulseIndex = -1;
	m_pulseT = -1.0f;
	m_hoveredIndex = -1;
	m_selectedIndex = -1;
	m_nearbyIndices.clear();
	m_nearbyCycleIndex = 0;
	recomputeColors();
	update();
}

void SampleMapCanvas::updateGroupsAndColors(const std::vector<SampleMapGroup>& groups)
{
	m_groups = groups;
	m_groupCentroidsValid = false;
	recomputeColors();
	update();
}

void SampleMapCanvas::setPointGroup(int pointIndex, int groupId)
{
	if (pointIndex < 0 || pointIndex >= static_cast<int>(m_points.size())) { return; }
	m_points[pointIndex].groupId = groupId;
	m_groupCentroidsValid = false;
	recomputeColors();
	update();
}

void SampleMapCanvas::setFilterText(const QString& filter)
{
	const QString trimmed = filter.trimmed();
	if (trimmed == m_filterText) { return; }
	m_filterText = trimmed;
	rebuildFilterMask();
	// The hovered cluster may now contain filtered-out dots
	if (m_hoveredIndex >= 0 && !matchesFilter(m_hoveredIndex))
	{
		m_hoveredIndex = -1;
		m_nearbyIndices.clear();
		m_nearbyCycleIndex = 0;
		emit hoveredPointChanged(-1);
	}
	update();
}

void SampleMapCanvas::rebuildFilterMask()
{
	invalidateDotLayer();
	m_filterMask.clear();
	if (m_filterText.isEmpty()) { return; }
	m_filterMask.resize(m_points.size());
	for (std::size_t i = 0; i < m_points.size(); ++i)
	{
		m_filterMask[i] = m_points[i].displayName.contains(m_filterText, Qt::CaseInsensitive)
			|| m_points[i].filePath.contains(m_filterText, Qt::CaseInsensitive);
	}
}

float SampleMapCanvas::baseScale() const
{
	const float minDim = static_cast<float>(std::max(1, std::min(width(), height())));
	return 0.44f * minDim * m_zoom;
}

QPointF SampleMapCanvas::mapToScreen(float mx, float my) const
{
	const float scale = baseScale();
	const float cx = 0.5f * static_cast<float>(width());
	const float cy = 0.5f * static_cast<float>(height());
	return QPointF(
		cx + (mx - m_panX) * scale,
		cy + (my - m_panY) * scale);
}

QPointF SampleMapCanvas::screenToMap(const QPointF& screenPos) const
{
	const float scale = std::max(1e-4f, baseScale());
	const float cx = 0.5f * static_cast<float>(width());
	const float cy = 0.5f * static_cast<float>(height());
	return QPointF(
		static_cast<float>(screenPos.x() - cx) / scale + m_panX,
		static_cast<float>(screenPos.y() - cy) / scale + m_panY);
}

void SampleMapCanvas::recomputeColors()
{
	m_pointColors = SampleMapEngine::computePointColors(
		m_points, m_groups, toMapColor(m_defaultDotColor));
	invalidateDotLayer();
}

bool SampleMapCanvas::matchesFilter(int pointIndex) const
{
	if (m_filterMask.empty()) { return true; }
	if (pointIndex < 0 || pointIndex >= static_cast<int>(m_filterMask.size())) { return false; }
	return m_filterMask[pointIndex] != 0;
}

void SampleMapCanvas::zoomAt(float factor, const QPointF& anchorScreenPos)
{
	const QPointF before = screenToMap(anchorScreenPos);
	m_zoom = std::clamp(m_zoom * factor, kMinZoom, kMaxZoom);
	const QPointF after = screenToMap(anchorScreenPos);
	m_panX += static_cast<float>(before.x() - after.x());
	m_panY += static_cast<float>(before.y() - after.y());
	update();
}

void SampleMapCanvas::zoomIn()
{
	zoomAt(1.3f, QPointF(0.5 * width(), 0.5 * height()));
}

void SampleMapCanvas::zoomOut()
{
	zoomAt(1.0f / 1.3f, QPointF(0.5 * width(), 0.5 * height()));
}

void SampleMapCanvas::resetView()
{
	m_zoom = 1.0f;
	m_panX = 0.0f;
	m_panY = 0.0f;
	update();
}

void SampleMapCanvas::updateHoverAt(const QPointF& screenPos, bool preserveCycleIfSameCluster)
{
	if (m_points.empty())
	{
		if (m_hoveredIndex != -1)
		{
			m_hoveredIndex = -1;
			m_nearbyIndices.clear();
			m_nearbyCycleIndex = 0;
			emit hoveredPointChanged(-1);
			update();
		}
		return;
	}

	const QPointF mapPos = screenToMap(screenPos);
	const float mapRadius = kHoverRadiusPx / std::max(1e-4f, baseScale());
	// Filtered-out points are excluded inside the query so they can't use up candidate slots
	auto candidates = m_spatialIndex.query(
		static_cast<float>(mapPos.x()),
		static_cast<float>(mapPos.y()),
		mapRadius,
		32,
		m_filterMask.empty() ? nullptr : &m_filterMask);

	const int prevHovered = m_hoveredIndex;
	const int prevCycle = m_nearbyCycleIndex;
	const std::vector<int> prevNearby = m_nearbyIndices;

	if (candidates.empty())
	{
		m_nearbyIndices.clear();
		m_nearbyCycleIndex = 0;
		m_hoveredIndex = -1;
	}
	else if (preserveCycleIfSameCluster
		&& !m_nearbyIndices.empty()
		&& QLineF(screenPos, m_lastHoverScreenPos).length() < kClusterLockRadiusPx
		&& std::find(candidates.begin(), candidates.end(), m_hoveredIndex) != candidates.end())
	{
		// Keep the user's scrolled selection stable while their cursor stays inside the cluster
		m_nearbyIndices = std::move(candidates);
		auto it = std::find(m_nearbyIndices.begin(), m_nearbyIndices.end(), m_hoveredIndex);
		m_nearbyCycleIndex = static_cast<int>(std::distance(m_nearbyIndices.begin(), it));
	}
	else
	{
		m_nearbyIndices = std::move(candidates);
		m_nearbyCycleIndex = 0;
		m_hoveredIndex = m_nearbyIndices[0];
		m_lastHoverScreenPos = screenPos;
	}

	if (m_hoveredIndex != prevHovered)
	{
		emit hoveredPointChanged(m_hoveredIndex);
	}
	// Moving the mouse over empty space or within the same dot changes nothing visible
	if (m_hoveredIndex != prevHovered || m_nearbyCycleIndex != prevCycle || m_nearbyIndices != prevNearby)
	{
		update();
	}
}

float SampleMapCanvas::dotRadius() const
{
	return std::clamp(3.6f + std::log2(std::max(1.0f, m_zoom)) * 1.15f, 3.2f, 7.5f);
}

void SampleMapCanvas::renderDotLayer(float dotRadius)
{
	const qreal dpr = devicePixelRatioF();
	const QSize pxSize = size() * dpr;
	if (m_dotLayer.size() != pxSize || m_dotLayer.devicePixelRatio() != dpr)
	{
		m_dotLayer = QPixmap(pxSize);
		m_dotLayer.setDevicePixelRatio(dpr);
	}

	QPainter p(&m_dotLayer);
	p.setRenderHint(QPainter::Antialiasing, true);

	// 1. Deep theme background
	p.fillRect(rect(), m_backgroundColor);

	// 2. Subtle coordinate grid
	{
		QPen gridPen(m_gridColor, 1.0);
		p.setPen(gridPen);
		const float step = (m_zoom > 4.0f) ? 0.1f : (m_zoom > 1.8f ? 0.25f : 0.5f);
		const QPointF topLeftMap = screenToMap(QPointF(0, 0));
		const QPointF botRightMap = screenToMap(QPointF(width(), height()));

		const float startX = std::floor(static_cast<float>(topLeftMap.x()) / step) * step;
		const float endX = static_cast<float>(botRightMap.x());
		for (float gx = startX; gx <= endX; gx += step)
		{
			const float sx = static_cast<float>(mapToScreen(gx, 0.0f).x());
			p.drawLine(QPointF(sx, 0.0), QPointF(sx, height()));
		}

		const float startY = std::floor(static_cast<float>(topLeftMap.y()) / step) * step;
		const float endY = static_cast<float>(botRightMap.y());
		for (float gy = startY; gy <= endY; gy += step)
		{
			const float sy = static_cast<float>(mapToScreen(0.0f, gy).y());
			p.drawLine(QPointF(0.0, sy), QPointF(width(), sy));
		}
	}

	// 3. All sample dots (hovered/selected dots are drawn larger on top by paintEvent)
	const float scale = baseScale();
	const float cx = 0.5f * static_cast<float>(width());
	const float cy = 0.5f * static_cast<float>(height());
	const float maxX = width() + 16.0f;
	const float maxY = height() + 16.0f;
	const QPen anchorPen(QColor(255, 255, 255, 210), 1.4);
	const QPen dotPen(QColor(10, 11, 13, 140), 0.8);
	const int n = static_cast<int>(m_points.size());
	const int numColors = static_cast<int>(m_pointColors.size());

	for (int i = 0; i < n; ++i)
	{
		const float sx = cx + (m_points[i].x - m_panX) * scale;
		const float sy = cy + (m_points[i].y - m_panY) * scale;
		if (sx < -16.0f || sx > maxX || sy < -16.0f || sy > maxY) { continue; }
		const QPointF sp(sx, sy);

		QColor fill = (i < numColors) ? toQColor(m_pointColors[i]) : m_defaultDotColor;

		if (!matchesFilter(i))
		{
			fill.setAlpha(38);
			p.setPen(Qt::NoPen);
			p.setBrush(fill);
			p.drawEllipse(sp, dotRadius * 0.75f, dotRadius * 0.75f);
			continue;
		}

		const bool isAnchor = m_points[i].groupId >= 0;
		fill.setAlpha(isAnchor ? 245 : 205);
		p.setPen(isAnchor ? anchorPen : dotPen);
		p.setBrush(fill);
		const float r = isAnchor ? dotRadius + 1.3f : dotRadius;
		p.drawEllipse(sp, r, r);
	}

	m_layerZoom = m_zoom;
	m_layerPanX = m_panX;
	m_layerPanY = m_panY;
	m_dotLayerValid = true;
}

void SampleMapCanvas::recomputeGroupCentroids()
{
	m_groupCentroids.clear();
	QHash<int, int> groupIndex;
	for (int gi = 0; gi < static_cast<int>(m_groups.size()); ++gi) { groupIndex.insert(m_groups[gi].id, gi); }

	std::vector<double> sumX(m_groups.size(), 0.0), sumY(m_groups.size(), 0.0);
	std::vector<int> count(m_groups.size(), 0);
	for (const auto& pt : m_points)
	{
		if (pt.groupId < 0) { continue; }
		const auto it = groupIndex.constFind(pt.groupId);
		if (it == groupIndex.constEnd()) { continue; }
		sumX[*it] += pt.x;
		sumY[*it] += pt.y;
		++count[*it];
	}
	for (int gi = 0; gi < static_cast<int>(m_groups.size()); ++gi)
	{
		if (count[gi] == 0) { continue; }
		m_groupCentroids.push_back({gi,
			static_cast<float>(sumX[gi] / count[gi]),
			static_cast<float>(sumY[gi] / count[gi])});
	}
	m_groupCentroidsValid = true;
}

void SampleMapCanvas::paintEvent(QPaintEvent* /*event*/)
{
	QPainter p(this);

	if (m_points.empty())
	{
		p.setRenderHint(QPainter::Antialiasing, true);
		p.fillRect(rect(), m_backgroundColor);
		p.setPen(m_dimTextColor);
		p.drawText(rect(), Qt::AlignCenter, tr("No audio samples loaded."));
		return;
	}

	const float dotRadius = this->dotRadius();
	const int n = static_cast<int>(m_points.size());

	// 1-3. Background, grid and dots come from a cached layer that is only re-rendered when the
	// view, data, colors or filter change -- hovering and cycling through a cluster just blits it.
	if (!m_dotLayerValid || m_layerZoom != m_zoom || m_layerPanX != m_panX || m_layerPanY != m_panY
		|| m_dotLayer.size() != size() * devicePixelRatioF())
	{
		renderDotLayer(dotRadius);
	}
	p.drawPixmap(0, 0, m_dotLayer);
	p.setRenderHint(QPainter::Antialiasing, true);

	// 4. Draw subtle halo on nearby cluster dots when hovering a cluster
	if (m_nearbyIndices.size() > 1)
	{
		p.setPen(QPen(QColor(m_highlightColor.red(), m_highlightColor.green(), m_highlightColor.blue(), 110), 1.2));
		p.setBrush(Qt::NoBrush);
		for (int idx : m_nearbyIndices)
		{
			if (idx == m_hoveredIndex || idx < 0 || idx >= n) { continue; }
			const QPointF sp = mapToScreen(m_points[idx].x, m_points[idx].y);
			p.drawEllipse(sp, dotRadius + 3.0f, dotRadius + 3.0f);
		}
	}

	// 5. Draw selected dot (if distinct from hovered)
	if (m_selectedIndex >= 0 && m_selectedIndex < n && m_selectedIndex != m_hoveredIndex)
	{
		const QPointF sp = mapToScreen(m_points[m_selectedIndex].x, m_points[m_selectedIndex].y);
		const QColor fill = toQColor(m_pointColors[m_selectedIndex]);
		p.setPen(QPen(m_textColor, 2.0));
		p.setBrush(fill);
		p.drawEllipse(sp, dotRadius + 2.2f, dotRadius + 2.2f);
	}

	// 5b. "Here you are" pulse after flying to a point from the history panel
	if (m_pulseIndex >= 0 && m_pulseIndex < n && m_pulseT >= 0.0f)
	{
		const QPointF sp = mapToScreen(m_points[m_pulseIndex].x, m_points[m_pulseIndex].y);
		for (int ring = 0; ring < 2; ++ring)
		{
			const float t = std::clamp(m_pulseT * 1.25f - ring * 0.25f, 0.0f, 1.0f);
			if (t <= 0.0f || t >= 1.0f) { continue; }
			QColor c = m_highlightColor;
			c.setAlphaF(0.85f * (1.0f - t));
			p.setPen(QPen(c, 2.5f - 1.5f * t));
			p.setBrush(Qt::NoBrush);
			const float r = dotRadius + 4.0f + 30.0f * t;
			p.drawEllipse(sp, r, r);
		}
	}

	// 6. Draw hovered / active dot on top with accent ring
	if (m_hoveredIndex >= 0 && m_hoveredIndex < n)
	{
		const QPointF sp = mapToScreen(m_points[m_hoveredIndex].x, m_points[m_hoveredIndex].y);
		const QColor fill = toQColor(m_pointColors[m_hoveredIndex]);

		// Outer accent glow ring
		p.setPen(QPen(QColor(m_highlightColor.red(), m_highlightColor.green(), m_highlightColor.blue(), 90), 4.0));
		p.setBrush(Qt::NoBrush);
		p.drawEllipse(sp, dotRadius + 4.5f, dotRadius + 4.5f);

		// Crisp inner highlight ring
		p.setPen(QPen(m_highlightColor, 2.0));
		p.setBrush(fill);
		p.drawEllipse(sp, dotRadius + 2.4f, dotRadius + 2.4f);
	}

	// 7. Draw group region label pills at the centroid of each group's anchors
	if (!m_groups.empty())
	{
		QFont labelFont = font();
		labelFont.setPointSizeF(std::max(8.0, labelFont.pointSizeF() - 0.5));
		labelFont.setBold(true);
		p.setFont(labelFont);
		const QFontMetrics fm(labelFont);

		if (!m_groupCentroidsValid) { recomputeGroupCentroids(); }
		for (const auto& centroid : m_groupCentroids)
		{
			const auto& group = m_groups[centroid.groupIndex];
			const QPointF sp = mapToScreen(centroid.x, centroid.y);

			const int textW = fm.horizontalAdvance(group.name);
			const int textH = fm.height();
			const QRectF pill(
				sp.x() - (textW + 22) * 0.5,
				sp.y() - dotRadius - textH - 12.0,
				textW + 22.0,
				textH + 6.0);

			QColor bg = m_panelColor;
			bg.setAlpha(210);
			p.setPen(QPen(toQColor(group.color), 1.2));
			p.setBrush(bg);
			p.drawRoundedRect(pill, 4.0, 4.0);

			p.setPen(Qt::NoPen);
			p.setBrush(toQColor(group.color));
			p.drawEllipse(QPointF(pill.left() + 9.0, pill.center().y()), 3.5, 3.5);

			p.setPen(m_textColor);
			p.drawText(
				QRectF(pill.left() + 16.0, pill.top(), pill.width() - 18.0, pill.height()),
				Qt::AlignVCenter | Qt::AlignLeft,
				group.name);
		}
	}

	// 8. Floating HUD pill for currently hovered or selected sample
	const int activeIdx = (m_hoveredIndex >= 0) ? m_hoveredIndex : m_selectedIndex;
	if (activeIdx >= 0 && activeIdx < n)
	{
		const auto& pt = m_points[activeIdx];
		QFileInfo fi(pt.filePath);
		QString title = pt.displayName;
		QString sub = fi.dir().dirName();
		if (m_hoveredIndex >= 0 && m_nearbyIndices.size() > 1)
		{
			sub += tr("  •  %1 / %2 nearby (scroll to cycle)")
				.arg(m_nearbyCycleIndex + 1)
				.arg(static_cast<int>(m_nearbyIndices.size()));
		}

		QFont titleFont = font();
		titleFont.setBold(true);
		QFont subFont = font();
		subFont.setPointSizeF(std::max(7.5, subFont.pointSizeF() - 1.0));

		const QFontMetrics fmTitle(titleFont);
		const QFontMetrics fmSub(subFont);
		const int w = std::min(width() - 24, std::max(fmTitle.horizontalAdvance(title), fmSub.horizontalAdvance(sub)) + 34);
		const int h = fmTitle.height() + fmSub.height() + 14;
		const QRectF hud(10.0, height() - h - 10.0, w, h);

		QColor bg = m_panelColor;
		bg.setAlpha(225);
		p.setPen(QPen(m_borderColor, 1.0));
		p.setBrush(bg);
		p.drawRoundedRect(hud, 4.0, 4.0);

		const QColor dotCol = toQColor(m_pointColors[activeIdx]);
		p.setPen(Qt::NoPen);
		p.setBrush(dotCol);
		p.drawEllipse(QPointF(hud.left() + 12.0, hud.center().y()), 4.5, 4.5);

		p.setFont(titleFont);
		p.setPen(m_textColor);
		p.drawText(
			QRectF(hud.left() + 24.0, hud.top() + 5.0, hud.width() - 30.0, fmTitle.height()),
			Qt::AlignVCenter | Qt::AlignLeft,
			fmTitle.elidedText(title, Qt::ElideMiddle, static_cast<int>(hud.width() - 30)));

		p.setFont(subFont);
		p.setPen(m_dimTextColor);
		p.drawText(
			QRectF(hud.left() + 24.0, hud.top() + 7.0 + fmTitle.height(), hud.width() - 30.0, fmSub.height()),
			Qt::AlignVCenter | Qt::AlignLeft,
			fmSub.elidedText(sub, Qt::ElideRight, static_cast<int>(hud.width() - 30)));
	}
}

void SampleMapCanvas::mouseMoveEvent(QMouseEvent* event)
{
	const QPointF pos = position(event);

	if (m_isPanning)
	{
		const float scale = std::max(1e-4f, baseScale());
		m_panX = m_panStartX - static_cast<float>(pos.x() - m_panStartPos.x()) / scale;
		m_panY = m_panStartY - static_cast<float>(pos.y() - m_panStartPos.y()) / scale;
		update();
		return;
	}

	if (m_leftPressedOnDot && m_pressedDotIndex >= 0 && m_pressedDotIndex < static_cast<int>(m_points.size()))
	{
		if ((pos - m_pressScreenPos).manhattanLength() > QApplication::startDragDistance())
		{
			m_leftPressedOnDot = false;
			const QString path = m_points[m_pressedDotIndex].filePath;
			m_pressedDotIndex = -1;
			new StringPairDrag(
				QStringLiteral("samplefile"),
				path,
				embed::getIconPixmap("sample_file"),
				this);
			return;
		}
	}

	updateHoverAt(pos, true);
}

void SampleMapCanvas::mousePressEvent(QMouseEvent* event)
{
	const QPointF pos = position(event);
	setFocus();

	if (event->button() == Qt::RightButton)
	{
		updateHoverAt(pos, true);
		const int target = (m_hoveredIndex >= 0) ? m_hoveredIndex : -1;
		if (target >= 0)
		{
			m_selectedIndex = target;
			emit selectedPointChanged(target);
			update();
		}
		emit contextMenuRequested(target, event->globalPos());
		return;
	}

	if (event->button() == Qt::MiddleButton)
	{
		m_isPanning = true;
		m_panStartPos = pos;
		m_panStartX = m_panX;
		m_panStartY = m_panY;
		setCursor(Qt::ClosedHandCursor);
		return;
	}

	if (event->button() == Qt::LeftButton)
	{
		updateHoverAt(pos, true);
		if (m_hoveredIndex >= 0)
		{
			m_selectedIndex = m_hoveredIndex;
			m_leftPressedOnDot = true;
			m_pressedDotIndex = m_hoveredIndex;
			m_pressScreenPos = pos;
			emit selectedPointChanged(m_selectedIndex);
			emit sampleAuditionRequested(m_selectedIndex);
			update();
		}
		else
		{
			m_isPanning = true;
			m_panStartPos = pos;
			m_panStartX = m_panX;
			m_panStartY = m_panY;
			setCursor(Qt::ClosedHandCursor);
		}
	}
}

void SampleMapCanvas::mouseReleaseEvent(QMouseEvent* event)
{
	if (m_isPanning)
	{
		m_isPanning = false;
		unsetCursor();
	}
	if (event->button() == Qt::LeftButton)
	{
		m_leftPressedOnDot = false;
		m_pressedDotIndex = -1;
	}
}

void SampleMapCanvas::wheelEvent(QWheelEvent* event)
{
	const int deltaY = event->angleDelta().y();
	if (deltaY == 0)
	{
		event->ignore();
		return;
	}

	const QPointF pos = wheelEventPos(event);
	const bool ctrlHeld = (event->modifiers() & Qt::ControlModifier) != 0;

	// When hovering over a cluster of nearby/overlapping dots (without Ctrl),
	// scroll cycles through the nearby dots instead of zooming.
	if (!ctrlHeld && m_hoveredIndex >= 0 && m_nearbyIndices.size() > 1)
	{
		const int count = static_cast<int>(m_nearbyIndices.size());
		const int step = (deltaY > 0) ? -1 : 1;
		m_nearbyCycleIndex = (m_nearbyCycleIndex + step + count) % count;
		m_hoveredIndex = m_nearbyIndices[m_nearbyCycleIndex];
		emit hoveredPointChanged(m_hoveredIndex);
		if (m_auditionOnScroll)
		{
			m_selectedIndex = m_hoveredIndex;
			emit selectedPointChanged(m_selectedIndex);
			emit sampleAuditionRequested(m_hoveredIndex);
		}
		update();
		event->accept();
		return;
	}

	// Otherwise zoom smoothly around the cursor
	const float factor = (deltaY > 0) ? 1.18f : (1.0f / 1.18f);
	zoomAt(factor, pos);
	event->accept();
}

void SampleMapCanvas::leaveEvent(QEvent* /*event*/)
{
	if (m_hoveredIndex != -1)
	{
		m_hoveredIndex = -1;
		m_nearbyIndices.clear();
		m_nearbyCycleIndex = 0;
		emit hoveredPointChanged(-1);
		update();
	}
}

void SampleMapCanvas::keyPressEvent(QKeyEvent* event)
{
	const int key = event->key();
	if (key == Qt::Key_Space && !event->isAutoRepeat())
	{
		const int target = (m_hoveredIndex >= 0) ? m_hoveredIndex : m_selectedIndex;
		if (target >= 0)
		{
			emit sampleAuditionRequested(target);
		}
		event->accept();
		return;
	}
	if (key == Qt::Key_Escape)
	{
		emit stopAuditionRequested();
		event->accept();
		return;
	}
	if (key == Qt::Key_Plus || key == Qt::Key_Equal)
	{
		zoomIn();
		event->accept();
		return;
	}
	if (key == Qt::Key_Minus)
	{
		zoomOut();
		event->accept();
		return;
	}
	if (key == Qt::Key_0)
	{
		resetView();
		event->accept();
		return;
	}
	if ((key == Qt::Key_Up || key == Qt::Key_Down || key == Qt::Key_BracketLeft || key == Qt::Key_BracketRight)
		&& m_nearbyIndices.size() > 1)
	{
		const int count = static_cast<int>(m_nearbyIndices.size());
		const int step = (key == Qt::Key_Up || key == Qt::Key_BracketLeft) ? -1 : 1;
		m_nearbyCycleIndex = (m_nearbyCycleIndex + step + count) % count;
		m_hoveredIndex = m_nearbyIndices[m_nearbyCycleIndex];
		emit hoveredPointChanged(m_hoveredIndex);
		if (m_auditionOnScroll)
		{
			m_selectedIndex = m_hoveredIndex;
			emit selectedPointChanged(m_selectedIndex);
			emit sampleAuditionRequested(m_hoveredIndex);
		}
		update();
		event->accept();
		return;
	}
	QWidget::keyPressEvent(event);
}

// ============================================================================
// SampleMapWindow
// ============================================================================

SampleMapWindow::SampleMapWindow(
	const QStringList& directories,
	const QString& scopeTitle,
	bool includeHidden,
	QWidget* parent)
	: QWidget(parent)
	, m_directories(directories)
	, m_scopeTitle(scopeTitle)
	, m_includeHidden(includeHidden)
{
	const QString title = m_scopeTitle.isEmpty()
		? tr("Sample Map")
		: tr("Sample Map — %1").arg(m_scopeTitle);
	setWindowTitle(title);
	setWindowIcon(embed::getIconPixmap("analysis"));
	resize(780, 560);

	m_previewLoader = std::make_unique<SamplePreviewLoader>(
		[this](const QString& path, std::shared_ptr<const SampleBuffer> buffer) {
			// Queued onto the GUI thread; dropped automatically if the window is gone
			QMetaObject::invokeMethod(this, [this, path, buffer = std::move(buffer)]() mutable {
				onPreviewLoaded(path, std::move(buffer));
			}, Qt::QueuedConnection);
		});

	// Load persisted user groups & sample anchor labels
	SampleMapEngine::loadLabels(SampleMapEngine::defaultLabelsPath(), m_groups, m_fileGroupMap);
	for (const auto& g : m_groups)
	{
		m_nextGroupId = std::max(m_nextGroupId, g.id + 1);
	}

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(6, 6, 6, 6);
	rootLayout->setSpacing(5);

	// --- Top toolbar ---
	auto* topBar = new QWidget(this);
	auto* topLayout = new QHBoxLayout(topBar);
	topLayout->setContentsMargins(0, 0, 0, 0);
	topLayout->setSpacing(5);

	m_filterEdit = new QLineEdit(topBar);
	m_filterEdit->setPlaceholderText(tr("Filter samples by name..."));
	m_filterEdit->setClearButtonEnabled(true);
	m_filterEdit->setMinimumWidth(160);
	topLayout->addWidget(m_filterEdit, 1);

	m_auditionOnScrollBox = new QCheckBox(tr("Audition on scroll"), topBar);
	m_auditionOnScrollBox->setToolTip(tr("Automatically play each sample as you scroll through nearby dots"));
	topLayout->addWidget(m_auditionOnScrollBox);

	auto* zoomOutBtn = new QPushButton(QStringLiteral("−"), topBar);
	zoomOutBtn->setFixedWidth(26);
	zoomOutBtn->setToolTip(tr("Zoom out (-)"));
	auto* zoomInBtn = new QPushButton(QStringLiteral("+"), topBar);
	zoomInBtn->setFixedWidth(26);
	zoomInBtn->setToolTip(tr("Zoom in (+)"));
	auto* resetBtn = new QPushButton(tr("Reset"), topBar);
	resetBtn->setToolTip(tr("Reset zoom and pan (0)"));
	m_reindexBtn = new QPushButton(embed::getIcon("reload"), QString(), topBar);
	m_reindexBtn->setToolTip(tr("Re-scan and re-index samples"));

	topLayout->addWidget(zoomOutBtn);
	topLayout->addWidget(zoomInBtn);
	topLayout->addWidget(resetBtn);
	topLayout->addWidget(m_reindexBtn);

	rootLayout->addWidget(topBar);

	// --- Group label & color bar ---
	auto* groupBar = new QWidget(this);
	auto* groupBarLayout = new QHBoxLayout(groupBar);
	groupBarLayout->setContentsMargins(0, 0, 0, 0);
	groupBarLayout->setSpacing(5);

	auto* groupsCaption = new QLabel(tr("Groups:"), groupBar);
	groupBarLayout->addWidget(groupsCaption);

	auto* addGroupBtn = new QPushButton(tr("+ Group"), groupBar);
	addGroupBtn->setToolTip(tr("Create a color-coded group (e.g. Snares, Hats, Kicks)"));
	groupBarLayout->addWidget(addGroupBtn);

	m_groupChipsContainer = new QWidget(groupBar);
	m_groupChipsLayout = new QHBoxLayout(m_groupChipsContainer);
	m_groupChipsLayout->setContentsMargins(0, 0, 0, 0);
	m_groupChipsLayout->setSpacing(4);
	m_groupChipsLayout->addStretch(1);
	groupBarLayout->addWidget(m_groupChipsContainer, 1);

	rootLayout->addWidget(groupBar);

	// --- Main 2D map canvas + "Recently heard" history panel ---
	auto* splitter = new QSplitter(Qt::Horizontal, this);
	splitter->setChildrenCollapsible(false);

	m_canvas = new SampleMapCanvas(splitter);
	splitter->addWidget(m_canvas);

	auto* historyPanel = new QWidget(splitter);
	auto* historyLayout = new QVBoxLayout(historyPanel);
	historyLayout->setContentsMargins(0, 0, 0, 0);
	historyLayout->setSpacing(4);

	auto* historyHeader = new QWidget(historyPanel);
	auto* historyHeaderLayout = new QHBoxLayout(historyHeader);
	historyHeaderLayout->setContentsMargins(0, 0, 0, 0);
	historyHeaderLayout->setSpacing(4);
	m_historyCaption = new QLabel(tr("Recently heard"), historyHeader);
	historyHeaderLayout->addWidget(m_historyCaption, 1);
	auto* clearHistoryBtn = new QPushButton(tr("Clear"), historyHeader);
	clearHistoryBtn->setToolTip(tr("Clear the list of recently heard samples"));
	historyHeaderLayout->addWidget(clearHistoryBtn);
	historyLayout->addWidget(historyHeader);

	m_historyList = new SampleHistoryList(historyPanel);
	m_historyList->setToolTip(tr("Samples you've auditioned, newest first.\n"
		"Click: jump to it on the map  •  Right-click: actions  •  Drag: drop onto a track"));
	m_historyList->setSelectionMode(QAbstractItemView::SingleSelection);
	m_historyList->setDragEnabled(true);
	m_historyList->setDragDropMode(QAbstractItemView::DragOnly);
	m_historyList->setContextMenuPolicy(Qt::CustomContextMenu);
	m_historyList->setUniformItemSizes(true);
	m_historyList->setTextElideMode(Qt::ElideMiddle);
	historyLayout->addWidget(m_historyList, 1);

	splitter->addWidget(historyPanel);
	splitter->setStretchFactor(0, 1);
	splitter->setStretchFactor(1, 0);
	splitter->setSizes({600, 190});
	historyPanel->setMinimumWidth(140);
	rootLayout->addWidget(splitter, 1);

	// --- Bottom status & progress bar ---
	auto* bottomBar = new QWidget(this);
	auto* bottomLayout = new QHBoxLayout(bottomBar);
	bottomLayout->setContentsMargins(0, 0, 0, 0);
	bottomLayout->setSpacing(8);

	m_statusLabel = new QLabel(tr("Ready"), bottomBar);
	bottomLayout->addWidget(m_statusLabel, 1);

	m_progressBar = new QProgressBar(bottomBar);
	m_progressBar->setFixedWidth(180);
	m_progressBar->setFixedHeight(14);
	m_progressBar->hide();
	bottomLayout->addWidget(m_progressBar);

	rootLayout->addWidget(bottomBar);

	// Connections
	connect(m_filterEdit, &QLineEdit::textChanged, m_canvas, &SampleMapCanvas::setFilterText);
	connect(m_auditionOnScrollBox, &QCheckBox::toggled, m_canvas, &SampleMapCanvas::setAuditionOnScroll);
	connect(zoomInBtn, &QPushButton::clicked, m_canvas, &SampleMapCanvas::zoomIn);
	connect(zoomOutBtn, &QPushButton::clicked, m_canvas, &SampleMapCanvas::zoomOut);
	connect(resetBtn, &QPushButton::clicked, m_canvas, &SampleMapCanvas::resetView);
	connect(m_reindexBtn, &QPushButton::clicked, this, [this] { startIndexing(true); });
	connect(addGroupBtn, &QPushButton::clicked, this, &SampleMapWindow::onAddGroupClicked);
	connect(clearHistoryBtn, &QPushButton::clicked, this, [this] {
		m_history.clear();
		rebuildHistoryList();
	});
	connect(m_historyList, &QListWidget::itemClicked, this, &SampleMapWindow::onHistoryItemActivated);
	connect(m_historyList, &QListWidget::itemActivated, this, &SampleMapWindow::onHistoryItemActivated);
	connect(m_historyList, &QListWidget::customContextMenuRequested, this, &SampleMapWindow::onHistoryContextMenu);

	connect(m_canvas, &SampleMapCanvas::sampleAuditionRequested, this, &SampleMapWindow::onSampleAuditionRequested);
	connect(m_canvas, &SampleMapCanvas::stopAuditionRequested, this, [this] {
		m_pendingAuditionPath.clear(); // also cancel a sample that is still loading
		stopPreview();
	});
	connect(m_canvas, &SampleMapCanvas::hoveredPointChanged, this, &SampleMapWindow::onHoveredPointChanged);
	connect(m_canvas, &SampleMapCanvas::selectedPointChanged, this, &SampleMapWindow::onSelectedPointChanged);
	connect(m_canvas, &SampleMapCanvas::contextMenuRequested, this, &SampleMapWindow::onCanvasContextMenu);

	rebuildGroupBar();

	if (!m_directories.isEmpty())
	{
		startIndexing(false);
	}
}

SampleMapWindow::~SampleMapWindow()
{
	cancelIndexing();
	m_previewLoader.reset();
	stopPreview();
}

SampleMapWindow* SampleMapWindow::openForDirectories(
	const QStringList& directories,
	const QString& scopeTitle,
	bool includeHidden)
{
	auto* win = new SampleMapWindow(directories, scopeTitle, includeHidden);
	if (getGUI() && getGUI()->mainWindow())
	{
		auto* subWin = getGUI()->mainWindow()->addWindowedWidget(win);
		subWin->setAttribute(Qt::WA_DeleteOnClose, true);
		subWin->resize(820, 600);
		subWin->show();
		subWin->raise();
		subWin->activateWindow();
	}
	else
	{
		win->setAttribute(Qt::WA_DeleteOnClose, true);
		win->show();
	}
	return win;
}

void SampleMapWindow::cancelIndexing()
{
	m_cancelFlag.store(true);
	if (m_workerThread.joinable())
	{
		m_workerThread.join();
	}
}

void SampleMapWindow::startIndexing(bool ignoreCache)
{
	cancelIndexing();
	m_cancelFlag.store(false);
	const int gen = ++m_indexingGeneration;

	m_progressBar->setRange(0, 0);
	m_progressBar->show();
	m_statusLabel->setText(tr("Scanning for audio samples..."));

	const QStringList dirs = m_directories;
	const bool includeHidden = m_includeHidden;
	const QHash<QString, int> fileGroupSnapshot = m_fileGroupMap;
	const QString cachePath = SampleMapEngine::defaultCachePath();

	m_workerThread = std::thread([this, dirs, includeHidden, ignoreCache, fileGroupSnapshot, cachePath, gen]() {
		const QStringList files = SampleMapEngine::collectAudioFiles(dirs, includeHidden);
		if (m_cancelFlag.load()) { return; }

		QMetaObject::invokeMethod(this, [this, count = files.size(), gen]() {
			if (gen != m_indexingGeneration.load()) { return; }
			if (count == 0)
			{
				m_progressBar->hide();
				m_canvas->setData({}, m_groups);
				m_statusLabel->setText(tr("No audio samples found in selected directory."));
			}
			else
			{
				m_progressBar->setRange(0, count);
				m_progressBar->setValue(0);
				m_statusLabel->setText(tr("Analyzing %1 samples...").arg(count));
			}
		}, Qt::QueuedConnection);

		if (files.isEmpty()) { return; }

		QHash<QString, SampleFeatureCacheEntry> cache = ignoreCache
			? QHash<QString, SampleFeatureCacheEntry>{}
			: SampleMapEngine::loadFeatureCache(cachePath);
		bool cacheDirty = false;

		std::vector<SampleMapPoint> points;
		points.reserve(files.size());

		int processed = 0;
		for (const QString& path : files)
		{
			if (m_cancelFlag.load()) { return; }

			QFileInfo fi(path);
			const std::int64_t fSize = fi.size();
			const std::int64_t fMtime = fi.lastModified().toMSecsSinceEpoch();

			std::optional<SampleFeatureVector> feat;
			auto cacheIt = cache.constFind(path);
			if (!ignoreCache && cacheIt != cache.constEnd()
				&& cacheIt->fileSize == fSize && cacheIt->mtimeMs == fMtime)
			{
				feat = cacheIt->features;
			}
			else
			{
				feat = SampleMapEngine::extractFeaturesFromFile(path);
				if (feat)
				{
					cache.insert(path, SampleFeatureCacheEntry{fSize, fMtime, *feat});
					cacheDirty = true;
				}
			}

			if (feat)
			{
				SampleMapPoint pt;
				pt.filePath = path;
				pt.displayName = fi.completeBaseName();
				pt.features = *feat;
				pt.groupId = fileGroupSnapshot.value(path, -1);
				points.push_back(std::move(pt));
			}

			++processed;
			if ((processed % 12) == 0 || processed == files.size())
			{
				QMetaObject::invokeMethod(this, [this, processed, total = files.size(), gen]() {
					if (gen != m_indexingGeneration.load()) { return; }
					m_progressBar->setValue(processed);
					m_statusLabel->setText(tr("Analyzing samples (%1 / %2)...").arg(processed).arg(total));
				}, Qt::QueuedConnection);
			}
		}

		if (m_cancelFlag.load()) { return; }

		if (cacheDirty)
		{
			SampleMapEngine::saveFeatureCache(cachePath, cache);
		}

		QMetaObject::invokeMethod(this, [this, count = points.size(), gen]() {
			if (gen != m_indexingGeneration.load()) { return; }
			m_progressBar->setRange(0, 0);
			m_statusLabel->setText(tr("Computing k-NN similarity map for %1 samples...").arg(count));
		}, Qt::QueuedConnection);

		SampleMapEngine::computeLayout(points, 12, 200);
		if (m_cancelFlag.load()) { return; }

		auto sharedPoints = std::make_shared<std::vector<SampleMapPoint>>(std::move(points));
		QMetaObject::invokeMethod(this, [this, sharedPoints, gen]() {
			if (gen != m_indexingGeneration.load()) { return; }
			m_progressBar->hide();
			m_canvas->setData(std::move(*sharedPoints), m_groups);
			rebuildGroupBar();
			updateStatusLabel();
		}, Qt::QueuedConnection);
	});
}

void SampleMapWindow::setPointsForTesting(std::vector<SampleMapPoint> points)
{
	cancelIndexing();
	m_progressBar->hide();
	m_canvas->setData(std::move(points), m_groups);
	rebuildGroupBar();
	updateStatusLabel();
}

int SampleMapWindow::addGroup(const QString& name, const QColor& color)
{
	const QString trimmed = name.trimmed();
	if (trimmed.isEmpty()) { return -1; }

	SampleMapGroup group;
	group.id = m_nextGroupId++;
	group.name = trimmed;
	group.color = toMapColor(color);
	m_groups.push_back(group);

	m_canvas->updateGroupsAndColors(m_groups);
	rebuildGroupBar();
	persistLabels();
	return group.id;
}

void SampleMapWindow::assignPointToGroup(int pointIndex, int groupId)
{
	const auto& pts = m_canvas->points();
	if (pointIndex < 0 || pointIndex >= static_cast<int>(pts.size())) { return; }

	const QString path = pts[pointIndex].filePath;
	if (groupId < 0)
	{
		m_fileGroupMap.remove(path);
	}
	else
	{
		m_fileGroupMap.insert(path, groupId);
	}

	m_canvas->setPointGroup(pointIndex, groupId);
	rebuildGroupBar();
	persistLabels();
	updateStatusLabel();
}

void SampleMapWindow::removeGroup(int groupId)
{
	m_groups.erase(
		std::remove_if(m_groups.begin(), m_groups.end(), [groupId](const SampleMapGroup& g) { return g.id == groupId; }),
		m_groups.end());

	for (auto it = m_fileGroupMap.begin(); it != m_fileGroupMap.end(); )
	{
		if (it.value() == groupId) { it = m_fileGroupMap.erase(it); }
		else { ++it; }
	}

	// Clear matching anchors on canvas
	for (int i = 0; i < static_cast<int>(m_canvas->points().size()); ++i)
	{
		if (m_canvas->points()[i].groupId == groupId)
		{
			m_canvas->setPointGroup(i, -1);
		}
	}

	m_canvas->updateGroupsAndColors(m_groups);
	rebuildGroupBar();
	persistLabels();
	updateStatusLabel();
}

void SampleMapWindow::persistLabels()
{
	if (!m_persistenceEnabled) { return; }
	SampleMapEngine::saveLabels(SampleMapEngine::defaultLabelsPath(), m_groups, m_fileGroupMap);
}

QColor SampleMapWindow::nextSuggestedGroupColor() const
{
	static const std::array<QColor, 8> palette = {
		QColor(0xf2, 0xd0, 0x3d), // Yellow (e.g. Snares)
		QColor(0x1d, 0xe2, 0x76), // Green  (e.g. Hats)
		QColor(0xe5, 0x48, 0x4d), // Red    (e.g. Kicks)
		QColor(0x3d, 0x9d, 0xf2), // Blue   (e.g. Claps)
		QColor(0xf2, 0x8c, 0x38), // Orange (e.g. Perc)
		QColor(0xa6, 0x6c, 0xf7), // Purple (e.g. FX)
		QColor(0x2d, 0xd4, 0xbf), // Cyan   (e.g. Toms)
		QColor(0xec, 0x5d, 0xa8)  // Pink   (e.g. Vocals)
	};
	return palette[m_groups.size() % palette.size()];
}

QString SampleMapWindow::groupNameForId(int groupId) const
{
	for (const auto& g : m_groups)
	{
		if (g.id == groupId) { return g.name; }
	}
	return {};
}

void SampleMapWindow::rebuildGroupBar()
{
	rebuildHistoryList();

	while (m_groupChipsLayout->count() > 0)
	{
		auto* item = m_groupChipsLayout->takeAt(0);
		if (item->widget()) { item->widget()->deleteLater(); }
		delete item;
	}

	if (m_groups.empty())
	{
		auto* hint = new QLabel(
			tr("Right-click a dot or click + Group to label & color-code regions"),
			m_groupChipsContainer);
		hint->setStyleSheet(QStringLiteral("color: #8d96a3; font-size: 8pt;"));
		m_groupChipsLayout->addWidget(hint);
		m_groupChipsLayout->addStretch(1);
		return;
	}

	const auto& pts = m_canvas->points();
	for (const auto& group : m_groups)
	{
		int anchorCount = 0;
		for (const auto& pt : pts)
		{
			if (pt.groupId == group.id) { ++anchorCount; }
		}

		const QString label = anchorCount > 0
			? QStringLiteral("%1 (%2)").arg(group.name).arg(anchorCount)
			: group.name;

		auto* chip = new QPushButton(makeColorSwatchIcon(toQColor(group.color)), label, m_groupChipsContainer);
		chip->setContextMenuPolicy(Qt::CustomContextMenu);
		chip->setToolTip(tr("Click to label the selected dot as '%1'. Right-click to edit or remove group.").arg(group.name));

		const int gid = group.id;
		connect(chip, &QPushButton::clicked, this, [this, gid]() {
			const int target = (m_canvas->selectedIndex() >= 0)
				? m_canvas->selectedIndex()
				: m_canvas->hoveredIndex();
			if (target >= 0)
			{
				assignPointToGroup(target, gid);
			}
		});

		connect(chip, &QPushButton::customContextMenuRequested, this, [this, chip, gid](const QPoint& pos) {
			QMenu menu(this);
			menu.addAction(tr("Rename group..."), this, [this, gid]() {
				auto it = std::find_if(m_groups.begin(), m_groups.end(), [gid](const SampleMapGroup& g) { return g.id == gid; });
				if (it == m_groups.end()) { return; }
				bool ok = false;
				const QString newName = QInputDialog::getText(
					this, tr("Rename Group"), tr("Group name:"), QLineEdit::Normal, it->name, &ok);
				if (ok && !newName.trimmed().isEmpty())
				{
					it->name = newName.trimmed();
					m_canvas->updateGroupsAndColors(m_groups);
					rebuildGroupBar();
					persistLabels();
				}
			});
			menu.addAction(tr("Change color..."), this, [this, gid]() {
				auto it = std::find_if(m_groups.begin(), m_groups.end(), [gid](const SampleMapGroup& g) { return g.id == gid; });
				if (it == m_groups.end()) { return; }
				const QColor chosen = QColorDialog::getColor(toQColor(it->color), this, tr("Choose Group Color"));
				if (chosen.isValid())
				{
					it->color = toMapColor(chosen);
					m_canvas->updateGroupsAndColors(m_groups);
					rebuildGroupBar();
					persistLabels();
				}
			});
			menu.addSeparator();
			menu.addAction(tr("Delete group"), this, [this, gid]() {
				removeGroup(gid);
			});
			menu.exec(chip->mapToGlobal(pos));
		});

		m_groupChipsLayout->addWidget(chip);
	}

	m_groupChipsLayout->addStretch(1);
}

void SampleMapWindow::onAddGroupClicked()
{
	bool ok = false;
	const QString name = QInputDialog::getText(
		this,
		tr("New Sample Group"),
		tr("Group label (e.g. Snares, Hats, Kicks):"),
		QLineEdit::Normal,
		QString(),
		&ok);
	if (!ok || name.trimmed().isEmpty()) { return; }

	const QColor color = QColorDialog::getColor(nextSuggestedGroupColor(), this, tr("Choose Group Color"));
	if (!color.isValid()) { return; }

	const int gid = addGroup(name, color);
	const int target = (m_canvas->selectedIndex() >= 0)
		? m_canvas->selectedIndex()
		: m_canvas->hoveredIndex();
	if (gid >= 0 && target >= 0)
	{
		assignPointToGroup(target, gid);
	}
}

void SampleMapWindow::onCanvasContextMenu(int pointIndex, const QPoint& globalPos)
{
	QMenu menu(this);

	if (pointIndex >= 0 && pointIndex < static_cast<int>(m_canvas->points().size()))
	{
		appendPointActions(menu, pointIndex);
	}
	else
	{
		menu.addAction(tr("Reset zoom & pan"), m_canvas, &SampleMapCanvas::resetView);
		menu.addAction(tr("Re-index samples"), this, [this]() { startIndexing(true); });
	}

	menu.exec(globalPos);
}

void SampleMapWindow::appendPointActions(QMenu& menu, int pointIndex)
{
	{
		const auto& pt = m_canvas->points()[pointIndex];
		auto* header = menu.addAction(pt.displayName);
		header->setEnabled(false);
		menu.addSeparator();

		menu.addAction(tr("Audition sample"), this, [this, pointIndex]() {
			onSampleAuditionRequested(pointIndex);
		});

		// Group labeling submenu / actions
		auto* labelMenu = menu.addMenu(tr("Label group"));
		for (const auto& group : m_groups)
		{
			const int gid = group.id;
			auto* act = labelMenu->addAction(
				makeColorSwatchIcon(toQColor(group.color)),
				group.name,
				this,
				[this, pointIndex, gid]() { assignPointToGroup(pointIndex, gid); });
			act->setCheckable(true);
			act->setChecked(pt.groupId == gid);
		}
		if (!m_groups.empty()) { labelMenu->addSeparator(); }
		labelMenu->addAction(tr("New group..."), this, [this, pointIndex]() {
			bool ok = false;
			const QString name = QInputDialog::getText(
				this, tr("New Sample Group"), tr("Group label:"), QLineEdit::Normal, QString(), &ok);
			if (!ok || name.trimmed().isEmpty()) { return; }
			const QColor color = QColorDialog::getColor(nextSuggestedGroupColor(), this, tr("Choose Group Color"));
			if (!color.isValid()) { return; }
			const int gid = addGroup(name, color);
			if (gid >= 0) { assignPointToGroup(pointIndex, gid); }
		});
		if (pt.groupId >= 0)
		{
			labelMenu->addAction(tr("Clear label"), this, [this, pointIndex]() {
				assignPointToGroup(pointIndex, -1);
			});
		}

		menu.addSeparator();
		const QString path = pt.filePath;
		menu.addAction(tr("Send to new AudioFileProcessor (Song Editor)"), this, [this, path]() {
			openInNewAudioFileProcessor(path, true);
		});
		menu.addAction(tr("Send to new AudioFileProcessor (Pattern Editor)"), this, [this, path]() {
			openInNewAudioFileProcessor(path, false);
		});
		menu.addAction(tr("Send to new Sample Track"), this, [this, path]() {
			openInNewSampleTrack(path);
		});
		menu.addSeparator();
		menu.addAction(embed::getIcon("folder"), tr("Show in file manager"), this, [path]() {
			FileRevealer::reveal(path);
		});
	}
}

void SampleMapWindow::onSampleAuditionRequested(int pointIndex)
{
	const auto& pts = m_canvas->points();
	if (pointIndex < 0 || pointIndex >= static_cast<int>(pts.size())) { return; }
	if (m_recordHistory) { recordHistory(pointIndex); }
	if (!Engine::audioEngine()) { return; }

	const QString& path = pts[pointIndex].filePath;
	if (auto buffer = m_previewLoader->cached(path))
	{
		m_pendingAuditionPath.clear();
		startPreview(std::move(buffer));
		return;
	}

	// Not decoded yet: silence the previous sample right away and play this one once it's loaded
	stopPreview();
	m_pendingAuditionPath = path;
	m_previewLoader->request(path);
}

void SampleMapWindow::onPreviewLoaded(const QString& path, std::shared_ptr<const SampleBuffer> buffer)
{
	if (path != m_pendingAuditionPath) { return; } // superseded by a newer audition (or stopped)
	m_pendingAuditionPath.clear();

	if (!buffer)
	{
		QMessageBox::warning(this, tr("Failed to load sample"),
			tr("The sample may be corrupted or unsupported."));
		return;
	}
	startPreview(std::move(buffer));
}

void SampleMapWindow::startPreview(std::shared_ptr<const SampleBuffer> buffer)
{
	if (!Engine::audioEngine() || !buffer) { return; }

	QMutexLocker locker(&m_pphMutex);
	stopPreview();

	auto* s = new SamplePlayHandle(new lmms::Sample{std::move(buffer)});
	s->setDoneMayReturnTrue(false);
	// addPlayHandle() takes ownership and deletes s on failure (e.g. criticalXRuns)
	if (Engine::audioEngine()->addPlayHandle(s))
	{
		m_previewPlayHandle = s;
	}
}

void SampleMapWindow::prefetchAround(int pointIndex)
{
	if (!Engine::audioEngine() || !m_previewLoader) { return; }
	const auto& pts = m_canvas->points();
	if (pointIndex < 0 || pointIndex >= static_cast<int>(pts.size())) { return; }

	// The hovered dot first, then the cluster in scroll-cycle order from the current position
	QStringList paths{pts[pointIndex].filePath};
	const auto& nearby = m_canvas->nearbyIndices();
	const int count = static_cast<int>(nearby.size());
	const int start = m_canvas->nearbyCycleIndex();
	for (int k = 1; k < count && paths.size() < 8; ++k)
	{
		for (int idx : {nearby[(start + k) % count], nearby[(start - k + count) % count]})
		{
			if (idx >= 0 && idx < static_cast<int>(pts.size()) && !paths.contains(pts[idx].filePath))
			{
				paths.append(pts[idx].filePath);
			}
		}
	}
	m_previewLoader->prefetch(paths);
}

void SampleMapWindow::recordHistory(int pointIndex)
{
	const auto& pts = m_canvas->points();
	if (pointIndex < 0 || pointIndex >= static_cast<int>(pts.size())) { return; }

	const QString& path = pts[pointIndex].filePath;
	if (!m_history.isEmpty() && m_history.first() == path) { return; }

	const int oldSize = m_history.size();
	const int existing = m_history.indexOf(path);
	if (existing >= 0) { m_history.removeAt(existing); }
	m_history.prepend(path);
	while (m_history.size() > MaxHistory)
	{
		m_history.removeLast();
	}

	// Update the list in place rather than rebuilding up to MaxHistory items on every audition
	if (!m_historyList) { return; }
	if (m_historyList->count() != oldSize)
	{
		rebuildHistoryList(); // out of sync; shouldn't happen
		return;
	}

	const int scroll = m_historyList->verticalScrollBar()->value();
	QListWidgetItem* current = m_historyList->currentItem();
	QListWidgetItem* item = nullptr;
	if (existing >= 0)
	{
		item = m_historyList->takeItem(existing);
	}
	else
	{
		item = new QListWidgetItem();
		fillHistoryItem(item, path);
	}
	m_historyList->insertItem(0, item);
	while (m_historyList->count() > MaxHistory)
	{
		QListWidgetItem* last = m_historyList->takeItem(m_historyList->count() - 1);
		if (last == current) { current = nullptr; }
		delete last;
	}
	if (current && m_historyList->currentItem() != current) { m_historyList->setCurrentItem(current); }
	m_historyList->verticalScrollBar()->setValue(scroll);
	m_historyCaption->setText(tr("Recently heard (%1)").arg(m_history.size()));
}

void SampleMapWindow::fillHistoryItem(QListWidgetItem* item, const QString& path)
{
	const int idx = m_canvas->indexOfPath(path);
	item->setData(Qt::UserRole, path);
	item->setToolTip(path);
	if (idx >= 0)
	{
		const auto& colors = m_canvas->pointColors();
		item->setText(m_canvas->points()[idx].displayName);
		const QColor c = idx < static_cast<int>(colors.size())
			? toQColor(colors[idx])
			: m_canvas->defaultDotColor();
		item->setIcon(colorSwatchIcon(c));
	}
	else
	{
		// Sample is no longer on the map (e.g. re-indexed with a different set)
		item->setText(QFileInfo(path).completeBaseName());
		item->setFlags(item->flags() & ~Qt::ItemIsEnabled);
	}
}

void SampleMapWindow::rebuildHistoryList()
{
	if (!m_historyList) { return; }

	const int scroll = m_historyList->verticalScrollBar()->value();
	const QString currentPath = m_historyList->currentItem()
		? m_historyList->currentItem()->data(Qt::UserRole).toString()
		: QString();

	m_historyList->clear();
	for (const QString& path : m_history)
	{
		auto* item = new QListWidgetItem(m_historyList);
		fillHistoryItem(item, path);
		if (path == currentPath) { m_historyList->setCurrentItem(item); }
	}
	m_historyList->verticalScrollBar()->setValue(scroll);

	m_historyCaption->setText(m_history.isEmpty()
		? tr("Recently heard")
		: tr("Recently heard (%1)").arg(m_history.size()));
}

void SampleMapWindow::onHistoryItemActivated(QListWidgetItem* item)
{
	if (!item) { return; }
	const int idx = m_canvas->indexOfPath(item->data(Qt::UserRole).toString());
	if (idx < 0) { return; }

	m_canvas->flyToPoint(idx);
	// Replay without reshuffling the list under the user's cursor
	m_recordHistory = false;
	onSampleAuditionRequested(idx);
	m_recordHistory = true;
}

void SampleMapWindow::onHistoryContextMenu(const QPoint& pos)
{
	QListWidgetItem* item = m_historyList->itemAt(pos);
	if (!item) { return; }
	const QString path = item->data(Qt::UserRole).toString();
	const int idx = m_canvas->indexOfPath(path);
	if (idx < 0) { return; }

	m_historyList->setCurrentItem(item);
	m_canvas->flyToPoint(idx);

	QMenu menu(this);
	menu.addAction(tr("Remove from history"), this, [this, path]() {
		m_history.removeAll(path);
		rebuildHistoryList();
	});
	menu.addSeparator();
	appendPointActions(menu, idx);
	menu.exec(m_historyList->viewport()->mapToGlobal(pos));
}

void SampleMapWindow::stopPreview()
{
	QMutexLocker locker(&m_pphMutex);
	if (m_previewPlayHandle != nullptr)
	{
		if (Engine::audioEngine())
		{
			Engine::audioEngine()->removePlayHandle(m_previewPlayHandle);
		}
		m_previewPlayHandle = nullptr;
	}
}

void SampleMapWindow::onHoveredPointChanged(int pointIndex)
{
	updateStatusLabel();
	prefetchAround(pointIndex);
}

void SampleMapWindow::onSelectedPointChanged(int /*pointIndex*/)
{
	updateStatusLabel();
}

void SampleMapWindow::updateStatusLabel()
{
	const int total = static_cast<int>(m_canvas->points().size());
	const int idx = (m_canvas->hoveredIndex() >= 0) ? m_canvas->hoveredIndex() : m_canvas->selectedIndex();

	if (idx >= 0 && idx < total)
	{
		const auto& pt = m_canvas->points()[idx];
		QString info = tr("%1 samples  •  %2").arg(total).arg(pt.displayName);
		if (pt.groupId >= 0)
		{
			const QString gName = groupNameForId(pt.groupId);
			if (!gName.isEmpty())
			{
				info += tr(" [%1]").arg(gName);
			}
		}
		m_statusLabel->setText(info);
	}
	else
	{
		m_statusLabel->setText(
			tr("%1 samples  •  Click dot: audition  •  Scroll on dot: cycle nearby  •  Drag empty: pan  •  Right-click: label  •  Recently heard: click to jump back")
				.arg(total));
	}
}

void SampleMapWindow::openInNewAudioFileProcessor(const QString& filePath, bool songEditor)
{
	TrackContainer* tc = songEditor
		? static_cast<TrackContainer*>(Engine::getSong())
		: static_cast<TrackContainer*>(Engine::patternStore());
	if (!tc) { return; }

	auto* track = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, tc));
	if (!track) { return; }

	track->loadInstrument("audiofileprocessor");
	if (track->instrument())
	{
		track->instrument()->loadFile(filePath);
	}
}

void SampleMapWindow::openInNewSampleTrack(const QString& filePath)
{
	if (!Engine::getSong()) { return; }
	auto* track = dynamic_cast<SampleTrack*>(Track::create(Track::Type::Sample, Engine::getSong()));
	if (!track) { return; }

	auto* clip = dynamic_cast<SampleClip*>(track->createClip(TimePos(0)));
	if (clip)
	{
		clip->setSampleFile(filePath);
	}
}

void SampleMapWindow::closeEvent(QCloseEvent* event)
{
	cancelIndexing();
	m_pendingAuditionPath.clear();
	stopPreview();
	QWidget::closeEvent(event);
}

void SampleMapWindow::hideEvent(QHideEvent* event)
{
	m_pendingAuditionPath.clear();
	stopPreview();
	QWidget::hideEvent(event);
}

} // namespace lmms::gui
