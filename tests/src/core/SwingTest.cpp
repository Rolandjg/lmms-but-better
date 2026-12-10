#include <QtTest>

#include <QTemporaryDir>

#include "Engine.h"
#include "InstrumentTrack.h"
#include "PatternStore.h"
#include "PatternTrack.h"
#include "Song.h"

using namespace lmms;

class SwingTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		Engine::init(true);
	}

	void cleanupTestCase()
	{
		Engine::destroy();
	}

	void swingDelayMath()
	{
		// 0% swing produces zero delay everywhere
		for (tick_t t = 0; t < DefaultTicksPerBar; ++t)
		{
			QCOMPARE(Song::swingDelayTicks(t, 0.0f, Song::SwingGrid::Sixteenth), 0.0f);
			QCOMPARE(Song::swingDelayTicks(t, 0.0f, Song::SwingGrid::Eighth), 0.0f);
		}

		// 1/16 grid: step = 12 ticks, pair = 24 ticks
		// On-beats stay on-beat
		QCOMPARE(Song::swingDelayTicks(0, 100.0f, Song::SwingGrid::Sixteenth), 0.0f);
		QCOMPARE(Song::swingDelayTicks(24, 100.0f, Song::SwingGrid::Sixteenth), 0.0f);
		QCOMPARE(Song::swingDelayTicks(48, 66.6667f, Song::SwingGrid::Sixteenth), 0.0f);
		QCOMPARE(Song::swingDelayTicks(192, 100.0f, Song::SwingGrid::Sixteenth), 0.0f);

		// Off-beat 16th at ~66.67% -> +4 ticks (exact 2:1 triplet swing: 16 vs 8)
		QVERIFY(std::abs(Song::swingDelayTicks(12, 200.0f / 3.0f, Song::SwingGrid::Sixteenth) - 4.0f) < 1e-4f);
		QVERIFY(std::abs(Song::swingDelayTicks(36, 200.0f / 3.0f, Song::SwingGrid::Sixteenth) - 4.0f) < 1e-4f);

		// Off-beat 16th at 100% -> +6 ticks (75/25 dotted feel: 18 vs 6)
		QCOMPARE(Song::swingDelayTicks(12, 100.0f, Song::SwingGrid::Sixteenth), 6.0f);

		// 1/8 grid: step = 24 ticks, pair = 48 ticks
		QCOMPARE(Song::swingDelayTicks(0, 100.0f, Song::SwingGrid::Eighth), 0.0f);
		QCOMPARE(Song::swingDelayTicks(48, 100.0f, Song::SwingGrid::Eighth), 0.0f);
		QVERIFY(std::abs(Song::swingDelayTicks(24, 200.0f / 3.0f, Song::SwingGrid::Eighth) - 8.0f) < 1e-4f);
		QCOMPARE(Song::swingDelayTicks(24, 100.0f, Song::SwingGrid::Eighth), 12.0f);

		// Monotonicity across an entire bar even at 100% swing (no note order inversion)
		float prev16 = -1.0f;
		float prev8 = -1.0f;
		for (tick_t t = 0; t < DefaultTicksPerBar; ++t)
		{
			const float pos16 = static_cast<float>(t) + Song::swingDelayTicks(t, 100.0f, Song::SwingGrid::Sixteenth);
			const float pos8 = static_cast<float>(t) + Song::swingDelayTicks(t, 100.0f, Song::SwingGrid::Eighth);
			QVERIFY(pos16 > prev16);
			QVERIFY(pos8 > prev8);
			prev16 = pos16;
			prev8 = pos8;
		}
	}

	void effectiveSwingHierarchy()
	{
		Song* song = Engine::getSong();
		song->createEmptyProject();

		auto* songTrack = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		auto* patternTrack = dynamic_cast<PatternTrack*>(Track::create(Track::Type::Pattern, song));
		auto* drumRow = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, Engine::patternStore()));
		QVERIFY(songTrack && patternTrack && drumRow);

		// Global swing applies to everything when no overrides are set
		song->swingModel().setValue(40.0f);
		QCOMPARE(songTrack->effectiveSwing(nullptr), 40.0f);
		QCOMPARE(drumRow->effectiveSwing(patternTrack), 40.0f);

		// Pattern override affects drum rows in that pattern, not song tracks
		patternTrack->swingOverrideModel()->setValue(true);
		patternTrack->swingModel()->setValue(70.0f);
		QCOMPARE(songTrack->effectiveSwing(nullptr), 40.0f);
		QCOMPARE(drumRow->effectiveSwing(patternTrack), 70.0f);

		// Drum row override beats both pattern override and global (e.g. straight kick at 0%)
		drumRow->swingOverrideModel()->setValue(true);
		drumRow->swingModel()->setValue(0.0f);
		QCOMPARE(drumRow->effectiveSwing(patternTrack), 0.0f);

		// Song track override beats global
		songTrack->swingOverrideModel()->setValue(true);
		songTrack->swingModel()->setValue(55.0f);
		QCOMPARE(songTrack->effectiveSwing(nullptr), 55.0f);
	}

	void projectPersistenceRoundTrip()
	{
		Song* song = Engine::getSong();
		song->createEmptyProject();

		auto* songTrack = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		auto* patternTrack = dynamic_cast<PatternTrack*>(Track::create(Track::Type::Pattern, song));
		auto* drumRow = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, Engine::patternStore()));
		QVERIFY(songTrack && patternTrack && drumRow);

		song->swingModel().setValue(62.0f);
		song->swingGridEighthModel().setValue(true);

		patternTrack->swingOverrideModel()->setValue(true);
		patternTrack->swingModel()->setValue(35.0f);

		songTrack->swingOverrideModel()->setValue(true);
		songTrack->swingModel()->setValue(80.0f);

		drumRow->swingOverrideModel()->setValue(true);
		drumRow->swingModel()->setValue(15.0f);

		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const QString path = dir.filePath("swing_roundtrip.mmp");
		QVERIFY(song->saveProjectFile(path));

		// Reset and verify defaults
		song->createEmptyProject();
		QCOMPARE(song->swingModel().value(), 0.0f);
		QCOMPARE(song->swingGrid(), Song::SwingGrid::Sixteenth);

		// Reload and verify all swing settings persisted
		song->loadProject(path);
		QCOMPARE(song->swingModel().value(), 62.0f);
		QCOMPARE(song->swingGrid(), Song::SwingGrid::Eighth);

		InstrumentTrack* loadedSongTrack = nullptr;
		PatternTrack* loadedPatternTrack = nullptr;
		for (Track* t : song->tracks())
		{
			if (auto* it = dynamic_cast<InstrumentTrack*>(t)) { loadedSongTrack = it; }
			if (auto* pt = dynamic_cast<PatternTrack*>(t)) { loadedPatternTrack = pt; }
		}
		QVERIFY(loadedSongTrack);
		QVERIFY(loadedPatternTrack);
		QCOMPARE(loadedSongTrack->swingOverrideModel()->value(), true);
		QCOMPARE(loadedSongTrack->swingModel()->value(), 80.0f);
		QCOMPARE(loadedPatternTrack->swingOverrideModel()->value(), true);
		QCOMPARE(loadedPatternTrack->swingModel()->value(), 35.0f);

		InstrumentTrack* loadedDrumRow = nullptr;
		for (Track* t : Engine::patternStore()->tracks())
		{
			if (auto* it = dynamic_cast<InstrumentTrack*>(t)) { loadedDrumRow = it; }
		}
		QVERIFY(loadedDrumRow);
		QCOMPARE(loadedDrumRow->swingOverrideModel()->value(), true);
		QCOMPARE(loadedDrumRow->swingModel()->value(), 15.0f);
	}
};

QTEST_GUILESS_MAIN(SwingTest)
#include "SwingTest.moc"
