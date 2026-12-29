/*
 * GopherTest.cpp - drives the Gopher instrument through its window
 *
 * This file is part of LMMS - https://lmms.io
 */

#include <QApplication>
#include <QDomDocument>
#include <QDropEvent>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QtTest>
#include <cmath>
#include <memory>

#include "AudioDummy.h"
#include "AudioEngine.h"
#include "Clipboard.h"
#include "ConfigManager.h"
#include "DataFile.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "InstrumentTrackView.h"
#include "InstrumentTrackWindow.h"
#include "MainWindow.h"
#include "MidiEvent.h"
#include "MidiPort.h"
#include "NotePlayHandle.h"
#include "PianoView.h"
#include "PluginView.h"
#include "ProjectJournal.h"
#include "ProjectResources.h"
#include "SampleBuffer.h"
#include "Sample.h"
#include "SamplerInterface.h"
#include "Song.h"
#include "TabWidget.h"

using namespace lmms;

class GopherTest : public QObject
{
	Q_OBJECT

	static constexpr int C4 = DefaultMiddleKey;
	static constexpr int GroundY = 78 + 10 + 6; // from the bottom of the stage: keyboard, scroll bar, half the ground

	QTemporaryDir m_dir;
	std::unique_ptr<gui::GuiApplication> m_gui;
	InstrumentTrack* m_track = nullptr;
	Instrument* m_gopher = nullptr;
	gui::InstrumentTrackWindow* m_window = nullptr;
	QWidget* m_stage = nullptr;
	QListWidget* m_list = nullptr;
	QDomDocument m_doc;

	QString sample(const QString& name) { return qEnvironmentVariable("LMMS_DATA_DIR") + "/samples/drums/" + name; }

	QDomElement state()
	{
		auto parent = m_doc.createElement("parent");
		return m_gopher->saveState(m_doc, parent);
	}

	//! "<root>:<low>-<high>:<sample name>" of every pad, sorted
	QStringList pads()
	{
		const auto element = state();
		const auto samples = element.elementsByTagName("gophersample");
		const auto pads = element.elementsByTagName("gopherpad");
		QStringList result;
		for (int i = 0; i < pads.count(); ++i)
		{
			const auto pad = pads.at(i).toElement();
			result << QString("%1:%2-%3:%4").arg(pad.attribute("key"), pad.attribute("low"), pad.attribute("high"),
				samples.at(pad.attribute("sample").toInt()).toElement().attribute("name"));
		}
		result.sort();
		return result;
	}

	int sampleCount() { return state().elementsByTagName("gophersample").count(); }

	//! Middle of a white key on the stage
	int whiteX(int key)
	{
		static constexpr int inOctave[] = {0, 1, 1, 2, 2, 3, 4, 4, 5, 5, 6, 6};
		return (key / 12 * 7 + inOctave[key % 12]) * 20 + 10 - m_stage->findChild<QScrollBar*>()->value();
	}
	QPoint whiteKey(int key) { return QPoint(whiteX(key), m_stage->height() - 25); }

	void send(QEvent::Type type, QPoint pos, Qt::MouseButtons buttons, Qt::MouseButton button = Qt::LeftButton)
	{
		QMouseEvent event(type, pos, m_stage->mapToGlobal(pos), button, buttons, Qt::NoModifier);
		QApplication::sendEvent(m_stage, &event);
	}

	void drag(QPoint from, QPoint to)
	{
		send(QEvent::MouseButtonPress, from, Qt::LeftButton);
		for (int i = 1; i <= 8; ++i) { send(QEvent::MouseMove, from + (to - from) * i / 8, Qt::LeftButton, Qt::NoButton); }
		send(QEvent::MouseButtonRelease, to, Qt::NoButton);
		QApplication::processEvents();
	}

	static std::unique_ptr<QMimeData> pairMime(const QString& key, const QString& value)
	{
		auto mime = std::make_unique<QMimeData>();
		mime->setData(Clipboard::mimeType(Clipboard::MimeType::StringPair), (key + ":" + value).toUtf8());
		return mime;
	}

