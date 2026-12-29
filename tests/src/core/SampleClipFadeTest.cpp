#include <QDomDocument>
#include <QtTest>

#include "Engine.h"
#include "ProjectRenderer.h"
#include "SampleBuffer.h"
#include "SampleClip.h"
#include "SampleTrack.h"
#include "Song.h"

class SampleClipFadeTest : public QObject
{
	Q_OBJECT
private slots:
	void initTestCase() { lmms::Engine::init(true); }
	void cleanupTestCase() { lmms::Engine::destroy(); }

	void fadeCurve()
	{
		using lmms::SampleClip;
		QCOMPARE(SampleClip::fadeGain(50.f, 100.f, 0.f, 0.f), 1.f);
		QCOMPARE(SampleClip::fadeGain(0.f, 100.f, 10.f, 0.f), 0.f);
		QCOMPARE(SampleClip::fadeGain(10.f, 100.f, 10.f, 0.f), 1.f);
		QCOMPARE(SampleClip::fadeGain(100.f, 100.f, 0.f, 10.f), 0.f);
		// Equal power: halfway through a fade is -3 dB
		QVERIFY(std::abs(SampleClip::fadeGain(5.f, 100.f, 10.f, 0.f) - std::sqrt(0.5f)) < 1e-4f);
		// Fades longer than the clip are squeezed so they meet in the middle
		QVERIFY(std::abs(SampleClip::fadeGain(50.f, 100.f, 100.f, 100.f) - 1.f) < 1e-4f);
		QVERIFY(SampleClip::fadeGain(25.f, 100.f, 100.f, 100.f) < 0.75f);
	}

	void bentFadeCurve()
	{
		using lmms::SampleClip;
		const auto in = [](float pos, float curve) { return SampleClip::fadeGain(pos, 100.f, 10.f, 0.f, curve, 0.f); };
		for (float curve : {-1.f, -0.5f, 0.5f, 1.f})
		{
			// The end points stay put, the fade stays monotonic, and fading out mirrors fading in
			QCOMPARE(in(0.f, curve), 0.f);
			QCOMPARE(in(10.f, curve), 1.f);
			for (int i = 1; i <= 10; ++i)
			{
				QVERIFY(in(i, curve) > in(i - 1, curve));
				QCOMPARE(SampleClip::fadeGain(100.f - i, 100.f, 0.f, 10.f, 0.f, curve), in(i, curve));
			}
		}
		QVERIFY(in(5.f, 1.f) > 0.9f);
		QVERIFY(in(5.f, -1.f) < 0.1f);
	}

	void settingsRoundTrip()
	{
		using namespace lmms;
		SampleTrack track(Engine::getSong());
		auto clip = new SampleClip(&track);
		clip->changeLength(TimePos{192});
		clip->setFadeIn(TimePos{24});
		clip->setFadeOut(TimePos{1000}); // clamped to the clip length
		clip->setGain(0.5f);
		clip->setFadeInCurve(0.25f);
		clip->setFadeOutCurve(-3.f); // clamped
		QCOMPARE(clip->fadeOutCurve(), -1.f);
		QCOMPARE(static_cast<int>(clip->fadeOut()), 192);

		QDomDocument doc;
		auto element = doc.createElement("sampleclip");
		clip->saveSettings(doc, element);
		auto copy = new SampleClip(&track);
		copy->loadSettings(element);
		QCOMPARE(static_cast<int>(copy->fadeIn()), 24);
		QCOMPARE(static_cast<int>(copy->fadeOut()), 192);
		QCOMPARE(copy->gain(), 0.5f);
		QCOMPARE(copy->fadeInCurve(), 0.25f);
		QCOMPARE(copy->fadeOutCurve(), -1.f);

		// Projects from before fade curves load as equal power, also over a clip that had a curve
		element.removeAttribute("fadeincurve");
		element.setAttribute("fadeoutcurve", "nan");
		copy->loadSettings(element);
		QCOMPARE(copy->fadeInCurve(), 0.f);
		QCOMPARE(copy->fadeOutCurve(), 0.f);
	}

