/*
 * AudioRecorderTest.cpp - core unit tests for AudioRecorder DSP, live SampleClip building, and WAV export
 */

#include <QtTest>
#include <cmath>
#include <numbers>
#include <vector>

#include "AudioRecorder.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "SampleBuffer.h"
#include "SampleClip.h"
#include "SampleTrack.h"
#include "Song.h"

using namespace lmms;

class AudioRecorderTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_tempDir;

	static std::vector<float> makeSine(f_cnt_t frames, sample_rate_t sr, float freqHz, float ampL, float ampR, int channels = 2)
	{
		std::vector<float> out(static_cast<std::size_t>(frames) * channels);
		for (f_cnt_t i = 0; i < frames; ++i)
		{
			const float s = std::sin(2.0f * std::numbers::pi_v<float> * freqHz * static_cast<float>(i) / static_cast<float>(sr));
			if (channels == 1)
			{
				out[static_cast<std::size_t>(i)] = s * ampL;
			}
			else
			{
				out[static_cast<std::size_t>(i) * 2] = s * ampL;
				out[static_cast<std::size_t>(i) * 2 + 1] = s * ampR;
			}
		}
		return out;
	}

private slots:
	void initTestCase()
	{
		QVERIFY(m_tempDir.isValid());
		ConfigManager::inst()->loadConfigFile(m_tempDir.path() + "/lmmsrc.xml");
		ConfigManager::inst()->setWorkingDir(m_tempDir.path() + "/work/");
		ConfigManager::inst()->createWorkingDir();
		Engine::init(true);
	}

	void cleanupTestCase()
	{
		Engine::destroy();
	}

	void preampDspChain()
	{
		AudioRecorder rec;
		rec.setHardwareCaptureEnabled(false);
		rec.setChannelMode(AudioRecorder::ChannelMode::Stereo);
		rec.setHighPassEnabled(false);
		rec.setNoiseGateEnabled(false);
		rec.setSoftLimiterEnabled(false);
		rec.setInputGainDb(6.0f);

		// +6 dB should approximately double a 0.25 sine wave to ~0.5
		auto sine = makeSine(1024, 44100, 440.0f, 0.25f, 0.125f, 2);
		rec.pushCapturedFrames(sine.data(), 1024, 2, 44100);
		QVERIFY(rec.peakLeft() > 0.45f && rec.peakLeft() < 0.55f);
		QVERIFY(rec.peakRight() > 0.22f && rec.peakRight() < 0.28f);

		// Soft limiter clamps hot signal safely below 0.98
		rec.setSoftLimiterEnabled(true);
		rec.setInputGainDb(18.0f);
		auto hot = makeSine(1024, 44100, 440.0f, 0.6f, 0.6f, 2);
		rec.pushCapturedFrames(hot.data(), 1024, 2, 44100);
		QVERIFY(rec.peakLeft() <= 0.98f);

		// High-pass filter rejects DC offset
		rec.setInputGainDb(0.0f);
		rec.setSoftLimiterEnabled(false);
		rec.setHighPassEnabled(true);
		rec.setHighPassCutoffHz(120.0f);
		std::vector<float> dc(4096 * 2, 0.5f);
		rec.pushCapturedFrames(dc.data(), 4096, 2, 44100);
		// Second block after transient settles should be near zero
		rec.pushCapturedFrames(dc.data(), 4096, 2, 44100);
		QVERIFY(rec.rmsLeft() < 0.02f);

		// Noise gate attenuates quiet signal below threshold
		rec.setHighPassEnabled(false);
		rec.setNoiseGateEnabled(true);
		rec.setNoiseGateThresholdDb(-20.0f);
		auto quiet = makeSine(44100 / 2, 44100, 440.0f, 0.01f, 0.01f, 2); // -40 dBFS
		rec.pushCapturedFrames(quiet.data(), 44100 / 2, 2, 44100);
		auto quiet2 = makeSine(2048, 44100, 440.0f, 0.01f, 0.01f, 2);
		rec.pushCapturedFrames(quiet2.data(), 2048, 2, 44100);
		QVERIFY(rec.peakLeft() < 0.002f);
	}

	void liveRecordingBuildsSampleClipAndWritesWav()
	{
		AudioRecorder rec;
		rec.setHardwareCaptureEnabled(false);
		rec.setCountInBars(0);
		rec.setThresholdStartEnabled(false);
		rec.setHighPassEnabled(false);
		rec.setNoiseGateEnabled(false);
		rec.setSoftLimiterEnabled(false);
		rec.setInputGainDb(0.0f);
		rec.setChannelMode(AudioRecorder::ChannelMode::MonoLeft);
		rec.setBitDepth(AudioRecorder::BitDepth::Int24);
		rec.setRecordingsDirectory(m_tempDir.path() + "/recs");
		rec.setTakeNamePrefix("Vocal");

		auto* song = Engine::getSong();
		auto* track = dynamic_cast<SampleTrack*>(Track::create(Track::Type::Sample, song));
		QVERIFY(track != nullptr);
		track->setRecordArmed(true);
		rec.setSelectedTargetTrack(track);

		QVERIFY(rec.startRecording(AudioRecorder::RecordingMode::Standalone));
		QCOMPARE(rec.state(), AudioRecorder::State::Recording);

		SampleClip* liveClip = rec.activeRecordingClip();
		QVERIFY(liveClip != nullptr);
		QVERIFY(liveClip->isLiveRecording());

		// Stream 3 chunks of audio and verify live waveform peaks & clip length grow incrementally
		const sample_rate_t sr = rec.effectiveTargetSampleRate();
		auto chunk = makeSine(4096, sr, 440.0f, 0.5f, 0.0f, 2);
		rec.pushCapturedFrames(chunk.data(), 4096, 2, sr);
		rec.processCapturedData();
		const auto peaksAfter1 = liveClip->livePeaks().size();
		const auto lenAfter1 = liveClip->length();
		QVERIFY(peaksAfter1 >= 16);

		rec.pushCapturedFrames(chunk.data(), 4096, 2, sr);
		rec.processCapturedData();
		QVERIFY(liveClip->livePeaks().size() > peaksAfter1);
		QVERIFY(liveClip->length() >= lenAfter1);

		rec.pushCapturedFrames(chunk.data(), 4096, 2, sr);
		rec.processCapturedData();
		QCOMPARE(rec.recordedFrames(), 4096 * 3);

		// Stop recording -> finalizes WAV file and loads it cleanly into the SampleClip
		rec.stopRecording(false);
		QCOMPARE(rec.state(), AudioRecorder::State::Idle);
		QVERIFY(!liveClip->isLiveRecording());
		QCOMPARE(rec.takes().size(), std::size_t{1});

		const auto& take = rec.takes().front();
		QVERIFY(QFileInfo::exists(take.filePath));
		QCOMPARE(take.frameCount, 4096 * 3);

		// Verify WAV file reloads cleanly via SampleBuffer::fromFile
		auto loaded = SampleBuffer::fromFile(take.filePath);
		QCOMPARE(static_cast<f_cnt_t>(loaded->size()), 4096 * 3);
		QCOMPARE(loaded->sampleRate(), sr);
		QVERIFY(liveClip->sample().sampleSize() == 4096 * 3);

		// Verify Undo Take removes clip cleanly
		QVERIFY(rec.undoLastTake());
		QVERIFY(rec.takes().empty());
	}

	void postProcessLatencyTrimSilenceAndNormalize()
	{
		const sample_rate_t sr = 48000;
		// 100 ms silence + 100 ms quiet tone + 100 ms silence
		std::vector<SampleFrame> buf(sr * 3 / 10, SampleFrame{0.0f, 0.0f});
		const std::size_t toneStart = sr / 10;
		const std::size_t toneEnd = sr * 2 / 10;
		for (std::size_t i = toneStart; i < toneEnd; ++i)
		{
			const float s = 0.1f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * i / sr);
			buf[i] = SampleFrame{s, s};
		}

		// Trim 20 ms latency, trim silence, normalize to -0.5 dBFS
		AudioRecorder::postProcessBuffer(buf, sr, 20.0, true, true);
		QVERIFY(buf.size() < sr * 2 / 10);
		QVERIFY(buf.size() >= (toneEnd - toneStart));

		float peak = 0.0f;
		for (const auto& f : buf)
		{
			peak = std::max(peak, std::max(std::abs(f.left()), std::abs(f.right())));
		}
		QVERIFY(std::abs(peak - std::pow(10.0f, -0.5f / 20.0f)) < 0.01f);
	}

	void thresholdAutoStartTriggersOnSignal()
	{
		AudioRecorder rec;
		rec.setHardwareCaptureEnabled(false);
		rec.setCountInBars(0);
		rec.setThresholdStartEnabled(true);
		rec.setThresholdStartDb(-24.0f);
		rec.setHighPassEnabled(false);
		rec.setNoiseGateEnabled(false);
		rec.setSoftLimiterEnabled(false);
		rec.setRecordingsDirectory(m_tempDir.path() + "/recs_trig");

		QVERIFY(rec.startRecording(AudioRecorder::RecordingMode::Standalone));
		QCOMPARE(rec.state(), AudioRecorder::State::WaitingForSignal);

		// Quiet input should stay waiting
		auto quiet = makeSine(512, 44100, 440.0f, 0.01f, 0.01f, 2);
		rec.pushCapturedFrames(quiet.data(), 512, 2, 44100);
		QTest::qWait(60);
		QCOMPARE(rec.state(), AudioRecorder::State::WaitingForSignal);

		// Loud input above -24 dB (~0.063) should trigger live recording
		auto loud = makeSine(2048, 44100, 440.0f, 0.5f, 0.5f, 2);
		rec.pushCapturedFrames(loud.data(), 2048, 2, 44100);
		QTest::qWait(80);
		QCOMPARE(rec.state(), AudioRecorder::State::Recording);

		rec.cancelRecording();
		QCOMPARE(rec.state(), AudioRecorder::State::Idle);
	}

	void songStopClearsRecordingFlag()
	{
		auto* song = Engine::getSong();
		song->playAndRecord();
		QVERIFY(song->isRecording());
		song->stop();
		QVERIFY(!song->isRecording());
	}

	void monitorHandleRemovedSynchronouslyOnDestroy()
	{
		// Previously ~AudioRecorder() only flipped m_monitorStopFlag without removing
		// AudioMonitorPlayHandle from AudioEngine, leaving dangling pointers to m_monitorRing
		// and m_monitorBusHandle on the audio thread.
		{
			AudioRecorder recorder;
			recorder.setHardwareCaptureEnabled(false);
			recorder.setMonitorMode(AudioRecorder::MonitorMode::WhileRecording);
			recorder.setCountInBars(0);
			recorder.setRecordingMode(AudioRecorder::RecordingMode::Standalone);
			QVERIFY(recorder.startRecording());
			// Trigger another audio period while monitor handle is active
			std::vector<float> tone(512 * 2, 0.2f);
			recorder.pushCapturedFrames(tone.data(), 512, 2, 44100);
			recorder.processCapturedData();
			// Destroy recorder while recording/monitoring is active
		}
		// Ensure audio engine can keep rendering cleanly after recorder teardown
		QTest::qWait(40);
	}

	void postProcessSilenceTrimPreservesMiddleSignal()
	{
		// Regression for std::vector::assign self-iterator UB in postProcessBuffer()
		std::vector<SampleFrame> frames(4410, SampleFrame{0.f, 0.f});
		for (std::size_t i = 2000; i < 2400; ++i)
		{
			frames[i] = SampleFrame{0.5f, -0.5f};
		}
		AudioRecorder::postProcessBuffer(frames, 44100, 0.0, true, false);
		QVERIFY(!frames.empty());
		QVERIFY(frames.size() < 4410);
		float peak = 0.f;
		for (const auto& f : frames) { peak = std::max(peak, std::max(std::abs(f.left()), std::abs(f.right()))); }
		QVERIFY(peak >= 0.49f);
	}
};

QTEST_GUILESS_MAIN(AudioRecorderTest)
#include "AudioRecorderTest.moc"