	bool dragOver(QWidget* target, const QMimeData* mime, QPoint pos)
	{
		QDragEnterEvent enter(pos, Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
		enter.ignore();
		QApplication::sendEvent(target, &enter);
		return enter.isAccepted();
	}

	bool dropOn(QWidget* target, const QMimeData* mime, QPoint pos)
	{
		if (!dragOver(target, mime, pos)) { return false; }
		QDropEvent drop(pos, Qt::CopyAction, mime, Qt::LeftButton, Qt::NoModifier);
		QApplication::sendEvent(target, &drop);
		QApplication::processEvents();
		return drop.isAccepted();
	}

	bool dropSample(const QString& name, int key)
	{
		return dropOn(m_stage, pairMime("samplefile", sample(name)).get(), whiteKey(key));
	}

	//! Render a note straight through the instrument, without the audio thread
	std::vector<float> render(int key, float seconds)
	{
		const auto engine = Engine::audioEngine();
		const auto frames = engine->framesPerPeriod();
		auto note = NotePlayHandleManager::acquire(m_track, 0, engine->outputSampleRate() * 10, Note(TimePos(0), TimePos(0), key, 100));
		std::vector<SampleFrame> buffer(frames);
		std::vector<float> result;
		while (result.size() < seconds * engine->outputSampleRate())
		{
			zeroSampleFrames(buffer.data(), frames);
			m_gopher->playNote(note, buffer.data());
			for (const auto& frame : buffer) { result.push_back(frame.left()); }
		}
		NotePlayHandleManager::release(note);
		result.resize(static_cast<std::size_t>(seconds * engine->outputSampleRate()));
		return result;
	}

	static int crossings(const std::vector<float>& samples)
	{
		// Ignoring the faint ringing of the resampler around silence
		int count = 0;
		bool low = true;
		for (float s : samples)
		{
			if (low && s > 0.001f) { ++count; low = false; }
			else if (s < -0.001f) { low = true; }
		}
		return count;
	}

	static float peak(const std::vector<float>& samples)
	{
		float result = 0.f;
		for (float s : samples) { result = std::max(result, std::abs(s)); }
		return result;
	}

	//! Open the context menu of a key and trigger the action with this text (also in submenus)
	bool chooseFromMenu(int key, const QString& text, QStringList* all = nullptr)
	{
		bool found = false;
		QTimer::singleShot(0, this, [&]
		{
			auto menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
			if (!menu) { return; }
			QAction* chosen = nullptr;
			for (auto action : menu->findChildren<QAction*>())
			{
				if (all) { *all << action->text(); }
				if (action->text() == text) { chosen = action; }
			}
			found = chosen != nullptr;
			if (chosen) { chosen->trigger(); }
			menu->close();
		});
		const auto pos = whiteKey(key);
		QContextMenuEvent event(QContextMenuEvent::Mouse, pos, m_stage->mapToGlobal(pos));
		QApplication::sendEvent(m_stage, &event);
		QApplication::processEvents();
		return found;
	}

	QPoint lowestCard(int key) { return QPoint(whiteX(key), m_stage->height() - 78 - 10 - 13 - 34 - 10); }

	//! Double-click a card, and return the sampler shown in its place
	Instrument* edit(int key)
	{
		send(QEvent::MouseButtonPress, lowestCard(key), Qt::LeftButton);
		send(QEvent::MouseButtonRelease, lowestCard(key), Qt::NoButton);
		send(QEvent::MouseButtonDblClick, lowestCard(key), Qt::LeftButton);
		send(QEvent::MouseButtonRelease, lowestCard(key), Qt::NoButton);
		QApplication::processEvents();
		return edited();
	}

	Instrument* edited()
	{
		for (auto widget : m_window->findChildren<QWidget*>())
		{
			if (widget->inherits("lmms::gui::AudioFileProcessorView") && widget->isVisible())
			{
				return dynamic_cast<Instrument*>(dynamic_cast<gui::PluginView&>(*widget).model());
			}
		}
		return nullptr;
	}

	static AutomatableModel* setting(Instrument* sampler, const QString& name)
	{
		for (auto model : sampler->findChildren<AutomatableModel*>())
		{
			if (model->displayName() == name) { return model; }
		}
		return nullptr;
	}

	static std::shared_ptr<const SampleBuffer> fourHits()
	{
		// Four tones, one after the other, with silence in between
		const int rate = Engine::audioEngine()->outputSampleRate();
		std::vector<SampleFrame> hits(rate);
		for (int i = 0; i < rate; ++i)
		{
			const int part = i / (rate / 4);
			const int t = i % (rate / 4);
			if (t < rate / 8) { hits[i] = SampleFrame(static_cast<float>(0.5 * std::sin(2 * M_PI * 400 * (part + 1) * t / rate))); }
		}
		return std::make_shared<SampleBuffer>(std::move(hits), rate);
	}

	//! Seconds until a note of one period is over
	double lengthOfShortNote(int key)
	{
		const auto engine = Engine::audioEngine();
		const auto frames = engine->framesPerPeriod();
		auto note = NotePlayHandleManager::acquire(m_track, 0, frames, Note(TimePos(1), TimePos(0), key, 100));
		std::vector<SampleFrame> buffer(frames);
		f_cnt_t played = 0;
		while (!note->isFinished() && played < 60u * engine->outputSampleRate())
		{
			zeroSampleFrames(buffer.data(), frames);
			note->play(buffer.data());
			played += frames;
		}
		NotePlayHandleManager::release(note);
		return static_cast<double>(played) / engine->outputSampleRate();
	}

	void snapshot(const QString& name)
	{
		if (const auto dir = qEnvironmentVariable("GOPHER_TEST_SNAPSHOTS"); !dir.isEmpty())
		{
			QApplication::processEvents();
			m_window->grab().save(dir + "/" + name + ".png");
		}
	}

	void clear()
	{
		auto empty = m_doc.createElement("gopher");
		empty.setAttribute("oneshot", 1);
		m_gopher->restoreState(empty);
		QApplication::processEvents();
	}

private slots:
	void initTestCase()
	{
		NotePlayHandleManager::init();
		QVERIFY(m_dir.isValid());
		ConfigManager::inst()->loadConfigFile(m_dir.path() + "/lmmsrc.xml");
		ConfigManager::inst()->setWorkingDir(m_dir.path() + "/work/");
		ConfigManager::inst()->createWorkingDir();
		ConfigManager::inst()->setValue("app", "configured", "1");
		ConfigManager::inst()->setValue("audioengine", "audiodev", AudioDummy::name());
		ConfigManager::inst()->setValue("ui", "enableautosave", "0");
		m_gui = std::make_unique<gui::GuiApplication>();

		m_track = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, Engine::getSong()));
		m_gopher = m_track->loadInstrument("gopher");
		QVERIFY(m_gopher);
		QCOMPARE(m_gopher->nodeName(), QString("gopher"));
		QApplication::processEvents();
		for (auto widget : QApplication::allWidgets())
		{
			auto trackView = dynamic_cast<gui::InstrumentTrackView*>(widget);
			if (trackView && trackView->model() == m_track) { m_window = trackView->getInstrumentTrackWindow(); }
		}
		QVERIFY(m_window);
		gui::getGUI()->mainWindow()->show();
		m_window->parentWidget()->show();
		m_window->show();
		QApplication::processEvents();
		for (auto widget : m_window->findChildren<QWidget*>())
		{
			if (widget->inherits("lmms::gui::GopherStage")) { m_stage = widget; }
			if (widget->parentWidget() && widget->parentWidget()->inherits("lmms::gui::GopherView")
				&& qobject_cast<QListWidget*>(widget)) { m_list = qobject_cast<QListWidget*>(widget); }
		}
		QVERIFY(m_stage);
		QVERIFY(m_list);
	}

	void cleanupTestCase() { m_gui.reset(); }

	void init() { clear(); }

	void replacesTheWindowKeyboard()
	{
		QVERIFY(!m_window->pianoView()->isVisible());
		m_window->tabWidgetParent()->setActiveTab(1);
		QVERIFY(m_window->pianoView()->isVisible());
		m_window->tabWidgetParent()->setActiveTab(0);
		QVERIFY(!m_window->pianoView()->isVisible());
		// All of the stage is inside the window
		const auto bottom = m_stage->mapTo(m_window, QPoint(0, m_stage->height()));
		QVERIFY2(bottom.y() <= m_window->height(), qPrintable(QString("%1 > %2").arg(bottom.y()).arg(m_window->height())));
		snapshot("empty");
	}

	void dropOnKey()
	{
		const auto mime = pairMime("samplefile", sample("kick01.ogg"));
		QVERIFY(dragOver(m_stage, mime.get(), whiteKey(C4)));
		QTest::qWait(250);
		// The key turns green
		const auto color = QColor(m_stage->grab().toImage().pixel(whiteKey(C4) * m_stage->devicePixelRatioF()));
		QVERIFY2(color.green() > 180 && color.green() > color.red() + 80, qPrintable(color.name()));
		snapshot("drag");
		QVERIFY(dropOn(m_stage, mime.get(), whiteKey(C4)));
		QCOMPARE(pads(), QStringList{"60:60-60:kick01"});
		QCOMPARE(m_list->count(), 1);

		QVERIFY(!dragOver(m_stage, pairMime("projectfile", "x.mmp").get(), whiteKey(C4)));
	}

	void dropClipFromSongEditor()
	{
		// The same structure as ClipView::createClipDataFiles() makes
		const auto clipMime = [](const QString& src, const QString& data) {
			DataFile file(DataFile::Type::DragNDropData);
			auto clips = file.createElement("clips");
			auto clip = file.createElement("clip");
			auto element = file.createElement("sampleclip");
			element.setAttribute("src", src);
			if (!data.isEmpty()) { element.setAttribute("data", data); }
			element.setAttribute("sample_rate", 44100);
			clip.appendChild(element);
			clips.appendChild(clip);
			file.content().appendChild(clips);
			return pairMime(QString("clip_%1").arg(static_cast<int>(Track::Type::Sample)), file.toString());
		};
		QVERIFY(dropOn(m_stage, clipMime(sample("kick01.ogg"), {}).get(), whiteKey(C4)));
		QCOMPARE(pads().size(), 1);
		QVERIFY(pads().first().startsWith(QString("%1:").arg(C4)));

		const SampleBuffer recorded(std::vector<SampleFrame>(1000, SampleFrame{0.5f}), 44100);
		QVERIFY(dropOn(m_stage, clipMime({}, recorded.toBase64()).get(), whiteKey(C4 + 2)));
		QCOMPARE(pads().size(), 2);
	}

	void dropReplacesOnlyThatKey()
	{
		QVERIFY(dropSample("kick01.ogg", C4));
		QVERIFY(dropSample("snare01.ogg", C4 + 2));
		QVERIFY(dropSample("hihat_closed01.ogg", C4));
		QCOMPARE(pads(), (QStringList{"60:60-60:hihat_closed01", "62:62-62:snare01"}));
		// The replaced sample can still be picked from the list
		QCOMPARE(sampleCount(), 3);
	}

	void dropFilesFromFileManager()
	{
		QVERIFY(dropSample("snare01.ogg", C4 + 2));
		QMimeData mime;
		mime.setUrls({QUrl::fromLocalFile(sample("kick01.ogg")), QUrl::fromLocalFile(sample("kick02.ogg")),
			QUrl::fromLocalFile(sample("clap01.ogg"))});
		QVERIFY(dropOn(m_stage, &mime, whiteKey(C4)));
		// They go around the key that is taken
		QCOMPARE(pads(), (QStringList{"60:60-60:kick01", "61:61-61:kick02", "62:62-62:snare01", "63:63-63:clap01"}));

		QMimeData folder;
		folder.setUrls({QUrl::fromLocalFile(sample(""))});
		QVERIFY(dropOn(m_stage, &folder, whiteKey(C4)));
		QCOMPARE(pads().size(), 4);
		QVERIFY2(m_list->count() > 10, qPrintable(QString("%1 in %2").arg(m_list->count()).arg(state().attribute("folder"))));
		QVERIFY(!m_list->findItems("kick01.ogg", Qt::MatchExactly).isEmpty());
		snapshot("folder");
	}

	void dropOnListOnlyCollects()
	{
		QVERIFY(dropOn(m_list->parentWidget(), pairMime("samplefile", sample("kick01.ogg")).get(), QPoint(5, 5)));
		QVERIFY(pads().isEmpty());
		QCOMPARE(sampleCount(), 1);
	}

	void dropOnTrackKeepsTheKit()
	{
		QVERIFY(dropSample("kick01.ogg", C4));
		QVERIFY(dropOn(m_window, pairMime("samplefile", sample("snare01.ogg")).get(), QPoint(5, 5)));
		QCOMPARE(m_track->instrument(), m_gopher);
		QCOMPARE(pads(), (QStringList{"48:48-48:snare01", "60:60-60:kick01"}));
	}

	void contextMenu()
	{
		QVERIFY(dropSample("kick01.ogg", C4));
		QStringList actions;
		QVERIFY(chooseFromMenu(C4 + 4, "kick01", &actions));
		QVERIFY(actions.contains("Load sample from file..."));
		QCOMPARE(pads(), (QStringList{"60:60-60:kick01", "64:64-64:kick01"}));
		QVERIFY(chooseFromMenu(C4, "Take off the keyboard"));
		QCOMPARE(pads(), QStringList{"64:64-64:kick01"});
	}

	void assignByPlayingAKey()
	{
		const auto play = [&](std::initializer_list<int> keys)
		{
			// The way a MIDI client delivers notes
			auto port = m_track->midiPort();
			port->setReadable(true);
			for (int key : keys) { port->processInEvent(MidiEvent(MidiNoteOn, 0, key, 100)); }
			for (int key : keys) { port->processInEvent(MidiEvent(MidiNoteOff, 0, key, 0)); }
			QApplication::processEvents();
		};
		const auto shiftClickRow = [&](int row)
		{
			QTest::mouseClick(m_list->viewport(), Qt::LeftButton, Qt::ShiftModifier,
				m_list->visualItemRect(m_list->item(row)).center());
		};

		// From the list: only the first note counts
		QVERIFY(dropSample("kick01.ogg", C4));
		QApplication::processEvents();
		play({C4 + 1});
		QCOMPARE(pads(), QStringList{"60:60-60:kick01"});
		shiftClickRow(0);
		QCOMPARE(pads(), QStringList{"60:60-60:kick01"});
		snapshot("waiting");
		play({C4 + 4, C4 + 7});
		QCOMPARE(pads(), (QStringList{"60:60-60:kick01", "64:64-64:kick01"}));
		play({C4 + 9});
		QCOMPARE(pads().size(), 2);
		Engine::projectJournal()->undo();
		QApplication::processEvents();
		QCOMPARE(pads(), QStringList{"60:60-60:kick01"});

		// From the menu of the list
		QTimer::singleShot(0, this, [&]
		{
			auto menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
			if (!menu) { return; }
			for (auto action : menu->actions())
			{
				if (!action->text().startsWith("Put on the next key")) { continue; }
				menu->setActiveAction(action);
				QTest::keyClick(menu, Qt::Key_Return);
				return;
			}
			menu->close();
		});
		emit m_list->customContextMenuRequested(m_list->visualItemRect(m_list->item(0)).center());
		play({C4 + 4});
		QCOMPARE(pads(), (QStringList{"60:60-60:kick01", "64:64-64:kick01"}));

		// A card moves, both from its menu and with Shift+click
		QVERIFY(chooseFromMenu(C4 + 4, "Move to the next key I play (Shift+click)"));
		play({C4 + 12});
		QCOMPARE(pads(), (QStringList{"60:60-60:kick01", "72:72-72:kick01"}));
		QTest::mouseClick(m_stage, Qt::LeftButton, Qt::ShiftModifier, lowestCard(C4 + 12));
		QApplication::processEvents();
		QCOMPARE(pads(), (QStringList{"60:60-60:kick01", "72:72-72:kick01"}));
		play({C4 + 5});
		QCOMPARE(pads(), (QStringList{"60:60-60:kick01", "65:65-65:kick01"}));

		// Escape, or removing the sample, cancels it
		shiftClickRow(0);
		QTest::keyClick(m_stage, Qt::Key_Escape);
		play({C4 + 9});
		QCOMPARE(pads().size(), 2);
		shiftClickRow(0);
		clear();
		play({C4 + 9});
		QVERIFY(pads().isEmpty());
	}

	void moveAndSwapCards()
	{
		QVERIFY(dropSample("kick01.ogg", C4));
		QVERIFY(dropSample("snare01.ogg", C4 + 12));
		// The lowest lane of cards ends 34 px above the ground
		const auto card = [&](int key) { return QPoint(whiteX(key), m_stage->height() - 78 - 10 - 13 - 34 - 10); };
		drag(card(C4), whiteKey(C4 + 5));
		QCOMPARE(pads(), (QStringList{"65:65-65:kick01", "72:72-72:snare01"}));
		drag(card(C4 + 5), whiteKey(C4 + 12));
		QCOMPARE(pads(), (QStringList{"65:65-65:snare01", "72:72-72:kick01"}));
		// Let go outside: nothing happens
		drag(card(C4 + 5), QPoint(whiteX(C4), -50));
		QCOMPARE(pads(), (QStringList{"65:65-65:snare01", "72:72-72:kick01"}));
	}

	void stretchedSamplesChangePitch()
	{
		// A tone makes the pitch measurable
		const int rate = Engine::audioEngine()->outputSampleRate();
		std::vector<SampleFrame> tone(rate);
		for (int i = 0; i < rate; ++i) { tone[i] = SampleFrame(static_cast<float>(0.5 * std::sin(2 * M_PI * 440 * i / rate))); }
		QVERIFY(m_gopher->loadSampleBuffer(std::make_shared<SampleBuffer>(std::move(tone), rate), "tone"));
		QCOMPARE(pads(), QStringList{"48:48-48:tone"});

		// Unchanged on its own key, whatever the base note is, and silent on others
		m_track->baseNoteModel()->setValue(57);
		QVERIFY(std::abs(crossings(render(48, 0.5f)) - 220) <= 2);
		m_track->baseNoteModel()->setValue(69);
		QVERIFY(std::abs(crossings(render(48, 0.5f)) - 220) <= 2);
		QCOMPARE(peak(render(60, 0.1f)), 0.f);

		// Drag the right end of its bar up an octave
		const int y = m_stage->height() - GroundY;
		drag(QPoint(whiteX(48) + 7, y), QPoint(whiteX(60), y));
		QCOMPARE(pads(), QStringList{"48:48-60:tone"});
		snapshot("stretched");
		const int octaveUp = crossings(render(60, 0.25f));
		QVERIFY2(std::abs(octaveUp - 220) <= 3, qPrintable(QString::number(octaveUp)));

		// The pitch knob bends it
		m_track->pitchModel()->setRange(-1200, 1200);
		m_track->pitchModel()->setValue(-1200);
		QVERIFY(std::abs(crossings(render(60, 0.5f)) - 220) <= 2);
		m_track->pitchModel()->setValue(0);

		// Stretching stops at other samples, and dropping one into the range makes room for it
		QVERIFY(dropSample("kick01.ogg", 55));
		QCOMPARE(pads(), (QStringList{"48:48-54:tone", "55:55-55:kick01"}));
	}

	void finishedNotesEnd()
	{
		QVERIFY(dropSample("kick01.ogg", C4));
		// A short note in a one-shot kit rings out, then ends well before the longest possible release
		const auto engine = Engine::audioEngine();
		const auto frames = engine->framesPerPeriod();
		auto note = NotePlayHandleManager::acquire(m_track, 0, frames, Note(TimePos(1), TimePos(0), C4, 100));
		std::vector<SampleFrame> buffer(frames);
		float afterRelease = 0.f;
		f_cnt_t played = 0;
		while (!note->isFinished() && played < 60u * engine->outputSampleRate())
		{
			zeroSampleFrames(buffer.data(), frames);
			note->play(buffer.data());
			if (played >= 2 * frames) { for (const auto& f : buffer) { afterRelease = std::max(afterRelease, std::abs(f.left())); } }
			played += frames;
		}
		NotePlayHandleManager::release(note);
		QVERIFY(afterRelease > 0.01f);
		const auto kick = SampleBuffer::fromFile(sample("kick01.ogg"));
		const double seconds = static_cast<double>(kick->size()) / kick->sampleRate();
		QVERIFY2(played < (seconds + 0.2) * engine->outputSampleRate(),
			qPrintable(QString("%1 s for a sample of %2 s").arg(static_cast<double>(played) / engine->outputSampleRate()).arg(seconds)));
	}

	void samplesAreEditedInAudioFileProcessor()
	{
		const auto trackName = m_track->name();
		const int baseNote = m_track->baseNoteModel()->value();
		QVERIFY(dropSample("kick01.ogg", C4));
		QVERIFY(dropSample("snare01.ogg", C4 + 12));
		QVERIFY(!edited());
		auto sampler = edit(C4);
		QVERIFY(sampler);
		QCOMPARE(sampler->nodeName(), QString("audiofileprocessor"));
		QCOMPARE(sampler->displayName(), QString("kick01"));
		QCOMPARE(m_track->name(), trackName);
		snapshot("edit");

		// Its settings change this sample only, and one undo step takes each back
		const float kick = peak(render(C4, 0.2f));
		const float snare = peak(render(C4 + 12, 0.2f));
		auto amp = setting(sampler, "Amplify");
		QVERIFY(amp);
		amp->setValue(50);
		QVERIFY(std::abs(peak(render(C4, 0.2f)) - kick / 2) < kick * 0.02f);
		QCOMPARE(peak(render(C4 + 12, 0.2f)), snare);
		Engine::projectJournal()->undo();
		QCOMPARE(amp->value<float>(), 100.f);
		QCOMPARE(pads().size(), 2);

		// The editor follows the selection, and goes away with its sample
		send(QEvent::MouseButtonPress, whiteKey(C4 + 12), Qt::LeftButton);
		send(QEvent::MouseButtonRelease, whiteKey(C4 + 12), Qt::NoButton);
		QApplication::processEvents();
		QVERIFY(edited());
		QCOMPARE(edited()->displayName(), QString("snare01"));
		QVERIFY(chooseFromMenu(C4 + 12, "Take off the keyboard"));
		QVERIFY(!edited());

		QVERIFY(edit(C4));
		QTest::keyClick(m_stage, Qt::Key_Escape);
		QApplication::processEvents();
		QVERIFY(!edited());
		QCOMPARE(m_track->baseNoteModel()->value(), baseNote);
	}

	void openingAnotherFileInTheEditor()
	{
		QVERIFY(dropSample("kick01.ogg", C4));
		auto sampler = edit(C4);
		QVERIFY(sampler);
		sampler->loadFile(sample("snare01.ogg"));
		QCOMPARE(pads(), QStringList{"60:60-60:snare01"});
		QCOMPARE(sampleCount(), 1);
		// Something that can't be read changes nothing
		bool warned = false;
		QTimer closer;
		connect(&closer, &QTimer::timeout, this, [&]
		{
			if (auto box = QApplication::activeModalWidget()) { warned = true; box->close(); }
		});
		closer.start(20);
		sampler->loadFile(m_dir.filePath("nothing.wav"));
		closer.stop();
		QVERIFY(warned);
		QCOMPARE(pads(), QStringList{"60:60-60:snare01"});
		QVERIFY(peak(render(C4, 0.1f)) > 0.01f);
	}

	void noteLengthIsUpToEachSample()
	{
		QVERIFY(dropSample("crash01.ogg", C4));
		QVERIFY(dropSample("crash01.ogg", C4 + 12));
		auto sampler = edit(C4);
		QVERIFY(sampler);
		setting(sampler, "One-shot")->setValue(0);
		// A long one-shot sample in the kit doesn't make this one ring
		const double gated = lengthOfShortNote(C4);
		const double ringing = lengthOfShortNote(C4 + 12);
		QVERIFY2(gated < 0.05 && ringing > 0.3, qPrintable(QString("%1, %2").arg(gated).arg(ringing)));
	}

	void slicesGoOnKeys()
	{
		QVERIFY(m_gopher->loadSampleBuffer(fourHits(), "loop"));
		QVERIFY(dropSample("kick01.ogg", 60));
		auto sampler = edit(48);
		QVERIFY(sampler);
		setting(sampler, "Playback mode")->setValue(1);
		QApplication::processEvents();
		QCOMPARE(dynamic_cast<SamplerInterface*>(sampler)->sliceCount(), 4);
		QCOMPARE(pads(), (QStringList{"48:48-51:loop", "60:60-60:kick01"}));
		snapshot("slices");
		for (int i = 0; i < 4; ++i)
		{
			const int count = crossings(render(48 + i, 0.1f));
			QVERIFY2(std::abs(count - 40 * (i + 1)) <= 3, qPrintable(QString("slice %1: %2").arg(i).arg(count)));
		}

		// They come back with the project
		auto saved = state();
		clear();
		m_gopher->restoreState(saved);
		QApplication::processEvents();
		QCOMPARE(pads(), (QStringList{"48:48-51:loop", "60:60-60:kick01"}));
		QVERIFY(std::abs(crossings(render(50, 0.1f)) - 120) <= 3);

		sampler = edit(48);
		QVERIFY(sampler);
		setting(sampler, "Playback mode")->setValue(0);
		QCOMPARE(pads(), (QStringList{"48:48-48:loop", "60:60-60:kick01"}));
	}

	void kitsOfTheFirstVersion()
	{
		QDomDocument doc;
		QVERIFY(doc.setContent(QString("<gopher version='1' oneshot='0'><gophersample src='%1' name='kick01'/>"
			"<gopherpad pad='0' sample='0' key='60' low='60' high='60' vol='50' pan='0' tune='2.5'/></gopher>").arg(sample("kick01.ogg"))));
		m_gopher->restoreState(doc.documentElement());
		QCOMPARE(pads(), QStringList{"60:60-60:kick01"});
		auto sampler = dynamic_cast<SamplerInterface*>(edit(C4));
		QVERIFY(sampler);
		QCOMPARE(sampler->ampModel().value(), 50.f);
		QCOMPARE(sampler->transposeModel().value() + sampler->tuneModel().value() / 100.f, 2.5f);
		QVERIFY(!sampler->oneShotModel().value());
	}

	void undo()
	{
		QVERIFY(dropSample("kick01.ogg", C4));
		QVERIFY(dropSample("snare01.ogg", C4 + 2));
		const auto before = pads();
		QVERIFY(dropSample("clap01.ogg", C4));
		const auto after = pads();
		Engine::projectJournal()->undo();
		QCOMPARE(pads(), before);
		Engine::projectJournal()->redo();
		QCOMPARE(pads(), after);
		QVERIFY(chooseFromMenu(C4 + 2, "Take off the keyboard"));
		QMimeData folder;
		folder.setUrls({QUrl::fromLocalFile(m_dir.path())});
		QVERIFY(dropOn(m_stage, &folder, whiteKey(C4)));
		const auto shown = state().attribute("folder");
		Engine::projectJournal()->undo();
		QCOMPARE(pads(), after);
		QCOMPARE(state().attribute("folder"), shown);
	}

	void saveAndLoad()
	{
		QVERIFY(dropSample("kick01.ogg", C4));
		auto tone = std::vector<SampleFrame>(1000, SampleFrame(0.25f));
		QVERIFY(m_gopher->loadSampleBuffer(std::make_shared<SampleBuffer>(std::move(tone), 22050), "in memory"));
		auto saved = state();
		saved.elementsByTagName("audiofileprocessor").at(0).toElement().setAttribute("amp", 50);
		const auto expected = pads();
		const float loud = peak(render(C4, 0.2f));

		clear();
		QVERIFY(pads().isEmpty());
		m_gopher->restoreState(saved);
		QCOMPARE(pads(), expected);
		QVERIFY(std::abs(peak(render(C4, 0.2f)) - loud / 2) < loud * 0.02f);
		QVERIFY(peak(render(48, 0.02f)) > 0.2f);

		// A missing file keeps its place
		saved.elementsByTagName("gophersample").at(0).toElement().setAttribute("src", "/nowhere/kick.wav");
		clear();
		m_gopher->restoreState(saved);
		QCOMPARE(pads(), expected);
		QCOMPARE(state().elementsByTagName("gophersample").at(0).toElement().attribute("src"), QString("/nowhere/kick.wav"));
		QCOMPARE(peak(render(C4, 0.05f)), 0.f);
		snapshot("missing");
	}

	void damagedStateIsSurvived()
	{
		QDomDocument doc;
		QVERIFY(doc.setContent(QString("<gopher oneshot='1'><gophersample src='%1' name='a'/>"
			"<gopherpad pad='0' sample='0' key='500' low='0' high='9'/><gopherpad pad='-3' sample='0' key='5' low='5' high='5'/>"
			"<gopherpad pad='1' sample='7' key='6' low='6' high='6'/><gopherpad pad='2' sample='0' key='10' low='-40' high='900'/>"
			"<gopherpad pad='2' sample='0' key='11' low='11' high='11'/></gopher>").arg(sample("kick01.ogg"))));
		m_gopher->restoreState(doc.documentElement());
		QCOMPARE(pads(), QStringList{"10:0-127:a"});
		render(127, 0.1f);
	}

	void projectKnowsItsFiles()
	{
		QVERIFY(dropSample("kick01.ogg", C4));
		DataFile project(DataFile::Type::SongProject);
		m_gopher->saveState(project, project.content());
		QCOMPARE(ProjectResources::scan(project, QString()).files.size(), std::size_t{1});
		QVERIFY(project.writeFile(m_dir.filePath("bundle.mmp"), true));
		QVERIFY(QFileInfo::exists(m_dir.filePath("bundle/resources/kick01.ogg")));
	}

	void fullKit()
	{
		// A chromatic kit: cards must not cover each other
		const QStringList names{"kick01", "kick02", "snare01", "snare02", "clap01", "hihat_closed01", "hihat_opened01",
			"crash01", "ride01", "shaker01", "rim01", "kick_hardcore01", "bassdrum01"};
		for (const auto& name : names)
		{
			if (QFileInfo::exists(sample(name + ".ogg"))) { m_gopher->loadFile(sample(name + ".ogg")); }
		}
		QVERIFY(pads().size() >= 8);
		send(QEvent::MouseButtonPress, whiteKey(50), Qt::LeftButton);
		QTest::qWait(500);
		snapshot("kit");
		send(QEvent::MouseButtonRelease, whiteKey(50), Qt::NoButton);
		m_window->parentWidget()->resize(900, 620);
		QApplication::processEvents();
		snapshot("kit_large");
	}

	void settingsStayUndoableAfterUndoingTheKit()
	{
		QVERIFY(dropSample("kick01.ogg", C4));
		auto sampler = edit(C4);
		QVERIFY(sampler);
		auto fade = setting(sampler, "Fade in");
		auto amp = setting(sampler, "Amplify");
		QVERIFY(fade && amp);
		amp->setValue(50);
		fade->setValue(100);
		QVERIFY(dropSample("snare01.ogg", C4 + 12));
		Engine::projectJournal()->undo();
		QCOMPARE(pads().size(), 1);
		QCOMPARE(fade->value<float>(), 100.f);
		Engine::projectJournal()->undo();
		QCOMPARE(fade->value<float>(), 0.f);
		Engine::projectJournal()->undo();
		QCOMPARE(amp->value<float>(), 100.f);
		Engine::projectJournal()->redo();
		Engine::projectJournal()->redo();
		QCOMPARE(fade->value<float>(), 100.f);
	}

	void openingAnotherFileCanBeUndone()
	{
		QVERIFY(dropSample("kick01.ogg", C4));
		auto sampler = edit(C4);
		QVERIFY(sampler);
		sampler->loadFile(sample("snare01.ogg"));
		QCOMPARE(pads(), QStringList{"60:60-60:snare01"});
		Engine::projectJournal()->undo();
		QCOMPARE(pads(), QStringList{"60:60-60:kick01"});
		QCOMPARE(sampler->displayName(), QString("kick01"));
	}

	void slicesMoveWithTheirSample()
	{
		QVERIFY(m_gopher->loadSampleBuffer(fourHits(), "loop"));
		QVERIFY(dropSample("kick01.ogg", 60));
		auto sampler = edit(48);
		QVERIFY(sampler);
		setting(sampler, "Playback mode")->setValue(1);
		QTest::keyClick(m_stage, Qt::Key_Escape);
		QApplication::processEvents();
		QCOMPARE(pads(), (QStringList{"48:48-51:loop", "60:60-60:kick01"}));
		drag(lowestCard(48), whiteKey(60));
		QCOMPARE(pads(), (QStringList{"48:48-48:kick01", "60:60-63:loop"}));
		drag(lowestCard(60), whiteKey(45));
		// Only three keys are free here, but all come back where there is room
		QCOMPARE(pads(), (QStringList{"45:45-47:loop", "48:48-48:kick01"}));
		drag(lowestCard(45), whiteKey(64));
		QCOMPARE(pads(), (QStringList{"48:48-48:kick01", "64:64-67:loop"}));
	}

	void undoStepsDontCopyAudio()
	{
		std::weak_ptr<const SampleBuffer> audio;
		{
			auto buffer = fourHits();
			audio = buffer;
			QVERIFY(m_gopher->loadSampleBuffer(std::move(buffer), "recorded"));
		}
		DataFile checkpoint(DataFile::Type::JournalData);
		m_gopher->saveState(checkpoint, checkpoint.content());
		QVERIFY(checkpoint.toString().size() < 20000);
		// Whatever else contains this instrument has to be complete, like projects and undoing the removal of a track
		QVERIFY(!state().elementsByTagName("gophersample").at(0).toElement().attribute("sampledata").isEmpty());

		const float loud = peak(render(48, 0.1f));
		QVERIFY(loud > 0.1f);
		QVERIFY(chooseFromMenu(48, "Take off the keyboard"));
		QVERIFY(pads().isEmpty());
		Engine::projectJournal()->undo();
		QCOMPARE(pads(), QStringList{"48:48-48:recorded"});
		QCOMPARE(peak(render(48, 0.1f)), loud);
	}

	void unusedAudioIsReleased()
	{
		const auto file = sample("crash01.ogg");
		m_gopher->loadFile(file);
		auto sampler = dynamic_cast<SamplerInterface*>(edit(48));
		QVERIFY(sampler);
		const std::weak_ptr<const SampleBuffer> audio = sampler->sourceBuffer();
		QVERIFY(!audio.expired());
		clear();
		QVERIFY(audio.expired());
	}

	void keysAndClicksWithoutSideEffects()
	{
		QVERIFY(dropSample("kick01.ogg", C4));
		QVERIFY(edit(C4));
		// Meant for something in the editor
		QTest::keyClick(m_stage, Qt::Key_Delete);
		QCOMPARE(pads().size(), 1);
		QTest::keyClick(m_stage, Qt::Key_Escape);
		QApplication::processEvents();

		// Just clicking the end of a bar is nothing to undo
		const QPoint end(whiteX(C4) + 7, m_stage->height() - GroundY);
		send(QEvent::MouseButtonPress, end, Qt::LeftButton);
		send(QEvent::MouseButtonRelease, end, Qt::NoButton);
		Engine::projectJournal()->undo();
		QVERIFY(pads().isEmpty());
	}

	void zReplacingTheInstrumentWhileEditing()
	{
		QVERIFY(dropSample("kick01.ogg", C4));
		QVERIFY(edit(C4));
		m_gopher = m_track->loadInstrument("audiofileprocessor");
		QApplication::processEvents();
		QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
		QTest::qWait(100);
		QCOMPARE(m_gopher->nodeName(), QString("audiofileprocessor"));
	}
};

QTEST_MAIN(GopherTest)
#include "GopherTest.moc"
