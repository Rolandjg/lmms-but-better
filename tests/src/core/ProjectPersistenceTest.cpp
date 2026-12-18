#include <QtTest>

#include <QDir>
#include <QDomDocument>
#include <QTemporaryDir>

#include "AudioBusHandle.h"
#include "DataFile.h"
#include "Engine.h"
#include "InstrumentTrack.h"
#include "MidiClip.h"
#include "Mixer.h"
#include "Note.h"
#include "PatternStore.h"
#include "ProjectRenderer.h"
#include "ProjectResources.h"
#include "SampleBuffer.h"
#include "SampleClip.h"
#include "SampleTrack.h"
#include "Song.h"

namespace
{

using namespace lmms;

QByteArray readProject(const QString& path)
{
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly)) { return {}; }
	const auto data = file.readAll();
	return path.endsWith(".mmpz") ? qUncompress(data) : data;
}

SampleClip* addConstantClip(SampleTrack* track, float level, tick_t start, tick_t length)
{
	const auto rate = Engine::audioEngine()->outputSampleRate();
	auto clip = new SampleClip(track);
	clip->setSampleBuffer(std::make_shared<SampleBuffer>(std::vector<SampleFrame>(rate * 4, SampleFrame{level}), rate));
	clip->movePosition(TimePos{start});
	clip->changeLength(TimePos{length});
	return clip;
}

struct RenderResult
{
	bool ready = false;
	QString error;
	float peak = 0.f;
};

RenderResult render(const QString& path, TimePos begin, TimePos end, bool tail)
{
	auto engine = Engine::audioEngine();
	RenderResult result;
	engine->storeAudioDevice();
	{
		ProjectRenderer renderer(OutputSettings(engine->outputSampleRate(), 0, OutputSettings::BitDepth::Depth32Bit),
			ProjectRenderer::ExportFileFormat::Wave, path, begin, end);
		result.ready = renderer.isReady();
		renderer.setRenderTail(tail);
		renderer.startProcessing();
		if (result.ready && !renderer.wait(20000)) { renderer.abortProcessing(); }
		result.error = renderer.errorString();
	}
	engine->restoreAudioDevice();
	if (result.ready && QFileInfo::exists(path))
	{
		const auto buffer = SampleBuffer::fromFile(path);
		for (const auto& frame : *buffer)
		{
			result.peak = std::max({result.peak, std::abs(frame.left()), std::abs(frame.right())});
		}
	}
	return result;
}

} // namespace


class ProjectPersistenceTest : public QObject
{
	Q_OBJECT
private slots:
	void initTestCase() { Engine::init(true); }
	void cleanupTestCase() { Engine::destroy(); }
	void init() { Engine::getSong()->createEmptyProject(); }

	void saveReplacesDestinationAndKeepsBackup()
	{
		QTemporaryDir dir;
		const auto path = dir.filePath("song.mmp");
		auto song = Engine::getSong();
		song->setTempo(111);
		QVERIFY(song->guiSaveProjectAs(path));
		song->setTempo(122);
		QVERIFY(song->guiSaveProjectAs(path));
		QVERIFY(readProject(path).contains("bpm=\"122\""));
		QVERIFY(readProject(path + ".bak").contains("bpm=\"111\""));
		QVERIFY(!QFileInfo::exists(path + ".new"));
	}

	void saveFailureIsReported()
	{
		QTemporaryDir dir;
		const auto path = dir.filePath("blocked.mmp");
		QVERIFY(QDir().mkpath(path));
		QVERIFY(QDir().mkpath(path + ".bak/occupied"));
		auto song = Engine::getSong();
		song->setModified();
		QVERIFY(!song->guiSaveProjectAs(path));
		QVERIFY(song->isModified());
		QVERIFY(QFileInfo(path).isDir());
	}

	void blockedBackupDoesNotBlockSave()
	{
		QTemporaryDir dir;
		const auto path = dir.filePath("song.mmp");
		auto song = Engine::getSong();
		QVERIFY(song->guiSaveProjectAs(path));
		QVERIFY(QDir().mkpath(path + ".bak/occupied"));
		song->setTempo(133);
		QVERIFY(song->guiSaveProjectAs(path));
		QVERIFY(readProject(path).contains("bpm=\"133\""));
	}

