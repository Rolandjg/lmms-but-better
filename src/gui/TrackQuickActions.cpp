/*
 * TrackQuickActions.cpp - quick automation track and effect picker helpers for tracks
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

#include "TrackQuickActions.h"

#include <algorithm>
#include <limits>
#include <unordered_set>

#include <QAbstractTableModel>
#include <QButtonGroup>
#include <QDialogButtonBox>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QTableView>
#include <QVBoxLayout>

#include "AudioBusHandle.h"
#include "AutomatableModel.h"
#include "AutomationClip.h"
#include "AutomationTrack.h"
#include "Clip.h"
#include "CommandPalette.h"
#include "Effect.h"
#include "EffectChain.h"
#include "EffectControls.h"
#include "EffectRackView.h"
#include "EffectSelectDialog.h"
#include "Engine.h"
#include "Instrument.h"
#include "InstrumentFunctions.h"
#include "InstrumentSoundShaping.h"
#include "InstrumentTrack.h"
#include "InstrumentTrackView.h"
#include "InstrumentTrackWindow.h"
#include "LinkedModelGroups.h"
#include "Midi.h"
#include "Mixer.h"
#include "PatternStore.h"
#include "PatternTrack.h"
#include "Piano.h"
#include "PluginFactory.h"
#include "SampleTrack.h"
#include "SampleTrackView.h"
#include "SampleTrackWindow.h"
#include "Song.h"
#include "Track.h"
#include "TrackContainer.h"
#include "TrackContainerView.h"
#include "TrackView.h"
#include "embed.h"

namespace lmms::gui
{

namespace
{

QString formatModelValue(const AutomatableModel* model)
{
	if (!model) { return {}; }
	if (dynamic_cast<const BoolModel*>(model))
	{
		return model->value<bool>() ? QObject::tr("On") : QObject::tr("Off");
	}
	if (const auto* combo = dynamic_cast<const ComboBoxModel*>(model))
	{
		const QString text = combo->currentText();
		if (!text.isEmpty()) { return text; }
	}
	if (dynamic_cast<const IntModel*>(model))
	{
		return QString::number(model->value<int>());
	}
	return QString::number(static_cast<double>(model->value<float>()), 'g', 4);
}

void collectEffectChainModels(EffectChain* chain, const QString& groupPrefix, const QString& category,
	std::vector<AutomatableParamEntry>& out, std::unordered_set<const AutomatableModel*>& seen)
{
	if (!chain) { return; }

	auto addModel = [&](AutomatableModel* model, const QString& group, const QString& fallbackName = {}) {
		if (!model || model->isDefaultConstructed()) { return; }
		if (!seen.insert(model).second) { return; }
		QString name = model->displayName().trimmed();
		if (name.isEmpty()) { name = model->objectName().trimmed(); }
		if (name.isEmpty()) { name = fallbackName.trimmed(); }
		if (name.isEmpty()) { return; }
		out.push_back({model, name, group, category, model->isAutomated()});
	};

	auto walkTree = [&](auto&& self, QObject* obj, const QString& group) -> void {
		if (!obj) { return; }
		if (auto* am = dynamic_cast<AutomatableModel*>(obj))
		{
			addModel(am, group);
		}
		if (auto* lmg = dynamic_cast<LinkedModelGroups*>(obj))
		{
			if (auto* grp = lmg->getGroup(0))
			{
				grp->foreach_model([&](const std::string&, const LinkedModelGroup::ModelInfo& info) {
					addModel(info.m_model, group, info.m_name);
				});
			}
		}
		for (QObject* child : obj->children())
		{
			self(self, child, group);
		}
	};

	for (Effect* fx : chain->effects())
	{
		if (!fx) { continue; }
		const QString fxName = fx->displayName().trimmed().isEmpty()
			? QObject::tr("Effect") : fx->displayName().trimmed();
		const QString group = groupPrefix.isEmpty() ? fxName : QStringLiteral("%1 · %2").arg(groupPrefix, fxName);

		// Collect effect-specific controls first so knobs come before generic Wet/Dry & Bypass
		if (EffectControls* ctrls = fx->controls())
		{
			walkTree(walkTree, ctrls, group);
		}
		// Then Effect's own Wet/Dry, Enabled, Decay models
		for (QObject* child : fx->children())
		{
			if (child == fx->controls()) { continue; }
			walkTree(walkTree, child, group);
		}
	}
}

QStringList orderedEffectTypes(const std::vector<QuickEffectEntry>& effects)
{
	QStringList result = {QStringLiteral("LMMS"), QStringLiteral("LV2"), QStringLiteral("VST3")};
	const QStringList optionalOrder = {QStringLiteral("LADSPA"), QStringLiteral("VST")};
	for (const QString& opt : optionalOrder)
	{
		const bool hasAny = std::any_of(effects.begin(), effects.end(), [&](const QuickEffectEntry& e) {
			return e.type.compare(opt, Qt::CaseInsensitive) == 0;
		});
		if (hasAny && !result.contains(opt)) { result << opt; }
	}
	for (const auto& e : effects)
	{
		if (!e.type.isEmpty() && !result.contains(e.type, Qt::CaseInsensitive))
		{
			result << e.type;
		}
	}
	return result;
}

} // namespace


std::vector<AutomatableParamEntry> collectTrackAutomatableParameters(Track* track)
{
	std::vector<AutomatableParamEntry> result;
	if (!track) { return result; }

	std::unordered_set<const AutomatableModel*> seen;

	auto addModel = [&](AutomatableModel* model, const QString& group, const QString& category,
		const QString& fallbackName = {}) {
		if (!model || model->isDefaultConstructed()) { return; }
		if (!seen.insert(model).second) { return; }
		QString name = model->displayName().trimmed();
		if (name.isEmpty()) { name = model->objectName().trimmed(); }
		if (name.isEmpty()) { name = fallbackName.trimmed(); }
		if (name.isEmpty()) { return; }
		result.push_back({model, name, group, category, model->isAutomated()});
	};

	auto walkTree = [&](auto&& self, QObject* obj, const QString& group, const QString& category) -> void {
		if (!obj) { return; }
		if (dynamic_cast<Clip*>(obj) || dynamic_cast<Piano*>(obj)) { return; }
		if (auto* am = dynamic_cast<AutomatableModel*>(obj))
		{
			addModel(am, group, category);
		}
		if (auto* lmg = dynamic_cast<LinkedModelGroups*>(obj))
		{
			if (auto* grp = lmg->getGroup(0))
			{
				grp->foreach_model([&](const std::string&, const LinkedModelGroup::ModelInfo& info) {
					addModel(info.m_model, group, category, info.m_name);
				});
			}
		}
		for (QObject* child : obj->children())
		{
			self(self, child, group, category);
		}
	};

	const QString catInstrument = QObject::tr("Instrument");
	const QString catTrack = QObject::tr("Track");
	const QString catEffects = QObject::tr("Effects");
	const QString catShaping = QObject::tr("Env / LFO");
	const QString catMixer = QObject::tr("Mixer");
	const QString catMidiCc = QObject::tr("MIDI CC");

	if (auto* it = dynamic_cast<InstrumentTrack*>(track))
	{
		// 1. Instrument parameters & macros first
		if (Instrument* inst = it->instrument())
		{
			const QString instName = inst->displayName().trimmed().isEmpty()
				? catInstrument : inst->displayName().trimmed();
			const std::size_t startIdx = result.size();
			walkTree(walkTree, inst, instName, catInstrument);
			// Surface macro controls to the very top of large synth parameter lists (e.g. Vital)
			if (result.size() - startIdx > 16)
			{
				std::stable_partition(result.begin() + static_cast<std::ptrdiff_t>(startIdx), result.end(),
					[](const AutomatableParamEntry& entry) {
						return entry.name.contains(QLatin1String("macro"), Qt::CaseInsensitive);
					});
			}
		}

		// 2. Direct Track controls (Volume, Panning, Pitch, Swing, Mute, Solo, ...)
		for (QObject* child : it->children())
		{
			if (child == it->instrument()
				|| dynamic_cast<InstrumentSoundShaping*>(child)
				|| dynamic_cast<InstrumentFunctionArpeggio*>(child)
				|| dynamic_cast<InstrumentFunctionNoteStacking*>(child)
				|| dynamic_cast<Piano*>(child)
				|| dynamic_cast<Clip*>(child))
			{
				continue;
			}
			walkTree(walkTree, child, catTrack, catTrack);
		}

		// 3. Track FX chain
		if (auto* bus = it->audioBusHandle())
		{
			collectEffectChainModels(bus->effects(), QObject::tr("FX"), catEffects, result, seen);
		}

		// 4. Sound shaping (Envelope / Filter / LFO) & Functions (Arpeggio / Chords)
		for (QObject* child : it->children())
		{
			if (dynamic_cast<InstrumentSoundShaping*>(child))
			{
				walkTree(walkTree, child, QObject::tr("Env / Filter / LFO"), catShaping);
			}
			else if (dynamic_cast<InstrumentFunctionArpeggio*>(child))
			{
				walkTree(walkTree, child, QObject::tr("Arpeggio"), catShaping);
			}
			else if (dynamic_cast<InstrumentFunctionNoteStacking*>(child))
			{
				walkTree(walkTree, child, QObject::tr("Chords"), catShaping);
			}
		}

		// 5. Assigned Mixer Channel (when routed to a non-master channel)
		const int chIdx = it->mixerChannelModel()->value();
		if (chIdx > 0 && Engine::mixer() && chIdx < Engine::mixer()->numChannels())
		{
			if (auto* ch = Engine::mixer()->mixerChannel(chIdx))
			{
				const QString chPrefix = QObject::tr("Mixer Ch %1").arg(chIdx);
				collectEffectChainModels(&ch->m_fxChain, chPrefix, catEffects, result, seen);
				addModel(&ch->m_volumeModel, chPrefix, catMixer, QObject::tr("Volume"));
				addModel(&ch->m_muteModel, chPrefix, catMixer, QObject::tr("Mute"));
			}
		}

		// 6. MIDI CC rack knobs (parent is nullptr, so gather explicitly)
		for (int i = 0; i < MidiControllerCount; ++i)
		{
			if (FloatModel* cc = it->midiCCModel(i))
			{
				addModel(cc, catMidiCc, catMidiCc, QObject::tr("CC %1").arg(i));
			}
		}
	}
	else if (auto* st = dynamic_cast<SampleTrack*>(track))
	{
		for (QObject* child : st->children())
		{
			if (dynamic_cast<Clip*>(child)) { continue; }
			walkTree(walkTree, child, catTrack, catTrack);
		}
		if (auto* bus = st->audioBusHandle())
		{
			collectEffectChainModels(bus->effects(), QObject::tr("FX"), catEffects, result, seen);
		}
		const int chIdx = st->mixerChannelModel()->value();
		if (chIdx > 0 && Engine::mixer() && chIdx < Engine::mixer()->numChannels())
		{
			if (auto* ch = Engine::mixer()->mixerChannel(chIdx))
			{
				const QString chPrefix = QObject::tr("Mixer Ch %1").arg(chIdx);
				collectEffectChainModels(&ch->m_fxChain, chPrefix, catEffects, result, seen);
				addModel(&ch->m_volumeModel, chPrefix, catMixer, QObject::tr("Volume"));
				addModel(&ch->m_muteModel, chPrefix, catMixer, QObject::tr("Mute"));
			}
		}
	}
	else
	{
		walkTree(walkTree, track, catTrack, catTrack);
	}

	return result;
}


std::vector<QuickEffectEntry> collectAvailableEffects()
{
	std::vector<QuickEffectEntry> entries;
	for (const auto* desc : getPluginFactory()->descriptors(Plugin::Type::Effect))
	{
		if (!desc) { continue; }
		if (desc->subPluginFeatures)
		{
			Plugin::Descriptor::SubPluginFeatures::KeyList keys;
			desc->subPluginFeatures->listSubPluginKeys(desc, keys);
			const QString type = QString::fromUtf8(desc->displayName);
			const QIcon fallbackIcon = desc->logo ? desc->logo->icon() : QIcon();
			for (const auto& key : keys)
			{
				const PixmapLoader* keyLogo = key.logo();
				entries.push_back({key, key.displayName(), type, keyLogo ? keyLogo->icon() : fallbackIcon});
			}
		}
		else
		{
			const Plugin::Descriptor::SubPluginFeatures::Key key(desc, desc->name);
			const QIcon icon = desc->logo ? desc->logo->icon() : embed::getIcon("effect_plugin");
			entries.push_back({key, QString::fromUtf8(desc->displayName), QStringLiteral("LMMS"), icon});
		}
	}

	std::sort(entries.begin(), entries.end(), [](const QuickEffectEntry& a, const QuickEffectEntry& b) {
		const int cmp = QString::compare(a.name, b.name, Qt::CaseInsensitive);
		if (cmp != 0) { return cmp < 0; }
		return QString::compare(a.type, b.type, Qt::CaseInsensitive) < 0;
	});
	return entries;
}


bool trackSupportsEffects(const Track* track)
{
	return dynamic_cast<const InstrumentTrack*>(track) != nullptr
		|| dynamic_cast<const SampleTrack*>(track) != nullptr;
}


EffectRackView* effectRackForTrackView(TrackView* trackView)
{
	if (!trackView) { return nullptr; }
	if (auto* itv = dynamic_cast<InstrumentTrackView*>(trackView))
	{
		if (auto* win = itv->getInstrumentTrackWindow()) { return win->effectRackView(); }
	}
	else if (auto* stv = dynamic_cast<SampleTrackView*>(trackView))
	{
		if (auto* win = stv->getSampleTrackWindow()) { return win->effectRackView(); }
	}
	return nullptr;
}


AutomationTrack* createAutomationTrackForModel(TrackView* sourceView, AutomatableModel* model, Clip* alignedClip)
{
	if (!sourceView || !model) { return nullptr; }
	Track* sourceTrack = sourceView->getTrack();
	TrackContainerView* containerView = sourceView->trackContainerView();
	if (!sourceTrack || !containerView) { return nullptr; }
	TrackContainer* tc = sourceTrack->trackContainer();
	if (!tc) { return nullptr; }

	auto* autoTrack = dynamic_cast<AutomationTrack*>(Track::create(Track::Type::Automation, tc));
	if (!autoTrack) { return nullptr; }

	const QString paramName = model->displayName().trimmed().isEmpty()
		? QObject::tr("Automation") : model->displayName().trimmed();
	const QString trackName = sourceTrack->name().trimmed();
	if (!trackName.isEmpty() && !paramName.startsWith(trackName, Qt::CaseInsensitive))
	{
		autoTrack->setName(QStringLiteral("%1 — %2").arg(trackName, paramName));
	}
	else
	{
		autoTrack->setName(paramName);
	}
	if (sourceTrack->color().has_value())
	{
		autoTrack->setColor(sourceTrack->color());
	}

	if (tc == Engine::patternStore())
	{
		int clipIdx = Engine::patternStore()->currentPattern();
		if (alignedClip)
		{
			const int foundIdx = sourceTrack->getClipNum(alignedClip);
			if (foundIdx >= 0) { clipIdx = foundIdx; }
		}
		if (clipIdx >= 0 && clipIdx < autoTrack->numOfClips())
		{
			if (auto* autoClip = dynamic_cast<AutomationClip*>(autoTrack->getClip(clipIdx)))
			{
				autoClip->addObject(model);
				autoClip->setName(paramName);
			}
		}
	}
	else
	{
		TimePos startPos(0);
		TimePos length(4, 0);

		if (alignedClip)
		{
			startPos = alignedClip->startPosition();
			length = alignedClip->length().getTicks() > 0 ? alignedClip->length() : TimePos(1, 0);
		}
		else if (!sourceTrack->getClips().empty())
		{
			tick_t minStart = std::numeric_limits<tick_t>::max();
			tick_t maxEnd = 0;
			for (const Clip* c : sourceTrack->getClips())
			{
				if (!c) { continue; }
				minStart = std::min(minStart, c->startPosition().getTicks());
				maxEnd = std::max(maxEnd, c->endPosition().getTicks());
			}
			if (minStart < std::numeric_limits<tick_t>::max() && maxEnd > minStart)
			{
				startPos = TimePos(minStart);
				length = TimePos(std::max<tick_t>(TimePos::ticksPerBar(), maxEnd - minStart));
			}
		}

		if (auto* autoClip = dynamic_cast<AutomationClip*>(autoTrack->createClip(startPos)))
		{
			autoClip->addObject(model);
			autoClip->setAutoResize(false);
			autoClip->changeLength(length);
			autoClip->setName(paramName);
		}
	}

	if (TrackView* autoView = containerView->createTrackView(autoTrack))
	{
		const int sourceIdx = containerView->trackViews().indexOf(sourceView);
		if (sourceIdx >= 0)
		{
			containerView->moveTrackView(autoView, sourceIdx + 1);
		}
		containerView->scrollToTrackView(autoView);
	}

	if (Engine::getSong())
	{
		Engine::getSong()->setModified();
	}
	return autoTrack;
}


/*
	TrackAutomationDialog - mirrors EffectSelectDialog's native LMMS layout and theme styling
*/

