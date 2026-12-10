/*
 * SampleMapWindow.h - 2D k-NN audio sample similarity map window & canvas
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

#ifndef LMMS_GUI_SAMPLE_MAP_WINDOW_H
#define LMMS_GUI_SAMPLE_MAP_WINDOW_H

#include "SampleMapEngine.h"
#include "lmms_export.h"

#include <QColor>
#include <QHash>
#include <QMutex>
#include <QPixmap>
#include <QPointF>
#include <QStringList>
#include <QWidget>

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

class QCheckBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QMenu;
class QProgressBar;
class QVariantAnimation;
class QPushButton;

namespace lmms
{

class PlayHandle;
class SampleBuffer;

namespace gui
{

class SamplePreviewLoader;

class LMMS_EXPORT SampleMapCanvas : public QWidget
{
	Q_OBJECT
	Q_PROPERTY(QColor backgroundColor READ backgroundColor WRITE setBackgroundColor)
	Q_PROPERTY(QColor gridColor READ gridColor WRITE setGridColor)
	Q_PROPERTY(QColor defaultDotColor READ defaultDotColor WRITE setDefaultDotColor)
	Q_PROPERTY(QColor highlightColor READ highlightColor WRITE setHighlightColor)
	Q_PROPERTY(QColor textColor READ textColor WRITE setTextColor)
	Q_PROPERTY(QColor dimTextColor READ dimTextColor WRITE setDimTextColor)
	Q_PROPERTY(QColor panelColor READ panelColor WRITE setPanelColor)
	Q_PROPERTY(QColor borderColor READ borderColor WRITE setBorderColor)

public:
	explicit SampleMapCanvas(QWidget* parent = nullptr);
	~SampleMapCanvas() override = default;

	void setData(
		std::vector<SampleMapPoint> points,
		std::vector<SampleMapGroup> groups);
	void updateGroupsAndColors(const std::vector<SampleMapGroup>& groups);
	void setPointGroup(int pointIndex, int groupId);
	void setFilterText(const QString& filter);

	const std::vector<SampleMapPoint>& points() const { return m_points; }
	const std::vector<SampleMapColor>& pointColors() const { return m_pointColors; }
	int hoveredIndex() const { return m_hoveredIndex; }
	int selectedIndex() const { return m_selectedIndex; }
	const std::vector<int>& nearbyIndices() const { return m_nearbyIndices; }
	int nearbyCycleIndex() const { return m_nearbyCycleIndex; }
	float zoom() const { return m_zoom; }

	void zoomIn();
	void zoomOut();
	void resetView();
	//! Select a point and smoothly pan/zoom the view onto it, then pulse it.
	void flyToPoint(int pointIndex);
	//! Index of the point with the given file path, or -1.
	int indexOfPath(const QString& filePath) const { return m_pathIndex.value(filePath, -1); }
	void setAuditionOnScroll(bool enabled) { m_auditionOnScroll = enabled; }
	bool auditionOnScroll() const { return m_auditionOnScroll; }

	QPointF mapToScreen(float mx, float my) const;
	QPointF screenToMap(const QPointF& screenPos) const;

	// Theme color properties
	QColor backgroundColor() const { return m_backgroundColor; }
	void setBackgroundColor(const QColor& c) { m_backgroundColor = c; invalidateDotLayer(); update(); }
	QColor gridColor() const { return m_gridColor; }
	void setGridColor(const QColor& c) { m_gridColor = c; invalidateDotLayer(); update(); }
	QColor defaultDotColor() const { return m_defaultDotColor; }
	void setDefaultDotColor(const QColor& c) { m_defaultDotColor = c; recomputeColors(); update(); }
	QColor highlightColor() const { return m_highlightColor; }
	void setHighlightColor(const QColor& c) { m_highlightColor = c; update(); }
	QColor textColor() const { return m_textColor; }
	void setTextColor(const QColor& c) { m_textColor = c; update(); }
	QColor dimTextColor() const { return m_dimTextColor; }
	void setDimTextColor(const QColor& c) { m_dimTextColor = c; update(); }
	QColor panelColor() const { return m_panelColor; }
	void setPanelColor(const QColor& c) { m_panelColor = c; update(); }
	QColor borderColor() const { return m_borderColor; }
	void setBorderColor(const QColor& c) { m_borderColor = c; update(); }

signals:
	void sampleAuditionRequested(int pointIndex);
	void stopAuditionRequested();
	void hoveredPointChanged(int pointIndex);
	void selectedPointChanged(int pointIndex);
	void contextMenuRequested(int pointIndex, const QPoint& globalPos);

protected:
	void paintEvent(QPaintEvent* event) override;
	void mouseMoveEvent(QMouseEvent* event) override;
	void mousePressEvent(QMouseEvent* event) override;
	void mouseReleaseEvent(QMouseEvent* event) override;
	void wheelEvent(QWheelEvent* event) override;
	void leaveEvent(QEvent* event) override;
	void keyPressEvent(QKeyEvent* event) override;

private:
	float baseScale() const;
	void recomputeColors();
	void updateHoverAt(const QPointF& screenPos, bool preserveCycleIfSameCluster);
	bool matchesFilter(int pointIndex) const;
	void rebuildFilterMask();
	void zoomAt(float factor, const QPointF& anchorScreenPos);
	float dotRadius() const;
	void invalidateDotLayer() { m_dotLayerValid = false; }
	void renderDotLayer(float dotRadius);
	void recomputeGroupCentroids();

	std::vector<SampleMapPoint> m_points;
	std::vector<SampleMapGroup> m_groups;
	std::vector<SampleMapColor> m_pointColors;
	QHash<QString, int> m_pathIndex;
	SampleMapSpatialIndex m_spatialIndex;

	QString m_filterText;
	std::vector<char> m_filterMask; // 1 = matches current filter; empty when no filter

	// Cached rendering of all dots for the current view; hover/selection overlays are drawn on top
	QPixmap m_dotLayer;
	bool m_dotLayerValid = false;
	float m_layerZoom = 0.0f;
	float m_layerPanX = 0.0f;
	float m_layerPanY = 0.0f;

	struct GroupCentroid
	{
		int groupIndex;
		float x;
		float y;
	};
	std::vector<GroupCentroid> m_groupCentroids;
	bool m_groupCentroidsValid = false;

	// Fly-to animation (history navigation) and arrival pulse
	QVariantAnimation* m_flyAnim = nullptr;
	QVariantAnimation* m_pulseAnim = nullptr;
	int m_pulseIndex = -1;
	float m_pulseT = -1.0f;

	float m_zoom = 1.0f;
	float m_panX = 0.0f;
	float m_panY = 0.0f;

	int m_hoveredIndex = -1;
	int m_selectedIndex = -1;
	std::vector<int> m_nearbyIndices;
	int m_nearbyCycleIndex = 0;
	QPointF m_lastHoverScreenPos;

	bool m_isPanning = false;
	bool m_leftPressedOnDot = false;
	int m_pressedDotIndex = -1;
	QPointF m_pressScreenPos;
	QPointF m_panStartPos;
	float m_panStartX = 0.0f;
	float m_panStartY = 0.0f;

	bool m_auditionOnScroll = false;

	// Default colors matching data/themes/default/style.css
	QColor m_backgroundColor{0x0e, 0x10, 0x13};
	QColor m_gridColor{0x1c, 0x20, 0x26};
	QColor m_defaultDotColor{0x74, 0x8f, 0xab};
	QColor m_highlightColor{0x1d, 0xe2, 0x76};
	QColor m_textColor{0xdc, 0xe2, 0xea};
	QColor m_dimTextColor{0x8d, 0x96, 0xa3};
	QColor m_panelColor{0x17, 0x1a, 0x1e};
	QColor m_borderColor{0x2d, 0x32, 0x3a};
};

class LMMS_EXPORT SampleMapWindow : public QWidget
{
	Q_OBJECT
public:
	explicit SampleMapWindow(
		const QStringList& directories,
		const QString& scopeTitle = QString(),
		bool includeHidden = false,
		QWidget* parent = nullptr);
	~SampleMapWindow() override;

	//! Open a SampleMapWindow inside LMMS's MDI workspace for the given directories.
	static SampleMapWindow* openForDirectories(
		const QStringList& directories,
		const QString& scopeTitle = QString(),
		bool includeHidden = false);

	SampleMapCanvas* canvas() const { return m_canvas; }

	//! Programmatic helpers (also used by tests)
	int addGroup(const QString& name, const QColor& color);
	void assignPointToGroup(int pointIndex, int groupId);
	void removeGroup(int groupId);
	void setPointsForTesting(std::vector<SampleMapPoint> points);
	void setPersistenceEnabled(bool enabled) { m_persistenceEnabled = enabled; }

	//! File paths of recently auditioned samples, most recent first.
	const QStringList& auditionHistory() const { return m_history; }
	QListWidget* historyList() const { return m_historyList; }
	static constexpr int MaxHistory = 50;

	void startIndexing(bool ignoreCache = false);
	void cancelIndexing();

protected:
	void closeEvent(QCloseEvent* event) override;
	void hideEvent(QHideEvent* event) override;

private slots:
	void onSampleAuditionRequested(int pointIndex);
	void stopPreview();
	void onHoveredPointChanged(int pointIndex);
	void onSelectedPointChanged(int pointIndex);
	void onCanvasContextMenu(int pointIndex, const QPoint& globalPos);
	void onAddGroupClicked();
	void onHistoryItemActivated(QListWidgetItem* item);
	void onHistoryContextMenu(const QPoint& pos);

private:
	void rebuildGroupBar();
	void recordHistory(int pointIndex);
	void fillHistoryItem(QListWidgetItem* item, const QString& path);
	void startPreview(std::shared_ptr<const SampleBuffer> buffer);
	void onPreviewLoaded(const QString& path, std::shared_ptr<const SampleBuffer> buffer);
	void prefetchAround(int pointIndex);
	void appendPointActions(QMenu& menu, int pointIndex);
	void rebuildHistoryList();
	void updateStatusLabel();
	void persistLabels();
	void openInNewAudioFileProcessor(const QString& filePath, bool songEditor);
	void openInNewSampleTrack(const QString& filePath);
	QColor nextSuggestedGroupColor() const;
	QString groupNameForId(int groupId) const;

	QStringList m_directories;
	QString m_scopeTitle;
	bool m_includeHidden = false;

	SampleMapCanvas* m_canvas = nullptr;
	QLineEdit* m_filterEdit = nullptr;
	QCheckBox* m_auditionOnScrollBox = nullptr;
	QPushButton* m_reindexBtn = nullptr;
	QWidget* m_groupChipsContainer = nullptr;
	QHBoxLayout* m_groupChipsLayout = nullptr;
	QProgressBar* m_progressBar = nullptr;
	QLabel* m_statusLabel = nullptr;
	QListWidget* m_historyList = nullptr;
	QLabel* m_historyCaption = nullptr;

	QStringList m_history;
	bool m_recordHistory = true;

	std::vector<SampleMapGroup> m_groups;
	QHash<QString, int> m_fileGroupMap;
	int m_nextGroupId = 1;
	bool m_persistenceEnabled = true;

	// Background indexing thread
	std::thread m_workerThread;
	std::atomic<bool> m_cancelFlag{false};
	std::atomic<int> m_indexingGeneration{0};

	// Audio preview handle; samples are decoded off the GUI thread and cached
	std::unique_ptr<SamplePreviewLoader> m_previewLoader;
	QString m_pendingAuditionPath;
	PlayHandle* m_previewPlayHandle = nullptr;
	QRecursiveMutex m_pphMutex;
};

} // namespace gui

} // namespace lmms

#endif // LMMS_GUI_SAMPLE_MAP_WINDOW_H
