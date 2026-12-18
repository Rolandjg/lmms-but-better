/*
 * Engine.cpp - implementation of LMMS' engine-system
 *
 * Copyright (c) 2006-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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


#include "Engine.h"
#include <atomic>
#include <mutex>
#include "AudioEngine.h"
#include "ConfigManager.h"
#include "Mixer.h"
#include "Ladspa2LMMS.h"
#include "Lv2Manager.h"
#include "PatternStore.h"
#include "Plugin.h"
#include "PresetPreviewPlayHandle.h"
#include "ProjectJournal.h"
#include "Song.h"
#include "BandLimitedWave.h"
#include "Oscillator.h"

namespace lmms
{

float Engine::s_framesPerTick;
AudioEngine* Engine::s_audioEngine = nullptr;
Mixer * Engine::s_mixer = nullptr;
PatternStore * Engine::s_patternStore = nullptr;
Song * Engine::s_song = nullptr;
ProjectJournal * Engine::s_projectJournal = nullptr;
#ifdef LMMS_HAVE_LV2
std::atomic<Lv2Manager*> Engine::s_lv2Manager{nullptr};
#endif
std::atomic<Ladspa2LMMS*> Engine::s_ladspaManager{nullptr};
void* Engine::s_dndPluginKey = nullptr;

namespace
{
std::atomic<bool> s_engineInitialized{false};
std::mutex s_pluginManagerMutex;
} // namespace

#ifdef LMMS_HAVE_LV2
Lv2Manager* Engine::getLv2Manager()
{
	if (auto* mgr = s_lv2Manager.load(std::memory_order_acquire)) { return mgr; }
	if (!s_engineInitialized.load(std::memory_order_acquire)) { return nullptr; }
	std::lock_guard<std::mutex> lock(s_pluginManagerMutex);
	if (auto* mgr = s_lv2Manager.load(std::memory_order_relaxed)) { return mgr; }
	if (s_engineInitialized.load(std::memory_order_relaxed))
	{
		auto* mgr = new Lv2Manager;
		mgr->initPlugins();
		s_lv2Manager.store(mgr, std::memory_order_release);
		return mgr;
	}
	return nullptr;
}
#endif

Ladspa2LMMS* Engine::getLADSPAManager()
{
	if (auto* mgr = s_ladspaManager.load(std::memory_order_acquire)) { return mgr; }
	if (!s_engineInitialized.load(std::memory_order_acquire)) { return nullptr; }
	std::lock_guard<std::mutex> lock(s_pluginManagerMutex);
	if (auto* mgr = s_ladspaManager.load(std::memory_order_relaxed)) { return mgr; }
	if (s_engineInitialized.load(std::memory_order_relaxed))
	{
		auto* mgr = new Ladspa2LMMS;
		s_ladspaManager.store(mgr, std::memory_order_release);
		return mgr;
	}
	return nullptr;
}




void Engine::init( bool renderOnly )
{
	Engine *engine = inst();

	// Oscillator wavetables and BandLimitedWave are initialized lazily on first use
	// (and pre-warmed asynchronously after the main window is shown in GUI mode),
	// so startup never blocks or contends for CPU on wavetable generation.

	emit engine->initProgress(tr("Initializing data structures"));
	s_projectJournal = new ProjectJournal;
	s_audioEngine = new AudioEngine( renderOnly );
	s_song = new Song;
	s_mixer = new Mixer;
	s_patternStore = new PatternStore;

	// LADSPA and LV2 managers are initialized lazily on first access in
	// getLADSPAManager() / getLv2Manager() so startup never dlopens unused plugins.
	s_engineInitialized.store(true, std::memory_order_release);

	s_projectJournal->setJournalling( true );

	emit engine->initProgress(tr("Opening audio and midi devices"));
	s_audioEngine->initDevices();

	PresetPreviewPlayHandle::init();

	emit engine->initProgress(tr("Launching audio engine threads"));
	s_audioEngine->startProcessing();
}




void Engine::destroy()
{
	s_engineInitialized.store(false, std::memory_order_release);
	s_projectJournal->stopAllJournalling();
	s_audioEngine->stopProcessing();

	PresetPreviewPlayHandle::cleanup();

	s_song->clearProject();

	deleteHelper( &s_patternStore );

	deleteHelper( &s_mixer );
	deleteHelper( &s_audioEngine );

	{
		std::lock_guard<std::mutex> lock(s_pluginManagerMutex);
#ifdef LMMS_HAVE_LV2
		delete s_lv2Manager.exchange(nullptr, std::memory_order_acq_rel);
#endif
		delete s_ladspaManager.exchange(nullptr, std::memory_order_acq_rel);
	}

	//delete ConfigManager::inst();
	deleteHelper( &s_projectJournal );

	deleteHelper( &s_song );

	delete ConfigManager::inst();

	// The oscillator FFT plans remain throughout the application lifecycle
	// due to being expensive to create, and being used whenever a userwave form is changed
	Oscillator::destroyFFTPlans();
}




float Engine::framesPerTick(sample_rate_t sampleRate)
{
	return sampleRate * 60.0f * 4 /
			DefaultTicksPerBar / s_song->getTempo();
}




void Engine::updateFramesPerTick()
{
	s_framesPerTick = s_audioEngine->outputSampleRate() * 60.0f * 4 / DefaultTicksPerBar / s_song->getTempo();
}




void Engine::setDndPluginKey(void *newKey)
{
	Q_ASSERT(static_cast<Plugin::Descriptor::SubPluginFeatures::Key*>(newKey));
	s_dndPluginKey = newKey;
}




void *Engine::pickDndPluginKey()
{
	return s_dndPluginKey;
}




Engine * Engine::s_instanceOfMe = nullptr;

} // namespace lmms
