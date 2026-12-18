/*
 * AudioRecorder.h - full-featured DAW microphone/line-in audio recorder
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

#ifndef LMMS_AUDIO_RECORDER_H
#define LMMS_AUDIO_RECORDER_H

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include <QDateTime>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>

#include "LmmsTypes.h"
#include "LocklessRingBuffer.h"
#include "ModernWidgets.h"
#include "SampleFrame.h"
#include "TimePos.h"
#include "lmms_export.h"

namespace lmms
{

class AudioBusHandle;
class AudioResampler;
class PlayHandle;
class SampleClip;
class SampleTrack;

namespace detail
{
class AudioMonitorPlayHandle;
}

//! Real-time safe microphone / line-in audio recorder with live SampleClip building,
//! count-in, punch-in/out, threshold auto-start, preamp DSP, monitoring, and WAV export.
class LMMS_EXPORT AudioRecorder : public QObject
{
	Q_OBJECT
public:
	enum class State
	{
		Idle,
		CountIn,
		WaitingForSignal,
		Recording,
		Paused
	};

	enum class RecordingMode
	{
		OverdubWithSong,   //!< Play the song while recording onto the timeline
		Standalone,        //!< Record freely without starting song playback
		PunchInOutLoop     //!< Use song loop points as automatic punch-in / punch-out region
	};

	enum class ChannelMode
	{
		MonoLeft,          //!< Record input channel 1 to both L/R
		MonoRight,         //!< Record input channel 2 to both L/R
		MonoSum,           //!< Average input L+R to mono
		Stereo             //!< Record stereo input channels 1 & 2
	};

	enum class MonitorMode
	{
		Off,
		WhileRecording,
		AlwaysWhenArmed
	};

	enum class BitDepth
	{
		Int16,
		Int24,
		Float32
	};

	struct InputDeviceInfo
	{
		QString id;        //!< Empty string means system default input device
		QString name;
		bool isDefault = false;
	};

	struct RecordedTake
	{
		QString id;
		QString name;
		QString filePath;
		QPointer<SampleTrack> track;
		QPointer<SampleClip> clip;
		TimePos startPos;
		sample_rate_t sampleRate = 44100;
		BitDepth bitDepth = BitDepth::Int24;
		f_cnt_t frameCount = 0;
		float peakLinear = 0.0f;
		QDateTime timestamp;
	};

	struct LivePeakBucket
	{
		float min = 0.0f;
		float max = 0.0f;
	};

	explicit AudioRecorder(QObject* parent = nullptr);
	~AudioRecorder() override;

	static bool hasCaptureBackend();
	static std::vector<InputDeviceInfo> enumerateInputDevices();

	//! Live capture stream control (for metering & monitoring even when not recording)
	bool openInputStream();
	void closeInputStream();
	bool isInputStreamOpen() const { return m_streamOpen.load(std::memory_order_acquire); }
	QString lastError() const { return m_lastError; }
	sample_rate_t capturedSampleRate() const { return m_captureSampleRate.load(std::memory_order_acquire); }
	ch_cnt_t capturedChannels() const { return m_captureChannels.load(std::memory_order_acquire); }

	//! Transport / recording actions
	bool startRecording();
	bool startRecording(RecordingMode overrideMode);
	void stopRecording(bool discard = false);
	void togglePauseRecording();
	void cancelRecording();
	bool undoLastTake();

	//! State queries
	State state() const { return m_state; }
	bool isRecording() const { return m_state == State::Recording || m_state == State::Paused; }
	bool isActive() const { return m_state != State::Idle; }
	int countInBeatsRemaining() const { return m_countInBeatsRemaining; }
	int countInTotalBeats() const { return m_countInTotalBeats; }
	f_cnt_t recordedFrames() const { return m_recordedFrames; }
	double recordedSeconds() const;
	TimePos recordingStartPos() const { return m_recordingStartPos; }
	SampleTrack* activeTargetTrack() const;
	SampleClip* activeRecordingClip() const;

	//! Configuration getters & setters (persisted via ConfigManager)
	QString inputDeviceId() const { return m_inputDeviceId; }
	void setInputDeviceId(const QString& id);

	ChannelMode channelMode() const { return m_channelMode; }
	void setChannelMode(ChannelMode mode);

	//! 0 means match the project / AudioEngine sample rate
	sample_rate_t requestedSampleRate() const { return m_requestedSampleRate; }
	void setRequestedSampleRate(sample_rate_t sr);
	sample_rate_t effectiveTargetSampleRate() const;

	BitDepth bitDepth() const { return m_bitDepth; }
	void setBitDepth(BitDepth depth);

	RecordingMode recordingMode() const { return m_recordingMode; }
	void setRecordingMode(RecordingMode mode);

	MonitorMode monitorMode() const { return m_monitorMode; }
	void setMonitorMode(MonitorMode mode);

	float monitorVolume() const { return m_monitorVolume.load(std::memory_order_relaxed); }
	void setMonitorVolume(float linearGain);

	//! Preamp DSP parameters
	float inputGainDb() const { return m_inputGainDb; }
	void setInputGainDb(float db);

	bool highPassEnabled() const { return m_hpfEnabled.load(std::memory_order_relaxed); }
	void setHighPassEnabled(bool enabled);
	float highPassCutoffHz() const { return m_hpfCutoffHz.load(std::memory_order_relaxed); }
	void setHighPassCutoffHz(float hz);

	bool noiseGateEnabled() const { return m_gateEnabled.load(std::memory_order_relaxed); }
	void setNoiseGateEnabled(bool enabled);
	float noiseGateThresholdDb() const { return m_gateThresholdDb; }
	void setNoiseGateThresholdDb(float db);

	bool softLimiterEnabled() const { return m_limiterEnabled.load(std::memory_order_relaxed); }
	void setSoftLimiterEnabled(bool enabled);

	//! Timing & workflow parameters
	int countInBars() const { return m_countInBars; }
	void setCountInBars(int bars);

	bool metronomeDuringRecord() const { return m_metronomeDuringRecord; }
	void setMetronomeDuringRecord(bool enabled);

	bool thresholdStartEnabled() const { return m_thresholdStartEnabled; }
	void setThresholdStartEnabled(bool enabled);
	float thresholdStartDb() const { return m_thresholdStartDb; }
	void setThresholdStartDb(float db);

	double latencyCompensationMs() const { return m_latencyCompensationMs; }
	void setLatencyCompensationMs(double ms);

	bool autoNormalize() const { return m_autoNormalize; }
	void setAutoNormalize(bool enabled);

	bool autoTrimSilence() const { return m_autoTrimSilence; }
	void setAutoTrimSilence(bool enabled);

	QString takeNamePrefix() const { return m_takeNamePrefix; }
	void setTakeNamePrefix(const QString& prefix);

	QString recordingsDirectory() const { return m_recordingsDir; }
	void setRecordingsDirectory(const QString& dir);
	QString resolvedRecordingsDirectory() const;

	//! Target track: nullptr means auto-use armed SampleTrack or create a new SampleTrack
	SampleTrack* selectedTargetTrack() const;
	void setSelectedTargetTrack(SampleTrack* track);

	//! Real-time metering & scope access (safe to read from GUI thread)
	float peakLeft() const { return m_peakLeft.load(std::memory_order_relaxed); }
	float peakRight() const { return m_peakRight.load(std::memory_order_relaxed); }
	float rmsLeft() const { return m_rmsLeft.load(std::memory_order_relaxed); }
	float rmsRight() const { return m_rmsRight.load(std::memory_order_relaxed); }
	bool clipped() const { return m_clipped.load(std::memory_order_relaxed); }
	void resetClipIndicator() { m_clipped.store(false, std::memory_order_relaxed); }
	const ScopeBuffer& scopeBuffer() const { return m_scopeBuffer; }

	//! Live waveform peaks of the in-progress recording (GUI thread only)
	const std::vector<LivePeakBucket>& liveWaveformPeaks() const { return m_livePeaks; }

	//! Session take history
	const std::vector<RecordedTake>& takes() const { return m_takes; }
	bool deleteTake(const QString& takeId, bool deleteFileFromDisk = false);
	bool normalizeTake(const QString& takeId);
	SampleClip* reinsertTakeAtPlayhead(const QString& takeId);

	//! Persistence
	void loadSettings();
	void saveSettings() const;

	//! Direct audio injection for real-time capture callback and deterministic unit tests.
	//! Processes preamp DSP, updates meters/scope, and writes into the lock-free capture rings.
	void pushCapturedFrames(const float* interleaved, f_cnt_t frames, ch_cnt_t channels, sample_rate_t sampleRate);

	//! Disable physical hardware stream opening (for deterministic offline unit tests)
	void setHardwareCaptureEnabled(bool enabled) { m_hardwareCaptureEnabled = enabled; }

	//! Manually pump the GUI-thread recording drain (called by internal 30ms timer, also exposed for unit tests)
	void processCapturedData();

	//! Write stereo SampleFrames to a WAV file using libsndfile. Returns error string on failure, empty on success.
	static QString writeWavFile(const QString& filePath, const std::vector<SampleFrame>& frames,
		sample_rate_t sampleRate, BitDepth bitDepth);

	//! Apply latency trim, optional silence trim, and optional peak normalization to a frame buffer
	static void postProcessBuffer(std::vector<SampleFrame>& frames, sample_rate_t sampleRate,
		double latencyCompMs, bool trimSilence, bool normalize);

signals:
	void stateChanged(lmms::AudioRecorder::State state);
	void countInUpdated(int beatsRemaining, int totalBeats);
	void recordingProgress(lmms::f_cnt_t frames, double seconds);
	void takeFinished(const lmms::AudioRecorder::RecordedTake& take);
	void takesChanged();
	void streamStateChanged(bool open, const QString& error);
	void settingsChanged();

private slots:
	void onPollTimer();
	void onCountInBeat();
	void onSongPlaybackStateChanged();

private:
	void setState(State newState);
	void updateHpfCoefficients(sample_rate_t sampleRate, float cutoffHz);
	void beginActualRecording(TimePos startPos);
	void finalizeRecording(bool discard);
	SampleTrack* resolveOrCreateTargetTrack();
	QString generateTakeFilePath(const QString& takeName) const;
	QString nextTakeName() const;
	void ensureMonitorHandle(bool shouldMonitor);
	void playCountInClick(bool accent);
	void appendLiveFrames(const SampleFrame* frames, f_cnt_t count);

	// Capture backend state (SDL2)
	std::uint32_t m_sdlDeviceId = 0;
	bool m_initializedSdlAudio = false;
	bool m_hardwareCaptureEnabled = true;
	std::atomic<bool> m_streamOpen{false};
	std::atomic<sample_rate_t> m_captureSampleRate{44100};
	std::atomic<ch_cnt_t> m_captureChannels{2};
	QString m_lastError;

	// Lock-free rings (capture callback -> recording drain & monitor playhandle)
	static constexpr std::size_t RecordRingFrames = 48000 * 8;
	static constexpr std::size_t MonitorRingFrames = 48000 * 2;
	std::unique_ptr<LocklessRingBuffer<SampleFrame>> m_recordRing;
	std::unique_ptr<LocklessRingBufferReader<SampleFrame>> m_recordReader;
	std::unique_ptr<LocklessRingBuffer<SampleFrame>> m_monitorRing;

	// Real-time DSP atomics & state (written by GUI, read by capture callback)
	std::atomic<int> m_channelModeAtomic{static_cast<int>(ChannelMode::MonoLeft)};
	std::atomic<float> m_inputGainLinear{1.0f};
	std::atomic<bool> m_hpfEnabled{true};
	std::atomic<float> m_hpfCutoffHz{80.0f};
	std::atomic<bool> m_gateEnabled{false};
	std::atomic<float> m_gateThresholdLinear{0.01f};
	std::atomic<bool> m_limiterEnabled{true};
	std::atomic<bool> m_captureActive{false};
	std::atomic<bool> m_monitorPushActive{false};
	std::atomic<float> m_monitorVolume{0.7f};

	// Filter & gate state (capture callback thread only)
	float m_hpfB0 = 1.0f;
	float m_hpfB1 = 0.0f;
	float m_hpfB2 = 0.0f;
	float m_hpfA1 = 0.0f;
	float m_hpfA2 = 0.0f;
	float m_hpfX1[2] = {0.0f, 0.0f};
	float m_hpfX2[2] = {0.0f, 0.0f};
	float m_hpfY1[2] = {0.0f, 0.0f};
	float m_hpfY2[2] = {0.0f, 0.0f};
	float m_gateEnv = 0.0f;
	float m_gateGain = 1.0f;
	sample_rate_t m_hpfPreparedRate = 0;
	float m_hpfPreparedCutoff = -1.0f;

	// Real-time metering & scope
	std::atomic<float> m_peakLeft{0.0f};
	std::atomic<float> m_peakRight{0.0f};
	std::atomic<float> m_rmsLeft{0.0f};
	std::atomic<float> m_rmsRight{0.0f};
	std::atomic<bool> m_clipped{false};
	ScopeBuffer m_scopeBuffer;

	// Configuration (GUI thread)
	QString m_inputDeviceId;
	ChannelMode m_channelMode = ChannelMode::MonoLeft;
	sample_rate_t m_requestedSampleRate = 0; // 0 = project rate
	BitDepth m_bitDepth = BitDepth::Int24;
	RecordingMode m_recordingMode = RecordingMode::OverdubWithSong;
	MonitorMode m_monitorMode = MonitorMode::Off;
	float m_inputGainDb = 0.0f;
	float m_gateThresholdDb = -45.0f;
	int m_countInBars = 1;
	bool m_metronomeDuringRecord = true;
	bool m_thresholdStartEnabled = false;
	float m_thresholdStartDb = -36.0f;
	double m_latencyCompensationMs = 0.0;
	bool m_autoNormalize = false;
	bool m_autoTrimSilence = false;
	QString m_takeNamePrefix = QStringLiteral("Rec");
	QString m_recordingsDir;
	QPointer<SampleTrack> m_selectedTrack;

	// Active recording session state (GUI thread)
	State m_state = State::Idle;
	RecordingMode m_activeMode = RecordingMode::OverdubWithSong;
	bool m_restoreMetronomeState = false;
	bool m_prevMetronomeActive = false;
	bool m_punchArmed = false;
	TimePos m_punchBegin;
	TimePos m_punchEnd;
	TimePos m_recordingStartPos;
	QPointer<SampleTrack> m_activeTrack;
	QPointer<SampleClip> m_activeClip;
	bool m_createdTrackForTake = false;
	sample_rate_t m_takeSampleRate = 44100;
	f_cnt_t m_recordedFrames = 0;
	float m_takePeakLinear = 0.0f;
	std::vector<SampleFrame> m_recordedBuffer;
	std::vector<LivePeakBucket> m_livePeaks;
	LivePeakBucket m_currentBucket;
	f_cnt_t m_currentBucketFrames = 0;
	static constexpr f_cnt_t FramesPerPeakBucket = 256;

	// Resampler for capture rate -> target rate conversion
	std::unique_ptr<AudioResampler> m_resampler;
	sample_rate_t m_resamplerInRate = 0;
	sample_rate_t m_resamplerOutRate = 0;

	// Count-in state
	QTimer m_pollTimer;
	QTimer m_countInTimer;
	int m_countInBeatsRemaining = 0;
	int m_countInTotalBeats = 0;
	int m_countInBeatsPerBar = 4;

	// Input monitoring handle
	std::unique_ptr<AudioBusHandle> m_monitorBusHandle;
	PlayHandle* m_monitorPlayHandle = nullptr;
	std::shared_ptr<std::atomic<bool>> m_monitorStopFlag;
	std::shared_ptr<std::atomic<bool>> m_monitorAliveFlag;
	std::shared_ptr<std::atomic<float>> m_monitorGainAtom;

	// Session history
	std::vector<RecordedTake> m_takes;
	int m_takeCounter = 0;
};

} // namespace lmms

#endif // LMMS_AUDIO_RECORDER_H
