/*
 * MidiClip.cpp - implementation of class MidiClip, which holds notes
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2005-2007 Danny McRae <khjklujn/at/yahoo.com>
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

#include "MidiClip.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <QDomElement>
#include <QPointer>
#include <QSet>
#include <QUuid>

#include "AudioEngine.h"
#include "GuiApplication.h"
#include "InstrumentTrack.h"
#include "MidiClipView.h"
#include "PatternStore.h"
#include "PianoRoll.h"
#include "ProjectJournal.h"



namespace lmms
{

namespace
{

// These are never destroyed, as clips may outlive other static objects

//! Clips on tracks by MidiClip::m_instanceSourceId
QHash<quint64, MidiClip*>& clipsById()
{
	static auto clips = new QHash<quint64, MidiClip*>;
	return *clips;
}

//! Distinguishes the source IDs of this process from those of other LMMS instances
const QString& processId()
{
	static const auto id = new QString(QUuid::createUuid().toString(QUuid::WithoutBraces));
	return *id;
}

quint64 nextSourceId()
{
	static quint64 lastId = 0;
	return ++lastId;
}

//! 0 -> A, 25 -> Z, 26 -> AA, 27 -> AB, ...
QString labelForIndex(int index)
{
	QString label;
	for (++index; index > 0; index = (index - 1) / 26)
	{
		label.prepend(QChar('A' + (index - 1) % 26));
	}
	return label;
}

//! Maps saved instance and family IDs to those of the duplicates while a DuplicationScope is alive
QHash<QString, QString>* s_duplicatedIds = nullptr;

} // namespace


MidiClip::Content::~Content()
{
	for (Note* note : notes) { delete note; }
}


class MidiClip::ContentLock
{
public:
	explicit ContentLock(const Content& content)
	{
		for (const MidiClip* clip : content.clips) { m_tracks.push_back(clip->instrumentTrack()); }
		// The tracks' locks are not recursive, and a fixed order rules out deadlocks
		std::sort(m_tracks.begin(), m_tracks.end(), std::less<Track*>());
		m_tracks.erase(std::unique(m_tracks.begin(), m_tracks.end()), m_tracks.end());
		for (Track* track : m_tracks) { track->lock(); }
	}
	~ContentLock()
	{
		for (Track* track : m_tracks) { track->unlock(); }
	}
	ContentLock(const ContentLock&) = delete;
	ContentLock& operator=(const ContentLock&) = delete;

private:
	std::vector<Track*> m_tracks;
};


MidiClip::MidiClip( InstrumentTrack * _instrument_track ) :
	Clip( _instrument_track ),
	m_instrumentTrack( _instrument_track ),
	m_content(std::make_shared<Content>()),
	m_instanceSourceId(nextSourceId())
{
	m_content->steps = TimePos::stepsPerBar();
	if (_instrument_track->trackContainer()	== Engine::patternStore())
	{
		resizeToFirstTrack();
	}
	init();
}




MidiClip::MidiClip( const MidiClip& other ) :
	Clip(other),
	m_instrumentTrack( other.m_instrumentTrack ),
	m_content(copyContent(*other.m_content)),
	m_instanceSourceId(nextSourceId())
{
	init();
}


MidiClip* MidiClip::clone()
{
	// The base constructor already adds the copy to the track, so keep the audio thread out until it is complete
	const auto guard = Engine::audioEngine()->requestChangesGuard();
	return new MidiClip(*this);
}




MidiClip::~MidiClip()
{
	emit destroyedMidiClip( this );

	clipsById().remove(m_instanceSourceId);
	// The track may be locked here, so this must not lock it. Callers make sure that the clip is not playing.
	auto& clips = m_content->clips;
	clips.erase(std::remove(clips.begin(), clips.end(), this), clips.end());
}




std::shared_ptr<MidiClip::Content> MidiClip::copyContent(const Content& other)
{
	auto content = std::make_shared<Content>();
	content->notes.reserve(other.notes.size());
	for (const Note* note : other.notes) { content->notes.push_back(note->clone()); }
	content->steps = other.steps;
	content->type = other.type;
	return content;
}




void MidiClip::setContent(std::shared_ptr<Content> content)
{
	if (content == m_content) { return; }

	// Keep the old notes alive until everybody has let go of them
	const auto oldContent = m_content;
	auto& oldClips = oldContent->clips;
	oldClips.erase(std::remove(oldClips.begin(), oldClips.end(), this), oldClips.end());

	instrumentTrack()->lock();
	m_content = std::move(content);
	instrumentTrack()->unlock();
	m_content->clips.push_back(this);

	// The other clips of both families still have the notes they had
	emit notesReset();
}




template<typename F>
void MidiClip::forEachInstance(F f)
{
	// The callback may lead to clips being deleted
	const auto content = m_content;
	std::vector<QPointer<MidiClip>> clips(content->clips.begin(), content->clips.end());
	for (const auto& clip : clips)
	{
		if (clip) { f(clip.data()); }
	}
}




void MidiClip::relayDataChanged()
{
	const auto content = m_content;
	// The other clips' signals end up here as well
	if (content->clips.size() < 2 || content->relaying) { return; }

	content->relaying = true;
	forEachInstance([this](MidiClip* clip)
	{
		if (clip == this) { return; }
		emit clip->dataChanged();
		clip->updatePatternTrack();
	});
	content->relaying = false;
}




void MidiClip::notifyNotesReset()
{
	forEachInstance([](MidiClip* clip) { emit clip->notesReset(); });
}




MidiClip::Content* MidiClip::findContent(const QString& id)
{
	if (id.isEmpty()) { return nullptr; }
	for (const MidiClip* clip : std::as_const(clipsById()))
	{
		if (clip->m_content->id == id) { return clip->m_content.get(); }
	}
	return nullptr;
}




std::shared_ptr<MidiClip::Family> MidiClip::findFamily(const QString& id)
{
	if (id.isEmpty()) { return nullptr; }
	for (const MidiClip* clip : std::as_const(clipsById()))
	{
		if (clip->isInstance() && clip->m_content->family->id == id) { return clip->m_content->family; }
	}
	return nullptr;
}




std::vector<MidiClip::InstanceFamily> MidiClip::instanceFamilies()
{
	// Families are found through their clips, so there is nothing to clean up when the last clip is gone
	std::unordered_map<const Family*, std::unordered_map<const Content*, const MidiClip*>> firstClips;
	for (const MidiClip* clip : std::as_const(clipsById()))
	{
		if (!clip->isInstance()) { continue; }
		const MidiClip*& first = firstClips[clip->m_content->family.get()][clip->m_content.get()];
		if (!first || clip->startPosition() < first->startPosition()
			|| (clip->startPosition() == first->startPosition() && clip->m_instanceSourceId < first->m_instanceSourceId))
		{
			first = clip;
		}
	}

	std::vector<InstanceFamily> families;
	for (const auto& [family, contents] : firstClips)
	{
		InstanceFamily result{family->label, 0, {}};
		for (const auto& [content, first] : contents)
		{
			const int count = static_cast<int>(content->clips.size());
			result.clipCount += count;
			result.parts.push_back({content->id, count, first});
		}
		std::sort(result.parts.begin(), result.parts.end(), [](const InstancePart& a, const InstancePart& b)
		{
			const int posA = a.firstClip->startPosition(), posB = b.firstClip->startPosition();
			return posA != posB ? posA < posB : a.firstClip->m_instanceSourceId < b.firstClip->m_instanceSourceId;
		});
		families.push_back(std::move(result));
	}
	std::sort(families.begin(), families.end(), [](const InstanceFamily& a, const InstanceFamily& b)
	{
		return a.label.size() != b.label.size() ? a.label.size() < b.label.size() : a.label < b.label;
	});
	return families;
}




QString MidiClip::freeLabel(const QString& wanted, const Family* self)
{
	QSet<QString> used;
	for (const MidiClip* clip : std::as_const(clipsById()))
	{
		const Family* family = clip->m_content->family.get();
		if (family && family != self) { used.insert(family->label); }
	}
	if (!wanted.isEmpty() && !used.contains(wanted)) { return wanted; }

	int index = 0;
	while (used.contains(labelForIndex(index))) { ++index; }
	return labelForIndex(index);
}




void MidiClip::setFamilyLabel(const std::shared_ptr<Family>& family, const QString& label)
{
	if (family->label == label) { return; }
	family->label = label;

	// One clip of each part is enough, as it notifies its instances
	std::unordered_set<const Content*> seen;
	std::vector<QPointer<MidiClip>> clips;
	for (MidiClip* clip : std::as_const(clipsById()))
	{
		if (clip->m_content->family == family && seen.insert(clip->m_content.get()).second) { clips.emplace_back(clip); }
	}
	for (const auto& clip : clips)
	{
		if (clip) { emit clip->dataChanged(); }
	}
}




void MidiClip::startInstances(const QString& id, const QString& familyId, const QString& label)
{
	auto family = findFamily(familyId);
	if (!family)
	{
		family = std::make_shared<Family>();
		family->id = familyId.isEmpty() ? QUuid::createUuid().toString(QUuid::WithoutBraces) : familyId;
		family->label = freeLabel(label, nullptr);
	}
	m_content->id = id.isEmpty() || findContent(id) ? QUuid::createUuid().toString(QUuid::WithoutBraces) : id;
	m_content->family = std::move(family);
	emit dataChanged();
}




void MidiClip::makeInstanceOf(MidiClip* source)
{
	if (source == this) { return; }
	if (!source->isInstance()) { source->startInstances({}, {}, {}); }
	joinInstances(source->instanceId());
}




bool MidiClip::joinInstances(const QString& id)
{
	const Content* content = findContent(id);
	if (!content) { return false; }
	if (content == m_content.get()) { return true; }

	setContent(content->clips.front()->m_content);
	updateOwnLength();
	emit dataChanged();
	return true;
}




void MidiClip::startNewFamily(const std::vector<MidiClip*>& clips)
{
	// Choose the label before any clip leaves its family. Otherwise it could be one that just became free,
	// and undoing could not give it back to the old family.
	const QString label = freeLabel({}, nullptr);
	const QString familyId = QUuid::createUuid().toString(QUuid::WithoutBraces);

	std::vector<std::pair<std::shared_ptr<Content>, MidiClip*>> moved;
	for (MidiClip* clip : clips)
	{
		const auto oldContent = clip->m_content;
		const auto linked = std::find_if(moved.begin(), moved.end(),
			[&oldContent](const auto& entry) { return entry.first == oldContent; });
		if (linked != moved.end())
		{
			clip->joinInstances(linked->second->instanceId());
			continue;
		}
		clip->makeUnique();
		clip->startInstances({}, familyId, label);
		moved.emplace_back(oldContent, clip);
	}
}




void MidiClip::makeUnique()
{
	if (!isInstance()) { return; }
	setContent(copyContent(*m_content));
	emit dataChanged();
}




bool MidiClip::setInstanceLabel(const QString& label)
{
	const QString wanted = label.trimmed();
	if (!isInstance() || wanted.isEmpty() || freeLabel(wanted, m_content->family.get()) != wanted) { return false; }
	setFamilyLabel(m_content->family, wanted);
	return true;
}




void MidiClip::saveInstanceSource(QDomElement& element, const QString& newFamilyId) const
{
	element.setAttribute("instanceprocess", processId());
	element.setAttribute("instancesource", QString::number(m_instanceSourceId));
	element.setAttribute("instancenewfamily", newFamilyId);
	// If the source is gone when pasting, the pasted clips use these, so that they get linked to each other even
	// if they are pasted one by one
	element.setAttribute("instanceid",
		isInstance() ? instanceId() : QUuid::createUuid().toString(QUuid::WithoutBraces));
	element.setAttribute("instancefamily", isInstance() ? m_content->family->id : newFamilyId);
}




MidiClip* MidiClip::findInstanceSource(const QDomElement& element)
{
	if (element.attribute("instanceprocess") != processId()) { return nullptr; }
	return clipsById().value(element.attribute("instancesource").toULongLong(), nullptr);
}




void MidiClip::makeInstanceOfCopied(const QDomElement& element)
{
	if (auto source = findInstanceSource(element))
	{
		if (source == this) { return; }
		// Clips that were copied together end up in the same family
		if (!source->isInstance()) { source->startInstances({}, element.attribute("instancenewfamily"), {}); }
		makeInstanceOf(source);
	}
	else if (const QString id = element.attribute("instanceid"); !joinInstances(id) && !isInstance())
	{
		startInstances(id, element.attribute("instancefamily"), {});
	}
}




MidiClip::DuplicationScope::DuplicationScope() :
	m_outermost(s_duplicatedIds == nullptr)
{
	if (m_outermost) { s_duplicatedIds = new QHash<QString, QString>; }
}


MidiClip::DuplicationScope::~DuplicationScope()
{
	if (!m_outermost) { return; }
	const auto ids = *s_duplicatedIds;
	delete s_duplicatedIds;
	s_duplicatedIds = nullptr;

	// A duplicate with nothing to be linked to is an ordinary clip
	for (const QString& id : ids)
	{
		if (const Content* content = findContent(id); content && content->clips.size() == 1)
		{
			content->clips.front()->makeUnique();
		}
	}
}




void MidiClip::removedFromTrack()
{
	// The clip may stay around until the event loop deletes it, but must not keep its family alive
	clipsById().remove(m_instanceSourceId);
	if (isInstance()) { setContent(copyContent(*m_content)); }
}




void MidiClip::resizeToFirstTrack()
{
	// Resize this track to be the same as existing tracks in the pattern
	const TrackContainer::TrackList & tracks =
		m_instrumentTrack->trackContainer()->tracks();
	for (const auto& track : tracks)
	{
		if (track->type() == Track::Type::Instrument)
		{
			if (track != m_instrumentTrack)
			{
				const auto& instrumentTrackClips = m_instrumentTrack->getClips();
				const auto currentClipIt = std::find(instrumentTrackClips.begin(), instrumentTrackClips.end(), this);
				unsigned int currentClip = currentClipIt != instrumentTrackClips.end() ?
					std::distance(instrumentTrackClips.begin(), currentClipIt) : -1;
				m_content->steps = static_cast<MidiClip*>(track->getClip(currentClip))->steps();
			}
			break;
		}
	}
}




void MidiClip::init()
{
	m_content->clips.push_back(this);
	clipsById().insert(m_instanceSourceId, this);
	connect(this, &Model::dataChanged, this, &MidiClip::relayDataChanged);
	connect(Engine::getSong(), &Song::timeSignatureChanged, this, &MidiClip::changeTimeSignature);
	if (getTrack()->trackContainer() != Engine::patternStore())
	{
		saveJournallingState(false);
		updateLength();
		restoreJournallingState();
	}
}




void MidiClip::updateLength()
{
	forEachInstance([](MidiClip* clip) { clip->updateOwnLength(); });
}




void MidiClip::updateOwnLength()
{
	// If the clip hasn't already been manually resized, automatically resize it.
	if (getAutoResize())
	{
		if (m_instrumentTrack->trackContainer()->type() == TrackContainer::Type::Pattern)
		{
			changeLength(beatClipLength());
			updatePatternTrack();
			return;
		}
		tick_t max_length = TimePos::ticksPerBar();

		for (const auto& note : m_content->notes)
		{
			if (note->length() > 0)
			{
				max_length = std::max<tick_t>(max_length, note->endPos());
			}
		}
		changeLength( TimePos( max_length ).nextFullBar() *
							TimePos::ticksPerBar() );
		setStartTimeOffset(TimePos(0));
		updatePatternTrack();
	}
}




TimePos MidiClip::beatClipLength() const
{
	tick_t max_length = TimePos::ticksPerBar();

	for (const auto& note : m_content->notes)
	{
		if (note->type() == Note::Type::Step)
		{
			max_length = std::max<tick_t>(max_length, note->pos() + 1);
		}
	}

	if (m_content->steps != TimePos::stepsPerBar())
	{
		max_length = m_content->steps * TimePos::ticksPerBar() / TimePos::stepsPerBar();
	}

	return TimePos{max_length}.nextFullBar() * TimePos::ticksPerBar();
}




Note * MidiClip::addNote( const Note & _new_note, const bool _quant_pos )
{
	auto new_note = _new_note.clone();
	if (_quant_pos && gui::getGUI() && gui::getGUI()->pianoRoll())
	{
		new_note->quantizePos(gui::getGUI()->pianoRoll()->quantization());
	}

	{
		ContentLock lock(*m_content);
		m_content->notes.insert(std::upper_bound(m_content->notes.begin(), m_content->notes.end(), new_note, Note::lessThan), new_note);
	}

	checkType();
	updateLength();

	emit dataChanged();

	return new_note;
}




NoteVector::const_iterator MidiClip::removeNote(NoteVector::const_iterator it)
{
	NoteVector::const_iterator new_it;
	{
		ContentLock lock(*m_content);
		delete *it;
		new_it = m_content->notes.erase(it);
	}

	checkType();
	updateLength();

	emit dataChanged();
	return new_it;
}

NoteVector::const_iterator MidiClip::removeNote(Note* note)
{
	NoteVector::iterator it;
	{
		ContentLock lock(*m_content);
		it = std::find(m_content->notes.begin(), m_content->notes.end(), note);
		if (it != m_content->notes.end())
		{
			delete *it;
			it = m_content->notes.erase(it);
		}
	}

	checkType();
	updateLength();

	emit dataChanged();
	return it;
}


NoteVector MidiClip::replaceNotes(const NoteVector& toRemove, const std::vector<Note>& toAdd)
{
	NoteVector added;
	added.reserve(toAdd.size());
	for (const Note& note : toAdd)
	{
		added.push_back(note.clone());
	}

	std::unordered_set<const Note*> removeSet(toRemove.begin(), toRemove.end());
	NoteVector deleted;
	deleted.reserve(toRemove.size());

	{
		ContentLock lock(*m_content);

		auto writeIt = m_content->notes.begin();
		for (Note* note : m_content->notes)
		{
			if (removeSet.contains(note))
			{
				deleted.push_back(note);
			}
			else
			{
				*writeIt++ = note;
			}
		}
		m_content->notes.erase(writeIt, m_content->notes.end());
		m_content->notes.insert(m_content->notes.end(), added.begin(), added.end());
		std::sort(m_content->notes.begin(), m_content->notes.end(), Note::lessThan);
	}

	for (Note* note : deleted)
	{
		delete note;
	}

	checkType();
	updateLength();
	emit dataChanged();

	return added;
}


std::vector<Note> MidiClip::buildChoppedNotes(const std::vector<Note>& originals, double division, int gatePercent)
{
	const double clampedDivision = std::clamp(division, 1.0, static_cast<double>(DefaultTicksPerBar));
	const int clampedGate = std::clamp(gatePercent, 1, 100);

	std::vector<Note> result;
	result.reserve(originals.size());
	for (const Note& orig : originals)
	{
		const tick_t origStart = orig.pos();
		const tick_t origLen = orig.length();
		if (origLen <= 0)
		{
			result.push_back(orig);
			continue;
		}
		const tick_t origEnd = origStart + origLen;
		for (int k = 0; ; ++k)
		{
			const auto offset = static_cast<tick_t>(
				std::llround((static_cast<double>(k) * DefaultTicksPerBar) / clampedDivision));
			const tick_t sliceStart = origStart + offset;
			if (sliceStart >= origEnd) { break; }

			const auto nextOffset = static_cast<tick_t>(
				std::llround((static_cast<double>(k + 1) * DefaultTicksPerBar) / clampedDivision));
			const tick_t sliceEnd = std::min(origEnd, origStart + nextOffset);
			const tick_t rawLen = sliceEnd - sliceStart;
			if (rawLen <= 0) { continue; }

			const tick_t gatedLen = (clampedGate == 100)
				? rawLen
				: std::max<tick_t>(1, static_cast<tick_t>(std::llround(rawLen * clampedGate / 100.0)));

			Note slice(orig);
			slice.setPos(TimePos(sliceStart));
			slice.setLength(TimePos(gatedLen));
			result.push_back(std::move(slice));
		}
	}
	return result;
}


// Returns a pointer to the note at specified step, or nullptr if note doesn't exist
Note * MidiClip::noteAtStep(int step)
{
	for (const auto& note : m_content->notes)
	{
		if (note->pos() == TimePos::stepPosition(step)
			&& note->type() == Note::Type::Step)
		{
			return note;
		}
	}
	return nullptr;
}



void MidiClip::rearrangeAllNotes()
{
	ContentLock lock(*m_content);
	// sort notes by start time
	std::sort(m_content->notes.begin(), m_content->notes.end(), Note::lessThan);
}



void MidiClip::clearNotes()
{
	NoteVector oldNotes;
	{
		ContentLock lock(*m_content);
		oldNotes.swap(m_content->notes);
	}

	notifyNotesReset();

	for (Note* note : oldNotes)
	{
		delete note;
	}

	checkType();
	updateLength();
	emit dataChanged();
}




Note * MidiClip::addStepNote( int step )
{
	Note stepNote = Note(TimePos(DefaultTicksPerBar / 16), TimePos::stepPosition(step));
	stepNote.setType(Note::Type::Step);

	return addNote(stepNote, false);
}




void MidiClip::setStep( int step, bool enabled )
{
	if( enabled )
	{
		if ( !noteAtStep( step ) )
		{
			addStepNote( step );
		}
		return;
	}

	while( Note * note = noteAtStep( step ) )
	{
		removeNote( note );
	}
}



void MidiClip::reverseNotes(const NoteVector& notes)
{
	if (notes.empty()) { return; }

	addJournalCheckPoint();

	// Find the very first start position and the very last end position of all the notes.
	TimePos firstPos = (*std::min_element(notes.begin(), notes.end(), [](const Note* n1, const Note* n2){ return Note::lessThan(n1, n2); }))->pos();
	TimePos lastPos = (*std::max_element(notes.begin(), notes.end(), [](const Note* n1, const Note* n2){ return n1->endPos() < n2->endPos(); }))->endPos();

	for (auto note : notes)
	{
		TimePos newStart = lastPos - (note->pos() - firstPos) - note->length();
		note->setPos(newStart);
	}

	rearrangeAllNotes();
	emit dataChanged();
}



void MidiClip::splitNotes(const NoteVector& notes, TimePos pos)
{
	if (notes.empty()) { return; }

	addJournalCheckPoint();

	for (const auto& note : notes)
	{
		int leftLength = pos.getTicks() - note->pos();
		int rightLength = note->length() - leftLength;

		// Split out of bounds
		if (leftLength <= 0 || rightLength <= 0)
		{
			continue;
		}

		// Reduce note length
		note->setLength(leftLength);

		// Add new note with the remaining length
		Note newNote = Note(*note);
		newNote.setLength(rightLength);
		newNote.setPos(note->pos() + leftLength);

		addNote(newNote, false);
	}
}

void MidiClip::splitNotesAlongLine(const NoteVector notes, TimePos pos1, int key1, TimePos pos2, int key2, bool deleteShortEnds)
{
	if (notes.empty()) { return; }

	// Don't split if the line is horitzontal
	if (key1 == key2) { return; }

	addJournalCheckPoint();

	const auto slope = 1.f * (pos2 - pos1) / (key2 - key1);
	const auto& [minKey, maxKey] = std::minmax(key1, key2);

	for (const auto& note : notes)
	{
		// Skip if the key is <= to minKey, since the line is drawn from the top of minKey to the top of maxKey, but only passes through maxKey - minKey - 1 total keys.
		if (note->key() <= minKey || note->key() > maxKey) { continue; }

		// Subtracting 0.5 to get the line's intercept at the "center" of the key, not the top.
		const TimePos keyIntercept = slope * (note->key() - 0.5 - key1) + pos1;
		if (note->pos() < keyIntercept && note->endPos() > keyIntercept)
		{
			auto newNote1 = Note{*note};
			newNote1.setLength(keyIntercept - note->pos());

			auto newNote2 = Note{*note};
			newNote2.setPos(keyIntercept);
			newNote2.setLength(note->endPos() - keyIntercept);

			if (deleteShortEnds)
			{
				addNote(newNote1.length() >= newNote2.length() ? newNote1 : newNote2, false);
			}
			else
			{
				addNote(newNote1, false);
				addNote(newNote2, false);
			}

			removeNote(note);
		}
	}
}



void MidiClip::setType( Type _new_clip_type )
{
	if( _new_clip_type == Type::BeatClip ||
				_new_clip_type == Type::MelodyClip )
	{
		m_content->type = _new_clip_type;
	}
}




void MidiClip::checkType()
{
	// If all notes are StepNotes, we have a BeatClip
	const auto beatClip = std::all_of(m_content->notes.begin(), m_content->notes.end(), [](auto note) { return note->type() == Note::Type::Step; });

	setType(beatClip ? Type::BeatClip : Type::MelodyClip);
}


void MidiClip::exportToXML(QDomDocument& doc, QDomElement& midiClipElement, bool onlySelectedNotes)
{
	midiClipElement.setAttribute("type", static_cast<int>(m_content->type));
	midiClipElement.setAttribute("name", name());
	midiClipElement.setAttribute("autoresize", QString::number(getAutoResize()));
	midiClipElement.setAttribute("off", startTimeOffset());
	
	if (const auto& c = color())
	{
		midiClipElement.setAttribute("color", c->name());
	}
	// as the target of copied/dragged MIDI clip is always an existing
	// MIDI clip, we must not store actual position, instead we store -1
	// which tells loadSettings() not to mess around with position
	if (midiClipElement.parentNode().nodeName() == "clipboard" ||
			midiClipElement.parentNode().nodeName() == "dnddata")
	{
		midiClipElement.setAttribute("pos", -1);
	}
	else
	{
		midiClipElement.setAttribute("pos", startPosition());
	}
	midiClipElement.setAttribute("muted", isMuted());
	midiClipElement.setAttribute("steps", m_content->steps);
	midiClipElement.setAttribute("len", length());

	// now save settings of all notes
	for (auto& note : m_content->notes)
	{
		if (!onlySelectedNotes || note->selected())
		{
			note->saveState(doc, midiClipElement);
		}
	}
}


void MidiClip::saveSettings( QDomDocument & _doc, QDomElement & _this )
{
	exportToXML(_doc, _this);
	if (_doc.documentElement().attribute("type") == "journaldata")
	{
		// Undoing recreates the clips of a track. They must still be found as the source of copied clips.
		_this.setAttribute("instancesource", QString::number(m_instanceSourceId));
	}
	if (isInstance())
	{
		// Every instance saves the notes as well, so it can be restored on its own and older versions can read it
		_this.setAttribute("instanceid", m_content->id);
		_this.setAttribute("instancefamily", m_content->family->id);
		_this.setAttribute("instancelabel", m_content->family->label);
	}
}




bool MidiClip::restoreFamily(const QDomElement& element)
{
	const bool undoing = Engine::projectJournal()->isRestoring();
	QString id = element.attribute("instanceid");
	// At first, every family had just one part and no ID of its own
	QString familyId = element.attribute("instancefamily", id);
	if (!undoing && !Engine::getSong()->isLoadingProject() && !id.isEmpty())
	{
		// This is a copy, which must not be linked to the original or overwrite its notes
		if (s_duplicatedIds)
		{
			for (QString* savedId : {&id, &familyId})
			{
				auto& newId = (*s_duplicatedIds)[*savedId];
				if (newId.isEmpty()) { newId = QUuid::createUuid().toString(QUuid::WithoutBraces); }
				*savedId = newId;
			}
		}
		else { id.clear(); }
	}

	if (id.isEmpty())
	{
		if (isInstance()) { setContent(std::make_shared<Content>()); }
		return true;
	}

	const QString label = element.attribute("instancelabel");
	if (instanceId() != id)
	{
		if (const Content* content = findContent(id))
		{
			setContent(content->clips.front()->m_content);
			// When loading, all instances were saved with the same notes
			if (!undoing) { return false; }
		}
		else
		{
			if (isInstance()) { setContent(std::make_shared<Content>()); }
			startInstances(id, familyId, label);
		}
	}
	// Undoing a change of the notes or the label through one instance undoes it for all that share it
	if (undoing) { setFamilyLabel(m_content->family, freeLabel(label, m_content->family.get())); }
	return true;
}




void MidiClip::loadSettings( const QDomElement & _this )
{
	if (const auto id = _this.attribute("instancesource").toULongLong();
		id != 0 && Engine::projectJournal()->isRestoring() && !clipsById().contains(id))
	{
		clipsById().remove(m_instanceSourceId);
		m_instanceSourceId = id;
		clipsById().insert(id, this);
	}
	loadFromXML(_this, restoreFamily(_this));
}




void MidiClip::importFromXML(const QDomElement& midiClipElement)
{
	loadFromXML(midiClipElement, true);
}




void MidiClip::loadFromXML(const QDomElement& _this, bool withContent)
{
	setName( _this.attribute( "name" ) );

	if (_this.hasAttribute("color"))
	{
		setColor(QColor{_this.attribute("color")});
	}

	if( _this.attribute( "pos" ).toInt() >= 0 )
	{
		movePosition( _this.attribute( "pos" ).toInt() );
	}
	if (static_cast<bool>(_this.attribute("muted").toInt()) != isMuted())
	{
		toggleMute();
	}

	if (withContent)
	{
		NoteVector newNotes;
		QDomNode node = _this.firstChild();
		while( !node.isNull() )
		{
			if( node.isElement() &&
				!node.toElement().attribute( "metadata" ).toInt() )
			{
				auto n = new Note;
				n->restoreState( node.toElement() );
				newNotes.push_back( n );
			}
			node = node.nextSibling();
		}

		NoteVector oldNotes;
		{
			ContentLock lock(*m_content);
			oldNotes.swap(m_content->notes);
			m_content->notes.swap(newNotes);
		}

		notifyNotesReset();

		for (Note* note : oldNotes)
		{
			delete note;
		}

		m_content->steps = _this.attribute( "steps" ).toInt();
		if( m_content->steps == 0 )
		{
			m_content->steps = TimePos::stepsPerBar();
		}

		checkType();

		// The length of this clip is restored below
		forEachInstance([this](MidiClip* clip) { if (clip != this) { clip->updateOwnLength(); } });
	}

	int len = _this.attribute("len").toInt();
	if (len <= 0)
	{
		// TODO: Handle with an upgrade method
		updateOwnLength();
	}
	else
	{
		changeLength(len);
	}
	
	setAutoResize(_this.attribute("autoresize", "1").toInt());
	setStartTimeOffset(_this.attribute("off").toInt());

	emit dataChanged();
}




MidiClip *  MidiClip::previousMidiClip() const
{
	return adjacentMidiClipByOffset(-1);
}




MidiClip *  MidiClip::nextMidiClip() const
{
	return adjacentMidiClipByOffset(1);
}




MidiClip * MidiClip::adjacentMidiClipByOffset(int offset) const
{
	auto& clips = m_instrumentTrack->getClips();
	int clipNum = m_instrumentTrack->getClipNum(this) + offset;
	if (clipNum < 0 || static_cast<size_t>(clipNum) >= clips.size()) { return nullptr; }
	return dynamic_cast<MidiClip*>(clips[clipNum]);
}




void MidiClip::clear()
{
	addJournalCheckPoint();
	clearNotes();
}




void MidiClip::addSteps()
{
	m_content->steps += TimePos::stepsPerBar();
	updateLength();
	emit dataChanged();
}

void MidiClip::cloneSteps()
{
	int oldLength = m_content->steps;
	m_content->steps *= 2; // cloning doubles the track
	for(int i = 0; i < oldLength; ++i )
	{
		Note *toCopy = noteAtStep( i );
		if( toCopy )
		{
			setStep( oldLength + i, true );
			Note *newNote = noteAtStep( oldLength + i );
			newNote->setKey( toCopy->key() );
			newNote->setLength( toCopy->length() );
			newNote->setPanning( toCopy->getPanning() );
			newNote->setVolume( toCopy->getVolume() );
		}
	}
	updateLength();
	emit dataChanged();
}




void MidiClip::removeSteps()
{
	int n = TimePos::stepsPerBar();
	if( n < m_content->steps )
	{
		for( int i = m_content->steps - n; i < m_content->steps; ++i )
		{
			setStep( i, false );
		}
		m_content->steps -= n;
		updateLength();
		emit dataChanged();
	}
}




gui::ClipView * MidiClip::createView( gui::TrackView * _tv )
{
	return new gui::MidiClipView( this, _tv );
}




void MidiClip::updatePatternTrack()
{
	if (getTrack()->trackContainer() == Engine::patternStore())
	{
		Engine::patternStore()->updatePatternTrack(this);
	}

	if (gui::getGUI() != nullptr
		&& gui::getGUI()->pianoRollIfCreated()
		&& gui::getGUI()->pianoRollIfCreated()->currentMidiClip() == this)
	{
		gui::getGUI()->pianoRollIfCreated()->update();
	}
}




bool MidiClip::empty()
{
	for (const auto& note : m_content->notes)
	{
		if (note->length() != 0)
		{
			return false;
		}
	}
	return true;
}




void MidiClip::changeTimeSignature()
{
	TimePos last_pos = TimePos::ticksPerBar() - 1;
	for (const auto& note : m_content->notes)
	{
		if (note->length() < 0 && note->pos() > last_pos)
		{
			last_pos = note->pos() + TimePos::ticksPerBar() / TimePos::stepsPerBar();
		}
	}
	last_pos = last_pos.nextFullBar() * TimePos::ticksPerBar();
	m_content->steps = std::max<tick_t>(TimePos::stepsPerBar(),
				last_pos.getBar() * TimePos::stepsPerBar());
	updateOwnLength(); // every instance gets the signal
}


} // namespace lmms
