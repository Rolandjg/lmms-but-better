/*
 * SingleFilterControls.cpp - controls and presets for the single multi-mode filter effect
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

#include "SingleFilterControls.h"

#include <array>

#include <QDomElement>

#include "SingleFilter.h"
#include "embed.h"

namespace lmms
{

namespace
{

using singlefilter::FilterCategory;
using singlefilter::FilterType;
using singlefilter::LfoShape;

struct FilterDescriptor
{
	FilterType type;
	const char* name;
	const char* icon;
};

constexpr std::array FilterDescriptors{
	// Analog / MG
	FilterDescriptor{FilterType::MgLow12,        QT_TRANSLATE_NOOP("SingleFilterControls", "MG Low 12"),          "filter_lp"},
	FilterDescriptor{FilterType::MgLow18,        QT_TRANSLATE_NOOP("SingleFilterControls", "MG Low 18"),          "filter_lp"},
	FilterDescriptor{FilterType::MgLow24,        QT_TRANSLATE_NOOP("SingleFilterControls", "MG Low 24"),          "filter_2lp"},
	FilterDescriptor{FilterType::MgHigh12,       QT_TRANSLATE_NOOP("SingleFilterControls", "MG High 12"),         "filter_hp"},
	FilterDescriptor{FilterType::MgHigh24,       QT_TRANSLATE_NOOP("SingleFilterControls", "MG High 24"),         "filter_hp"},
	FilterDescriptor{FilterType::MgBand12,       QT_TRANSLATE_NOOP("SingleFilterControls", "MG Band 12"),         "filter_bp"},
	FilterDescriptor{FilterType::DirtyLow12,     QT_TRANSLATE_NOOP("SingleFilterControls", "Dirty 12 LP"),        "filter_lp"},
	FilterDescriptor{FilterType::DirtyLow24,     QT_TRANSLATE_NOOP("SingleFilterControls", "Dirty 24 LP"),        "filter_2lp"},

	// Clean / Surgical
	FilterDescriptor{FilterType::LowCut12,       QT_TRANSLATE_NOOP("SingleFilterControls", "Low Cut 12"),         "filter_hp"},
	FilterDescriptor{FilterType::LowCut24,       QT_TRANSLATE_NOOP("SingleFilterControls", "Low Cut 24"),         "filter_hp"},
	FilterDescriptor{FilterType::HighCut12,      QT_TRANSLATE_NOOP("SingleFilterControls", "High Cut 12"),        "filter_lp"},
	FilterDescriptor{FilterType::HighCut24,      QT_TRANSLATE_NOOP("SingleFilterControls", "High Cut 24"),        "filter_2lp"},
	FilterDescriptor{FilterType::BandPass12,     QT_TRANSLATE_NOOP("SingleFilterControls", "Band Pass 12"),       "filter_bp"},
	FilterDescriptor{FilterType::BandPass24,     QT_TRANSLATE_NOOP("SingleFilterControls", "Band Pass 24"),       "filter_bp"},
	FilterDescriptor{FilterType::Notch12,        QT_TRANSLATE_NOOP("SingleFilterControls", "Notch 12"),           "filter_notch"},
	FilterDescriptor{FilterType::Notch24,        QT_TRANSLATE_NOOP("SingleFilterControls", "Notch 24"),           "filter_notch"},
	FilterDescriptor{FilterType::Peak,           QT_TRANSLATE_NOOP("SingleFilterControls", "Peak"),               "filter_bp"},
	FilterDescriptor{FilterType::AllPass,        QT_TRANSLATE_NOOP("SingleFilterControls", "All Pass"),           "filter_ap"},

	// Morph / Multi
	FilterDescriptor{FilterType::MorphLpBpHp,    QT_TRANSLATE_NOOP("SingleFilterControls", "LP <-> BP <-> HP"),   "filter_lp"},
	FilterDescriptor{FilterType::MorphLpNotchHp, QT_TRANSLATE_NOOP("SingleFilterControls", "LP <-> Notch <-> HP"),"filter_notch"},
	FilterDescriptor{FilterType::Morph24,        QT_TRANSLATE_NOOP("SingleFilterControls", "Morph 24 LP-BP-HP"),  "filter_2lp"},
	FilterDescriptor{FilterType::BandSpread,     QT_TRANSLATE_NOOP("SingleFilterControls", "Band Spread"),        "filter_bp"},

	// Formant
	FilterDescriptor{FilterType::FormantI,       QT_TRANSLATE_NOOP("SingleFilterControls", "Formant I (Vowel)"),  "filter_hp"},
	FilterDescriptor{FilterType::FormantII,      QT_TRANSLATE_NOOP("SingleFilterControls", "Formant II (Vocal)"), "filter_hp"},

	// FX (Comb & Phaser)
	FilterDescriptor{FilterType::CombPlus,       QT_TRANSLATE_NOOP("SingleFilterControls", "Comb +"),             "filter_ap"},
	FilterDescriptor{FilterType::CombMinus,      QT_TRANSLATE_NOOP("SingleFilterControls", "Comb -"),             "filter_ap"},
	FilterDescriptor{FilterType::Phaser4,        QT_TRANSLATE_NOOP("SingleFilterControls", "Phaser 4"),           "filter_notch"},
	FilterDescriptor{FilterType::Phaser8,        QT_TRANSLATE_NOOP("SingleFilterControls", "Phaser 8"),           "filter_notch"},
};

struct SyncOption
{
	const char* label;
	float ticks; // 0 = free Hz; 1 bar = 192 ticks in LMMS
};

constexpr std::array SyncOptions{
	SyncOption{"Free",  0.f},
	SyncOption{"1/16",  12.f},
	SyncOption{"1/8",   24.f},
	SyncOption{"1/4",   48.f},
	SyncOption{"1/2",   96.f},
	SyncOption{"1 bar", 192.f},
	SyncOption{"2 bars", 384.f},
	SyncOption{"4 bars", 768.f},
};

struct FilterPreset
{
	const char* name;
	FilterType type = FilterType::MgLow24;
	float cutoff = 1800.f;
	float resonance = 25.f;
	float drive = 15.f;
	float morph = 50.f;
	float stereo = 0.f;
	int lfoShape = static_cast<int>(LfoShape::Sine);
	int lfoSync = 0;
	float lfoRate = 1.0f;
	float lfoAmount = 0.f;
	float envAmount = 0.f;
	float envAttack = 8.f;
	float envRelease = 140.f;
	bool postDrive = false;
	float mix = 100.f;
	float gain = 0.f;
};

const std::array Presets{
	FilterPreset{.name = QT_TRANSLATE_NOOP("SingleFilterControls", "Init (MG Low 24)")},
	FilterPreset{.name = QT_TRANSLATE_NOOP("SingleFilterControls", "Warm Analog Sweep"),
		.type = FilterType::MgLow24, .cutoff = 950.f, .resonance = 42.f, .drive = 32.f, .morph = 65.f,
		.lfoShape = 0, .lfoSync = 6, .lfoAmount = 38.f},
	FilterPreset{.name = QT_TRANSLATE_NOOP("SingleFilterControls", "Acid Squelch (MG 18)"),
		.type = FilterType::MgLow18, .cutoff = 520.f, .resonance = 78.f, .drive = 55.f, .morph = 80.f,
		.envAmount = 58.f, .envAttack = 4.f, .envRelease = 160.f},
	FilterPreset{.name = QT_TRANSLATE_NOOP("SingleFilterControls", "Sub Low Cut 100 Hz"),
		.type = FilterType::LowCut24, .cutoff = 100.f, .resonance = 12.f, .drive = 0.f, .morph = 50.f},
	FilterPreset{.name = QT_TRANSLATE_NOOP("SingleFilterControls", "MG High Resonant"),
		.type = FilterType::MgHigh24, .cutoff = 650.f, .resonance = 54.f, .drive = 22.f, .morph = 55.f},
	FilterPreset{.name = QT_TRANSLATE_NOOP("SingleFilterControls", "Dirty Wobble 1/8"),
		.type = FilterType::DirtyLow24, .cutoff = 420.f, .resonance = 62.f, .drive = 64.f, .morph = 50.f,
		.lfoShape = 0, .lfoSync = 2, .lfoAmount = 68.f},
	FilterPreset{.name = QT_TRANSLATE_NOOP("SingleFilterControls", "Vocal Formant Sweep"),
		.type = FilterType::FormantI, .cutoff = 850.f, .resonance = 55.f, .drive = 28.f, .morph = 50.f,
		.lfoShape = 0, .lfoSync = 5, .lfoAmount = 48.f},
	FilterPreset{.name = QT_TRANSLATE_NOOP("SingleFilterControls", "Talking Bass Formant"),
		.type = FilterType::FormantII, .cutoff = 420.f, .resonance = 70.f, .drive = 45.f, .morph = 38.f,
		.envAmount = 55.f, .envAttack = 5.f, .envRelease = 180.f},
	FilterPreset{.name = QT_TRANSLATE_NOOP("SingleFilterControls", "Auto-Wah Funk"),
		.type = FilterType::BandPass12, .cutoff = 550.f, .resonance = 64.f, .drive = 24.f,
		.envAmount = 65.f, .envAttack = 3.f, .envRelease = 110.f, .mix = 85.f},
	FilterPreset{.name = QT_TRANSLATE_NOOP("SingleFilterControls", "Stereo Band Split"),
		.type = FilterType::BandSpread, .cutoff = 1200.f, .resonance = 68.f, .drive = 18.f,
		.morph = 55.f, .stereo = 35.f, .lfoShape = 1, .lfoSync = 5, .lfoAmount = 30.f},
	FilterPreset{.name = QT_TRANSLATE_NOOP("SingleFilterControls", "Metallic Comb +"),
		.type = FilterType::CombPlus, .cutoff = 260.f, .resonance = 76.f, .drive = 15.f,
		.morph = 25.f, .stereo = 12.f, .mix = 72.f},
	FilterPreset{.name = QT_TRANSLATE_NOOP("SingleFilterControls", "Lush 8-Stage Phaser"),
		.type = FilterType::Phaser8, .cutoff = 900.f, .resonance = 62.f, .drive = 10.f,
		.morph = 55.f, .stereo = 24.f, .lfoShape = 0, .lfoSync = 6, .lfoAmount = 52.f, .mix = 80.f},
	FilterPreset{.name = QT_TRANSLATE_NOOP("SingleFilterControls", "Telephone Bandpass"),
		.type = FilterType::BandPass24, .cutoff = 1350.f, .resonance = 35.f, .drive = 48.f, .postDrive = true},
};

} // namespace


SingleFilterControls::SingleFilterControls(SingleFilterEffect* effect) :
	EffectControls(effect),
	m_effect(effect),
	m_presetModel(this, tr("Preset")),
	m_categoryModel(this, tr("Category")),
	m_typeModel(this, tr("Filter type")),
	m_cutoffModel(1800.f, 20.f, 20000.f, 0.1f, this, tr("Cutoff frequency")),
	m_resonanceModel(25.f, 0.f, 100.f, 0.1f, this, tr("Resonance")),
	m_driveModel(15.f, 0.f, 100.f, 0.1f, this, tr("Drive")),
	m_morphModel(50.f, 0.f, 100.f, 0.1f, this, tr("Morph")),
	m_stereoModel(0.f, -100.f, 100.f, 0.1f, this, tr("Stereo cutoff offset")),
	m_lfoShapeModel(this, tr("LFO shape")),
	m_lfoSyncModel(this, tr("LFO tempo sync")),
	m_lfoRateModel(1.0f, 0.05f, 20.f, 0.01f, this, tr("LFO rate")),
	m_lfoAmountModel(0.f, -100.f, 100.f, 0.1f, this, tr("LFO depth")),
	m_envAmountModel(0.f, -100.f, 100.f, 0.1f, this, tr("Envelope depth")),
	m_envAttackModel(8.f, 1.f, 200.f, 0.5f, this, tr("Envelope attack")),
	m_envReleaseModel(140.f, 10.f, 1000.f, 1.f, this, tr("Envelope release")),
	m_keyDrivePostModel(false, this, tr("Post-filter drive")),
	m_mixModel(100.f, 0.f, 100.f, 0.1f, this, tr("Mix")),
	m_gainModel(0.f, -24.f, 12.f, 0.1f, this, tr("Output gain"))
{
	for (const auto& preset : Presets) { m_presetModel.addItem(tr(preset.name)); }
	for (const auto& cat : {tr("MG"), tr("CLEAN"), tr("MORPH"), tr("FORMANT"), tr("FX")})
	{
		m_categoryModel.addItem(cat);
	}
	for (const auto& fd : FilterDescriptors)
	{
		m_typeModel.addItem(tr(fd.name), std::make_unique<PixmapLoader>(fd.icon));
	}
	m_typeModel.setValue(static_cast<int>(FilterType::MgLow24));

	for (const auto& shape : {tr("Sine"), tr("Triangle"), tr("Saw Up"), tr("Saw Down"), tr("Square"), tr("S&H")})
	{
		m_lfoShapeModel.addItem(shape);
	}
	for (const auto& opt : SyncOptions) { m_lfoSyncModel.addItem(tr(opt.label)); }

	m_cutoffModel.setScaleLogarithmic(true);
	m_lfoRateModel.setScaleLogarithmic(true);
	m_envAttackModel.setScaleLogarithmic(true);
	m_envReleaseModel.setScaleLogarithmic(true);

	m_stereoModel.setCenterValue(0.f);
	m_lfoAmountModel.setCenterValue(0.f);
	m_envAmountModel.setCenterValue(0.f);
	m_gainModel.setCenterValue(0.f);

	connect(&m_presetModel, &Model::dataChanged, this, [this] {
		if (!m_loadingPreset) { applyPreset(m_presetModel.value()); }
	});

	// Keep category bar and filter type selector cleanly synchronized
	connect(&m_categoryModel, &Model::dataChanged, this, [this] {
		if (m_syncingCategory) { return; }
		const auto cat = static_cast<FilterCategory>(m_categoryModel.value());
		const auto currentType = static_cast<FilterType>(m_typeModel.value());
		if (singlefilter::categoryOf(currentType) != cat)
		{
			m_syncingCategory = true;
			m_typeModel.setValue(static_cast<int>(singlefilter::firstFilterInCategory(cat)));
			m_syncingCategory = false;
		}
	});

	connect(&m_typeModel, &Model::dataChanged, this, [this] {
		if (m_syncingCategory) { return; }
		const auto cat = singlefilter::categoryOf(static_cast<FilterType>(m_typeModel.value()));
		if (m_categoryModel.value() != static_cast<int>(cat))
		{
			m_syncingCategory = true;
			m_categoryModel.setValue(static_cast<int>(cat));
			m_syncingCategory = false;
		}
	});
}


float SingleFilterControls::lfoSyncTicks() const
{
	const int idx = std::clamp(m_lfoSyncModel.value(), 0, static_cast<int>(SyncOptions.size()) - 1);
	return SyncOptions[static_cast<std::size_t>(idx)].ticks;
}


QString SingleFilterControls::morphLabelFor(FilterType type)
{
	switch (type)
	{
	case FilterType::MgLow12:
	case FilterType::MgLow18:
	case FilterType::MgLow24:
	case FilterType::MgHigh12:
	case FilterType::MgHigh24:
	case FilterType::MgBand12:
		return tr("FAT");
	case FilterType::FormantI:
	case FilterType::FormantII:
		return tr("SHIFT");
	case FilterType::CombPlus:
	case FilterType::CombMinus:
		return tr("DAMP");
	case FilterType::Phaser4:
	case FilterType::Phaser8:
	case FilterType::BandSpread:
		return tr("SPREAD");
	case FilterType::Peak:
		return tr("GAIN");
	default:
		return tr("MORPH");
	}
}


QString SingleFilterControls::morphTooltipFor(FilterType type)
{
	switch (type)
	{
	case FilterType::MgLow12:
	case FilterType::MgLow18:
	case FilterType::MgLow24:
	case FilterType::MgHigh12:
	case FilterType::MgHigh24:
	case FilterType::MgBand12:
		return tr("Ladder bass-compensation / analog fatness when resonance is raised");
	case FilterType::FormantI:
	case FilterType::FormantII:
		return tr("Shifts vocal tract size / gender (±1 octave across all formants)");
	case FilterType::CombPlus:
	case FilterType::CombMinus:
		return tr("High-frequency damping inside the comb feedback loop");
	case FilterType::Phaser4:
	case FilterType::Phaser8:
		return tr("Spreads the allpass stages apart for wider vocal phaser sweeps");
	case FilterType::BandSpread:
		return tr("Splits the dual resonant peaks symmetrically around Cutoff");
	case FilterType::Peak:
		return tr("Peak polarity & gain (below 50% cuts, above 50% boosts)");
	default:
		return tr("Continuously morphs filter shape (LP <-> BP/Notch <-> HP)");
	}
}


void SingleFilterControls::applyPreset(int index)
{
	if (index < 0 || index >= static_cast<int>(Presets.size())) { return; }
	const auto& p = Presets[static_cast<std::size_t>(index)];
	m_typeModel.setValue(static_cast<int>(p.type));
	m_cutoffModel.setValue(p.cutoff);
	m_resonanceModel.setValue(p.resonance);
	m_driveModel.setValue(p.drive);
	m_morphModel.setValue(p.morph);
	m_stereoModel.setValue(p.stereo);
	m_lfoShapeModel.setValue(p.lfoShape);
	m_lfoSyncModel.setValue(p.lfoSync);
	m_lfoRateModel.setValue(p.lfoRate);
	m_lfoAmountModel.setValue(p.lfoAmount);
	m_envAmountModel.setValue(p.envAmount);
	m_envAttackModel.setValue(p.envAttack);
	m_envReleaseModel.setValue(p.envRelease);
	m_keyDrivePostModel.setValue(p.postDrive);
	m_mixModel.setValue(p.mix);
	m_gainModel.setValue(p.gain);
}


void SingleFilterControls::loadSettings(const QDomElement& parent)
{
	m_loadingPreset = true;
	m_presetModel.loadSettings(parent, "preset");
	m_loadingPreset = false;

	m_typeModel.loadSettings(parent, "type");
	m_cutoffModel.loadSettings(parent, "cutoff");
	m_resonanceModel.loadSettings(parent, "resonance");
	m_driveModel.loadSettings(parent, "drive");
	m_morphModel.loadSettings(parent, "morph");
	m_stereoModel.loadSettings(parent, "stereo");
	m_lfoShapeModel.loadSettings(parent, "lfo_shape");
	m_lfoSyncModel.loadSettings(parent, "lfo_sync");
	m_lfoRateModel.loadSettings(parent, "lfo_rate");
	m_lfoAmountModel.loadSettings(parent, "lfo_amount");
	m_envAmountModel.loadSettings(parent, "env_amount");
	m_envAttackModel.loadSettings(parent, "env_attack");
	m_envReleaseModel.loadSettings(parent, "env_release");
	m_keyDrivePostModel.loadSettings(parent, "post_drive");
	m_mixModel.loadSettings(parent, "mix");
	m_gainModel.loadSettings(parent, "gain");

	m_cutoffModel.setScaleLogarithmic(true);
	m_lfoRateModel.setScaleLogarithmic(true);
	m_envAttackModel.setScaleLogarithmic(true);
	m_envReleaseModel.setScaleLogarithmic(true);
}


void SingleFilterControls::saveSettings(QDomDocument& doc, QDomElement& parent)
{
	m_presetModel.saveSettings(doc, parent, "preset");
	m_typeModel.saveSettings(doc, parent, "type");
	m_cutoffModel.saveSettings(doc, parent, "cutoff");
	m_resonanceModel.saveSettings(doc, parent, "resonance");
	m_driveModel.saveSettings(doc, parent, "drive");
	m_morphModel.saveSettings(doc, parent, "morph");
	m_stereoModel.saveSettings(doc, parent, "stereo");
	m_lfoShapeModel.saveSettings(doc, parent, "lfo_shape");
	m_lfoSyncModel.saveSettings(doc, parent, "lfo_sync");
	m_lfoRateModel.saveSettings(doc, parent, "lfo_rate");
	m_lfoAmountModel.saveSettings(doc, parent, "lfo_amount");
	m_envAmountModel.saveSettings(doc, parent, "env_amount");
	m_envAttackModel.saveSettings(doc, parent, "env_attack");
	m_envReleaseModel.saveSettings(doc, parent, "env_release");
	m_keyDrivePostModel.saveSettings(doc, parent, "post_drive");
	m_mixModel.saveSettings(doc, parent, "mix");
	m_gainModel.saveSettings(doc, parent, "gain");
}

} // namespace lmms