	void unnamedSaveIsRefused()
	{
		QTemporaryDir dir;
		const auto previous = QDir::currentPath();
		QDir::setCurrent(dir.path());
		auto song = Engine::getSong();
		const bool saved = song->guiSaveProject();
		QDir::setCurrent(previous);
		QVERIFY(!saved);
		QVERIFY(song->projectFileName().isEmpty());
		QVERIFY(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden).isEmpty());
	}

	void headlessRoundTripKeepsMarkersAndEditorState()
	{
		QTemporaryDir dir;
		const auto path = dir.filePath("arranged.mmp");
		auto song = Engine::getSong();
		song->getTimeline(Song::PlayMode::Song).addMarker(TimePos{192}, "Chorus", QColor("#336699"));
		QVERIFY(song->guiSaveProjectAs(path));
		QVERIFY(readProject(path).contains("Chorus"));

		// add GUI-only state (normally written by the editors) and check a headless open/save keeps it
		auto xml = QString::fromUtf8(readProject(path));
		xml.replace("</song>", "<projectnotes visible=\"0\"><![CDATA[remember the bridge]]></projectnotes></song>");
		{
			QFile file(path);
			QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
			file.write(xml.toUtf8());
		}

		song->createEmptyProject();
		QCOMPARE(song->getTimeline(Song::PlayMode::Song).markers().size(), std::size_t{0});
		song->loadProject(path);
		const auto& markers = song->getTimeline(Song::PlayMode::Song).markers();
		QCOMPARE(markers.size(), std::size_t{1});
		QCOMPARE(markers.front().name, QString("Chorus"));
		QCOMPARE(markers.front().pos.getTicks(), 192);

		QVERIFY(song->guiSaveProject());
		const auto saved = readProject(path);
		QVERIFY(saved.contains("Chorus"));
		QVERIFY(saved.contains("remember the bridge"));

		// a different project must not inherit that state
		song->createEmptyProject();
		const auto other = dir.filePath("other.mmp");
		QVERIFY(song->guiSaveProjectAs(other));
		QVERIFY(!readProject(other).contains("remember the bridge"));
	}

	void instrumentTrackKeepsMpeMode()
	{
		QTemporaryDir dir;
		const auto path = dir.filePath("mpe.mmp");
		auto song = Engine::getSong();
		auto firstInstrumentTrack = [song]() -> InstrumentTrack*
		{
			for (auto* track : song->tracks())
			{
				if (auto* instrumentTrack = dynamic_cast<InstrumentTrack*>(track)) { return instrumentTrack; }
			}
			return nullptr;
		};
		auto* track = firstInstrumentTrack();
		if (!track) { track = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song)); }
		QVERIFY(track);
		QVERIFY(!track->isMpeEnabled());
		track->mpeModel()->setValue(true);
		track->mpeChannelsModel()->setValue(7);
		QVERIFY(song->guiSaveProjectAs(path));

		song->createEmptyProject();
		song->loadProject(path);
		track = firstInstrumentTrack();
		QVERIFY(track);
		QVERIFY(track->isMpeEnabled());
		QCOMPARE(track->mpeChannelsModel()->value(), 7);

		// projects from before MPE mode load with it off
		auto xml = QString::fromUtf8(readProject(path));
		const QRegularExpression mpeAttributes(" mpe(channels)?=\"[^\"]*\"");
		QVERIFY(xml.contains(mpeAttributes));
		xml.remove(mpeAttributes);
		// Only attributes count, names such as "trumpet" may contain "mpe"
		QVERIFY(!xml.contains(QRegularExpression("\\smpe\\w*=")));
		{
			QFile file(path);
			QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
			file.write(xml.toUtf8());
		}
		song->createEmptyProject();
		song->loadProject(path);
		track = firstInstrumentTrack();
		QVERIFY(track);
		QVERIFY(!track->isMpeEnabled());
		QCOMPARE(track->mpeChannelsModel()->value(), 15);
	}

	void exportOpenErrorIsReturned()
	{
		QTemporaryDir dir;
		const auto path = dir.filePath("blocked.wav");
		QVERIFY(QDir().mkpath(path));
		const auto result = render(path, TimePos{0}, TimePos{48}, false);
		QVERIFY(!result.ready);
		QVERIFY(!result.error.isEmpty());
	}

	void tailDoesNotStartLaterClips()
	{
		auto song = Engine::getSong();
		auto track = new SampleTrack(song);
		addConstantClip(track, 0.1f, 0, 48);
		addConstantClip(track, 0.7f, 48, 48);
		QTemporaryDir dir;
		const auto result = render(dir.filePath("range.wav"), TimePos{0}, TimePos{48}, true);
		QVERIFY(result.ready);
		QVERIFY(result.error.isEmpty());
		QVERIFY(result.peak > 0.05f);
		QVERIFY2(result.peak < 0.2f, qPrintable(QString("peak %1").arg(result.peak)));
	}

	void resourcesAreListed()
	{
		QTemporaryDir dir;
		const auto projectFile = dir.filePath("song.mmpz");
		{
			QFile bounce(dir.filePath("lead-bounce-abc123.wav"));
			QVERIFY(bounce.open(QIODevice::WriteOnly));
		}
		QDomDocument project;
		project.setContent(QStringLiteral(
			"<lmms-project><song>"
			"<sampleclip src=\"lead-bounce-abc123.wav\"/><sampleclip src=\"lead-bounce-abc123.wav\"/>"
			"<sampleclip src=\"/nowhere/gone.wav\"/>"
			"<instrument name=\"tripleoscillator\"/><instrument name=\"tripleoscillator\"/>"
			"<effect name=\"amplifier\"/>"
			"</song></lmms-project>"));
		const auto resources = ProjectResources::scan(project, projectFile);
		QCOMPARE(resources.files.size(), std::size_t{2});
		const auto& bounce = resources.files[0];
		QCOMPARE(bounce.kind, ProjectResources::File::Kind::Bounce);
		QCOMPARE(bounce.location, ProjectResources::File::Location::ProjectFolder);
		QCOMPARE(bounce.uses, 2);
		QVERIFY(!bounce.missing);
		const auto& gone = resources.files[1];
		QVERIFY(gone.missing);
		QCOMPARE(gone.location, ProjectResources::File::Location::Elsewhere);
		QCOMPARE(resources.missingCount(), 1);
		QCOMPARE(resources.nonPortableCount(), 1);
		QCOMPARE(resources.instruments.at("tripleoscillator"), 2);
		QCOMPARE(resources.effects.at("amplifier"), 1);
	}

	void bundleSkipsEmptySamplePaths()
	{
		QTemporaryDir dir;
		DataFile project(DataFile::Type::SongProject);
		auto sample = project.createElement("audiofileprocessor");
		sample.setAttribute("src", "");
		project.content().appendChild(sample);
		QVERIFY(project.writeFile(dir.filePath("empty.mmp"), true));
		QVERIFY(QFileInfo::exists(dir.filePath("empty/empty.mmp")));
	}

	void bundleKeepsCollidingSampleNamesDistinct()
	{
		QTemporaryDir dir;
		DataFile project(DataFile::Type::SongProject);
		const QStringList paths{"a/kick.wav", "b/kick.wav", "c/kick-1.wav", "d/kick"};
		for (int i = 0; i < paths.size(); ++i)
		{
			const auto path = dir.filePath(paths[i]);
			QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
			QFile file(path);
			QVERIFY(file.open(QIODevice::WriteOnly));
			file.write(QByteArray::number(i));
			file.close();
			auto sample = project.createElement("sampleclip");
			sample.setAttribute("src", path);
			project.content().appendChild(sample);
		}
		QVERIFY(project.writeFile(dir.filePath("bundle.mmp"), true));
		DataFile saved(dir.filePath("bundle/bundle.mmp"));
		const auto samples = saved.elementsByTagName("sampleclip");
		QCOMPARE(samples.size(), paths.size());
		for (int i = 0; i < samples.size(); ++i)
		{
			const auto path = samples.at(i).toElement().attribute("src");
			QVERIFY(path.startsWith("local:resources/"));
			QFile file(dir.filePath("bundle/" + path.mid(QString("local:").size())));
			QVERIFY(file.open(QIODevice::ReadOnly));
			QCOMPARE(file.readAll(), QByteArray::number(i));
		}
	}

	void failedBundleCanBeRetried()
	{
		QTemporaryDir dir;
		const auto samplePath = dir.filePath("missing.wav");
		const auto save = [&] {
			DataFile project(DataFile::Type::SongProject);
			auto sample = project.createElement("sampleclip");
			sample.setAttribute("src", samplePath);
			project.content().appendChild(sample);
			return project.writeFile(dir.filePath("song.v2.mmp"), true);
		};
		QVERIFY(!save());
		QVERIFY(QDir(dir.path()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());
		QFile sample(samplePath);
		QVERIFY(sample.open(QIODevice::WriteOnly));
		sample.write("sample");
		sample.close();
		QVERIFY(save());
		QVERIFY(QFileInfo::exists(dir.filePath("song.v2/song.v2.mmp")));
	}

	void bounceTapSkipsMasterSection()
	{
		auto song = Engine::getSong();
		auto track = new SampleTrack(song);
		addConstantClip(track, 0.4f, 0, 96);
		song->setMasterVolume(50);
		QTemporaryDir dir;
		const auto plain = render(dir.filePath("plain.wav"), TimePos{0}, TimePos{96}, false);

		auto engine = Engine::audioEngine();
		engine->requestChangeInModel();
		Engine::mixer()->setBounceTap({track->audioBusHandle()});
		engine->doneChangeInModel();
		const auto tapped = render(dir.filePath("tapped.wav"), TimePos{0}, TimePos{96}, false);
		engine->requestChangeInModel();
		Engine::mixer()->clearBounceTap();
		engine->doneChangeInModel();
		song->setMasterVolume(100);

		QVERIFY(plain.ready && tapped.ready);
		QVERIFY2(std::abs(plain.peak - 0.2f) < 0.01f, qPrintable(QString("plain %1").arg(plain.peak)));
		QVERIFY2(std::abs(tapped.peak - 0.4f) < 0.01f, qPrintable(QString("tapped %1").arg(tapped.peak)));
	}

	void nonJournallingTracksAndMidiClipsAreStillSaved()
	{
		QTemporaryDir dir;
		auto* song = Engine::getSong();

		auto* trackWithMutedClipJournal = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		trackWithMutedClipJournal->setName("Melody");
		auto* clip1 = dynamic_cast<MidiClip*>(trackWithMutedClipJournal->createClip(TimePos(0)));
		clip1->addNote(Note(TimePos(48), TimePos(0), 60), false);
		clip1->addNote(Note(TimePos(48), TimePos(48), 64), false);
		clip1->setJournalling(false);

		auto* trackWithMutedTrackJournal = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		trackWithMutedTrackJournal->setName("Bass");
		auto* clip2 = dynamic_cast<MidiClip*>(trackWithMutedTrackJournal->createClip(TimePos(1, 0)));
		clip2->addNote(Note(TimePos(96), TimePos(0), 36), false);
		trackWithMutedTrackJournal->setJournalling(false);

		// Crash-save path must include both tracks & all MIDI notes and clear the flag afterward
		const auto crashDom = song->toDataFile(false, true);
		QVERIFY(!song->isCrashSaving());
		QCOMPARE(crashDom.elementsByTagName("midiclip").size(), 2);
		QCOMPARE(crashDom.elementsByTagName("note").size(), 3);

		// Normal save & reload path must also preserve every track and MIDI clip
		const QString path = dir.filePath("recovery.mmp");
		QVERIFY(song->saveProjectFile(path));

		song->createEmptyProject();
		song->loadProject(path);

		int foundMelodyNotes = 0;
		int foundBassNotes = 0;
		for (Track* t : song->tracks())
		{
			if (t->name() == "Melody" && t->numOfClips() == 1)
			{
				if (auto* mc = dynamic_cast<MidiClip*>(t->getClip(0))) { foundMelodyNotes = static_cast<int>(mc->notes().size()); }
			}
			else if (t->name() == "Bass" && t->numOfClips() == 1)
			{
				if (auto* mc = dynamic_cast<MidiClip*>(t->getClip(0))) { foundBassNotes = static_cast<int>(mc->notes().size()); }
			}
		}
		QCOMPARE(foundMelodyNotes, 2);
		QCOMPARE(foundBassNotes, 1);
	}

	void loadProjectWithXmlCommentInTrackContainerDoesNotHang()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const QString path = dir.filePath("comment.mmp");
		auto* song = Engine::getSong();
		song->createEmptyProject();
		QVERIFY(song->saveProjectFile(path));

		auto xml = QString::fromUtf8(readProject(path));
		xml.replace("<trackcontainer type=\"song\">", "<trackcontainer type=\"song\"><!-- comment node -->");
		{
			QFile f(path);
			QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
			f.write(xml.toUtf8());
		}

		song->createEmptyProject();
		song->loadProject(path);
		QVERIFY(!song->isLoadingProject());
	}

	void clearProjectResetsMasterMixerChannel()
	{
		auto* song = Engine::getSong();
		song->createEmptyProject();
		auto* master = Engine::mixer()->mixerChannel(0);
		QVERIFY(master != nullptr);
		master->m_volumeModel.setValue(0.25f);
		master->m_muteModel.setValue(true);

		song->clearProject();
		QCOMPARE(master->m_volumeModel.value(), 1.0f);
		QCOMPARE(master->m_muteModel.value(), false);
	}
};

QTEST_GUILESS_MAIN(ProjectPersistenceTest)
#include "ProjectPersistenceTest.moc"
