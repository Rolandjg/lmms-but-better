/*
 * SingleFilterControls.h - controls for the single multi-mode filter effect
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

#ifndef LMMS_SINGLE_FILTER_CONTROLS_H
#define LMMS_SINGLE_FILTER_CONTROLS_H

#include <atomic>

#include "AutomatableModel.h"
#include "ComboBoxModel.h"
#include "EffectControls.h"
#include "FilterDsp.h"
#include "ModernWidgets.h"
#include "SingleFilterControlDialog.h"

namespace lmms
{

class SingleFilterEffect;

class SingleFilterControls : public EffectControls
{
	Q_OBJECT
public:
	SingleFilterControls(SingleFilterEffect* effect);
	~SingleFilterControls() override = default;

	void saveSettings(QDomDocument& doc, QDomElement& parent) override;
	void loadSettings(const QDomElement& parent) override;
	QString nodeName() const override { return "SingleFilterControls"; }

	int controlCount() override { return 18; }

	gui::EffectControlDialog* createView() override
	{
		return new gui::SingleFilterControlDialog(this);
	}

	void applyPreset(int index);
	float lfoSyncTicks() const;

	static QString morphLabelFor(singlefilter::FilterType type);
	static QString morphTooltipFor(singlefilter::FilterType type);

private:
	SingleFilterEffect* m_effect;

	ComboBoxModel m_presetModel;
	ComboBoxModel m_categoryModel;
	ComboBoxModel m_typeModel;

	// Core filter parameters
	FloatModel m_cutoffModel;
	FloatModel m_resonanceModel;
	FloatModel m_driveModel;
	FloatModel m_morphModel;
	FloatModel m_stereoModel;

	// LFO modulation
	ComboBoxModel m_lfoShapeModel;
	ComboBoxModel m_lfoSyncModel;
	FloatModel m_lfoRateModel;
	FloatModel m_lfoAmountModel;

	// Envelope follower modulation
	FloatModel m_envAmountModel;
	FloatModel m_envAttackModel;
	FloatModel m_envReleaseModel;

	// Output
	BoolModel m_keyDrivePostModel;
	FloatModel m_mixModel;
	FloatModel m_gainModel;

	bool m_loadingPreset = false;
	bool m_syncingCategory = false;

	// Live audio-thread telemetry for display (dry/wet spectrum + live modulated cutoff + peaks)
	ScopeBuffer m_scope;
	std::atomic<float> m_liveCutoffL{1800.f};
	std::atomic<float> m_liveCutoffR{1800.f};
	std::atomic<float> m_liveEnv{0.f};
	float m_outPeakL = 0.f;
	float m_outPeakR = 0.f;

	friend class SingleFilterEffect;
	friend class gui::SingleFilterControlDialog;
	friend class gui::SingleFilterDisplay;
};

} // namespace lmms

#endif // LMMS_SINGLE_FILTER_CONTROLS_H
