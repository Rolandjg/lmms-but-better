/*
 * SampleEditorWindow.h - precise editor for the audio of a sample clip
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

#ifndef LMMS_GUI_SAMPLE_EDITOR_WINDOW_H
#define LMMS_GUI_SAMPLE_EDITOR_WINDOW_H

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QElapsedTimer>
#include <QPointer>
#include <QTimer>
#include <QWidget>

#include "lmms_export.h"
#include "SampleClip.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QScrollBar;
class QSpinBox;

namespace lmms
{

class SampleBuffer;
class SamplePlayHandle;
class Track;

namespace gui
{

//! The zoomable waveform of the sample editor. Shows the clip's whole sample and highlights the part the clip plays.
//! All positions are frames of the clip's sample in playback order, so frame 0 is the last one of a reversed sample.
class LMMS_EXPORT SampleWaveEditor : public QWidget
{
	Q_OBJECT
public:
	//! Positions snap to a grid of the song or to a time step; with neither they snap to single frames
	struct Snap
	{
		double ticks = 0.;
		double milliseconds = 0.;
		bool transients = false;
	};

	explicit SampleWaveEditor(QWidget* parent = nullptr);

	void setClip(SampleClip* clip);
	//! Catch up with changes of the clip
	void syncWithClip();

	double framesPerTick() const;
	//! Number of frames of the sample
	double sampleFrames() const;
	double clipStart() const;
	double clipEnd() const;

	double cursorFrame() const { return m_cursor; }
	void setCursorFrame(double frame);
	//! The selected range, if any
	std::optional<std::pair<double, double>> selection() const;
	void setSelection(double from, double to);
	void clearSelection();
	void setPlayhead(std::optional<double> frame);

	//! With the knife, clicking slices the sample and dragging slices out a section
	void setKnifeMode(bool on);
	bool knifeMode() const { return m_knifeMode; }
	//! The slice that is being edited, or -1 for the whole clip
	int activeSlice() const { return m_activeSlice; }
	void setActiveSlice(int index);
	//! First and last frame of a slice
	std::optional<std::pair<double, double>> sliceRange(int index) const;
	int sliceAt(double frame) const;
	//! The loudest sample of a range, before the clip's gain and fades
	float peakLevel(double from, double to) const;

	void setSnap(Snap snap) { m_snap = snap; }
	Snap snap() const { return m_snap; }
	//! Where the sample's hits (drums, plucks, ...) start
	const std::vector<double>& transients() const;
	//! The point of the song's grid closest to @p frame, for a grid of @p ticks
	double nearestGridPoint(double frame, double ticks) const;
	void setSnapToZeroCrossings(bool on) { m_snapToZeroCrossings = on; }
	//! @p frame moved to where the current snapping settings allow it
	double snapped(double frame) const;

	double frameAt(double x) const { return m_viewStart + x * m_framesPerPixel; }
	double xOf(double frame) const { return (frame - m_viewStart) / m_framesPerPixel; }
	double framesPerPixel() const { return m_framesPerPixel; }
	double viewStart() const { return m_viewStart; }
	void setViewStart(double frame);
	//! First and last frame that can be scrolled to
	std::pair<double, double> scrollRange() const;
	void zoom(double factor, double anchorX);
	void showRange(double from, double to);

	QSize sizeHint() const override { return {900, 280}; }
	QSize minimumSizeHint() const override { return {320, 140}; }

signals:
	void viewChanged();
	void cursorChanged();
	//! An interactive edit is about to change the clip for the first time
	void editStarted();
	void activeSliceChanged();
	//! The knife was used on this range, or on a single point if both are the same
	void sliceRequested(double from, double to);
	//! A slice was stretched by dragging its right edge
	void sliceStretched(int index, double newLength);
	//! The square on a slice's right edge was dragged to @p frame
	void edgeWarped(int index, double frame);
	void joinRequested(int index);

protected:
	void paintEvent(QPaintEvent* event) override;
	void mousePressEvent(QMouseEvent* event) override;
	void mouseMoveEvent(QMouseEvent* event) override;
	void mouseReleaseEvent(QMouseEvent* event) override;
	void mouseDoubleClickEvent(QMouseEvent* event) override;
	void wheelEvent(QWheelEvent* event) override;
	void resizeEvent(QResizeEvent* event) override;
	void leaveEvent(QEvent* event) override;

private:
	enum class Drag { None, Knife, StretchSlice, WarpEdge, Select, Pan, Start, End, FadeIn, FadeOut, FadeInCurve, FadeOutCurve };

	struct Peak
	{
		float min = 0.f;
		float max = 0.f;
	};

	void rebuildPeaks();
	float sampleAt(long frame, int channel) const;
	Peak peakOf(long from, long to, int channel) const;
	double nearestZeroCrossing(double frame) const;
	QRectF waveRect() const;
	//! Where the handle of @p drag is, if the clip has it right now
	std::optional<QPointF> handlePos(Drag drag) const;
	Drag dragAt(const QPointF& pos) const;
	void updateMouseCursor(Drag drag);
	//! The slice whose right edge is at @p x, or -1
	int sliceEdgeAt(double x) const;
	//! Whether @p pos is on the square of the edge at the same place
	bool onEdgeSquare(const QPointF& pos) const;
	//! While an edge is dragged only the picture is stretched. Convert between frames and where they are shown.
	double shownFrame(double frame) const;
	double sourceFrame(double shown) const;
	void paintSlices(QPainter& p);
	void paintMarkerStrip(QPainter& p);
	void paintRuler(QPainter& p);
	void paintLane(QPainter& p, const QRectF& lane, int channel);
	void paintHandles(QPainter& p);

	QPointer<SampleClip> m_clip;
	std::shared_ptr<const SampleBuffer> m_buffer;
	std::size_t m_unslicedSize = 0;
	//! Peaks of PeakFrames frames each, per channel and in buffer order
	std::array<std::vector<Peak>, 2> m_peaks;

	mutable std::optional<std::vector<double>> m_transients; //!< found when needed
	bool m_transientsReversed = false;

	double m_viewStart = 0.;
	double m_framesPerPixel = 1.;
	double m_cursor = 0.;
	double m_selectionAnchor = 0.;
	double m_selectionEnd = 0.;
	std::optional<double> m_playhead;
	Snap m_snap;
	bool m_snapToZeroCrossings = false;
	bool m_knifeMode = false;
	std::optional<double> m_knifeFrame; //!< where the knife is hovering, or where its drag is
	double m_knifeStart = 0.;
	int m_activeSlice = -1;
	int m_dragSlice = -1;

	Drag m_drag = Drag::None;
	Drag m_hover = Drag::None;
	bool m_dragEdited = false;
	QPointF m_dragStart;
	double m_dragStartValue = 0.;
	//! How far an edge may be dragged
	std::pair<double, double> m_dragLimits;
};




//! Window for editing a sample clip more precisely than in the Song Editor: its edges and cuts can be placed on
//! single sample frames instead of ticks. There is one window, which shows the last clip it was opened for.
class LMMS_EXPORT SampleEditorWindow : public QWidget
{
	Q_OBJECT
public:
	explicit SampleEditorWindow(QWidget* parent = nullptr);
	~SampleEditorWindow() override;

	//! Show @p clip in the sample editor, opening it if needed
	static SampleEditorWindow* open(SampleClip* clip);

	void setClip(SampleClip* clip);
	SampleClip* clip() const { return m_clip; }
	SampleWaveEditor* waveEditor() const { return m_wave; }

	QSize sizeHint() const override { return {960, 480}; }

public slots:
	void togglePreview();
	void stopPreview();
	//! Split the clip at the cursor
	void cutAtCursor();
	void trimToSelection();
	//! Cut the selected part out of the clip, leaving a gap
	void deleteSelection();
	void reverse();
	void normalize();
	//! Make slices at both ends of a range and edit the part between them, or slice once if both are the same.
	//! Unlike cutting, this keeps the clip in one piece.
	void sliceRange(double from, double to);
	void stretchSlice(int index, double newLength);
	//! Move the edge between a slice and the next one, stretching both of them
	void warpEdge(int index, double frame);
	//! Slice the clip, or the slice that is being edited, at every transient
	void sliceAtTransients();
	//! Warp all slice edges to the grid that is set for snapping, or to 1/16 notes
	void quantizeSlices();
	//! Remove the edge between a slice and the next one
	void joinSlices(int index);
	void removeSlices();
	//! Show the previous (-1) or next (1) clip of the track
	void showNeighbor(int direction);

protected:
	bool event(QEvent* event) override;
	void keyPressEvent(QKeyEvent* event) override;
	void hideEvent(QHideEvent* event) override;

private slots:
	void refresh();
	void updateInfo();
	void updateScrollBar();
	void updatePlayhead();
	void clipDestroyed();

private:
	//! Remember the clip for undo. Quick successive edits of the same @p field are undone together.
	void checkPoint(const QObject* field = nullptr);
	void cutOut(double from, double to);
	void applySpeedAndPitch(bool speedChanged);
	void followTempo(double bpm);
	void setSpeedAndPitch(double speed, double semitones);
	//! Run an edit of the clip that may take a while, with undo and a progress dialog
	void runClipEdit(const std::function<void(const std::function<void(float)>&)>& edit, const QObject* field = nullptr);
	void warpTo(const std::vector<double>& edges);
	//! Set the speed of the clip or slice; the pitch follows unless it is preserved
	void changeSpeed(double speed);
	void editActiveSlice(const SampleClip::SliceEdit& edit, const QObject* field = nullptr);
	void updateSliceBox();
	SampleClip* neighbor(int direction) const;
	//! After undoing a cut the track has new clip objects, so look for the one that took the place of ours
	void findReplacement();
	void closeWindow();

	QPointer<SampleClip> m_clip;
	QPointer<Track> m_track;
	int m_lastPosition = 0;
	QString m_lastFile;

	SampleWaveEditor* m_wave;
	QScrollBar* m_scrollBar;
	QLabel* m_info;
	QPushButton* m_playButton;
	QPushButton* m_cutButton;
	QPushButton* m_knifeButton;
	QPushButton* m_removeSlicesButton;
	QPushButton* m_quantizeButton;
	QComboBox* m_sliceBox;
	QPushButton* m_trimButton;
	QPushButton* m_deleteButton;
	QPushButton* m_previousButton;
	QPushButton* m_nextButton;
	QPushButton* m_resetSpeedButton;
	QDoubleSpinBox* m_start;
	QDoubleSpinBox* m_end;
	QDoubleSpinBox* m_length;
	QDoubleSpinBox* m_fadeIn;
	QDoubleSpinBox* m_fadeOut;
	QSpinBox* m_fadeInCurve;
	QSpinBox* m_fadeOutCurve;
	QDoubleSpinBox* m_gain;
	QDoubleSpinBox* m_speed;
	QDoubleSpinBox* m_pitch;
	QCheckBox* m_preservePitch;
	QCheckBox* m_followTempo;
	QDoubleSpinBox* m_sampleBpm;

	bool m_refreshing = false;
	bool m_stretching = false;
	const QObject* m_checkPointField = nullptr;
	QElapsedTimer m_checkPointTimer;

	SamplePlayHandle* m_preview = nullptr;
	double m_previewStart = 0.; //!< frame of the clip's sample where the preview started
	QTimer m_previewTimer;
};


} // namespace gui

} // namespace lmms

#endif // LMMS_GUI_SAMPLE_EDITOR_WINDOW_H
