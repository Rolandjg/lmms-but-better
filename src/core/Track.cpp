/*
 * Track.cpp - implementation of Track class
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

/** \file Track.cpp
 *  \brief Implementation of Track class
 */


#include "Track.h"

#include <QDomElement>
#include <QVariant>

#include "AudioEngine.h"
#include "AutomationClip.h"
#include "AutomationTrack.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "InstrumentTrack.h"
#include "MidiClip.h"
#include "PatternStore.h"
#include "PatternTrack.h"
#include "SampleTrack.h"
#include "Song.h"
#include <QUuid>


namespace lmms
{

namespace
{

//! Blocks audio processing while the model changes. A no-op once the audio engine is gone,
//! which happens during Engine::destroy() before the song and its tracks are deleted.
AudioEngine::RequestChangesGuard changesGuard()
{
	auto* audioEngine = Engine::audioEngine();
	return audioEngine ? audioEngine->requestChangesGuard() : AudioEngine::RequestChangesGuard{};
}

} // namespace

Track::Track(Type type, TrackContainer* tc)
	: Model(tc)
	, m_trackContainer(tc)
	, m_type(type)
	, m_name()
	, m_mutedModel(false, this, tr("Mute"))
	, m_soloModel(false, this, tr("Solo"))
	, m_clips()
{	
	m_trackContainer->addTrack( this );
	m_height = -1;
}




Track::~Track()
{
	lock();
	emit destroyedTrack();

	while (!m_clips.empty())
	{
		delete m_clips.back();
	}

	m_trackContainer->removeTrack( this );

	if (m_inlineAutomationTrack)
	{
		auto guard = changesGuard();
		m_activeInlineAutomation = nullptr;
		delete m_inlineAutomationTrack;
		m_inlineAutomationTrack = nullptr;
	}

	unlock();
}




Track * Track::create( Type tt, TrackContainer * tc )
{
	Engine::audioEngine()->requestChangeInModel();

	Track * t = nullptr;

	switch( tt )
	{
		case Type::Instrument: t = new class InstrumentTrack( tc ); break;
		case Type::Pattern: t = new class PatternTrack( tc ); break;
		case Type::Sample: t = new class SampleTrack( tc ); break;
//		case Type::Event:
//		case Type::Video:
		case Type::Automation: t = new class AutomationTrack( tc ); break;
		case Type::HiddenAutomation:
						t = new class AutomationTrack( tc, true ); break;
		default: break;
	}

	if (tc == Engine::patternStore() && t)
	{
		t->createClipsForPattern(Engine::patternStore()->numOfPatterns() - 1);
	}

	tc->updateAfterTrackAdd();

	Engine::audioEngine()->doneChangeInModel();

	return t;
}




Track * Track::create( const QDomElement & element, TrackContainer * tc )
{
	Engine::audioEngine()->requestChangeInModel();
	// A duplicated track must not stay linked to the original
	MidiClip::DuplicationScope duplicationScope;

	Track * t = create(
		static_cast<Type>( element.attribute( "type" ).toInt() ),
									tc );
	if( t != nullptr )
	{
		t->restoreState( element );
	}

	Engine::audioEngine()->doneChangeInModel();

	return t;
}




Track* Track::clone()
{
	// Save track to temporary XML and load it to create a new identical track
	QDomDocument doc;
	QDomElement parent = doc.createElement("clonedtrack");
	saveState(doc, parent);
	Track* t = create(parent.firstChild().toElement(), m_trackContainer);
	if (t) { t->m_freezeId.clear(); }

	AutomationClip::resolveAllIDs();
	return t;
}

const QString& Track::ensureFreezeId()
{
	if (m_freezeId.isEmpty()) { m_freezeId = QUuid::createUuid().toString(QUuid::WithoutBraces); }
	return m_freezeId;
}


void Track::saveTrack(QDomDocument& doc, QDomElement& element, bool presetMode)
{
	if (!presetMode)
	{
		element.setTagName( "track" );
	}
	element.setAttribute( "type", static_cast<int>(type()) );
	element.setAttribute( "name", name() );
	m_mutedModel.saveSettings( doc, element, "muted" );
	m_soloModel.saveSettings( doc, element, "solo" );
	// Save the mutedBeforeSolo value so we can recover the muted state if any solo was active (issue 5562)
	element.setAttribute( "mutedBeforeSolo", int(m_mutedBeforeSolo) );

	if( m_height >= MINIMAL_TRACK_HEIGHT )
	{
		element.setAttribute( "trackheight", m_height );
	}
	
	if (m_color.has_value())
	{
		element.setAttribute("color", m_color->name());
	}
	
	QDomElement tsDe = doc.createElement( nodeName() );
	// let actual track (InstrumentTrack, PatternTrack, SampleTrack etc.) save its settings
	element.appendChild( tsDe );
	saveTrackSpecificSettings(doc, tsDe, presetMode);

	if (presetMode)
	{
		return;
	}

	// now save settings of all Clip's
	for (const auto& clip : m_clips)
	{
		clip->saveState(doc, element);
	}

	if (m_inlineAutomationTrack && !m_inlineAutomationTrack->getClips().empty())
	{
		QDomElement inlineEl = doc.createElement("inlineautomations");
		bool savedAny = false;
		for (const auto& clip : m_inlineAutomationTrack->getClips())
		{
			auto* ac = dynamic_cast<AutomationClip*>(clip);
			if (ac && ac->hasAutomation() && !ac->objects().empty())
			{
				ac->saveState(doc, inlineEl);
				savedAny = true;
			}
		}
		if (savedAny)
		{
			element.appendChild(inlineEl);
		}
	}
}


void Track::loadTrack(const QDomElement& element, bool presetMode)
{
	if( static_cast<Type>(element.attribute( "type" ).toInt()) != type() )
	{
		qWarning( "Current track-type does not match track-type of "
							"settings-node!\n" );
	}

	setName( element.hasAttribute( "name" ) ? element.attribute( "name" ) :
			element.firstChild().toElement().attribute( "name" ) );

	m_mutedModel.loadSettings( element, "muted" );
	m_soloModel.loadSettings( element, "solo" );
	// Get the mutedBeforeSolo value so we can recover the muted state if any solo was active.
	// Older project files that didn't have this attribute will set the value to false (issue 5562)
	m_mutedBeforeSolo = QVariant( element.attribute( "mutedBeforeSolo", "0" ) ).toBool();

	if (element.hasAttribute("color"))
	{
		setColor(QColor{element.attribute("color")});
	}

	if (presetMode)
	{
		QDomNode node = element.firstChild();
		while( !node.isNull() )
		{
			if( node.isElement() && node.nodeName() == nodeName() )
			{
				loadTrackSpecificSettings( node.toElement() );
				break;
			}
			node = node.nextSibling();
		}

		return;
	}

	{
		auto guard = changesGuard();
		deleteClips();
		clearInlineAutomations();
	}

	QDomNode node = element.firstChild();
	while( !node.isNull() )
	{
		if( node.isElement() )
		{
			if( node.nodeName() == nodeName() )
			{
				loadTrackSpecificSettings( node.toElement() );
			}
			else if (node.nodeName() == QLatin1String("inlineautomations"))
			{
				loadInlineAutomations(node.toElement());
			}
			else if( node.nodeName() != "muted"
			&& node.nodeName() != "solo"
			&& !node.toElement().attribute( "metadata" ).toInt() )
			{
				Clip * clip = createClip(
								TimePos( 0 ) );
				clip->restoreState( node.toElement() );
			}
		}
		node = node.nextSibling();
	}

	int storedHeight = element.attribute( "trackheight" ).toInt();
	if( storedHeight >= MINIMAL_TRACK_HEIGHT )
	{
		m_height = storedHeight;
	}
}

void Track::savePreset(QDomDocument & doc, QDomElement & element)
{
	saveTrack(doc, element, true);
}

void Track::loadPreset(const QDomElement & element)
{
	loadTrack(element, true);
}

void Track::saveSettings(QDomDocument& doc, QDomElement& element)
{
	// Assume that everything should be saved if we are called through SerializingObject::saveSettings
	saveTrack(doc, element, false);
	if (!m_freezeId.isEmpty()) { element.setAttribute("freezeid", m_freezeId); }
}

void Track::loadSettings(const QDomElement& element)
{
	// Assume that everything should be loaded if we are called through SerializingObject::loadSettings 
	loadTrack(element, false);
	m_freezeId = element.attribute("freezeid");
}




Clip * Track::addClip( Clip * clip )
{
	{
		auto guard = changesGuard();
		m_clips.push_back( clip );
	}

	emit clipAdded( clip );

	return clip; // just for convenience
}




void Track::removeClip( Clip * clip )
{
	bool removed = false;
	{
		auto guard = changesGuard();
		clipVector::iterator it = std::find( m_clips.begin(), m_clips.end(), clip );
		if( it != m_clips.end() )
		{
			m_clips.erase( it );
			removed = true;
		}
	}
	if( removed )
	{
		clip->removedFromTrack();
		if( Engine::getSong() )
		{
			Engine::getSong()->updateLength();
			Engine::getSong()->setModified();
		}
	}
}


void Track::deleteClips()
{
	while (!m_clips.empty())
	{
		delete m_clips.front();
	}
}




auto Track::getClip(std::size_t clipNum) -> Clip*
{
	if( clipNum < m_clips.size() )
	{
		return m_clips[clipNum];
	}
	printf( "called Track::getClip( %zu ), "
			"but Clip %zu doesn't exist\n", clipNum, clipNum );
	return createClip( clipNum * TimePos::ticksPerBar() );

}




int Track::getClipNum( const Clip * clip )
{
//	for( int i = 0; i < getTrackContentWidget()->numOfClips(); ++i )
	clipVector::iterator it = std::find( m_clips.begin(), m_clips.end(), clip );
	if( it != m_clips.end() )
	{
/*		if( getClip( i ) == _clip )
		{
			return i;
		}*/
		return it - m_clips.begin();
	}
	qWarning( "Track::getClipNum(...) -> _clip not found!\n" );
	return 0;
}




void Track::getClipsInRange( clipVector & clipV, const TimePos & start,
							const TimePos & end )
{
	for( Clip* clip : m_clips )
	{
		int s = clip->startPosition();
		int e = clip->endPosition();
		if( ( s <= end ) && ( e >= start ) )
		{
			// Clip is within given range
			// Insert sorted by Clip's position
			clipV.insert(std::upper_bound(clipV.begin(), clipV.end(), clip, Clip::comparePosition),
						clip);
		}
	}
}




void Track::swapPositionOfClips( int clipNum1, int clipNum2 )
{
	qSwap( m_clips[clipNum1], m_clips[clipNum2] );

	const TimePos pos = m_clips[clipNum1]->startPosition();

	m_clips[clipNum1]->movePosition( m_clips[clipNum2]->startPosition() );
	m_clips[clipNum2]->movePosition( pos );
}




void Track::createClipsForPattern(int pattern)
{
	while( numOfClips() < pattern + 1 )
	{
		TimePos position = TimePos( numOfClips(), 0 );
		Clip * clip = createClip( position );
		clip->changeLength( TimePos( 1, 0 ) );
	}
}




//! @todo If we stepped through this list last to first, and the list was in ascending order by Clip time, once we hit
//! a Clip that was earlier than the insert time, we could fall out of the loop early.
void Track::insertBar( const TimePos & pos )
{
	// we'll increase the position of every Clip, positioned behind pos, by
	// one bar
	for (const auto& clip : m_clips)
	{
		if (clip->startPosition() >= pos)
		{
			clip->movePosition(clip->startPosition() + TimePos::ticksPerBar());
		}
	}

	if (m_inlineAutomationTrack)
	{
		const int cutTick = pos.getTicks();
		const int barTicks = TimePos::ticksPerBar();
		for (Clip* clip : m_inlineAutomationTrack->getClips())
		{
			auto* ac = dynamic_cast<AutomationClip*>(clip);
			if (!ac || !ac->hasAutomation()) { continue; }
			const auto& tm = ac->getTimeMap();
			AutomationClip::timeMap shifted;
			bool changed = false;
			for (auto it = tm.constBegin(); it != tm.constEnd(); ++it)
			{
				const int oldPos = POS(it);
				const int newPos = (oldPos >= cutTick) ? (oldPos + barTicks) : oldPos;
				if (newPos != oldPos) { changed = true; }
				AutomationNode node(ac, INVAL(it), OUTVAL(it), newPos);
				node.setInTangent(INTAN(it));
				node.setOutTangent(OUTTAN(it));
				node.setLockedTangents(LOCKEDTAN(it));
				node.setCurve(CURVE(it));
				shifted[newPos] = node;
			}
			if (changed)
			{
				ac->replaceTimeMap(shifted);
				ac->changeLength(std::max(TimePos(4, 0), ac->timeMapLength()));
			}
		}
	}
}




void Track::removeBar( const TimePos & pos )
{
	// we'll decrease the position of every Clip, positioned behind pos, by
	// one bar
	for (const auto& clip : m_clips)
	{
		if (clip->startPosition() >= pos)
		{
			clip->movePosition(clip->startPosition() - TimePos::ticksPerBar());
		}
	}

	if (m_inlineAutomationTrack)
	{
		const int barTicks = TimePos::ticksPerBar();
		const int cutTick = pos.getTicks();
		const int keepBefore = std::max(0, cutTick - barTicks);
		const int shiftFrom = std::max(cutTick, barTicks);
		for (Clip* clip : m_inlineAutomationTrack->getClips())
		{
			auto* ac = dynamic_cast<AutomationClip*>(clip);
			if (!ac || !ac->hasAutomation()) { continue; }
			const auto& tm = ac->getTimeMap();
			AutomationClip::timeMap shifted;
			bool changed = false;
			for (auto it = tm.constBegin(); it != tm.constEnd(); ++it)
			{
				const int oldPos = POS(it);
				if (oldPos < keepBefore)
				{
					shifted[oldPos] = it.value();
				}
				else if (oldPos >= shiftFrom)
				{
					const int newPos = oldPos - barTicks;
					changed = true;
					AutomationNode node(ac, INVAL(it), OUTVAL(it), newPos);
					node.setInTangent(INTAN(it));
					node.setOutTangent(OUTTAN(it));
					node.setLockedTangents(LOCKEDTAN(it));
					node.setCurve(CURVE(it));
					shifted[newPos] = node;
				}
				else
				{
					changed = true;
				}
			}
			if (changed)
			{
				ac->replaceTimeMap(shifted);
				ac->changeLength(std::max(TimePos(4, 0), ac->timeMapLength()));
			}
		}
	}
}




bar_t Track::length() const
{
	// find last end-position
	tick_t last = 0;
	for (const auto& clip : m_clips)
	{
		if (Engine::getSong()->isExporting() && clip->isMuted())
		{
			continue;
		}

		const tick_t cur = clip->endPosition();
		if( cur > last )
		{
			last = cur;
		}
	}

	return last / TimePos::ticksPerBar();
}



void Track::toggleSolo()
{
	const TrackContainer::TrackList & tl = m_trackContainer->tracks();

	bool soloBefore = false;
	for (const auto& track : tl)
	{
		if (track != this)
		{
			if (track->m_soloModel.value())
			{
				soloBefore = true;
				break;
			}
		}
	}

	const bool solo = m_soloModel.value();
	// Should we use the new behavior of solo or the older/legacy one?
	const bool soloLegacyBehavior = ConfigManager::inst()->value("app", "sololegacybehavior", "0").toInt();

	for (const auto& track : tl)
	{
		if (solo)
		{
			// save mute-state in case no track was solo before
			if (!soloBefore)
			{
				track->m_mutedBeforeSolo = track->isMuted();
			}
			// Don't mute AutomationTracks (keep their original state) unless we are on the sololegacybehavior mode
			if (track == this)
			{
				track->setMuted(false);
			}
			else if (soloLegacyBehavior || track->type() != Type::Automation)
			{
				track->setMuted(true);
			}
			if (track != this)
			{
				track->m_soloModel.setValue(false);
			}
		}
		else if (!soloBefore)
		{
			// Unless we are on the sololegacybehavior mode, only restores the
			// mute state if the track isn't an Automation Track
			if (soloLegacyBehavior || track->type() != Type::Automation)
			{
				track->setMuted(track->m_mutedBeforeSolo);
			}
		}
	}
}

void Track::setColor(const std::optional<QColor>& color)
{
	m_color = color;
	emit colorChanged();
}

BoolModel *Track::getMutedModel()
{
	return &m_mutedModel;
}


bool Track::hasInlineAutomations() const
{
	return m_inlineAutomationTrack && !m_inlineAutomationTrack->getClips().empty();
}


std::vector<AutomationClip*> Track::inlineAutomations() const
{
	std::vector<AutomationClip*> result;
	if (!m_inlineAutomationTrack) { return result; }
	for (Clip* clip : m_inlineAutomationTrack->getClips())
	{
		if (auto* ac = dynamic_cast<AutomationClip*>(clip))
		{
			result.push_back(ac);
		}
	}
	return result;
}


AutomationClip* Track::inlineAutomationForModel(const AutomatableModel* model) const
{
	if (!model || !m_inlineAutomationTrack) { return nullptr; }
	for (Clip* clip : m_inlineAutomationTrack->getClips())
	{
		if (auto* ac = dynamic_cast<AutomationClip*>(clip))
		{
			for (const auto& obj : ac->objects())
			{
				if (obj == model) { return ac; }
			}
		}
	}
	return nullptr;
}


AutomationClip* Track::ensureInlineAutomation(AutomatableModel* model)
{
	if (!model || !supportsInlineAutomation()) { return nullptr; }

	if (auto* existing = inlineAutomationForModel(model))
	{
		setActiveInlineAutomation(existing);
		return existing;
	}

	AutomationClip* clip = nullptr;
	{
		auto guard = changesGuard();
		if (!m_inlineAutomationTrack)
		{
			m_inlineAutomationTrack = new AutomationTrack(m_trackContainer, true);
		}
		clip = new AutomationClip(m_inlineAutomationTrack);
		clip->setProgressionType(AutomationClip::ProgressionType::Linear);
		clip->setAutoResize(false);
		clip->movePosition(TimePos(0));
		clip->changeLength(TimePos(4, 0));
		clip->addObject(model);
	}

	m_activeInlineAutomation = clip;
	if (auto* song = Engine::getSong())
	{
		song->setModified();
	}
	emit inlineAutomationsChanged();
	emit activeInlineAutomationChanged();
	return clip;
}


void Track::removeInlineAutomation(AutomationClip* clip)
{
	if (!clip || !m_inlineAutomationTrack) { return; }

	const auto& clips = m_inlineAutomationTrack->getClips();
	if (std::find(clips.begin(), clips.end(), clip) == clips.end()) { return; }

	const bool wasActive = (m_activeInlineAutomation == clip);
	{
		auto guard = changesGuard();
		if (wasActive)
		{
			m_activeInlineAutomation = nullptr;
		}
		delete clip;
	}

	if (wasActive)
	{
		const auto remaining = inlineAutomations();
		m_activeInlineAutomation = remaining.empty() ? nullptr : remaining.front();
	}

	if (auto* song = Engine::getSong())
	{
		song->setModified();
	}
	emit inlineAutomationsChanged();
	if (wasActive)
	{
		emit activeInlineAutomationChanged();
	}
}


void Track::clearInlineAutomations()
{
	if (!m_inlineAutomationTrack) { return; }
	const bool hadAny = !m_inlineAutomationTrack->getClips().empty();
	{
		auto guard = changesGuard();
		m_activeInlineAutomation = nullptr;
		m_inlineAutomationTrack->deleteClips();
	}
	if (hadAny)
	{
		emit inlineAutomationsChanged();
		emit activeInlineAutomationChanged();
	}
}


AutomationClip* Track::activeInlineAutomation() const
{
	if (m_activeInlineAutomation) { return m_activeInlineAutomation; }
	if (m_inlineAutomationTrack)
	{
		for (Clip* clip : m_inlineAutomationTrack->getClips())
		{
			if (auto* ac = dynamic_cast<AutomationClip*>(clip))
			{
				return ac;
			}
		}
	}
	return nullptr;
}


void Track::setActiveInlineAutomation(AutomationClip* clip)
{
	if (m_activeInlineAutomation == clip) { return; }
	if (clip && m_inlineAutomationTrack)
	{
		const auto& clips = m_inlineAutomationTrack->getClips();
		if (std::find(clips.begin(), clips.end(), clip) == clips.end()) { return; }
	}
	else if (clip)
	{
		return;
	}
	m_activeInlineAutomation = clip;
	emit activeInlineAutomationChanged();
}


void Track::cycleInlineAutomation(int delta)
{
	const auto list = inlineAutomations();
	if (list.empty()) { return; }

	const auto* current = activeInlineAutomation();
	int idx = 0;
	for (int i = 0; i < static_cast<int>(list.size()); ++i)
	{
		if (list[i] == current)
		{
			idx = i;
			break;
		}
	}
	const int n = static_cast<int>(list.size());
	const int nextIdx = ((idx + delta) % n + n) % n;
	setActiveInlineAutomation(list[nextIdx]);
}


void Track::loadInlineAutomations(const QDomElement& element)
{
	if (!supportsInlineAutomation()) { return; }

	{
		auto guard = changesGuard();
		if (!m_inlineAutomationTrack)
		{
			m_inlineAutomationTrack = new AutomationTrack(m_trackContainer, true);
		}

		QDomNode node = element.firstChild();
		while (!node.isNull())
		{
			if (node.isElement() && node.nodeName() == AutomationClip::classNodeName())
			{
				auto* clip = new AutomationClip(m_inlineAutomationTrack);
				clip->restoreState(node.toElement());
				clip->setAutoResize(false);
			}
			node = node.nextSibling();
		}
	}

	const auto list = inlineAutomations();
	m_activeInlineAutomation = list.empty() ? nullptr : list.front();
	emit inlineAutomationsChanged();
	emit activeInlineAutomationChanged();
}

void Track::setName(const QString& newName)
{
	if (m_name != newName)
	{
		m_name = newName;

		if (auto song = Engine::getSong())
		{
			song->setModified();
		}
		
		emit nameChanged();
	}
}

} // namespace lmms
