/*
 * AudioRecorderWindow.h - LMMS-themed audio recording window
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

#ifndef LMMS_GUI_AUDIO_RECORDER_WINDOW_H
#define LMMS_GUI_AUDIO_RECORDER_WINDOW_H

#include <QPointer>
#include <QTimer>
#include <QWidget>

#include "AudioRecorder.h"
#include "lmms_export.h"

class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QStackedWidget;
class QToolButton;

namespace lmms
{

class BoolModel;
class ComboBoxModel;
class FloatModel;
class SamplePlayHandle;
class Track;

namespace gui
{

class Knob;
class LcdWidget;
class LiveWaveformDisplay;
class ModernSegmented;
class ModernToggle;
class StereoLevelMeterWidget;

//! LMMS-themed audio recording studio window: 7-segment LCD timecode, live oscilloscope/waveform
//! & dBFS meters, ModernSection preamp/input/session racks with LMMS knobs & toggles, and take bin.
class LMMS_EXPORT AudioRecorderWindow : public QWidget
{
	Q_OBJECT
public:
	explicit AudioRecorderWindow(AudioRecorder* recorder, QWidget* parent = nullptr);
	~AudioRecorderWindow() override;

	AudioRecorder* recorder() const { return m_recorder; }

	QSize sizeHint() const override { return {780, 560}; }

	//! Public helpers so toolbar/SongEditor/tests can trigger or refresh state cleanly
	void refreshDevices();
	void refreshTargetTracks();

public slots:
	void onRecordStopClicked();
	void onPauseResumeClicked();
	void onUndoTakeClicked();

protected:
	void showEvent(QShowEvent* event) override;
	void hideEvent(QHideEvent* event) override;
	void closeEvent(QCloseEvent* event) override;

private slots:
	void onMeterTick();
	void onRecorderStateChanged(lmms::AudioRecorder::State state);
	void onCountInUpdated(int beatsRemaining, int totalBeats);
	void onStreamStateChanged(bool open, const QString& error);
	void onTakesChanged();
	void onTrackAddedOrRemoved(lmms::Track* track);
	void onBrowseRecordingsDir();
	void onResetRecordingsDir();
	void onCreateNewSampleTrack();
	void onAuditionSelectedTake();
	void onInsertSelectedTake();
	void onNormalizeSelectedTake();
	void onRevealSelectedTake();
	void onDeleteSelectedTake();

private:
	void syncControlsFromRecorder();
	void updateTransportUi();
	void updateTakeActionButtons();
	void updateTimecodeLcd(double seconds, bool recordingColor);
	void stopAudition();
	QString selectedTakeId() const;

	AudioRecorder* m_recorder = nullptr;
	QTimer m_uiTimer;

	// Audition playback handle
	SamplePlayHandle* m_previewHandle = nullptr;
	QString m_previewingTakeId;

	// Top LMMS toolbar transport & LCD readout
	QToolButton* m_recordBtn = nullptr;
	QToolButton* m_pauseBtn = nullptr;
	QToolButton* m_undoBtn = nullptr;
	QToolButton* m_metronomeBtn = nullptr;
	QStackedWidget* m_lcdStack = nullptr;
	LcdWidget* m_minLcdIdle = nullptr;
	LcdWidget* m_secLcdIdle = nullptr;
	LcdWidget* m_csecLcdIdle = nullptr;
	LcdWidget* m_minLcdRec = nullptr;
	LcdWidget* m_secLcdRec = nullptr;
	LcdWidget* m_csecLcdRec = nullptr;
	QLabel* m_barBeatLabel = nullptr;
	QLabel* m_statusBadge = nullptr;
	QLabel* m_streamInfoLabel = nullptr;

	// Visualizers
	LiveWaveformDisplay* m_waveformDisplay = nullptr;
	StereoLevelMeterWidget* m_levelMeter = nullptr;

	// Input source & monitoring controls (models owned by their ModelViews)
	QComboBox* m_deviceCombo = nullptr;
	QToolButton* m_refreshDevicesBtn = nullptr;
	ModernSegmented* m_channelModeSeg = nullptr;
	ComboBoxModel* m_channelModeModel = nullptr;
	QComboBox* m_sampleRateCombo = nullptr;
	ModernSegmented* m_bitDepthSeg = nullptr;
	ComboBoxModel* m_bitDepthModel = nullptr;
	ModernSegmented* m_monitorModeSeg = nullptr;
	ComboBoxModel* m_monitorModeModel = nullptr;
	Knob* m_monitorVolKnob = nullptr;
	FloatModel* m_monitorVolModel = nullptr;

	// Preamp DSP controls
	Knob* m_inputGainKnob = nullptr;
	FloatModel* m_inputGainModel = nullptr;
	Knob* m_hpfCutoffKnob = nullptr;
	FloatModel* m_hpfCutoffModel = nullptr;
	Knob* m_gateThreshKnob = nullptr;
	FloatModel* m_gateThreshModel = nullptr;
	ModernToggle* m_hpfToggle = nullptr;
	BoolModel* m_hpfModel = nullptr;
	ModernToggle* m_gateToggle = nullptr;
	BoolModel* m_gateModel = nullptr;
	ModernToggle* m_limiterToggle = nullptr;
	BoolModel* m_limiterModel = nullptr;
	ModernToggle* m_autoNormalizeToggle = nullptr;
	BoolModel* m_autoNormalizeModel = nullptr;
	ModernToggle* m_autoTrimToggle = nullptr;
	BoolModel* m_autoTrimModel = nullptr;

	// Session & timing controls
	QComboBox* m_targetTrackCombo = nullptr;
	QToolButton* m_newTrackBtn = nullptr;
	ModernSegmented* m_recordModeSeg = nullptr;
	ComboBoxModel* m_recordModeModel = nullptr;
	ModernSegmented* m_countInSeg = nullptr;
	ComboBoxModel* m_countInModel = nullptr;
	ModernToggle* m_threshStartToggle = nullptr;
	BoolModel* m_threshStartModel = nullptr;
	Knob* m_threshStartKnob = nullptr;
	FloatModel* m_threshStartDbModel = nullptr;
	QDoubleSpinBox* m_latencyCompSpin = nullptr;
	QLineEdit* m_takePrefixEdit = nullptr;
	QLabel* m_dirLabel = nullptr;

	// Takes bin
	QListWidget* m_takesList = nullptr;
	QPushButton* m_auditionBtn = nullptr;
	QPushButton* m_insertBtn = nullptr;
	QPushButton* m_normalizeBtn = nullptr;
	QPushButton* m_revealBtn = nullptr;
	QPushButton* m_deleteTakeBtn = nullptr;

	bool m_syncing = false;
};

} // namespace gui

} // namespace lmms

#endif // LMMS_GUI_AUDIO_RECORDER_WINDOW_H