class TrackAutomationDialog::ParamTableModel : public QAbstractTableModel
{
public:
	explicit ParamTableModel(const std::vector<AutomatableParamEntry>& entries, QObject* parent = nullptr)
		: QAbstractTableModel(parent)
		, m_entries(entries)
	{
	}

	void setIndices(std::vector<std::size_t> indices)
	{
		beginResetModel();
		m_indices = std::move(indices);
		endResetModel();
	}

	int rowCount(const QModelIndex& parent = QModelIndex()) const override
	{
		return parent.isValid() ? 0 : static_cast<int>(m_indices.size());
	}

	int columnCount(const QModelIndex& parent = QModelIndex()) const override
	{
		return parent.isValid() ? 0 : 3;
	}

	QVariant headerData(int section, Qt::Orientation orientation, int role) const override
	{
		if (orientation == Qt::Horizontal && role == Qt::DisplayRole)
		{
			switch (section)
			{
			case 0: return QObject::tr("Parameter");
			case 1: return QObject::tr("Source");
			case 2: return QObject::tr("Value");
			default: return {};
			}
		}
		return {};
	}

	const AutomatableParamEntry* entryAt(int row) const
	{
		if (row < 0 || row >= static_cast<int>(m_indices.size())) { return nullptr; }
		return &m_entries[m_indices[static_cast<std::size_t>(row)]];
	}