	void normalizeHitsFullScale()
	{
		using namespace lmms;
		SampleTrack track(Engine::getSong());
		auto clip = new SampleClip(&track);
		const auto rate = Engine::audioEngine()->outputSampleRate();
		std::vector<SampleFrame> frames(rate, SampleFrame{0.1f});
		frames[rate / 2] = SampleFrame{0.25f, -0.4f};
		clip->setSampleBuffer(std::make_shared<SampleBuffer>(std::move(frames), rate));
		clip->normalize();
		QVERIFY(std::abs(clip->gain() - 2.5f) < 1e-4f);
	}

	void rendersFadedAudio()
	{
		using namespace lmms;
		auto song = Engine::getSong();
		auto engine = Engine::audioEngine();
		QTemporaryDir directory;
		QVERIFY(directory.isValid());
		const auto path = directory.filePath("fade.wav");
		SampleTrack track(song);
		auto clip = new SampleClip(&track);
		const auto rate = engine->outputSampleRate();
		clip->setSampleBuffer(std::make_shared<SampleBuffer>(
			std::vector<SampleFrame>(rate * 4, SampleFrame{0.5f}), rate));
		clip->changeLength(TimePos{192});
		clip->setFadeIn(TimePos{96});
		clip->setGain(0.5f);
		engine->storeAudioDevice();
		bool finished;
		{
			ProjectRenderer renderer(OutputSettings(rate, 0, OutputSettings::BitDepth::Depth32Bit),
				ProjectRenderer::ExportFileFormat::Wave, path, TimePos{0}, TimePos{192});
			renderer.startProcessing();
			finished = renderer.wait(10000);
			if (!finished) { renderer.abortProcessing(); }
		}
		engine->restoreAudioDevice();
		QVERIFY(finished);

		const auto buffer = SampleBuffer::fromFile(path);
		const auto framesPerTick = Engine::framesPerTick();
		const auto at = [&](double ticks) { return std::abs(buffer->data()[static_cast<std::size_t>(ticks * framesPerTick)].left()); };
		QVERIFY(buffer->size() > 180 * framesPerTick);
		// Silent at the start, ramping up through the fade, then the full (gain-scaled) level.
		// The track's default volume and panning law leave some headroom, so compare ratios.
		const float full = at(150);
		QVERIFY(full > 0.05f);
		QVERIFY(at(1) < full * 0.1f);
		QVERIFY(std::abs(at(48) / full - std::sqrt(0.5f)) < 0.05f);
		QVERIFY(std::abs(at(120) / full - 1.f) < 0.01f);
	}

	void dragDataRoundTrip()
	{
		using namespace lmms;
		SampleTrack track(Engine::getSong());
		auto clip = new SampleClip(&track);
		const auto rate = Engine::audioEngine()->outputSampleRate();
		const auto framesPerTick = Engine::framesPerTick(rate);
		const auto totalFrames = static_cast<std::size_t>(std::lround(48 * framesPerTick));
		std::vector<SampleFrame> frames(totalFrames);
		for (std::size_t i = 0; i < totalFrames; ++i)
		{
			const float v = static_cast<float>(i) / static_cast<float>(totalFrames);
			frames[i] = SampleFrame{v, -v};
		}
		clip->setSampleBuffer(std::make_shared<SampleBuffer>(std::move(frames), rate));
		clip->setName("MyReversedHit");
		clip->sample().setReversed(true);
		clip->setGain(0.5f);
		QVERIFY(!clip->isUnmodifiedFile());

		const QString payload = clip->encodeSampleDragData();
		QVERIFY(!payload.isEmpty());

		QString decodedName;
		const auto decoded = SampleClip::decodeSampleDragData(payload, &decodedName);
		QCOMPARE(decodedName, QStringLiteral("MyReversedHit"));
		QCOMPARE(decoded->sampleRate(), rate);
		QCOMPARE(decoded->size(), totalFrames);
		// Reversed + 0.5 gain: first sample should be ~0.5, last sample should be ~0.0
		QVERIFY(decoded->data()[0].left() > 0.49f);
		QVERIFY(std::abs(decoded->data()[totalFrames - 1].left()) < 0.01f);
	}
};

QTEST_GUILESS_MAIN(SampleClipFadeTest)
#include "SampleClipFadeTest.moc"
