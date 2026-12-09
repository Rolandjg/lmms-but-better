/* Copyright (c) 2026 LMMS developers. SPDX-License-Identifier: GPL-2.0-or-later */
#include <QtTest>

#include <QElapsedTimer>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <vector>

#include "AudioEngine.h"
#include "Engine.h"
#include "InstrumentTrack.h"
#include "MidiClip.h"
#include "MixHelpers.h"
#include "NotePlayHandle.h"
#include "ProjectRenderer.h"
#include "SampleBuffer.h"
#include "SampleClip.h"
#include "SampleFrame.h"
#include "SampleTrack.h"
#include "Song.h"
#include "Track.h"

using namespace lmms;

//! Performance regression & audio-engine stability tests.
//! Thresholds are intentionally generous for shared CI runners while catching
//! order-of-magnitude slowdowns, deadlocks, NaN/Inf explosions, or O(N^2) regressions.
class PerformanceRegressionTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		NotePlayHandleManager::init();
		Engine::init(true);
	}

	void cleanupTestCase()
	{
		Engine::destroy();
		NotePlayHandleManager::free();
	}

	void init()
	{
		Engine::getSong()->createEmptyProject();
	}

	//! Renders a dense multi-track polyphonic arrangement and checks speed + finite non-silent output.
	void multiTrackRenderThroughput()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		song->setTempo(140);

		constexpr int kInstrumentTracks = 6;
		constexpr int kSampleTracks = 2;
		constexpr tick_t kRenderEnd = 192 * 4; // 4 bars

		std::vector<Track*> tracks;
		for (int t = 0; t < kInstrumentTracks; ++t)
		{
			auto* track = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
			QVERIFY(track);
			QVERIFY(track->loadInstrument("tripleoscillator"));
			tracks.push_back(track);

			auto* clip = dynamic_cast<MidiClip*>(track->createClip(TimePos{0}));
			QVERIFY(clip);
			clip->clearNotes();
			for (int step = 0; step < 32; ++step)
			{
				const tick_t pos = step * 24;
				const int baseKey = 48 + ((t * 5 + step * 3) % 24);
				clip->addNote(Note{TimePos{24}, TimePos{pos}, baseKey}, false);
				clip->addNote(Note{TimePos{24}, TimePos{pos}, baseKey + 7}, false);
			}
		}

		const auto rate = engine->outputSampleRate();
		auto sampleBuf = std::make_shared<SampleBuffer>(
			std::vector<SampleFrame>(rate * 2, SampleFrame{0.15f, -0.15f}), rate);
		for (int t = 0; t < kSampleTracks; ++t)
		{
			auto* track = dynamic_cast<SampleTrack*>(Track::create(Track::Type::Sample, song));
			QVERIFY(track);
			tracks.push_back(track);
			auto* clip = new SampleClip(track);
			clip->setSampleBuffer(sampleBuf);
			clip->movePosition(TimePos{t * 96});
			clip->changeLength(TimePos{kRenderEnd - t * 96});
		}

		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const QString outPath = dir.filePath("perf_mixdown.wav");

		engine->storeAudioDevice();
		QElapsedTimer timer;
		bool ready = false;
		bool finished = false;
		timer.start();
		{
			ProjectRenderer renderer(
				OutputSettings(rate, 0, OutputSettings::BitDepth::Depth32Bit),
				ProjectRenderer::ExportFileFormat::Wave, outPath, TimePos{0}, TimePos{kRenderEnd});
			ready = renderer.isReady();
			renderer.startProcessing();
			finished = renderer.wait(30000);
			if (!finished) { renderer.abortProcessing(); }
		}
		const qint64 elapsedMs = timer.elapsed();
		engine->restoreAudioDevice();

		QVERIFY(ready);
		QVERIFY2(finished, "Multi-track render timed out");

		const auto rendered = SampleBuffer::fromFile(outPath);
		QVERIFY(rendered && rendered->size() > 0);
		float peak = 0.f;
		bool allFinite = true;
		for (const auto& frame : *rendered)
		{
			if (!std::isfinite(frame.left()) || !std::isfinite(frame.right()))
			{
				allFinite = false;
				break;
			}
			peak = std::max({peak, std::abs(frame.left()), std::abs(frame.right())});
		}
		QVERIFY2(allFinite, "Rendered audio contained NaN or Inf");
		QVERIFY2(peak > 0.01f, "Rendered multi-track audio was unexpectedly silent");

		const double audioDurationMs = (static_cast<double>(rendered->size()) / static_cast<double>(rate)) * 1000.0;
		const double realtimeRatio = audioDurationMs / std::max<double>(1.0, static_cast<double>(elapsedMs));
		qInfo().nospace() << "[perf] multiTrackRenderThroughput: "
			<< elapsedMs << " ms for " << static_cast<int>(audioDurationMs)
			<< " ms audio (" << QString::number(realtimeRatio, 'f', 2) << "x realtime, peak="
			<< QString::number(peak, 'f', 3) << ")";

		// Even on slow CI runners, 8 lightweight tracks should render well within 15 seconds.
		QVERIFY2(elapsedMs < 15000, qPrintable(QString("Multi-track render too slow: %1 ms").arg(elapsedMs)));
	}

	//! Adding, sorting, and clearing 2,000 notes in a MidiClip must avoid O(N^2) stalls.
	void midiClipLargeNoteMutationSpeed()
	{
		auto* song = Engine::getSong();
		auto* track = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		QVERIFY(track);
		auto* clip = dynamic_cast<MidiClip*>(track->createClip(TimePos{0}));
		QVERIFY(clip);
		clip->clearNotes();

		constexpr int kNotes = 2000;
		QElapsedTimer timer;
		timer.start();
		for (int i = 0; i < kNotes; ++i)
		{
			// Insert out-of-order to exercise sorting/rearrangement
			const tick_t pos = ((kNotes - 1 - i) * 12);
			clip->addNote(Note{TimePos{24}, TimePos{pos}, 36 + (i % 48)}, false);
		}
		clip->rearrangeAllNotes();
		const qint64 elapsedMs = timer.elapsed();

		QCOMPARE(clip->notes().size(), static_cast<std::size_t>(kNotes));
		QVERIFY(std::is_sorted(clip->notes().begin(), clip->notes().end(), Note::lessThan));

		qInfo().nospace() << "[perf] midiClipLargeNoteMutationSpeed: "
			<< elapsedMs << " ms for " << kNotes << " notes";
		QVERIFY2(elapsedMs < 5000, qPrintable(QString("Adding/sorting %1 notes took %2 ms").arg(kNotes).arg(elapsedMs)));
	}

	//! Hot-path audio mixing loop throughput & NaN/Inf sanity check.
	void mixHelpersHotPathThroughput()
	{
		constexpr f_cnt_t kFrames = 256;
		constexpr int kIterations = 4000;
		std::vector<SampleFrame> dst(kFrames, SampleFrame{0.f, 0.f});
		std::vector<SampleFrame> src(kFrames);
		for (f_cnt_t i = 0; i < kFrames; ++i)
		{
			const float v = std::sin(static_cast<float>(i) * 0.1f) * 0.25f;
			src[i] = SampleFrame{v, -v};
		}

		QElapsedTimer timer;
		timer.start();
		for (int it = 0; it < kIterations; ++it)
		{
			MixHelpers::addMultiplied(dst.data(), src.data(), 0.5f, kFrames);
			if ((it & 63) == 63)
			{
				std::fill(dst.begin(), dst.end(), SampleFrame{0.f, 0.f});
			}
		}
		const qint64 elapsedMs = timer.elapsed();

		bool allFinite = true;
		for (const auto& frame : dst)
		{
			if (!std::isfinite(frame.left()) || !std::isfinite(frame.right()))
			{
				allFinite = false;
				break;
			}
		}
		QVERIFY(allFinite);

		qInfo().nospace() << "[perf] mixHelpersHotPathThroughput: "
			<< elapsedMs << " ms for " << kIterations << " x " << kFrames << " frames";
		QVERIFY2(elapsedMs < 2000, qPrintable(QString("MixHelpers hot path too slow: %1 ms").arg(elapsedMs)));
	}
};

QTEST_GUILESS_MAIN(PerformanceRegressionTest)
#include "PerformanceRegressionTest.moc"