	QVariant data(const QModelIndex& index, int role) const override
	{
		if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(m_indices.size()))
		{
			return {};
		}
		const auto& entry = m_entries[m_indices[static_cast<std::size_t>(index.row())]];
		if (role == Qt::DisplayRole)
		{
			switch (index.column())
			{
			case 0: return entry.automated ? entry.name + QObject::tr(" (automated)") : entry.name;
			case 1: return entry.group;
			case 2: return formatModelValue(entry.model);
			default: return {};
			}
		}
		if (role == Qt::TextAlignmentRole && index.column() == 2)
		{
			return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
		}
		return {};
	}

private:
	const std::vector<AutomatableParamEntry>& m_entries;
	std::vector<std::size_t> m_indices;
};


TrackAutomationDialog::TrackAutomationDialog(Track* track, QWidget* parent)
	: QDialog(parent)
	, m_allEntries(collectTrackAutomatableParameters(track))
{
	const QString trackName = track ? track->name() : tr("Track");
	setWindowTitle(tr("Add automation track — %1").arg(trackName));
	setWindowIcon(embed::getIcon("add_automation"));
	resize(640, 480);

	auto* mainLayout = new QHBoxLayout(this);

	auto* leftSectionLayout = new QVBoxLayout();
	m_categoryGroup = new QButtonGroup(this);
	m_categoryGroup->setExclusive(true);
	rebuildCategoryButtons(leftSectionLayout);
	leftSectionLayout->addStretch();
	mainLayout->addLayout(leftSectionLayout);

	m_filterEdit = new QLineEdit(this);
	m_filterEdit->setFocus();
	m_filterEdit->setFocusPolicy(Qt::StrongFocus);
	m_filterEdit->setPlaceholderText(tr("Search"));
	m_filterEdit->setClearButtonEnabled(true);
	m_filterEdit->addAction(embed::getIcon("zoom"), QLineEdit::LeadingPosition);
	connect(m_filterEdit, &QLineEdit::textChanged, this, &TrackAutomationDialog::refilter);

	m_tableModel = new ParamTableModel(m_allEntries, this);
	m_paramList = new QTableView(this);
	m_paramList->setModel(m_tableModel);
	m_paramList->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_paramList->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_paramList->setSelectionMode(QAbstractItemView::SingleSelection);
	m_paramList->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
	m_paramList->verticalHeader()->hide();
	m_paramList->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
	m_paramList->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
	m_paramList->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
	m_paramList->setFocusPolicy(Qt::NoFocus);

	m_buttonBox = new QDialogButtonBox(Qt::Horizontal, this);
	m_buttonBox->setStandardButtons(QDialogButtonBox::Cancel | QDialogButtonBox::Ok);
	m_buttonBox->setFocusPolicy(Qt::NoFocus);
	connect(m_buttonBox, &QDialogButtonBox::accepted, this, &TrackAutomationDialog::acceptCurrent);
	connect(m_buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);

	auto* rightSectionLayout = new QVBoxLayout();
	rightSectionLayout->addWidget(m_filterEdit);
	rightSectionLayout->addWidget(m_paramList);
	rightSectionLayout->addWidget(m_buttonBox);
	mainLayout->addLayout(rightSectionLayout);

	setLayout(mainLayout);

	connect(m_paramList, &QTableView::doubleClicked, this, [this](const QModelIndex& idx) {
		acceptRow(idx.row());
	});

	setModal(true);
	installEventFilter(this);

	refilter();
}


