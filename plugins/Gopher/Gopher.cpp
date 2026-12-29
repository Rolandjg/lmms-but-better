/*
 * Gopher.cpp - an instrument that maps samples onto the keys of the piano roll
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

#include "Gopher.h"

#include <QDomElement>
#include <QFileInfo>
#include <algorithm>
#include <cmath>
#include <utility>

#include "AudioEngine.h"
#include "Engine.h"
#include "GopherView.h"
#include "InstrumentTrack.h"
#include "NotePlayHandle.h"
#include "PathUtil.h"
#include "ProjectJournal.h"
#include "SampleDecoder.h"
#include "SamplerInterface.h"
#include "Song.h"
#include "embed.h"
#include "plugin_export.h"

namespace lmms
{

extern "C"
{

Plugin::Descriptor PLUGIN_EXPORT gopher_plugin_descriptor =
{
	LMMS_STRINGIFY(PLUGIN_NAME),
	"Gopher",
	QT_TRANSLATE_NOOP("PluginBrowser", "Put samples on piano roll keys, like a custom drum kit"),
	"Roland Guerriere",
	0x0100,
	Plugin::Type::Instrument,
	new PluginPixmapLoader("logo"),
	// No file types: samples opened without a target still go to AudioFileProcessor
	nullptr,
	nullptr,
};

PLUGIN_EXPORT Plugin* lmms_plugin_main(Model* model, void*)
{
	return new Gopher(static_cast<InstrumentTrack*>(model));
}

}

namespace
{

// Fade at the end of a note's release
constexpr float FadeMs = 3.f;

//! Locks the audio thread out while the kit changes
class ModelChange
{
public:
	ModelChange() { Engine::audioEngine()->requestChangeInModel(); }
	~ModelChange() { Engine::audioEngine()->doneChangeInModel(); }
	ModelChange(const ModelChange&) = delete;
	ModelChange& operator=(const ModelChange&) = delete;
};

//! Keeps changes to samplers from adding undo steps of their own, and from being taken for changes by the user
class SamplerUpdate
{
public:
	explicit SamplerUpdate(bool& updating)
		: m_updating(updating)
		, m_wasUpdating(std::exchange(updating, true))
		, m_wasJournalling(Engine::projectJournal()->isJournalling())
	{
		Engine::projectJournal()->setJournalling(false);
	}
	~SamplerUpdate()
	{
		Engine::projectJournal()->setJournalling(m_wasJournalling);
		m_updating = m_wasUpdating;
	}
	SamplerUpdate(const SamplerUpdate&) = delete;
	SamplerUpdate& operator=(const SamplerUpdate&) = delete;

private:
	bool& m_updating;
	bool m_wasUpdating;
	bool m_wasJournalling;
};

bool sameAudio(const SampleBuffer& a, const SampleBuffer& b)
{
	return a.size() == b.size() && a.sampleRate() == b.sampleRate()
		&& std::equal(a.data(), a.data() + a.size(), b.data(), [](const SampleFrame& x, const SampleFrame& y)
			{ return x.left() == y.left() && x.right() == y.right(); });
}

//! Whether this is the element of an undo step of the instrument itself, not of a track or a project containing it
bool isOwnCheckPoint(const QDomElement& element)
{
	return element.parentNode().nodeName() == "journaldata";
}

//! Models are saved with a variant of their ID that is meant for files. Taking it on when an undo step is restored
//! would cut them off from earlier undo steps, so put in the one they have.
void restoreModelIds(const QDomElement& parent)
{
	auto journal = Engine::projectJournal();
	for (auto child = parent.firstChildElement(); !child.isNull(); child = child.nextSiblingElement())
	{
		if (child.hasAttribute("id") && child.hasAttribute("value"))
		{
			const auto id = static_cast<jo_id_t>(child.attribute("id").toInt());
			const auto current = ProjectJournal::idFromSave(id);
			if (!journal->journallingObject(id) && journal->journallingObject(current)) { child.setAttribute("id", current); }
		}
		restoreModelIds(child);
	}
}

} // namespace


struct Gopher::NoteState
{
	GopherPad* pad = nullptr;
	//! The sampler's own data of the note
	void* samplerData = nullptr;
	unsigned generation = 0;
	unsigned hit = 0;
	float left = -1.f;
	float right = -1.f;
	bool finished = false;
};




GopherPad::GopherPad(Model* parent, std::unique_ptr<Instrument> instrument)
	: Model(parent)
	, m_instrument(std::move(instrument))
	, m_sampler(dynamic_cast<SamplerInterface*>(m_instrument.get()))
	, m_panningModel(0.f, -100.f, 100.f, 1.f, this, tr("Panning"))
{
}




GopherPad::~GopherPad() = default;




Gopher::Gopher(InstrumentTrack* track)
	: Instrument(track, &gopher_plugin_descriptor)
{
}




void Gopher::playNote(NotePlayHandle* handle, SampleFrame* workingBuffer)
{
	const f_cnt_t frames = handle->framesLeftForCurrentPeriod();
	const f_cnt_t offset = handle->noteOffset();

	if (!handle->m_pluginData)
	{
		auto state = new NoteState;
		handle->m_pluginData = state;
		auto pad = padAt(handle->key());
		state->finished = !pad || !pad->m_sample->loaded();
		if (pad)
		{
			state->pad = pad;
			state->generation = pad->m_generation;
			state->hit = pad->m_hits.fetch_add(1, std::memory_order_relaxed) + 1;
		}
		if (handle->key() >= 0 && handle->key() < NumKeys)
		{
			m_keyHits[handle->key()].fetch_add(1, std::memory_order_relaxed);
		}
	}

	auto state = static_cast<NoteState*>(handle->m_pluginData);
	auto pad = state->pad;
	const auto setPosition = [&](float position)
	{
		if (pad && state->hit == pad->hits()) { pad->m_playPosition.store(position, std::memory_order_relaxed); }
	};

	// The frequency is 0 for keys that a microtuner keymap leaves out
	if (pad && state->generation != pad->m_generation) { state->finished = true; }
	if (state->finished || handle->frequency() <= 0.f)
	{
		zeroSampleFrames(workingBuffer, frames + offset);
		setPosition(-1.f);
		handle->endRelease();
		return;
	}

	// The sampler sees the note as its own
	const auto tick = pad->m_sampler->playTick();
	handle->m_pluginData = state->samplerData;
	pad->m_instrument->playNote(handle, workingBuffer);
	state->samplerData = handle->m_pluginData;
	handle->m_pluginData = state;

	// Panning, ramped over the period so automation doesn't crackle
	SampleFrame* buf = workingBuffer + offset;
	const float panning = pad->m_panningModel.value() / 100.f;
	const float left = std::min(1.f, 1.f - panning);
	const float right = std::min(1.f, 1.f + panning);
	if (state->left < 0.f)
	{
		state->left = left;
		state->right = right;
	}
	for (f_cnt_t f = 0; f < frames; ++f)
	{
		const float t = static_cast<float>(f + 1) / frames;
		buf[f] *= SampleFrame(std::lerp(state->left, left, t), std::lerp(state->right, right, t));
	}
	state->left = left;
	state->right = right;

	// The release of the note is long enough for the longest sample of the kit, so end it when this sampler
	// would have. Envelopes of the track have the last word about the release, as in other instruments.
	const bool released = handle->isReleased()
		&& (handle->isReleaseStarted() || !instrumentTrack()->isSustainPedalPressed());
	if (released && handle->actualReleaseFramesToDo() == desiredReleaseFrames())
	{
		const auto release = static_cast<double>(pad->m_instrument->desiredReleaseFrames());
		const double fade = std::min<double>(release, FadeMs * Engine::audioEngine()->outputSampleRate() / 1000.f);
		const double done = static_cast<double>(handle->releaseFramesDone()) - static_cast<double>(handle->framesBeforeRelease());
		for (f_cnt_t f = 0; f < frames + offset; ++f)
		{
			workingBuffer[f] *= static_cast<float>(std::clamp((release - done - f) / std::max(1.0, fade), 0.0, 1.0));
		}
		if (done + frames + offset >= release)
		{
			state->finished = true;
			handle->endRelease();
		}
	}

	const auto& sample = pad->m_sampler->sample();
	const int length = sample.endFrame() - sample.startFrame();
	const bool sounding = !state->finished && length > 0 && pad->m_sampler->playTick() != tick;
	const float position = sounding
		? static_cast<float>(pad->m_sampler->playFrame() - sample.startFrame()) / length : -1.f;
	setPosition(position < 1.f ? position : -1.f);
}




void Gopher::deleteNotePluginData(NotePlayHandle* handle)
{
	auto state = static_cast<NoteState*>(handle->m_pluginData);
	if (state->pad && state->hit == state->pad->hits())
	{
		state->pad->m_playPosition.store(-1.f, std::memory_order_relaxed);
	}
	if (state->samplerData)
	{
		handle->m_pluginData = state->samplerData;
		state->pad->m_instrument->deleteNotePluginData(handle);
	}
	delete state;
}




f_cnt_t Gopher::beatLen(NotePlayHandle* handle) const
{
	// Steps in the pattern editor play the whole sample
	const auto pad = padAt(handle->key());
	return pad && pad->m_sample->loaded() ? pad->m_instrument->beatLen(handle) : 0;
}




float Gopher::desiredReleaseTimeMs() const
{
	float ms = FadeMs;
	for (const auto& pad : m_pads)
	{
		if (pad->m_sample) { ms = std::max(ms, pad->m_instrument->desiredReleaseTimeMs()); }
	}
	return ms;
}




bool Gopher::isAudioExtension(const QString& extension)
{
	const auto& types = SampleDecoder::supportedAudioTypes();
	const auto lower = extension.toLower().toStdString();
	return std::any_of(types.begin(), types.end(), [&](const auto& type) { return type.extension == lower; })
		|| lower == "aif" || lower == "ogg" || lower == "mp3";
}




QString Gopher::keyName(int key)
{
	static constexpr auto names = std::array{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
	return names[key % KeysPerOctave] + QString::number(key / KeysPerOctave + FirstOctave);
}




void Gopher::beginEdit()
{
	addJournalCheckPoint();
	Engine::getSong()->setModified();
}




GopherSamplePtr Gopher::addFile(const QString& file)
{
	const auto stored = PathUtil::toShortestRelative(file);
	const auto existing = std::find_if(m_samples.begin(), m_samples.end(),
		[&](const auto& sample) { return sample->file == stored; });
	if (existing != m_samples.end()) { return *existing; }

	auto sample = std::make_shared<GopherSample>();
	sample->file = stored;
	sample->name = PathUtil::cleanName(stored);
	m_samples.push_back(sample);
	emit kitChanged();
	return sample;
}




GopherSamplePtr Gopher::addBuffer(std::shared_ptr<const SampleBuffer> buffer, const QString& name)
{
	auto sample = std::make_shared<GopherSample>();
	sample->name = name.isEmpty() ? tr("Sample %1").arg(m_samples.size() + 1) : name;
	sample->buffer = std::move(buffer);
	sample->thumbnail = SampleThumbnail(Sample(sample->buffer));
	m_samples.push_back(sample);
	emit kitChanged();
	return sample;
}




void Gopher::removeSample(const GopherSamplePtr& sample)
{
	const auto it = std::find(m_samples.begin(), m_samples.end(), sample);
	if (it == m_samples.end()) { return; }
	{
		const ModelChange change;
		for (const auto& pad : m_pads)
		{
			if (pad->m_sample == *it) { clearPad(pad.get()); }
		}
		rebuildKeys();
	}
	m_samples.erase(it);
	emit kitChanged();
}




bool Gopher::load(GopherSample& sample)
{
	if (sample.loaded()) { return true; }
	if (!QFileInfo::exists(PathUtil::toAbsolute(sample.file))) { return false; }
	sample.buffer = SampleBuffer::fromFile(sample.file);
	if (!sample.loaded()) { return false; }
	sample.thumbnail = SampleThumbnail(Sample(sample.buffer));
	return true;
}




std::vector<GopherPad*> Gopher::pads() const
{
	std::vector<GopherPad*> used;
	for (const auto& pad : m_pads)
	{
		if (pad->m_sample) { used.push_back(pad.get()); }
	}
	return used;
}




int Gopher::nextFreeKey(int from) const
{
	for (int key = from; key < NumKeys; ++key)
	{
		if (!m_keys[key]) { return key; }
	}
	for (int key = std::min(from, NumKeys) - 1; key >= 0; --key)
	{
		if (!m_keys[key]) { return key; }
	}
	return -1;
}




GopherPad* Gopher::unusedPad()
{
	// Prefer new pads, since automation may still be connected to the ones used before
	if (m_pads.size() < static_cast<std::size_t>(NumKeys)) { return createPad(); }
	const auto it = std::find_if(m_pads.begin(), m_pads.end(), [](const auto& pad) { return !pad->m_sample; });
	return it != m_pads.end() ? it->get() : nullptr;
}




GopherPad* Gopher::createPad()
{
	const SamplerUpdate update(m_updating);
	std::unique_ptr<Instrument> instrument(Instrument::instantiate("audiofileprocessor", instrumentTrack(), nullptr));
	auto sampler = dynamic_cast<SamplerInterface*>(instrument.get());
	if (!sampler) { return nullptr; }
	sampler->setRootKey(0);

	if (m_samplerDefaults.isNull())
	{
		auto root = m_samplerDefaults.createElement("defaults");
		m_samplerDefaults.appendChild(root);
		auto defaults = instrument->saveState(m_samplerDefaults, root);
		defaults.removeAttribute("src");
		defaults.removeAttribute("sampledata");
		// Settings with a logarithmic scale are saved as elements with the ID of the model, which belongs to this
		// one sampler. As attributes they have none.
		while (!defaults.firstChildElement().isNull())
		{
			const auto child = defaults.firstChildElement();
			if (child.hasAttribute("value")) { defaults.setAttribute(child.tagName(), child.attribute("value")); }
			defaults.removeChild(child);
		}
		// Made for drums, and for samples that are repitched
		defaults.setAttribute("oneshot", 1);
		defaults.setAttribute("interp", 2);
	}
	instrument->restoreState(m_samplerDefaults.documentElement().firstChildElement());

	// The classes of plugins can't be linked to, so these are only known by name
	connect(instrument.get(), SIGNAL(sampleUpdated()), this, SLOT(samplerUpdated()));
	connect(instrument.get(), SIGNAL(slicesChanged()), this, SLOT(slicesChanged()));
	connect(instrument.get(), &Model::dataChanged, this, &Gopher::padChanged);

	auto pad = std::make_unique<GopherPad>(this, std::move(instrument));
	const ModelChange change;
	m_pads.push_back(std::move(pad));
	return m_pads.back().get();
}




GopherPad* Gopher::senderPad() const
{
	const auto it = std::find_if(m_pads.begin(), m_pads.end(),
		[this](const auto& pad) { return static_cast<QObject*>(pad->m_instrument.get()) == sender(); });
	return it != m_pads.end() ? it->get() : nullptr;
}




void Gopher::loadSampler(GopherPad& pad, const GopherSample& sample)
{
	const SamplerUpdate update(m_updating);
	if (sample.loaded() && pad.m_sampler->sourceBuffer() != sample.buffer)
	{
		pad.m_instrument->loadSampleBuffer(sample.buffer, sample.name);
	}
	pad.m_instrument->setDisplayName(sample.name);
}




void Gopher::samplerUpdated()
{
	auto pad = m_updating ? nullptr : senderPad();
	if (!pad || !pad->m_sample) { return; }
	const auto source = pad->m_sampler->sourceBuffer();
	if (source == pad->m_sample->buffer)
	{
		emit padChanged();
		return;
	}
	if (!source || source->empty())
	{
		// The file can't be read, so keep what was there
		loadSampler(*pad, *pad->m_sample);
		return;
	}

	// Another sample was opened in the sampler's own window: that is the pad's sample from now on
	const auto old = pad->m_sample;
	const auto file = source->audioFile().isEmpty() ? QString() : PathUtil::toShortestRelative(source->audioFile());
	if (old->loaded() && (file.isEmpty() ? old->file.isEmpty() && sameAudio(*old->buffer, *source) : file == old->file))
	{
		emit padChanged();
		return;
	}

	beginEdit();
	const auto existing = std::find_if(m_samples.begin(), m_samples.end(),
		[&](const auto& sample) { return !file.isEmpty() && sample->file == file; });
	GopherSamplePtr sample;
	if (existing != m_samples.end()) { sample = *existing; }
	else
	{
		sample = std::make_shared<GopherSample>();
		sample->file = file;
		sample->name = file.isEmpty() ? pad->m_instrument->displayName() : PathUtil::cleanName(file);
	}
	if (!sample->loaded())
	{
		sample->buffer = source;
		sample->thumbnail = SampleThumbnail(Sample(source));
	}

	{
		const ModelChange change;
		pad->m_sample = sample;
		pad->setDisplayName(sample->name);
		++pad->m_generation;
	}
	// It takes the place of the old one in the list, so that stepping through a folder doesn't fill it up
	const bool oldUsed = std::any_of(m_pads.begin(), m_pads.end(), [&](const auto& other) { return other->m_sample == old; });
	const auto place = std::find(m_samples.begin(), m_samples.end(), old);
	if (std::find(m_samples.begin(), m_samples.end(), sample) == m_samples.end())
	{
		if (oldUsed || place == m_samples.end()) { m_samples.push_back(sample); }
		else { *place = sample; }
	}
	else if (!oldUsed && place != m_samples.end()) { m_samples.erase(place); }
	Engine::getSong()->setModified();
	emit kitChanged();
}




void Gopher::slicesChanged()
{
	auto pad = m_updating ? nullptr : senderPad();
	if (!pad || !pad->m_sample) { return; }
	const int slices = pad->m_sampler->sliceCount();
	if (slices == pad->m_slices) { return; }
	pad->m_slices = slices;
	// Put the slices on the keys from the root up, as far as they are free
	setPadRange(pad, pad->m_root, pad->m_root + std::max(1, slices) - 1);
}




void Gopher::clearPad(GopherPad* pad)
{
	pad->m_sample.reset();
	pad->m_slices = 0;
	++pad->m_generation;
	const SamplerUpdate update(m_updating);
	pad->m_panningModel.setValue(0.f);
	pad->m_sampler->unload();
	pad->m_instrument->restoreState(m_samplerDefaults.documentElement().firstChildElement());
}




void Gopher::carveOut(int key)
{
	auto pad = m_keys[key];
	if (!pad) { return; }
	if (key < pad->m_root) { pad->m_low = key + 1; }
	else if (key > pad->m_root) { pad->m_high = key - 1; }
}




void Gopher::rebuildKeys()
{
	m_keys.fill(nullptr);
	for (const auto& pad : m_pads)
	{
		if (!pad->m_sample) { continue; }
		for (int key = pad->m_low; key <= pad->m_high; ++key) { m_keys[key] = pad.get(); }
		pad->m_sampler->setRootKey(pad->m_root);
	}
}




bool Gopher::assign(int key, const GopherSamplePtr& sample)
{
	if (key < 0 || key >= NumKeys || !sample || !load(*sample)) { return false; }
	auto pad = m_keys[key];
	const bool replace = pad && pad->m_root == key;
	if (!replace)
	{
		pad = unusedPad();
		if (!pad) { return false; }
	}
	loadSampler(*pad, *sample);
	{
		const ModelChange change;
		if (!replace)
		{
			carveOut(key);
			pad->m_root = pad->m_low = pad->m_high = key;
		}
		pad->m_sample = sample;
		++pad->m_generation;
		pad->setDisplayName(sample->name);
		rebuildKeys();
	}
	if (const int slices = pad->m_sampler->sliceCount(); slices != pad->m_slices)
	{
		pad->m_slices = slices;
		setPadRange(pad, key, key + std::max(1, slices) - 1);
	}
	emit kitChanged();
	return true;
}




void Gopher::removePad(GopherPad* pad)
{
	if (!pad || !pad->m_sample) { return; }
	{
		const ModelChange change;
		clearPad(pad);
		rebuildKeys();
	}
	emit kitChanged();
}




void Gopher::movePad(GopherPad* pad, int key)
{
	if (!pad || !pad->m_sample || key < 0 || key >= NumKeys || key == pad->m_root) { return; }
	GopherPad* swapped = nullptr;
	{
		const ModelChange change;
		auto other = m_keys[key];
		++pad->m_generation;
		if (other && other != pad && other->m_root == key)
		{
			swapped = other;
			++other->m_generation;
			std::swap(pad->m_root, other->m_root);
			std::swap(pad->m_low, other->m_low);
			std::swap(pad->m_high, other->m_high);
			if (pad->m_slices > 0 || other->m_slices > 0)
			{
				// Slices take their keys with them
				for (auto p : {pad, other}) { p->m_low = p->m_high = p->m_root; }
			}
		}
		else
		{
			if (other != pad) { carveOut(key); }
			const int below = pad->m_slices > 0 ? 0 : pad->m_root - pad->m_low;
			const int above = pad->m_slices > 0 ? pad->m_slices - 1 : pad->m_high - pad->m_root;
			// Lift the pad, then stretch it again as far as the new place allows
			pad->m_root = pad->m_low = pad->m_high = key;
			rebuildKeys();
			while (pad->m_low > std::max(0, key - below) && !m_keys[pad->m_low - 1]) { --pad->m_low; }
			while (pad->m_high < std::min(NumKeys - 1, key + above) && !m_keys[pad->m_high + 1]) { ++pad->m_high; }
		}
		rebuildKeys();
	}
	if (swapped)
	{
		for (auto p : {pad, swapped})
		{
			if (p->m_slices > 0) { setPadRange(p, p->m_root, p->m_root + p->m_slices - 1); }
		}
	}
	emit kitChanged();
}




void Gopher::setPadRange(GopherPad* pad, int low, int high)
{
	if (!pad || !pad->m_sample) { return; }

	const auto isFree = [&](int key) { return !m_keys[key] || m_keys[key] == pad; };
	int newLow = pad->m_root;
	int newHigh = pad->m_root;
	while (newLow > std::max(0, low) && isFree(newLow - 1)) { --newLow; }
	while (newHigh < std::min(NumKeys - 1, high) && isFree(newHigh + 1)) { ++newHigh; }
	if (newLow == pad->m_low && newHigh == pad->m_high) { return; }
	{
		const ModelChange change;
		pad->m_low = newLow;
		pad->m_high = newHigh;
		rebuildKeys();
	}
	emit kitChanged();
}




void Gopher::setFolder(const QString& folder)
{
	m_folder = folder.isEmpty() ? QString() : PathUtil::toShortestRelative(folder);
	emit kitChanged();
}




void Gopher::loadFile(const QString& file)
{
	const int key = nextFreeKey();
	if (key < 0) { return; }
	const bool known = std::any_of(m_samples.begin(), m_samples.end(),
		[stored = PathUtil::toShortestRelative(file)](const auto& sample) { return sample->file == stored; });
	const auto sample = addFile(file);
	if (!assign(key, sample) && !known) { removeSample(sample); }
}




bool Gopher::loadSampleBuffer(std::shared_ptr<const SampleBuffer> buffer, const QString& name)
{
	const int key = nextFreeKey();
	if (!buffer || buffer->empty() || key < 0) { return false; }
	return assign(key, addBuffer(std::move(buffer), name));
}




void Gopher::saveSettings(QDomDocument& doc, QDomElement& element)
{
	element.setAttribute("version", "2");
	element.setAttribute("folder", m_folder);

	const bool ownCheckPoint = isOwnCheckPoint(element);
	for (const auto& sample : m_samples)
	{
		auto child = doc.createElement("gophersample");
		child.setAttribute("name", sample->name);
		child.setAttribute("src", sample->file);
		if (sample->file.isEmpty() && ownCheckPoint)
		{
			auto it = std::find(m_journalSamples.begin(), m_journalSamples.end(), sample);
			if (it == m_journalSamples.end()) { it = m_journalSamples.insert(it, sample); }
			child.setAttribute("journalsample", static_cast<int>(it - m_journalSamples.begin()));
		}
		else if (sample->file.isEmpty())
		{
			child.setAttribute("sampledata", sample->buffer->toBase64());
			child.setAttribute("samplerate", static_cast<int>(sample->buffer->sampleRate()));
		}
		element.appendChild(child);
	}

	for (std::size_t i = 0; i < m_pads.size(); ++i)
	{
		const auto& pad = m_pads[i];
		if (!pad->m_sample) { continue; }
		auto child = doc.createElement("gopherpad");
		// Automation is connected to the pad objects, so undo has to find the same ones again
		child.setAttribute("pad", static_cast<int>(i));
		child.setAttribute("sample", static_cast<int>(
			std::find(m_samples.begin(), m_samples.end(), pad->m_sample) - m_samples.begin()));
		child.setAttribute("key", pad->m_root);
		child.setAttribute("low", pad->m_low);
		child.setAttribute("high", pad->m_high);
		pad->m_panningModel.saveSettings(doc, child, "pan");

		auto sampler = pad->m_instrument->saveState(doc, child);
		// The audio is in the sample list
		sampler.removeAttribute("src");
		sampler.removeAttribute("sampledata");
		element.appendChild(child);
	}
}




void Gopher::loadSettings(const QDomElement& element)
{
	if (Engine::projectJournal()->isRestoring()) { restoreModelIds(element); }

	// Read the samples before locking out the audio thread. Undo finds its files already decoded.
	std::vector<GopherSamplePtr> samples;
	for (auto child = element.firstChildElement("gophersample"); !child.isNull();
		child = child.nextSiblingElement("gophersample"))
	{
		const auto file = child.attribute("src");
		const auto existing = std::find_if(m_samples.begin(), m_samples.end(),
			[&](const auto& sample) { return !file.isEmpty() && sample->file == file; });
		if (existing != m_samples.end())
		{
			samples.push_back(*existing);
			continue;
		}

		if (const int index = child.attribute("journalsample", "-1").toInt();
			index >= 0 && index < static_cast<int>(m_journalSamples.size()))
		{
			samples.push_back(m_journalSamples[index]);
			continue;
		}

		auto sample = std::make_shared<GopherSample>();
		sample->file = file;
		sample->name = child.attribute("name", PathUtil::cleanName(file));
		if (file.isEmpty())
		{
			const int rate = child.attribute("samplerate").toInt();
			sample->buffer = SampleBuffer::fromBase64(child.attribute("sampledata"),
				rate > 0 ? rate : static_cast<int>(Engine::audioEngine()->outputSampleRate()));
			sample->thumbnail = SampleThumbnail(Sample(sample->buffer));
		}
		samples.push_back(std::move(sample));
	}

	std::vector<QDomElement> padElements;
	for (auto child = element.firstChildElement("gopherpad"); !child.isNull();
		child = child.nextSiblingElement("gopherpad"))
	{
		const int index = child.attribute("sample", "-1").toInt();
		if (index < 0 || index >= static_cast<int>(samples.size())) { continue; }
		padElements.push_back(child);

		// Keep pads of missing files, so the project isn't damaged by saving it without them
		auto& sample = *samples[index];
		if (!load(sample) && !sample.file.isEmpty())
		{
			Engine::getSong()->collectError(tr("Sample not found: %1").arg(sample.file));
		}
	}

	const SamplerUpdate update(m_updating);

	// Set up the samplers first, which can take a while, too. Each pad object is used once.
	std::vector<bool> restored(NumKeys, false);
	std::erase_if(padElements, [&](const QDomElement& child)
	{
		const int index = child.attribute("pad", "-1").toInt();
		const int root = child.attribute("key", "-1").toInt();
		if (index < 0 || index >= NumKeys || restored[index] || root < 0 || root >= NumKeys) { return true; }
		while (static_cast<int>(m_pads.size()) <= index)
		{
			if (!createPad()) { return true; }
		}
		restored[index] = true;

		auto& pad = *m_pads[index];
		loadSampler(pad, *samples[child.attribute("sample").toInt()]);
		if (const auto sampler = child.firstChildElement(pad.m_instrument->nodeName()); !sampler.isNull())
		{
			pad.m_instrument->restoreState(sampler);
		}
		else
		{
			// Version 1 had a few settings of its own
			pad.m_instrument->restoreState(m_samplerDefaults.documentElement().firstChildElement());
			const float tune = child.attribute("tune", "0").toFloat();
			pad.m_sampler->ampModel().setValue(child.attribute("vol", "100").toFloat());
			pad.m_sampler->transposeModel().setValue(std::round(tune));
			pad.m_sampler->tuneModel().setValue((tune - std::round(tune)) * 100.f);
			pad.m_sampler->oneShotModel().setValue(element.attribute("oneshot", "1").toInt() != 0);
		}
		return false;
	});

	{
		const ModelChange change;
		m_keys.fill(nullptr);
		restored.assign(NumKeys, false);
		for (const auto& child : padElements)
		{
			const int index = child.attribute("pad").toInt();
			const int root = child.attribute("key").toInt();
			if (m_keys[root]) { continue; }

			auto pad = m_pads[index].get();
			const auto& sample = samples[child.attribute("sample").toInt()];
			restored[index] = true;
			if (pad->m_sample != sample || pad->m_root != root) { ++pad->m_generation; }
			pad->m_sample = sample;
			pad->m_slices = pad->m_sampler->sliceCount();
			pad->setDisplayName(sample->name);
			pad->m_root = pad->m_low = pad->m_high = root;
			const int low = std::max(0, child.attribute("low").toInt());
			const int high = std::min(NumKeys - 1, child.attribute("high").toInt());
			while (pad->m_low > low && !m_keys[pad->m_low - 1]) { --pad->m_low; }
			while (pad->m_high < high && !m_keys[pad->m_high + 1]) { ++pad->m_high; }
			for (int key = pad->m_low; key <= pad->m_high; ++key) { m_keys[key] = pad; }
			pad->m_panningModel.loadSettings(child, "pan");
		}
		for (std::size_t i = 0; i < m_pads.size(); ++i)
		{
			if (!restored[i] && m_pads[i]->m_sample) { clearPad(m_pads[i].get()); }
		}
		m_samples = std::move(samples);
		// Undo must not take the folder list back to where it was at the time
		if (!Engine::projectJournal()->isRestoring()) { m_folder = element.attribute("folder"); }
		rebuildKeys();
	}
	emit kitChanged();
}




QString Gopher::nodeName() const
{
	return gopher_plugin_descriptor.name;
}




gui::PluginView* Gopher::instantiateView(QWidget* parent)
{
	return new gui::GopherView(this, parent);
}

} // namespace lmms
