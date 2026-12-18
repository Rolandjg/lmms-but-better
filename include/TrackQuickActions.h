/*
 * TrackQuickActions.h - quick automation track and effect picker helpers for tracks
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

#ifndef LMMS_GUI_TRACK_QUICK_ACTIONS_H
#define LMMS_GUI_TRACK_QUICK_ACTIONS_H

#include <QDialog>
#include <QIcon>
#include <QPointer>
#include <QString>
#include <vector>

#include "Plugin.h"
#include "lmms_export.h"

class QButtonGroup;
class QDialogButtonBox;
class QLineEdit;
class QMenu;
class QTableView;
class QVBoxLayout;

namespace lmms
{

class AutomatableModel;
class AutomationTrack;
class Clip;
class Effect;
class Track;

namespace gui
{

class EffectRackView;
class TrackView;

//! One automatable parameter belonging to a track (instrument param/macro, track control, effect param, etc.)
struct LMMS_EXPORT AutomatableParamEntry
{
	QPointer<AutomatableModel> model;
	QString name;
	QString group;
	QString category;
	bool automated = false;
};

//! One installed effect plugin available to add to a track
struct LMMS_EXPORT QuickEffectEntry
{
	Plugin::Descriptor::SubPluginFeatures::Key key;
	QString name;
	QString type; //!< "LMMS", "LV2", "VST3", "LADSPA", "VST", ...
	QIcon icon;
};

//! Collect all automatable parameters reachable from @p track (instrument parameters & macros,
//! track controls, track effects, sound shaping, mixer channel effects, MIDI CC).
LMMS_EXPORT std::vector<AutomatableParamEntry> collectTrackAutomatableParameters(Track* track);

//! Collect all installed effect plugins sorted alphabetically by display name.
LMMS_EXPORT std::vector<QuickEffectEntry> collectAvailableEffects();

//! Returns true if @p track owns an EffectChain (InstrumentTrack or SampleTrack).
LMMS_EXPORT bool trackSupportsEffects(const Track* track);

//! Returns the EffectRackView for @p trackView, or nullptr if the track has no effect chain.
LMMS_EXPORT EffectRackView* effectRackForTrackView(TrackView* trackView);

//! Creates a new AutomationTrack directly below @p sourceView, linked to @p model.
//! When @p alignedClip is given, the new AutomationClip starts at the exact position and matches
//! the exact length of @p alignedClip (or binds to the same pattern clip in PatternStore).
LMMS_EXPORT AutomationTrack* createAutomationTrackForModel(
	TrackView* sourceView, AutomatableModel* model, Clip* alignedClip = nullptr);

//! Searchable, categorized dialog matching EffectSelectDialog's native LMMS UI to pick
//! an automatable parameter/macro on a track.
class LMMS_EXPORT TrackAutomationDialog : public QDialog
{
	Q_OBJECT
public:
	explicit TrackAutomationDialog(Track* track, QWidget* parent = nullptr);

	AutomatableModel* selectedModel() const { return m_selectedModel.data(); }

	//! Exposed for tests
	void setCategoryFilter(const QString& category);
	void setQuery(const QString& query);
	int visibleCount() const;
	QString visibleName(int row) const;
	void acceptRow(int row);

protected:
	bool eventFilter(QObject* watched, QEvent* event) override;

private:
	void rebuildCategoryButtons(QVBoxLayout* leftLayout);
	void refilter();
	void acceptCurrent();

	class ParamTableModel;

	std::vector<AutomatableParamEntry> m_allEntries;
	QString m_activeCategory;
	QPointer<AutomatableModel> m_selectedModel;

	QLineEdit* m_filterEdit = nullptr;
	QButtonGroup* m_categoryGroup = nullptr;
	QTableView* m_paramList = nullptr;
	ParamTableModel* m_tableModel = nullptr;
	QDialogButtonBox* m_buttonBox = nullptr;
};

//! Open TrackAutomationDialog for @p sourceView's track and create the automation track below it.
//! If @p alignedClip is given, aligns the automation clip with @p alignedClip.
LMMS_EXPORT AutomationTrack* quickAddAutomationTrack(TrackView* sourceView, Clip* alignedClip = nullptr);

//! Open LMMS's native EffectSelectDialog for @p trackView, add the chosen effect, and open its GUI immediately.
LMMS_EXPORT Effect* quickAddEffectToTrack(TrackView* trackView, const QString& initialTypeFilter = QString());

//! Instantiate @p key onto @p trackView's EffectChain and open its GUI immediately.
LMMS_EXPORT Effect* addEffectKeyToTrack(
	TrackView* trackView, const Plugin::Descriptor::SubPluginFeatures::Key& key);

//! Build the "Add effect" submenu (All / LMMS / LV2 / VST3 / ...) for a track's gear menu.
//! Returns nullptr if the track does not support effects.
LMMS_EXPORT QMenu* buildQuickAddEffectMenu(TrackView* trackView, QWidget* parent);

} // namespace gui
} // namespace lmms

#endif // LMMS_GUI_TRACK_QUICK_ACTIONS_H
