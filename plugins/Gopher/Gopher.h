/*
 * Gopher.h - an instrument that maps samples onto the keys of the piano roll
 *
 * Copyright (c) 2026 Roland Guerriere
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

#ifndef LMMS_GOPHER_H
#define LMMS_GOPHER_H

#include <QDomDocument>
#include <array>
#include <atomic>
#include <memory>
#include <vector>

#include "AutomatableModel.h"
#include "Instrument.h"
#include "Note.h"
#include "Sample.h"
#include "SampleThumbnail.h"

namespace lmms
{

class SamplerInterface;

//! An entry of the sample list: an audio file, or audio that was dragged in and has no file.
//! Files are only decoded once they are put on a key.
struct GopherSample
{
	QString file; //!< As stored in projects, possibly relative to a PathUtil base. Empty for in-memory audio.
	QString name;
	std::shared_ptr<const SampleBuffer> buffer;
	SampleThumbnail thumbnail;

	bool loaded() const { return buffer && !buffer->empty(); }
};

using GopherSamplePtr = std::shared_ptr<GopherSample>;


//! A sample sitting on the keyboard. It plays unchanged on its root key and can be stretched over the
//! neighboring keys, which repitch it. The sound comes from a sampler instrument (AudioFileProcessor) of its own.
class GopherPad : public Model
{
	Q_OBJECT
public:
	GopherPad(Model* parent, std::unique_ptr<Instrument> instrument);
	~GopherPad() override;

	const GopherSamplePtr& sample() const { return m_sample; }
	int root() const { return m_root; }
	int low() const { return m_low; }
	int high() const { return m_high; }

	//! Both are the same object
	Instrument& instrument() const { return *m_instrument; }
	SamplerInterface& sampler() const { return *m_sampler; }

	FloatModel& panningModel() { return m_panningModel; }

	//! Progress (0..1) of the newest note through the played region, or a negative value
	float playPosition() const { return m_playPosition.load(std::memory_order_relaxed); }
	//! Increases with every note
	unsigned hits() const { return m_hits.load(std::memory_order_relaxed); }

private:
	GopherSamplePtr m_sample; //!< null while the pad is unused
	int m_root = 0;
	int m_low = 0;
	int m_high = 0;
	int m_slices = 0; //!< slices the keys were last fitted to
	//! Increases when the pad gets another sample or key, which ends its notes
	unsigned m_generation = 0;

	std::unique_ptr<Instrument> m_instrument;
	SamplerInterface* m_sampler;
	FloatModel m_panningModel;

	std::atomic<float> m_playPosition = -1.f;
	std::atomic<unsigned> m_hits = 0;

	friend class Gopher;
};


class Gopher : public Instrument
{
	Q_OBJECT
public:
	//! The key of "Z" on the computer keyboard, where samples go that aren't dropped on a key
	static constexpr int FirstKey = DefaultMiddleKey - KeysPerOctave;

	explicit Gopher(InstrumentTrack* track);

	void playNote(NotePlayHandle* handle, SampleFrame* workingBuffer) override;
	void deleteNotePluginData(NotePlayHandle* handle) override;
	f_cnt_t beatLen(NotePlayHandle* handle) const override;
	float desiredReleaseTimeMs() const override;

	void saveSettings(QDomDocument& doc, QDomElement& element) override;
	void loadSettings(const QDomElement& element) override;

	//! These put the sample on the next free key
	void loadFile(const QString& file) override;
	bool loadSampleBuffer(std::shared_ptr<const SampleBuffer> buffer, const QString& name = {}) override;
	bool acceptsFile(const QString& extension) const override { return isAudioExtension(extension); }

	QString nodeName() const override;
	gui::PluginView* instantiateView(QWidget* parent) override;

	static bool isAudioExtension(const QString& extension);
	static QString keyName(int key);

	//! Call once before a group of edits, so they can be undone in one step
	void beginEdit();

	const std::vector<GopherSamplePtr>& samples() const { return m_samples; }
	//! Add to the list, or find the existing entry of the same file
	GopherSamplePtr addFile(const QString& file);
	GopherSamplePtr addBuffer(std::shared_ptr<const SampleBuffer> buffer, const QString& name);
	//! Remove from the list and from all keys
	void removeSample(const GopherSamplePtr& sample);

	//! Pads in use, in no particular order. Pad objects live as long as the instrument.
	std::vector<GopherPad*> pads() const;
	GopherPad* padAt(int key) const { return key >= 0 && key < NumKeys ? m_keys[key] : nullptr; }
	//! First key from @p from upwards (then downwards) without a sample, or -1
	int nextFreeKey(int from = FirstKey) const;

	//! Put a sample on a key. Replaces the sample of a pad whose root is this key, keeping its
	//! settings. Returns false if the file can't be read.
	bool assign(int key, const GopherSamplePtr& sample);
	void removePad(GopherPad* pad);
	//! Move a pad to another root key. Trades places with a pad that has its root there.
	void movePad(GopherPad* pad, int key);
	//! Set the keys a pad covers. Stops at its root and at other pads.
	void setPadRange(GopherPad* pad, int low, int high);

	//! The folder shown in the folder list, as stored in projects
	const QString& folder() const { return m_folder; }
	void setFolder(const QString& folder);

	//! Increases with every note on a key, whether or not it has a sample
	unsigned keyHits(int key) const { return m_keyHits[key].load(std::memory_order_relaxed); }

signals:
	//! The sample list, the pads or the folder changed
	void kitChanged();
	//! The sound of a pad changed
	void padChanged();

private slots:
	void samplerUpdated();
	void slicesChanged();

private:
	struct NoteState;

	static bool load(GopherSample& sample);
	//! Null if there are no more, or the sampler plugin is missing
	GopherPad* unusedPad();
	GopherPad* createPad();
	//! The pad whose sampler sent the current signal
	GopherPad* senderPad() const;
	//! Give the pad's sampler the audio of a loaded sample
	void loadSampler(GopherPad& pad, const GopherSample& sample);
	void clearPad(GopherPad* pad);
	//! Take a key away from the pad that is stretched over it
	void carveOut(int key);
	void rebuildKeys();

	std::vector<GopherSamplePtr> m_samples;
	//! Samples without a file that undo steps refer to, instead of each having a copy of the audio
	std::vector<GopherSamplePtr> m_journalSamples;
	std::vector<std::unique_ptr<GopherPad>> m_pads;
	std::array<GopherPad*, NumKeys> m_keys = {};
	std::array<std::atomic<unsigned>, NumKeys> m_keyHits = {};
	QString m_folder;

	//! Settings of a new sampler
	QDomDocument m_samplerDefaults;
	//! Whether the samplers are being changed by this class, not by the user
	bool m_updating = false;
};

} // namespace lmms

#endif // LMMS_GOPHER_H
