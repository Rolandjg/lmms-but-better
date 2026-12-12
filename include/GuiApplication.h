/*
 * GuiApplication.h
 *
 * Copyright (c) 2014 Lukas W <lukaswhl/at/gmail.com>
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

#ifndef LMMS_GUI_GUI_APPLICATION_H
#define LMMS_GUI_GUI_APPLICATION_H

#include <memory>

#include <QDomDocument>
#include <QDomElement>
#include <QElapsedTimer>
#include <QObject>

#include "lmms_export.h"
#include "lmmsconfig.h"

class QLabel;
class QSplashScreen;
class QSocketNotifier;

namespace lmms::gui
{

class AutomationEditorWindow;
class ControllerRackView;
class MixerView;
class MainWindow;
class MicrotunerConfig;
class PatternEditorWindow;
class PianoRollWindow;
class ProjectNotes;
class SongEditorWindow;

class LMMS_EXPORT GuiApplication : public QObject
{
	Q_OBJECT;
public:
	explicit GuiApplication();
	~GuiApplication() override;

	static GuiApplication* instance();

	//! @brief Called from main when SIGINT is fired
	//!
	//! Unix signal handlers can only call async-signal-safe functions:
	//! `write(fd)` -> `QSocketNotifier` -> `SLOT sigintOccurred()`
	//!
	//! @see https://doc.qt.io/qt-6/unix-signals.html
	static void sigintHandler(int);

	static bool isWayland();
#ifdef LMMS_BUILD_WIN32
	//! @brief Returns the Windows System font.
	static QFont getWin32SystemFont();
#endif

	void createSocketNotifier();

	MainWindow* mainWindow() { return m_mainWindow; }
	MixerView* mixerView() { return m_mixerView; }
	SongEditorWindow* songEditor() { return m_songEditor; }
	PatternEditorWindow* patternEditor() { return m_patternEditor; }
	PianoRollWindow* pianoRoll();
	PianoRollWindow* pianoRollIfCreated() const { return m_pianoRoll; }
	ProjectNotes* getProjectNotes();
	ProjectNotes* projectNotesIfCreated() const { return m_projectNotes; }
	MicrotunerConfig* getMicrotunerConfig();
	AutomationEditorWindow* automationEditor();
	AutomationEditorWindow* automationEditorIfCreated() const { return m_automationEditor; }
	ControllerRackView* getControllerRackView() { return m_controllerRackView; }

	void setPendingPianoRollState(const QDomElement& el);
	void setPendingAutomationEditorState(const QDomElement& el);
	void setPendingProjectNotesState(const QDomElement& el);
	QDomElement pendingPianoRollState() const { return m_pendingPianoRoll.documentElement(); }
	QDomElement pendingAutomationEditorState() const { return m_pendingAutomationEditor.documentElement(); }
	QDomElement pendingProjectNotesState() const { return m_pendingProjectNotes.documentElement(); }
	void clearPendingEditorStates();

	//! File descriptors for unix socketpair, used to receive SIGINT
	static inline int s_sigintFd[2];

signals:
	void currentMidiClipChanged();
	void currentAutomationClipChanged();

public slots:
	void displayInitProgress(const QString &msg);

private slots:
	void childDestroyed(QObject *obj);
	void sigintOccurred();

private:
	static GuiApplication* s_instance;

	MainWindow* m_mainWindow = nullptr;
	MixerView* m_mixerView = nullptr;
	SongEditorWindow* m_songEditor = nullptr;
	AutomationEditorWindow* m_automationEditor = nullptr;
	PatternEditorWindow* m_patternEditor = nullptr;
	PianoRollWindow* m_pianoRoll = nullptr;
	ProjectNotes* m_projectNotes = nullptr;
	MicrotunerConfig* m_microtunerConfig = nullptr;
	ControllerRackView* m_controllerRackView = nullptr;
	QDomDocument m_pendingPianoRoll;
	QDomDocument m_pendingAutomationEditor;
	QDomDocument m_pendingProjectNotes;
	std::unique_ptr<QSplashScreen> m_splashScreen;
	QLabel* m_loadingProgressLabel = nullptr;
	QElapsedTimer m_initTimer;
	qint64 m_lastSplashUpdateMs = -1;
	bool m_initializing = false;
	QSocketNotifier* m_sigintNotifier = nullptr;
};

// Short-hand function
LMMS_EXPORT GuiApplication* getGUI();

} // namespace lmms::gui

#endif // LMMS_GUI_GUI_APPLICATION_H