void TrackAutomationDialog::rebuildCategoryButtons(QVBoxLayout* leftLayout)
{
	QStringList categories;
	QHash<QString, int> counts;
	for (const auto& entry : m_allEntries)
	{
		if (!counts.contains(entry.category))
		{
			categories.push_back(entry.category);
		}
		counts[entry.category]++;
	}

	int buttonWidth = 84;
	const QFontMetrics fm(font());
	buttonWidth = std::max(buttonWidth, fm.horizontalAdvance(tr("All")) + 24);
	for (const QString& cat : categories)
	{
		buttonWidth = std::max(buttonWidth, fm.horizontalAdvance(cat) + 24);
	}

	auto addFilterButton = [&](const QString& label, const QString& categoryValue, bool checked) {
		auto* button = new QPushButton(label, this);
		button->setObjectName(QStringLiteral("btn"));
		button->setCheckable(true);
		button->setChecked(checked);
		button->setFixedSize(buttonWidth, 42);
		button->setFocusPolicy(Qt::NoFocus);
		button->setProperty("categoryFilter", categoryValue);
		m_categoryGroup->addButton(button);
		leftLayout->addWidget(button);
		connect(button, &QPushButton::clicked, this, [this, categoryValue] {
			m_activeCategory = categoryValue;
			refilter();
		});
	};

	addFilterButton(tr("All"), QString(), true);
	for (const QString& cat : categories)
	{
		addFilterButton(cat, cat, false);
	}
}


