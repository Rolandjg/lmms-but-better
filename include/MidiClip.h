/*
 * MidiClip.h - declaration of class MidiClip, which contains all information
 *              about a clip
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef LMMS_MIDI_CLIP_H
#define LMMS_MIDI_CLIP_H

#include <memory>
#include <vector>

#include <QHash>

#include "Clip.h"
#include "Note.h"


namespace lmms
{


class InstrumentTrack;

namespace gui
{
class MidiClipView;
}


class LMMS_EXPORT MidiClip : public Clip
{
	Q_OBJECT
public:
	enum class Type
	{
		BeatClip,
		MelodyClip
	} ;

	MidiClip( InstrumentTrack* instrumentTrack );
	~MidiClip() override;

	void init();

	void updateLength() override;

	// note management
	Note * addNote( const Note & _new_note, const bool _quant_pos = true );

	NoteVector::const_iterator removeNote(NoteVector::const_iterator it);
	NoteVector::const_iterator removeNote(Note* note);

	//! Atomically replaces @p toRemove with deep copies of @p toAdd under the track lock.
	//! Returns the pointers to the newly inserted notes.
	NoteVector replaceNotes(const NoteVector& toRemove, const std::vector<Note>& toAdd);

	//! Splits @p originals into slices of length (DefaultTicksPerBar / division),
	//! scaled by @p gatePercent (1..100). Notes with length <= 0 are kept unchanged.
	static std::vector<Note> buildChoppedNotes(const std::vector<Note>& originals, double division, int gatePercent = 100);

	Note * noteAtStep( int _step );

	void rearrangeAllNotes();
	void clearNotes();

	int steps() const { return m_content->steps; }

	// Instances: linked clips share the same notes and steps. Everything else (position, length, offset, name,
	// color, mute) belongs to the single clip. Clips that were turned into instances together form a family with
	// a common label, in which every one of the original clips keeps its own notes ("part") and its own instances.
	// Parts and families live exactly as long as they have clips on tracks.

	struct InstancePart
	{
		QString id;
		int clipCount;
		const MidiClip* firstClip; //!< the first one in the song
	};

	struct InstanceFamily
	{
		QString label;
		int clipCount;
		std::vector<InstancePart> parts;
	};

	bool isInstance() const { return m_content->family != nullptr; }
	//! Identifies the notes shared by this clip and its instances. Empty if the clip is not an instance.
	const QString& instanceId() const { return m_content->id; }
	QString instanceLabel() const { return isInstance() ? m_content->family->label : QString(); }

	//! Whether editing one of the clips edits the other one. Bulk edits must skip clips sharing handled notes.
	bool sharesNotesWith(const MidiClip* other) const { return m_content == other->m_content; }

	//! All existing families, ordered A, B, ..., Z, AA, AB, ...
	static std::vector<InstanceFamily> instanceFamilies();

	//! Become an instance of @p source, which founds a new family if it is not in one yet
	void makeInstanceOf(MidiClip* source);
	//! Become an instance of the clips with this instanceId(). Returns false if there are none.
	bool joinInstances(const QString& id);
	//! Put @p clips into one new family. Each keeps its notes, and clips that were linked to each other stay linked.
	static void startNewFamily(const std::vector<MidiClip*>& clips);
	//! Leave the family, keeping an own copy of the notes
	void makeUnique();
	//! Rename the family. Returns false if the label is empty or used by another family.
	bool setInstanceLabel(const QString& label);

	//! Add what makeInstanceOfCopied() needs to clipboard or drag data of this clip
	//! @param newFamilyId Family to found for clips that are not instances yet. Clips copied together get the same.
	void saveInstanceSource(QDomElement& element, const QString& newFamilyId) const;
	//! The clip the data was copied from, or nullptr if it is gone or belongs to another process
	static MidiClip* findInstanceSource(const QDomElement& element);
	//! Link this clip, already restored from copied data, to the clip it was copied from
	void makeInstanceOfCopied(const QDomElement& element);

	//! While alive, restored clips that were instances in the saved data are linked to each other, but not to the
	//! clips they were saved from. Used to duplicate whole tracks.
	class DuplicationScope
	{
	public:
		DuplicationScope();
		~DuplicationScope();
		DuplicationScope(const DuplicationScope&) = delete;
		DuplicationScope& operator=(const DuplicationScope&) = delete;
	private:
		bool m_outermost;
	};

	inline const NoteVector & notes() const
	{
		return m_content->notes;
	}

	Note * addStepNote( int step );
	void setStep( int step, bool enabled );

	//! Horizontally flip the positions of the given notes.
	void reverseNotes(const NoteVector& notes);

	// Split the list of notes on the given position
	void splitNotes(const NoteVector& notes, TimePos pos);

	// Split the list of notes along a line
	void splitNotesAlongLine(const NoteVector notes, TimePos pos1, int key1, TimePos pos2, int key2, bool deleteShortEnds);

	// clip-type stuff
	inline Type type() const
	{
		return m_content->type;
	}


	// next/previous track based on position in the containing track
	MidiClip * previousMidiClip() const;
	MidiClip * nextMidiClip() const;

	// settings-management
	void exportToXML(QDomDocument& doc, QDomElement& midiClipElement, bool onlySelectedNotes = false);
	void saveSettings( QDomDocument & _doc, QDomElement & _parent ) override;
	void loadSettings( const QDomElement & _this ) override;
	//! Load an exported clip. Unlike loadSettings(), an instance stays in its family.
	void importFromXML(const QDomElement& midiClipElement);
	inline QString nodeName() const override
	{
		return "midiclip";
	}

	inline InstrumentTrack * instrumentTrack() const
	{
		return m_instrumentTrack;
	}

	bool empty();


	gui::ClipView * createView( gui::TrackView * _tv ) override;

	//! The copy is never an instance
	MidiClip* clone() override;


	using Model::dataChanged;

public slots:
	void addSteps();
	void cloneSteps();
	void removeSteps();
	void clear();

protected:
	MidiClip( const MidiClip& other );
	void updatePatternTrack();
	void removedFromTrack() override;

protected slots:
	void changeTimeSignature();


private:
	//! What the parts of a family have in common
	struct Family
	{
		QString id;
		QString label;
	};

	//! What linked clips have in common
	struct Content
	{
		Content() = default;
		~Content();
		Content(const Content&) = delete;
		Content& operator=(const Content&) = delete;

		NoteVector notes;
		int steps = 0;
		Type type = Type::BeatClip;

		QString id; //!< empty if the clip is not an instance
		std::shared_ptr<Family> family; //!< nullptr if the clip is not an instance
		std::vector<MidiClip*> clips; //!< the clips using this content
		bool relaying = false;
	};

	//! Locks the tracks of all clips using a content, as each of them may be playing its notes
	class ContentLock;

	static std::shared_ptr<Content> copyContent(const Content& other);
	static Content* findContent(const QString& id);
	static std::shared_ptr<Family> findFamily(const QString& id);
	//! @p wanted if it is not used by a family other than @p self, otherwise the next free label
	static QString freeLabel(const QString& wanted, const Family* self);
	static void setFamilyLabel(const std::shared_ptr<Family>& family, const QString& label);

	void setContent(std::shared_ptr<Content> content);
	//! Turn a clip that is not an instance into the first one, in a new family unless @p familyId exists
	void startInstances(const QString& id, const QString& familyId, const QString& label);
	//! Returns false if the notes of the family are to be kept instead of the saved ones
	bool restoreFamily(const QDomElement& element);
	void loadFromXML(const QDomElement& element, bool withContent);
	//! Calls @p f for all clips sharing this clip's content, including this one
	template<typename F> void forEachInstance(F f);
	void relayDataChanged();
	void notifyNotesReset();
	void updateOwnLength();

	TimePos beatClipLength() const;

	void setType( Type _new_clip_type );
	void checkType();

	void resizeToFirstTrack();

	InstrumentTrack * m_instrumentTrack;

	std::shared_ptr<Content> m_content;
	//! Identifies the clip in copied data. Never reused, unlike journalling IDs.
	quint64 m_instanceSourceId;

	MidiClip * adjacentMidiClipByOffset(int offset) const;

	friend class gui::MidiClipView;


signals:
	void destroyedMidiClip( lmms::MidiClip* );
	void notesReset();
} ;


} // namespace lmms

#endif // LMMS_MIDI_CLIP_H
