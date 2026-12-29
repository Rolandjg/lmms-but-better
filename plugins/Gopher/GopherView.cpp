/*
 * GopherView.cpp - window of the Gopher instrument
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

#include "GopherView.h"

#include <QApplication>
#include <QDir>
#include <QDomElement>
#include <QFileInfo>
#include <QKeyEvent>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QUrl>

#include "AudioEngine.h"
#include "Clipboard.h"
#include "ConfigManager.h"
#include "DataFile.h"
#include "DeprecationHelper.h"
#include "Engine.h"
#include "FileDialog.h"
#include "FontHelper.h"
#include "GopherArt.h"
#include "GopherStage.h"
#include "InstrumentTrack.h"
#include "Knob.h"
#include "ModernWidgets.h"
#include "PathUtil.h"
#include "SampleClip.h"
#include "SamplePlayHandle.h"
#include "SamplerInterface.h"
#include "StringPairDrag.h"
#include "Track.h"
#include "embed.h"

namespace lmms::gui
{

namespace
{

constexpr int HeaderHeight = 38;
constexpr int SideWidth = 176;
constexpr int PadPanelHeight = 102;
constexpr int Margin = 8;
//! Size of AudioFileProcessor's view, which has to fit above the keyboard
constexpr QSize EditorSize(560, 342);
constexpr int KeyboardHeight = 101;

constexpr auto SampleKey = "samplefile";
constexpr auto SampleDataKey = "sampleclip_data";
//! In-memory audio from the list of a Gopher: "<instrument id>/<index>"
constexpr auto ListKey = "gophersample";

enum ItemRole
{
	KindRole = Qt::UserRole,
	PathRole,  //!< file or folder
	IndexRole, //!< in the instrument's sample list
	KeysRole   //!< keys the sample is on, shown at the right
};

enum ItemKind { SampleItem, FileItem, FolderItem };

QString clipKey()
{
	return QString("clip_%1").arg(static_cast<int>(Track::Type::Sample));
}

//! Flat push button, like ModernToggle when it is off
class FlatButton : public QPushButton
{
public:
	FlatButton(const QString& text, QWidget* parent)
		: QPushButton(text, parent)
	{
		setCursor(Qt::PointingHandCursor);
		setFocusPolicy(Qt::NoFocus);
		setFont(adjustedToPixelSize(font(), SMALL_FONT_SIZE));
	}

	QSize sizeHint() const override { return QSize(QFontMetrics(font()).horizontalAdvance(text()) + 16, 18); }

protected:
	void paintEvent(QPaintEvent*) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing);
		p.setPen(QPen(modern::sectionBorder(), 1));
		p.setBrush(isDown() ? modern::activeButtonColor()
			: underMouse() ? modern::buttonColor().lighter(120) : modern::buttonColor());
		p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 2, 2);
		p.setPen(isDown() ? modern::accentColor() : modern::textColor());
		p.drawText(rect(), Qt::AlignCenter, text());
	}
};

//! Shows the keys of a sample at the right of its row
class SampleDelegate : public QStyledItemDelegate
{
public:
	using QStyledItemDelegate::QStyledItemDelegate;

	QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override { return QSize(60, 18); }

	void paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const override
	{
		const bool selected = option.state & QStyle::State_Selected;
		if (selected) { p->fillRect(option.rect, modern::activeButtonColor()); }
		else if (option.state & QStyle::State_MouseOver) { p->fillRect(option.rect, modern::gridColor()); }

		auto r = option.rect.adjusted(6, 0, -6, 0);
		const QFontMetrics metrics(option.font);
		p->setFont(option.font);
		if (const auto keys = index.data(KeysRole).toString(); !keys.isEmpty())
		{
			const auto text = metrics.elidedText(keys, Qt::ElideRight, r.width() / 2);
			p->setPen(modern::accentColor());
			p->drawText(r, Qt::AlignRight | Qt::AlignVCenter, text);
			r.setRight(r.right() - metrics.horizontalAdvance(text) - 6);
		}
		const bool folder = index.data(KindRole).toInt() == FolderItem;
		if (folder)
		{
			const auto icon = embed::getIcon("folder");
			icon.paint(p, QRect(r.left(), r.center().y() - 6, 13, 13));
			r.setLeft(r.left() + 18);
		}
		p->setPen(folder && !selected ? modern::dimTextColor() : modern::textColor());
		p->drawText(r, Qt::AlignLeft | Qt::AlignVCenter,
			metrics.elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideMiddle, r.width()));
	}
};

QFileInfoList audioFilesIn(const QDir& folder)
{
	auto entries = folder.entryInfoList(QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase | QDir::LocaleAware);
	entries.erase(std::remove_if(entries.begin(), entries.end(),
		[](const QFileInfo& info) { return !Gopher::isAudioExtension(info.suffix()); }), entries.end());
	return entries;
}

} // namespace


//! List of samples that can be dragged onto keys
class GopherList : public QListWidget
{
public:
	explicit GopherList(GopherView* view)
		: QListWidget(view)
		, m_view(view)
	{
		setItemDelegate(new SampleDelegate(this));
		setUniformItemSizes(true);
		setFrameShape(QFrame::NoFrame);
		setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
		setMouseTracking(true);
		setFont(adjustedToPixelSize(font(), SMALL_FONT_SIZE));
		setContextMenuPolicy(Qt::CustomContextMenu);
		setStyleSheet(QString("QListWidget { background: %1; border: none; }").arg(modern::displayColor().name()));
	}

protected:
	void mousePressEvent(QMouseEvent* event) override
	{
		QListWidget::mousePressEvent(event);
		if (event->button() != Qt::LeftButton) { return; }
		if (event->modifiers() & Qt::ShiftModifier)
		{
			m_pressed = nullptr;
			if (const auto item = itemAt(position(event)))
			{
				m_view->preview(item);
				m_view->waitForKey(item);
			}
			return;
		}
		m_pressed = itemAt(position(event));
		m_pressPos = position(event);
		if (m_pressed) { m_view->preview(m_pressed); }
	}

	void mouseDoubleClickEvent(QMouseEvent* event) override
	{
		// Two quick Shift+clicks still wait for a key, instead of using the next free one
		if (event->modifiers() & Qt::ShiftModifier) { mousePressEvent(event); }
		else { QListWidget::mouseDoubleClickEvent(event); }
	}

	void mouseMoveEvent(QMouseEvent* event) override
	{
		if (!(event->buttons() & Qt::LeftButton))
		{
			QListWidget::mouseMoveEvent(event);
			return;
		}
		if (!m_pressed || (position(event) - m_pressPos).manhattanLength() < QApplication::startDragDistance()) { return; }

		const auto item = std::exchange(m_pressed, nullptr);
		const auto path = item->data(PathRole).toString();
		if (item->data(KindRole).toInt() == FolderItem) { return; }
		m_view->stopPreview();
		const auto icon = embed::getIconPixmap("sample_file");
		// StringPairDrag runs the drag in its constructor and is deleted by Qt
		if (!path.isEmpty()) { new StringPairDrag(SampleKey, path, icon, this); }
		else
		{
			new StringPairDrag(ListKey, QString("%1/%2").arg(m_view->m_gopher->id()).arg(item->data(IndexRole).toInt()),
				icon, this);
		}
	}

	void mouseReleaseEvent(QMouseEvent* event) override
	{
		m_pressed = nullptr;
		QListWidget::mouseReleaseEvent(event);
	}

	void keyPressEvent(QKeyEvent* event) override
	{
		const auto before = currentItem();
		switch (event->key())
		{
		case Qt::Key_Return:
		case Qt::Key_Enter:
			if (before) { m_view->activateItem(before); }
			return;
		case Qt::Key_Space:
			if (before && !event->isAutoRepeat()) { m_view->preview(before); }
			return;
		default:
			QListWidget::keyPressEvent(event);
			if (currentItem() && currentItem() != before) { m_view->preview(currentItem()); }
		}
	}

private:
	GopherView* m_view;
	QListWidgetItem* m_pressed = nullptr;
	QPoint m_pressPos;
};




GopherView::GopherView(Gopher* gopher, QWidget* parent)
	: InstrumentView(gopher, parent)
	, m_gopher(gopher)
	, m_tabModel(0, 0, 1, nullptr, tr("List"))
{
	setMinimumSize(SideWidth + EditorSize.width(), HeaderHeight + EditorSize.height() + KeyboardHeight);
	setMaximumSize(10000, 10000);
	resize(sizeHint());
	setAcceptDrops(true);
	modern::applyWindowStyle(this);
	setFont(adjustedToPixelSize(font(), SMALL_FONT_SIZE));

	m_oneShotToggle = new ModernToggle(tr("ONE-SHOT"), this);
	m_oneShotToggle->setToolTip(tr("Play this sample to its end, however short the notes are"));
	m_oneShotToggle->hide();

	m_editButton = new FlatButton(QString(), this);
	m_editButton->hide();
	connect(m_editButton, &QPushButton::clicked, this, [this] { editPad(isEditing() ? nullptr : m_stage->selectedPad()); });

	m_openButton = new FlatButton(tr("OPEN SAMPLES"), this);
	m_openButton->setToolTip(tr("Choose audio files and put them on the next free keys"));
	connect(m_openButton, &QPushButton::clicked, this, [this] { openSamples(-1); });

	m_folderButton = new FlatButton(tr("OPEN FOLDER"), this);
	m_folderButton->setToolTip(tr("List the samples of a folder, to drag them onto keys"));
	connect(m_folderButton, &QPushButton::clicked, this, &GopherView::openFolder);

	m_tabModel.setJournalling(false);
	m_tabs = new ModernSegmented(this);
	m_tabs->setLabels({tr("KIT"), tr("FOLDER")});
	m_tabs->setToolTips({tr("Samples you have added to this instrument"), tr("Samples in the opened folder")});
	m_tabs->setModel(&m_tabModel);
	connect(&m_tabModel, &Model::dataChanged, this, &GopherView::refreshList);

	m_list = new GopherList(this);
	connect(m_list, &QListWidget::itemDoubleClicked, this, &GopherView::activateItem);
	connect(m_list, &QWidget::customContextMenuRequested, this, &GopherView::showListMenu);

	const auto makeKnob = [this](const QString& label, const QString& hint, const QString& unit, const QString& tip)
	{
		auto knob = new Knob(KnobType::Modern, label, this);
		knob->setHintText(hint, unit);
		knob->setToolTip(tip);
		knob->hide();
		return knob;
	};
	m_volumeKnob = makeKnob(tr("VOL"), tr("Volume:"), "%", tr("Volume of this sample"));
	m_panningKnob = makeKnob(tr("PAN"), tr("Panning:"), "", tr("Panning of this sample"));
	m_tuneKnob = makeKnob(tr("TUNE"), tr("Tune:"), tr(" semitones"), tr("Pitch of this sample"));

	m_stage = new GopherStage(m_gopher, this);
	connect(m_stage, &GopherStage::padSelected, this, &GopherView::padSelected);
	setFocusProxy(m_stage);

	m_editorPanel = new QWidget(this);
	modern::applyWindowStyle(m_editorPanel);
	m_editorPanel->setAutoFillBackground(true);
	m_editorPanel->hide();

	updateEditButton();

	// Open on the folder if there is nothing else to see
	if (m_gopher->samples().empty() && !m_gopher->folder().isEmpty()) { m_tabModel.setValue(1); }
	m_shownFolder = m_gopher->folder();
	refreshList();
}




GopherView::~GopherView()
{
	stopPreview();
}




void GopherView::modelChanged()
{
	// Not in the constructor: setting the model, which happens after it, cuts all connections to the view
	connect(m_gopher, &Gopher::kitChanged, this, &GopherView::kitChanged, Qt::UniqueConnection);
}




void GopherView::resizeEvent(QResizeEvent*)
{
	int x = width() - Margin;
	for (QWidget* widget : std::initializer_list<QWidget*>{m_folderButton, m_openButton})
	{
		const int w = widget->sizeHint().width();
		x -= w;
		widget->setGeometry(x, (HeaderHeight - 18) / 2, w, 18);
		x -= 4;
	}

	const int bottom = height() - PadPanelHeight;
	m_tabs->setGeometry(Margin, HeaderHeight + 2, SideWidth - 2 * Margin, 18);
	m_list->setGeometry(Margin, HeaderHeight + 26, SideWidth - 2 * Margin, bottom - HeaderHeight - 32);

	const int step = (SideWidth - 2 * Margin) / 3;
	int center = Margin + step / 2;
	for (auto knob : {m_volumeKnob, m_panningKnob, m_tuneKnob})
	{
		const auto size = knob->sizeHint();
		knob->move(center - size.width() / 2, bottom + 26);
		center += step;
	}
	const int oneShotWidth = m_oneShotToggle->sizeHint().width();
	m_oneShotToggle->setGeometry(Margin, height() - 26, oneShotWidth, 18);
	m_editButton->setGeometry(Margin + oneShotWidth + 4, height() - 26, SideWidth - 2 * Margin - oneShotWidth - 4, 18);
	m_stage->setGeometry(SideWidth, HeaderHeight, width() - SideWidth, height() - HeaderHeight);
	layoutEditor();
}




void GopherView::layoutEditor()
{
	m_editorPanel->setGeometry(SideWidth, HeaderHeight, m_stage->width(), m_stage->groundTop());
	if (m_editor)
	{
		m_editor->move((m_editorPanel->width() - m_editor->width()) / 2,
			std::max(0, (m_editorPanel->height() - m_editor->height()) / 2));
	}
}




void GopherView::editPad(GopherPad* pad)
{
	if (pad && !pad->sample()->loaded())
	{
		showStatus(tr("The file of this sample is missing"));
		pad = nullptr;
	}
	if (pad == m_editedPad) { return; }
	m_editedPad = pad;
	if (m_editor)
	{
		// Later, as this can be the result of a click in it
		m_editor->hide();
		m_editor->deleteLater();
		m_editor = nullptr;
	}
	if (pad)
	{
		m_editor = pad->instrument().createView(m_editorPanel);
		layoutEditor();
		m_editor->show();
		m_stage->selectPad(pad);
	}
	m_editorPanel->setVisible(m_editor != nullptr);
	m_editorPanel->raise();
	updateEditButton();
	m_stage->setFocus();
}




void GopherView::updateEditButton()
{
	m_editButton->setText(isEditing() ? tr("BACK TO KIT") : tr("EDIT"));
	m_editButton->setToolTip(isEditing() ? tr("Show all samples of the kit again (Esc)")
		: tr("Open this sample in AudioFileProcessor: start and end, loop, fades, slices, warp and more"));
}




void GopherView::paintEvent(QPaintEvent*)
{
	QPainter p(this);
	p.fillRect(rect(), modern::windowColor());
	p.fillRect(QRect(0, HeaderHeight - 1, width(), 1), modern::sectionBorder());

	paintGopher(p, QPointF(Margin + 14, HeaderHeight - 1), 32, 0.95);

	auto title = adjustedToPixelSize(font(), DEFAULT_FONT_SIZE);
	title.setBold(true);
	title.setLetterSpacing(QFont::AbsoluteSpacing, 2);
	p.setFont(title);
	p.setPen(modern::textColor());
	const int left = Margin + 36;
	p.drawText(QPointF(left, 17), tr("GOPHER"));

	const auto small = adjustedToPixelSize(font(), SMALL_FONT_SIZE);
	const QFontMetrics metrics(small);
	p.setFont(small);
	const bool waiting = isWaitingForKey();
	auto status = waiting ? tr("Play a key for %1 (Esc to cancel)").arg(m_waitingName) : m_status;
	if (status.isEmpty())
	{
		const auto pads = static_cast<int>(m_gopher->pads().size());
		status = pads == 0 ? tr("Digs up samples and plants them on your keys")
			: pads == 1 ? tr("1 sample on the keyboard") : tr("%1 samples on the keyboard").arg(pads);
	}
	p.setPen(m_status.isEmpty() && !waiting ? modern::dimTextColor() : modern::accentColor());
	p.drawText(QPointF(left, 30), metrics.elidedText(status, Qt::ElideRight, m_openButton->x() - left - 8));

	// The selected sample
	const QRect panel(Margin, height() - PadPanelHeight, SideWidth - 2 * Margin, PadPanelHeight);
	p.fillRect(QRect(panel.left(), panel.top(), panel.width(), 1), modern::sectionBorder());
	if (const auto pad = m_stage->selectedPad())
	{
		auto key = Gopher::keyName(pad->low());
		if (pad->low() != pad->high()) { key += QString::fromUtf8("–") + Gopher::keyName(pad->high()); }
		const QRect row(panel.left(), panel.top() + 5, panel.width(), 16);
		p.setPen(modern::accentColor());
		p.drawText(row, Qt::AlignRight | Qt::AlignVCenter, key);
		p.setPen(modern::textColor());
		p.drawText(row, Qt::AlignLeft | Qt::AlignVCenter,
			metrics.elidedText(pad->sample()->name, Qt::ElideMiddle, row.width() - metrics.horizontalAdvance(key) - 8));
	}
	else
	{
		p.setPen(modern::dimTextColor());
		p.drawText(panel, Qt::AlignCenter, tr("Select a sample to\nadjust its sound"));
	}

	if (m_list->count() == 0)
	{
		// refreshList() hides the list while it is empty
		p.fillRect(m_list->geometry(), modern::displayColor());
		p.setPen(modern::dimTextColor());
		p.drawText(m_list->geometry().adjusted(8, 0, -8, 0), Qt::AlignCenter | Qt::TextWordWrap,
			m_tabModel.value() == static_cast<int>(ListTab::Kit)
				? tr("Samples you drop or open are collected here") : tr("Open a folder to browse its samples"));
	}
}




void GopherView::hideEvent(QHideEvent* event)
{
	stopPreview();
	stopWaitingForKey();
	InstrumentView::hideEvent(event);
}




void GopherView::keyPressEvent(QKeyEvent* event)
{
	// From the list or the editor, when one of its controls has the focus
	if (event->key() == Qt::Key_Escape && isWaitingForKey()) { stopWaitingForKey(); }
	else if (event->key() == Qt::Key_Escape && isEditing()) { editPad(nullptr); }
	else { InstrumentView::keyPressEvent(event); }
}




void GopherView::showStatus(const QString& text)
{
	m_status = text;
	update();
	QTimer::singleShot(4000, this, [this, text]
	{
		if (m_status != text) { return; }
		m_status.clear();
		update();
	});
}




void GopherView::padSelected(GopherPad* pad)
{
	const auto connectKnob = [pad](Knob* knob, FloatModel* model)
	{
		if (model) { knob->setModel(model); }
		knob->setVisible(pad != nullptr);
	};
	connectKnob(m_volumeKnob, pad ? &pad->sampler().ampModel() : nullptr);
	connectKnob(m_panningKnob, pad ? &pad->panningModel() : nullptr);
	connectKnob(m_tuneKnob, pad ? &pad->sampler().transposeModel() : nullptr);
	if (pad) { m_oneShotToggle->setModel(&pad->sampler().oneShotModel()); }
	m_oneShotToggle->setVisible(pad != nullptr);
	m_editButton->setVisible(pad != nullptr);
	// The editor follows the selection
	if (isEditing()) { editPad(pad); }

	// Show it in the list, too
	if (pad && m_tabModel.value() == static_cast<int>(ListTab::Kit))
	{
		const auto& samples = m_gopher->samples();
		m_list->setCurrentRow(static_cast<int>(std::find(samples.begin(), samples.end(), pad->sample()) - samples.begin()));
	}
	update();
}




// The sample list

void GopherView::kitChanged()
{
	// What was going to be put on a key can be gone now
	const auto pads = m_gopher->pads();
	const auto& samples = m_gopher->samples();
	if ((m_waitingPad && std::find(pads.begin(), pads.end(), m_waitingPad) == pads.end())
		|| (m_waitingSample && std::find(samples.begin(), samples.end(), m_waitingSample) == samples.end()))
	{
		stopWaitingForKey();
	}

	// A newly opened folder is what the user wants to see next
	if (m_shownFolder != m_gopher->folder())
	{
		m_shownFolder = m_gopher->folder();
		if (!m_shownFolder.isEmpty() && m_tabModel.value() != static_cast<int>(ListTab::Folder))
		{
			m_tabModel.setValue(static_cast<int>(ListTab::Folder));
		}
		else { refreshList(); }
	}
	else if (m_tabModel.value() == static_cast<int>(ListTab::Kit)) { refreshList(); }
	update();
}




void GopherView::refreshList()
{
	const int row = m_list->currentRow();
	const bool folder = m_tabModel.value() == static_cast<int>(ListTab::Folder);
	m_list->clear();
	if (folder) { fillFolderList(); }
	else
	{
		fillKitList();
		if (row >= 0 && row < m_list->count()) { m_list->setCurrentRow(row); }
	}
	m_list->setVisible(m_list->count() > 0);
	update();
}




void GopherView::fillKitList()
{
	const auto pads = m_gopher->pads();
	const auto& samples = m_gopher->samples();
	for (std::size_t i = 0; i < samples.size(); ++i)
	{
		std::vector<int> keys;
		for (const auto pad : pads)
		{
			if (pad->sample() == samples[i]) { keys.push_back(pad->root()); }
		}
		std::sort(keys.begin(), keys.end());
		QStringList names;
		for (int key : keys) { names << Gopher::keyName(key); }

		auto item = new QListWidgetItem(samples[i]->name, m_list);
		item->setData(KindRole, SampleItem);
		item->setData(PathRole, samples[i]->file.isEmpty() ? QString() : PathUtil::toAbsolute(samples[i]->file));
		item->setData(IndexRole, static_cast<int>(i));
		item->setData(KeysRole, names.join(' '));
		item->setToolTip(samples[i]->file.isEmpty() ? samples[i]->name : PathUtil::toAbsolute(samples[i]->file));
	}
}




void GopherView::fillFolderList()
{
	if (m_gopher->folder().isEmpty()) { return; }
	const QDir folder(PathUtil::toAbsolute(m_gopher->folder()));

	const auto add = [this](const QString& text, const QString& path, ItemKind kind)
	{
		auto item = new QListWidgetItem(text, m_list);
		item->setData(KindRole, kind);
		item->setData(PathRole, path);
		item->setToolTip(path);
	};
	if (auto parent = folder; parent.cdUp()) { add("..", parent.absolutePath(), FolderItem); }
	for (const auto& info : folder.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable,
		QDir::Name | QDir::IgnoreCase | QDir::LocaleAware))
	{
		add(info.fileName(), info.absoluteFilePath(), FolderItem);
	}
	for (const auto& info : audioFilesIn(folder)) { add(info.fileName(), info.absoluteFilePath(), FileItem); }
}




void GopherView::activateItem(QListWidgetItem* item)
{
	const auto path = item->data(PathRole).toString();
	switch (item->data(KindRole).toInt())
	{
	case FolderItem:
		m_gopher->setFolder(path);
		break;
	case FileItem:
		assignFiles({path}, -1);
		break;
	case SampleItem:
		assignSample(m_gopher->samples()[item->data(IndexRole).toInt()], -1);
		break;
	}
}




void GopherView::showListMenu(const QPoint& pos)
{
	const auto item = m_list->itemAt(pos);
	if (!item || item->data(KindRole).toInt() == FolderItem) { return; }

	QMenu menu(this);
	const int key = m_gopher->nextFreeKey();
	auto assign = key >= 0 ? menu.addAction(tr("Put on the next free key (%1)").arg(Gopher::keyName(key))) : nullptr;
	auto wait = menu.addAction(tr("Put on the next key I play (Shift+click)"));
	auto remove = item->data(KindRole).toInt() == SampleItem
		? menu.addAction(embed::getIcon("cancel"), tr("Remove from this instrument")) : nullptr;
	const auto chosen = menu.exec(m_list->viewport()->mapToGlobal(pos));
	if (!chosen) { return; }
	if (chosen == assign) { activateItem(item); }
	else if (chosen == wait) { waitForKey(item); }
	else if (chosen == remove)
	{
		const auto sample = m_gopher->samples()[item->data(IndexRole).toInt()];
		stopPreview();
		m_gopher->beginEdit();
		m_gopher->removeSample(sample);
	}
}




void GopherView::preview(QListWidgetItem* item)
{
	stopPreview();
	std::shared_ptr<const SampleBuffer> buffer;
	if (item->data(KindRole).toInt() == SampleItem)
	{
		buffer = m_gopher->samples()[item->data(IndexRole).toInt()]->buffer;
	}
	const auto path = item->data(PathRole).toString();
	if ((!buffer || buffer->empty()) && item->data(KindRole).toInt() != FolderItem && QFileInfo(path).isFile())
	{
		buffer = SampleBuffer::fromFile(path);
	}
	if (!buffer || buffer->empty()) { return; }

	auto handle = new SamplePlayHandle(new Sample(std::move(buffer)));
	// Stay alive until stopPreview(), so the pointer remains valid
	handle->setDoneMayReturnTrue(false);
	if (Engine::audioEngine()->addPlayHandle(handle)) { m_preview = handle; }
}




void GopherView::stopPreview()
{
	if (m_preview) { Engine::audioEngine()->removePlayHandle(std::exchange(m_preview, nullptr)); }
}




// Adding samples

void GopherView::openSamples(int key)
{
	QString directory;
	if (!m_gopher->folder().isEmpty()) { directory = PathUtil::toAbsolute(m_gopher->folder()); }
	else if (!m_gopher->samples().empty() && !m_gopher->samples().back()->file.isEmpty())
	{
		directory = QFileInfo(PathUtil::toAbsolute(m_gopher->samples().back()->file)).absolutePath();
	}
	const auto files = FileDialog::openAudioFiles(directory);
	if (!files.isEmpty()) { assignFiles(files, key); }
}




void GopherView::openFolder()
{
	const auto start = m_gopher->folder().isEmpty() ? ConfigManager::inst()->userSamplesDir()
		: PathUtil::toAbsolute(m_gopher->folder());
	const auto folder = FileDialog::getExistingDirectory(this, tr("Open sample folder"), start);
	if (folder.isEmpty()) { return; }
	m_gopher->setFolder(folder);
	m_tabModel.setValue(static_cast<int>(ListTab::Folder));
}




void GopherView::assignFiles(const QStringList& files, int key)
{
	m_gopher->beginEdit();
	int assigned = 0;
	int first = -1;
	QString name;
	for (const auto& file : files)
	{
		// The first one goes exactly where it was dropped, the others must not replace anything
		const int target = assigned == 0 && key >= 0 ? key
			: m_gopher->nextFreeKey(first >= 0 ? first : Gopher::FirstKey);
		if (target < 0) { break; }
		const auto known = m_gopher->samples().size();
		const auto sample = m_gopher->addFile(file);
		if (!m_gopher->assign(target, sample))
		{
			if (m_gopher->samples().size() > known) { m_gopher->removeSample(sample); }
			continue;
		}
		if (first < 0) { first = target; }
		name = sample->name;
		++assigned;
	}
	if (assigned == 0)
	{
		showStatus(m_gopher->nextFreeKey() < 0 && key < 0 ? tr("All keys are taken") : tr("Couldn't read this file"));
		return;
	}
	m_stage->selectPad(m_gopher->padAt(first));
	m_stage->scrollToKey(first);
	showStatus(assigned == 1 ? tr("%1 is on %2").arg(name, Gopher::keyName(first))
		: tr("%1 samples, starting at %2").arg(assigned).arg(Gopher::keyName(first)));
}




void GopherView::assignSample(const GopherSamplePtr& sample, int key)
{
	if (key < 0) { key = m_gopher->nextFreeKey(); }
	if (key < 0)
	{
		showStatus(tr("All keys are taken"));
		return;
	}
	m_gopher->beginEdit();
	if (!m_gopher->assign(key, sample))
	{
		showStatus(tr("Couldn't read this file"));
		return;
	}
	m_stage->selectPad(m_gopher->padAt(key));
	m_stage->scrollToKey(key);
	showStatus(tr("%1 is on %2").arg(sample->name, Gopher::keyName(key)));
}




// Choosing a key by playing it

void GopherView::waitForKey(GopherPad* pad)
{
	stopWaitingForKey();
	m_waitingPad = pad;
	startWaitingForKey(pad->sample()->name);
}




void GopherView::waitForKey(QListWidgetItem* item)
{
	const int kind = item->data(KindRole).toInt();
	if (kind == FolderItem) { return; }
	stopWaitingForKey();
	if (kind == SampleItem) { m_waitingSample = m_gopher->samples()[item->data(IndexRole).toInt()]; }
	else { m_waitingFile = item->data(PathRole).toString(); }
	startWaitingForKey(item->text());
}




void GopherView::startWaitingForKey(const QString& name)
{
	m_waitingName = name;
	// Notes can arrive from the MIDI thread, and while the note is still being created
	m_keyConnection = connect(m_gopher->instrumentTrack(), &InstrumentTrack::midiNoteOn, this,
		[this](const Note& note) { keyPlayed(note.key()); }, Qt::QueuedConnection);

	// The focus also brings the MIDI keyboard to this track
	if (m_stage->hasFocus()) { m_gopher->instrumentTrack()->autoAssignMidiDevice(true); }
	else { m_stage->setFocus(); }
	update();
}




void GopherView::stopWaitingForKey()
{
	if (!isWaitingForKey()) { return; }
	disconnect(m_keyConnection);
	m_keyConnection = {};
	m_waitingPad = nullptr;
	m_waitingSample.reset();
	m_waitingFile.clear();
	m_waitingName.clear();
	update();
}




void GopherView::keyPlayed(int key)
{
	// Other notes of a chord can still be queued
	if (!isWaitingForKey() || key < 0 || key >= NumKeys) { return; }
	const auto pad = m_waitingPad;
	const auto sample = m_waitingSample;
	const auto file = m_waitingFile;
	stopWaitingForKey();

	if (sample) { assignSample(sample, key); }
	else if (!file.isEmpty()) { assignFiles({file}, key); }
	else if (pad)
	{
		if (key != pad->root())
		{
			m_gopher->beginEdit();
			m_gopher->movePad(pad, key);
		}
		m_stage->selectPad(pad);
		m_stage->scrollToKey(key);
		showStatus(tr("%1 is on %2").arg(pad->sample()->name, Gopher::keyName(key)));
	}
}




void GopherView::showKeyMenu(int key, const QPoint& globalPos)
{
	// Long lists go into a submenu
	constexpr std::size_t maxInlineSamples = 12;

	const auto keyName = Gopher::keyName(key);
	const auto pad = m_gopher->padAt(key);

	QMenu menu(this);
	auto title = menu.addAction(pad ? QString("%1: %2").arg(keyName, pad->sample()->name) : keyName);
	title->setEnabled(false);
	menu.addSeparator();
	menu.addAction(embed::getIcon("sample_file"), tr("Load sample from file..."), this, [this, key] { openSamples(key); });

	if (const auto& samples = m_gopher->samples(); !samples.empty())
	{
		auto target = &menu;
		if (samples.size() > maxInlineSamples) { target = menu.addMenu(tr("Samples in this kit")); }
		else { menu.addSection(tr("Samples in this kit")); }
		for (const auto& sample : samples)
		{
			auto action = target->addAction(QString(sample->name).replace('&', "&&"), this,
				[this, sample, key] { assignSample(sample, key); });
			action->setCheckable(true);
			action->setChecked(pad && pad->root() == key && pad->sample() == sample);
		}
	}

	if (!m_gopher->folder().isEmpty())
	{
		const QDir folder(PathUtil::toAbsolute(m_gopher->folder()));
		if (const auto files = audioFilesIn(folder); !files.isEmpty())
		{
			auto folderMenu = menu.addMenu(embed::getIcon("folder"), tr("From folder \"%1\"").arg(folder.dirName()));
			for (const auto& info : files)
			{
				const auto path = info.absoluteFilePath();
				folderMenu->addAction(info.fileName().replace('&', "&&"), this, [this, path, key] { assignFiles({path}, key); });
			}
		}
	}

	if (pad)
	{
		menu.addSeparator();
		auto edit = menu.addAction(embed::getIcon("edit_draw"), tr("Edit sample"), this, [this, pad] { editPad(pad); });
		edit->setEnabled(pad->sample()->loaded());
		menu.addAction(tr("Move to the next key I play (Shift+click)"), this, [this, pad] { waitForKey(pad); });
		if (pad->low() != pad->high())
		{
			menu.addAction(tr("Shrink to one key"), this, [this, pad]
			{
				m_gopher->beginEdit();
				m_gopher->setPadRange(pad, pad->root(), pad->root());
			});
		}
		menu.addAction(embed::getIcon("cancel"), tr("Take off the keyboard"), this, [this, pad]
		{
			m_gopher->beginEdit();
			m_gopher->removePad(pad);
		});
	}
	menu.exec(globalPos);
}




// Drag and drop

bool GopherView::canDrop(const QDropEvent* event) const
{
	const auto mime = event->mimeData();
	if (mime->hasFormat(Clipboard::mimeType(Clipboard::MimeType::StringPair)))
	{
		const auto key = StringPairDrag::decodeKey(const_cast<QDropEvent*>(event));
		return key == SampleKey || key == SampleDataKey || key == ListKey || key == clipKey();
	}
	const auto urls = mime->urls();
	return std::any_of(urls.begin(), urls.end(), [](const QUrl& url)
	{
		const QFileInfo info(url.toLocalFile());
		return url.isLocalFile() && (info.isDir() || Gopher::isAudioExtension(info.suffix()));
	});
}




bool GopherView::drop(QDropEvent* event, int key)
{
	if (!canDrop(event)) { return false; }

	QStringList files;
	GopherSamplePtr sample;
	std::shared_ptr<const SampleBuffer> buffer;
	QString name;

	if (event->mimeData()->hasFormat(Clipboard::mimeType(Clipboard::MimeType::StringPair)))
	{
		const auto type = StringPairDrag::decodeKey(event);
		const auto value = StringPairDrag::decodeValue(event);
		if (type == SampleKey) { files << value; }
		else if (type == SampleDataKey) { buffer = SampleClip::decodeSampleDragData(value, &name); }
		else if (type == ListKey)
		{
			// Only valid in the instrument it was dragged from
			const int index = value.section('/', 1).toInt();
			if (value.section('/', 0, 0) != QString::number(m_gopher->id())
				|| index >= static_cast<int>(m_gopher->samples().size())) { return false; }
			sample = m_gopher->samples()[index];
		}
		else
		{
			DataFile dataFile(value.toUtf8());
			const auto clip = dataFile.content().firstChildElement("clips").firstChildElement("clip")
				.firstChildElement("sampleclip");
			name = clip.attribute("name");
			if (const auto src = clip.attribute("src"); !src.isEmpty()) { files << src; }
			else if (const int rate = clip.attribute("sample_rate").toInt(); rate > 0)
			{
				buffer = SampleBuffer::fromBase64(clip.attribute("data"), rate);
			}
		}
	}
	else
	{
		for (const auto& url : event->mimeData()->urls())
		{
			const QFileInfo info(url.toLocalFile());
			if (info.isDir()) { m_gopher->setFolder(info.absoluteFilePath()); }
			else if (Gopher::isAudioExtension(info.suffix())) { files << info.absoluteFilePath(); }
		}
		// Just a folder: it is open now
		if (files.isEmpty()) { return true; }
	}

	if (buffer && !buffer->empty())
	{
		m_gopher->beginEdit();
		sample = m_gopher->addBuffer(std::move(buffer), name);
		if (key >= 0 && m_gopher->assign(key, sample)) { m_stage->selectPad(m_gopher->padAt(key)); }
		return true;
	}
	if (sample)
	{
		if (key >= 0) { assignSample(sample, key); }
		return true;
	}
	if (files.isEmpty()) { return false; }
	if (key >= 0) { assignFiles(files, key); }
	else
	{
		m_gopher->beginEdit();
		for (const auto& file : files) { m_gopher->addFile(file); }
		m_tabModel.setValue(static_cast<int>(ListTab::Kit));
	}
	return true;
}




void GopherView::dragEnterEvent(QDragEnterEvent* event)
{
	if (canDrop(event)) { event->acceptProposedAction(); }
	else { event->ignore(); }
}




void GopherView::dropEvent(QDropEvent* event)
{
	// Next to the stage: only collect the samples
	if (drop(event, -1)) { event->accept(); }
	else { event->ignore(); }
}

} // namespace lmms::gui