void TrackAutomationDialog::setCategoryFilter(const QString& category)
{
	m_activeCategory = category;
	for (auto* btn : m_categoryGroup->buttons())
	{
		if (btn->property("categoryFilter").toString().compare(category, Qt::CaseInsensitive) == 0)
		{
			btn->setChecked(true);
			break;
		}
	}
	refilter();
}


void TrackAutomationDialog::setQuery(const QString& query)
{
	m_filterEdit->setText(query);
	refilter();
}


int TrackAutomationDialog::visibleCount() const
{
	return m_tableModel->rowCount();
}


QString TrackAutomationDialog::visibleName(int row) const
{
	const auto* entry = m_tableModel->entryAt(row);
	return entry ? entry->name : QString();
}


void TrackAutomationDialog::acceptRow(int row)
{
	const auto* entry = m_tableModel->entryAt(row);
	if (!entry || !entry->model) { return; }
	m_selectedModel = entry->model;
	accept();
}


void TrackAutomationDialog::acceptCurrent()
{
	const QModelIndex idx = m_paramList->currentIndex();
	acceptRow(idx.isValid() ? idx.row() : 0);
}


void TrackAutomationDialog::refilter()
{
	const QString query = m_filterEdit->text().trimmed();
	struct Scored
	{
		std::size_t index;
		int score;
	};
	std::vector<Scored> matches;
	matches.reserve(m_allEntries.size());

	for (std::size_t i = 0; i < m_allEntries.size(); ++i)
	{
		const auto& entry = m_allEntries[i];
		if (!m_activeCategory.isEmpty()
			&& entry.category.compare(m_activeCategory, Qt::CaseInsensitive) != 0)
		{
			continue;
		}
		if (query.isEmpty())
		{
			matches.push_back({i, 0});
			continue;
		}
		int score = fuzzyMatchScore(query, entry.name);
		if (score < 0)
		{
			score = fuzzyMatchScore(query, entry.group + QLatin1Char(' ') + entry.name);
		}
		if (score >= 0)
		{
			matches.push_back({i, score});
		}
	}

	if (!query.isEmpty())
	{
		std::stable_sort(matches.begin(), matches.end(), [](const Scored& a, const Scored& b) {
			return a.score > b.score;
		});
	}

	std::vector<std::size_t> indices;
	indices.reserve(matches.size());
	for (const auto& m : matches)
	{
		indices.push_back(m.index);
	}
	m_tableModel->setIndices(std::move(indices));

	const int count = m_tableModel->rowCount();
	if (auto* okBtn = m_buttonBox->button(QDialogButtonBox::Ok))
	{
		okBtn->setEnabled(count > 0);
	}
	if (count > 0)
	{
		const QModelIndex first = m_tableModel->index(0, 0);
		m_paramList->selectionModel()->setCurrentIndex(
			first, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
	}
}


bool TrackAutomationDialog::eventFilter(QObject* watched, QEvent* event)
{
	if (watched == this && event->type() == QEvent::KeyPress)
	{
		const auto* ke = static_cast<QKeyEvent*>(event);
		const int rowCount = m_tableModel->rowCount();
		if (rowCount > 0
			&& (ke->key() == Qt::Key_Up || ke->key() == Qt::Key_Down
				|| ke->key() == Qt::Key_PageUp || ke->key() == Qt::Key_PageDown))
		{
			QItemSelectionModel* sel = m_paramList->selectionModel();
			const int currentRow = sel->currentIndex().isValid() ? sel->currentIndex().row() : 0;
			int delta = 0;
			if (ke->key() == Qt::Key_Up) { delta = -1; }
			else if (ke->key() == Qt::Key_Down) { delta = 1; }
			else if (ke->key() == Qt::Key_PageUp) { delta = -10; }
			else if (ke->key() == Qt::Key_PageDown) { delta = 10; }
			const int newRow = qBound(0, currentRow + delta, rowCount - 1);
			const QModelIndex idx = m_tableModel->index(newRow, 0);
			sel->setCurrentIndex(idx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
			m_paramList->scrollTo(idx);
			return true;
		}
	}
	return QDialog::eventFilter(watched, event);
}


/*
	Top-level entry points
*/

AutomationTrack* quickAddAutomationTrack(TrackView* sourceView, Clip* alignedClip)
{
	if (!sourceView || !sourceView->getTrack()) { return nullptr; }
	QPointer<TrackView> guardedView = sourceView;
	QPointer<Clip> guardedClip = alignedClip;

	TrackAutomationDialog dialog(sourceView->getTrack(), sourceView->window());
	if (dialog.exec() != QDialog::Accepted || !dialog.selectedModel() || !guardedView)
	{
		return nullptr;
	}
	return createAutomationTrackForModel(guardedView, dialog.selectedModel(), guardedClip);
}


Effect* addEffectKeyToTrack(TrackView* trackView, const Plugin::Descriptor::SubPluginFeatures::Key& key)
{
	if (!trackView || !key.isValid()) { return nullptr; }
	EffectRackView* rack = effectRackForTrackView(trackView);
	if (!rack) { return nullptr; }
	Effect* fx = rack->addEffectFromKey(key);
	if (fx && Engine::getSong())
	{
		Engine::getSong()->setModified();
	}
	return fx;
}


Effect* quickAddEffectToTrack(TrackView* trackView, const QString& initialTypeFilter)
{
	if (!trackView || !trackSupportsEffects(trackView->getTrack())) { return nullptr; }
	QPointer<TrackView> guardedView = trackView;

	EffectSelectDialog dialog(trackView->window(), initialTypeFilter);
	dialog.setWindowTitle(QObject::tr("Add effect — %1").arg(trackView->getTrack()->name()));
	if (dialog.exec() != QDialog::Accepted || !dialog.hasSelection() || !guardedView)
	{
		return nullptr;
	}
	return addEffectKeyToTrack(guardedView, dialog.selectedKey());
}


QMenu* buildQuickAddEffectMenu(TrackView* trackView, QWidget* parent)
{
	if (!trackView || !trackSupportsEffects(trackView->getTrack())) { return nullptr; }

	auto* fxMenu = new QMenu(QObject::tr("Add effect"), parent);
	fxMenu->setIcon(embed::getIcon("fx_tab"));

	QPointer<TrackView> guardedView = trackView;
	fxMenu->addAction(embed::getIcon("zoom"), QObject::tr("All effects…"), parent, [guardedView] {
		if (guardedView) { quickAddEffectToTrack(guardedView); }
	});
	fxMenu->addSeparator();

	const auto effects = collectAvailableEffects();
	for (const QString& type : orderedEffectTypes(effects))
	{
		const int count = static_cast<int>(std::count_if(effects.begin(), effects.end(),
			[&](const QuickEffectEntry& e) { return e.type.compare(type, Qt::CaseInsensitive) == 0; }));
		const QString label = count > 0
			? QStringLiteral("%1 (%2)…").arg(type).arg(count)
			: QStringLiteral("%1…").arg(type);
		fxMenu->addAction(label, parent, [guardedView, type] {
			if (guardedView) { quickAddEffectToTrack(guardedView, type); }
		});
	}

	return fxMenu;
}


} // namespace lmms::gui
