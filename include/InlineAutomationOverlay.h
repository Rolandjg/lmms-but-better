/*
 * InlineAutomationOverlay.h - Ableton-style inline track automation overlay widget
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

#ifndef LMMS_GUI_INLINE_AUTOMATION_OVERLAY_H
#define LMMS_GUI_INLINE_AUTOMATION_OVERLAY_H

#include <optional>
#include <vector>

#include <QPointF>
#include <QPointer>
#include <QRect>
#include <QWidget>

#include "AutomationClip.h"
#include "WheelAccumulator.h"
#include "lmms_export.h"

class QMenu;

namespace lmms
{

class AutomatableModel;
class Track;

namespace gui
{

class TextFloat;
class TrackView;

//! Built-in Ableton-style quick automation shapes insertable at any timeline position
enum class InlineAutomationShape
{
	Sine1,
	Sine2,
	Triangle,
	RampUp,
	RampDown,
	ExpSwellUp,
	ExpDropDown,
	SCurveUp,
	SCurveDown,
	SquareGate,
	Gate4Step,
	RandomSteps
};

//! Normalized (0..1) automation pattern snapshot for copy/paste/duplicate/move across bars, params, or tracks
struct CopiedAutomationNode
{
	int relTick = 0;
	float normIn = 0.f;
	float normOut = 0.f;
	float curve = 0.f;
};

struct CopiedAutomationPattern
{
	int lengthTicks = 0;
	std::vector<CopiedAutomationNode> nodes;
};

//! Find the Song Track that owns @p model (track controls, instrument, track FX, MIDI CC), or nullptr.
LMMS_EXPORT Track* findOwningSongTrack(AutomatableModel* model);

//! Show / create inline automation for @p model on its owning track (or @p explicitTrack),
//! enabling Song Editor inline automation mode and switching the track to that parameter.
LMMS_EXPORT AutomationClip* showInlineAutomationForModel(AutomatableModel* model, Track* explicitTrack = nullptr);

//! Insert one of the preset shapes into @p clip spanning [startTick, startTick + lengthTicks].
LMMS_EXPORT void insertInlineAutomationShape(
	AutomationClip* clip, InlineAutomationShape shape, int startTick, int lengthTicks);

//! Populate @p menu with Ableton-style automation actions for @p trackView.
//! @param insertAtTick Optional timeline tick (when right-clicking on the lane) where inserted shapes/pastes start.
//! @param insertLengthTicks Optional length override (e.g., from an active time selection).
LMMS_EXPORT void populateInlineAutomationMenu(
	QMenu* menu, TrackView* trackView, int insertAtTick = -1, int insertLengthTicks = -1);

//! Try to accept an "automatable_model" drop onto @p trackView as an inline automation lane.
//! Returns true if handled.
LMMS_EXPORT bool handleInlineAutomationDrop(TrackView* trackView, QDropEvent* de);

//! Overlay painted directly on top of a TrackContentWidget in Song Editor when
//! Ableton-style inline automation mode is active.
class LMMS_EXPORT InlineAutomationOverlay : public QWidget
{
	Q_OBJECT
public:
	explicit InlineAutomationOverlay(TrackView* trackView, QWidget* parent);
	~InlineAutomationOverlay() override;

	//! Sync visibility and connections with the current SongEditor automation mode & setting.
	void syncVisibility();

	//! Currently displayed AutomationClip (may be nullptr if previewing an unautomated parameter).
	AutomationClip* activeClip() const;

	//! Parameter model currently displayed (either activeClip's firstObject or preview model).
	AutomatableModel* displayedModel() const;

	//! Clear any Alt+Scroll preview override and return to the track's active inline automation clip.
	void clearPreviewOverride();

	//! Cycle what this track is currently displaying (+1 next, -1 previous).
	//! When the track has >= 2 inline automations, cycles between them;
	//! otherwise cycles preview parameters on the track without creating empty lanes.
	void cycleDisplayedParameter(int delta);

	//! Handle Alt+Scroll wheel switching (can also be forwarded from TrackView header).
	bool handleAltWheelSwitch(QWheelEvent* we);

	//! Time-range selection & Ableton-style pattern operations (Move, Copy, Paste, Duplicate, Delete)
	bool hasTimeSelection() const { return m_selStartTick >= 0 && m_selEndTick > m_selStartTick; }
	int selectionStartTick() const { return m_selStartTick; }
	int selectionEndTick() const { return m_selEndTick; }
	void setTimeSelection(int startTick, int endTick);
	void clearTimeSelection();
	bool copySelection();
	bool pasteAt(int destTick);
	bool duplicateSelection();
	bool deleteSelection();
	static bool hasCopiedPattern();

	//! Coordinate helpers exposed for painting and tests
	float pixelsPerTick() const;
	float xOfTick(int tick) const;
	int tickAtX(float x) const;
	float yOfValue(float value) const;
	float valueAtY(float y) const;
	QRect hudRect() const { return computeHudLayout().container; }

protected:
	void paintEvent(QPaintEvent* pe) override;
	void mousePressEvent(QMouseEvent* me) override;
	void mouseMoveEvent(QMouseEvent* me) override;
	void mouseReleaseEvent(QMouseEvent* me) override;
	void mouseDoubleClickEvent(QMouseEvent* me) override;
	void keyPressEvent(QKeyEvent* ke) override;
	void contextMenuEvent(QContextMenuEvent* cme) override;
	void dragEnterEvent(QDragEnterEvent* dee) override;
	void dropEvent(QDropEvent* de) override;
	void leaveEvent(QEvent* e) override;
	void wheelEvent(QWheelEvent* we) override;

private slots:
	void onTrackAutomationsChanged();
	void onAutomationModeChanged(bool enabled);

private:
	enum class HudHit
	{
		None,
		ParamButton,
		PrevButton,
		NextButton,
		AddButton,
		DrawButton
	};

	struct HudLayout
	{
		QRect container;
		QRect paramRect;
		QRect prevRect;
		QRect nextRect;
		QRect addRect;
		QRect drawRect;
	};

	struct SegmentInfo
	{
		int startTick = 0;
		int endTick = 0;
		QPointF handlePos;
		float currentCurve = 0.0f;
		bool bendable = false;
	};

	enum class DragMode
	{
		None,
		PendingClickOrSelect,
		Node,
		CurveBend,
		SegmentShift,
		PencilDraw,
		RangeSelect,
		RangeMove
	};

	Track* track() const;
	bool isDrawMode() const;
	void reconnectWatchedClip();
	void reconnectPreviewModel();
	int snapStepTicks() const;
	int quantizeTick(int tick, bool unquantized) const;
	float snapValue(float value, const AutomatableModel* model) const;
	std::optional<int> nodeAt(const QPoint& pos) const;
	std::optional<SegmentInfo> segmentAt(const QPoint& pos, bool requireNearCurve = false) const;
	bool isOnCurveHandle(const QPoint& pos, const SegmentInfo& seg) const;
	bool isOnCurve(const QPoint& pos) const;
	bool isInSelectionBand(const QPoint& pos) const;
	HudLayout computeHudLayout() const;
	HudHit hudHitAt(const QPoint& pos) const;
	void updateHover(const QPoint& pos, Qt::KeyboardModifiers mods = Qt::NoModifier);
	void showNodeReadout(AutomationClip* clip, int tick, bool showOutValue = false);
	void showCurveReadout(AutomationClip* clip, float curve, const QPoint& anchor);
	void showRangeReadout(const QString& title, int startTick, int endTick, const QPoint& anchor);
	void hideNodeReadout();
	void applyPencilPoint(AutomationClip* clip, int tick, float value, bool unquantized, bool stepped);
	void paintSelection(QPainter& p) const;
	void paintCurve(QPainter& p, const AutomationClip* clip, const QColor& stroke,
		bool drawFill, float penWidth) const;
	void paintNodes(QPainter& p, const AutomationClip* clip) const;
	void paintCurveHandle(QPainter& p, const AutomationClip* clip) const;
	void paintHud(QPainter& p) const;
	void openParamPicker();
	void openHudMenu();

	TrackView* m_trackView;
	QPointer<AutomationClip> m_watchedClip;
	QPointer<AutomatableModel> m_watchedPreviewModel;
	QPointer<AutomatableModel> m_previewOverrideModel;

	std::optional<int> m_hoverNode;
	std::optional<SegmentInfo> m_hoverSegment;
	bool m_hoverCurveHandle = false;
	bool m_hoverCurve = false;
	bool m_hoverSelection = false;
	HudHit m_hoverHud = HudHit::None;

	DragMode m_dragMode = DragMode::None;
	std::optional<int> m_dragNode;
	QPointer<AutomationClip> m_dragClip;
	QPoint m_dragOffset;
	float m_fineAnchorValue = 0.f;
	float m_fineAnchorY = 0.f;
	bool m_fineModeActive = false;

	// Pending click vs horizontal range-select drag
	QPoint m_pendingPressPos;
	int m_pendingPressTick = 0;
	bool m_pendingUnquantized = false;
	bool m_hadSelectionOnPress = false;

	// Time-range selection state
	int m_selStartTick = -1;
	int m_selEndTick = -1;
	int m_rangeAnchorTick = 0;

	// Range move / copy-drag state
	int m_moveOrigStartTick = 0;
	int m_moveOrigEndTick = 0;
	int m_moveGrabTick = 0;
	bool m_moveCopyMode = false;
	AutomationClip::timeMap m_moveOrigTimeMap;
	CopiedAutomationPattern m_movePattern;

	// Curve bend drag state
	int m_bendStartTick = 0;
	int m_bendEndTick = 0;
	float m_bendStartCurve = 0.f;
	float m_bendStartY = 0.f;

	// Segment vertical shift drag state
	int m_segStartTick = 0;
	int m_segEndTick = 0;
	float m_segStartY = 0.f;
	float m_segOrigStartIn = 0.f;
	float m_segOrigStartOut = 0.f;
	float m_segOrigEndIn = 0.f;
	float m_segOrigEndOut = 0.f;

	// Pencil draw drag state
	int m_lastPencilTick = -1;
	float m_lastPencilValue = 0.f;

	bool m_skipContextMenu = false;
	WheelAccumulator m_altWheelSteps;

	static QPointer<TextFloat> s_readoutFloat;
	static CopiedAutomationPattern s_clipboardPattern;
};

} // namespace gui
} // namespace lmms

#endif // LMMS_GUI_INLINE_AUTOMATION_OVERLAY_H
