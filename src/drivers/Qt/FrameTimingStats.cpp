/* FCE Ultra - NES/Famicom Emulator
 *
 * Copyright notice for this file:
 *  Copyright (C) 2020 mjbudd77
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */
#include "Qt/FrameTimingStats.h"
#include "Qt/FramePresentHistory.h"

#include <algorithm>
#include <array>
#include <cstdio>

#include <QCloseEvent>
#include <QCoreApplication>
#include <QPainter>
#include <QPaintEvent>
#include <QRegion>
#include <QScrollArea>
#include <QSettings>
#include <QLabel>
#include <QSpinBox>
#include <QStyle>
#include <QStyleOptionHeader>

#include "../../profiler.h"
#include "Qt/throttle.h"
#include "Qt/VsyncMonitor.h"
#include "Qt/WindowLayoutManager.h"

class FrameTimingDisplay : public QWidget
{
public:
	explicit FrameTimingDisplay(QWidget *parent = nullptr) : QWidget(parent)
	{
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	}

	void setStats(const frameTimingStat_t &value, const QString &pacing, const QString &pattern)
	{
		const Rows nextRows = formatRows(value);
		ensureLayout();
		QRegion dirty;
		if (!haveStats || stats.enabled != value.enabled)
		{
			dirty = rect();
		}
		else
		{
			if (pacingText != pacing || patternText != pattern)
				dirty += QRect(0, 0, width(), tableTop());

			const int valueWidth = (width() - cachedParameterWidth) / 5;
			for (int row = 0; row < static_cast<int>(nextRows.size()); ++row)
			{
				const int y = tableTop() + (row + 1) * rowHeight();
				for (int col = 0; col < 5; ++col)
				{
					if (rows[row][col] != nextRows[row][col])
						dirty += columnRect(col + 1, y, cachedParameterWidth, valueWidth, rowHeight());
				}
			}
		}
		stats = value;
		rows = nextRows;
		pacingText = pacing;
		patternText = pattern;
		haveStats = true;
		if (!dirty.isEmpty())
			update(dirty);
	}

	QSize sizeHint() const override
	{
		ensureLayout();
		return cachedSizeHint;
	}

	QSize minimumSizeHint() const override { return sizeHint(); }

protected:
	void changeEvent(QEvent *event) override
	{
		QWidget::changeEvent(event);
		if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange ||
		    event->type() == QEvent::LanguageChange)
		{
			layoutValid = false;
			updateGeometry();
			update();
		}
	}

	void paintEvent(QPaintEvent *event) override
	{
		FCEU_PROFILE_FUNC("Frame Timing Statistics paint");
		ensureLayout();
		QPainter painter(this);
		painter.fillRect(event->rect(), palette().base());

		const QFontMetrics fm(font());
		const int margin = 8;
		const int textWidth = width() - 2 * margin;
		const QRegion &dirty = event->region();
		if (dirty.intersects(QRect(0, 0, width(), tableTop())))
		{
			int y = margin;
			const int textFlags = Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap;
			painter.setPen(palette().color(QPalette::Text));
			const int pacingHeight = fm.boundingRect(QRect(0, 0, textWidth, 10000), textFlags, pacingText).height();
			painter.drawText(QRect(margin, y, textWidth, pacingHeight), textFlags, pacingText);
			y += pacingHeight + margin;
			paintPattern(painter, margin, y, textWidth);
			y = cachedStatusHeight;
			painter.drawText(QRect(margin, y, textWidth, rowHeight()), Qt::AlignLeft | Qt::AlignVCenter,
			                 label("Timing Statistics"));
		}
		const int tableTop = this->tableTop();
		const int parameterWidth = cachedParameterWidth;
		const int valueWidth = (width() - parameterWidth) / 5;
		const int height = rowHeight();
		for (int col = 0; col < 6; ++col)
		{
			if (!dirty.intersects(columnRect(col, tableTop, parameterWidth, valueWidth, height)))
				continue;
			QStyleOptionHeader option;
			option.initFrom(this);
			option.rect = columnRect(col, tableTop, parameterWidth, valueWidth, height);
			option.section = col;
			option.position = col == 0 ? QStyleOptionHeader::Beginning :
				(col == 5 ? QStyleOptionHeader::End : QStyleOptionHeader::Middle);
			option.text = cachedHeaders[col];
			option.textAlignment = col == 0 ? Qt::AlignLeft | Qt::AlignVCenter : Qt::AlignCenter;
			if (!stats.enabled)
			{
				option.state &= ~QStyle::State_Enabled;
				option.palette.setCurrentColorGroup(QPalette::Disabled);
			}
			painter.save();
			style()->drawControl(QStyle::CE_Header, &option, &painter, this);
			painter.restore();
		}

		const QPalette::ColorGroup group = stats.enabled ? palette().currentColorGroup() : QPalette::Disabled;
		painter.setPen(palette().color(group, QPalette::Text));
		for (int row = 0; row < static_cast<int>(rows.size()); ++row)
		{
			const int y = tableTop + (row + 1) * height;
			const QRect rowRect(0, y, width(), height);
			if (!dirty.intersects(rowRect))
				continue;
			if (row % 2)
				painter.fillRect(rowRect, palette().brush(group, QPalette::AlternateBase));
			QRect nameRect = columnRect(0, y, parameterWidth, valueWidth, height).adjusted(8, 0, -4, 0);
			if (dirty.intersects(nameRect))
				painter.drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter, cachedRowLabels[row]);
			for (int col = 1; col < 6; ++col)
			{
				QRect cell = columnRect(col, y, parameterWidth, valueWidth, height).adjusted(2, 0, -2, 0);
				if (!dirty.intersects(cell))
					continue;
				painter.drawText(cell, Qt::AlignCenter, fm.elidedText(rows[row][col - 1], Qt::ElideRight, cell.width()));
			}
		}
	}

private:
	using Row = std::array<QString, 5>;
	using Rows = std::array<Row, 11>;

	static Rows formatRows(const frameTimingStat_t &stats)
	{
		auto number = [](double value, int precision) { return QString::number(value, 'f', precision); };
		auto timeRow = [&number](double target, double average, double deviation, double minimum, double maximum, bool valid,
		                         const QString &prefix = QString()) -> Row {
			return { prefix + number(target * 1000.0, 3),
			         valid ? number(average * 1000.0, 3) : QStringLiteral("-"),
			         valid ? number(deviation * 1000.0, 3) : QStringLiteral("-"),
			         number(minimum * 1000.0, 3), number(maximum * 1000.0, 3) };
		};
		auto percentRow = [&number, &stats](double target, double average, double deviation, double minimum, double maximum,
		                                  const QString &prefix) -> Row {
			if (stats.frameTimeAbs.tgt <= 0.0)
				return { QStringLiteral("-"), QStringLiteral("-"), QStringLiteral("-"), QStringLiteral("-"), QStringLiteral("-") };
			const double scale = 100.0 / stats.frameTimeAbs.tgt;
			return { prefix + number(target * scale, 1),
			         stats.frameAverageValid ? number(average, 1) : QStringLiteral("-"),
			         stats.frameAverageValid ? number(deviation, 1) : QStringLiteral("-"),
			         number(minimum * scale, 1), number(maximum * scale, 1) };
		};
		const auto &a = stats.frameTimeAbs;
		const auto &d = stats.frameTimeDel;
		const auto &w = stats.frameTimeWork;
		const auto &i = stats.frameTimeIdle;
		const auto &v = stats.videoTimeDel;
		const auto &s = stats.emuSignalDelay;
		return {{
			timeRow(a.tgt, a.avg, a.stddev, a.min, a.max, stats.frameAverageValid),
			timeRow(d.tgt, d.avg, d.stddev, d.min, d.max, stats.frameAverageValid),
			timeRow(w.tgt, w.avg, w.stddev, w.min, w.max, stats.frameAverageValid, QStringLiteral("lt ")),
			timeRow(i.tgt, i.avg, i.stddev, i.min, i.max, stats.frameAverageValid, QStringLiteral("gt ")),
			percentRow(w.tgt, stats.frameWorkPercentAvg, stats.frameWorkPercentStddev, w.min, w.max, QStringLiteral("lt ")),
			percentRow(i.tgt, stats.frameIdlePercentAvg, stats.frameIdlePercentStddev, i.min, i.max, QStringLiteral("gt ")),
			timeRow(v.tgt, v.avg, v.stddev, v.min, v.max, stats.videoAverageValid),
			timeRow(s.tgt, s.avg, s.stddev, s.min, s.max, stats.signalAverageValid),
			{ QStringLiteral("0"), QString::number(stats.lateCount), QStringLiteral("-"), QString(), QString() },
			{ QStringLiteral("-"), QString::number(stats.repeatCount), QStringLiteral("-"), QString(), QString() },
			{ QStringLiteral("0"), QString::number(stats.dropCount), QStringLiteral("-"), QString(), QString() }
		}};
	}

	void ensureLayout() const
	{
		if (layoutValid)
			return;
		const QFontMetrics fm(font());
		int parameterWidth = fm.horizontalAdvance(label("Parameter"));
		for (size_t row = 0; row < rowNames.size(); ++row)
		{
			cachedRowLabels[row] = label(rowNames[row]);
			parameterWidth = std::max(parameterWidth, fm.horizontalAdvance(cachedRowLabels[row]));
		}
		int columnWidth = fm.horizontalAdvance(QStringLiteral("lt -0000.000"));
		for (size_t col = 0; col < headerNames.size(); ++col)
		{
			cachedHeaders[col] = label(headerNames[col]);
			if (col > 0)
				columnWidth = std::max(columnWidth, fm.horizontalAdvance(cachedHeaders[col]));
		}
		cachedParameterWidth = parameterWidth + 16;
		for (QString &rowLabel : cachedRowLabels)
			rowLabel = fm.elidedText(rowLabel, Qt::ElideRight, cachedParameterWidth - 12);
		const int preferredWidth = cachedParameterWidth + 5 * (columnWidth + 16);
		cachedStatusHeight = statusHeight(preferredWidth);
		cachedSizeHint = QSize(preferredWidth, cachedStatusHeight +
		                       rowHeight() * static_cast<int>(rowNames.size() + 2));
		layoutValid = true;
	}

	int tableTop() const { return cachedStatusHeight + rowHeight(); }

	static QString label(const char *text)
	{
		return QCoreApplication::translate("FrameTimingDialog_t", text);
	}
	int rowHeight() const { return fontMetrics().height() + 8; }
	int statusHeight(int width) const
	{
		const QFontMetrics fm(font());
		const int flags = Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap;
		const int textWidth = width - 16;
		const QRect bounds(0, 0, textWidth, 10000);
		const QString messages[] = {
			label("Frame pacing: Video VSync, locked to the display") + label(" vblank") +
				label(" (%1 Hz)").arg(1000.0, 0, 'f', 3),
			label("Frame pacing: Video VSync, measuring the display refresh (sleep timer paced)"),
			label("Frame pacing: sleep timer fallback. Video VSync is selected but no display vblanks arrive; "
			      "the display may be asleep or disconnected."),
			label("Frame pacing: sleep timer fallback. Video VSync is selected but no video swaps arrive; "
			      "it needs the OpenGL or Vulkan driver with Enable Vertical Sync turned on."),
			label("Frame pacing: sleep timer")
		};
		int pacingHeight = 0;
		for (const QString &message : messages)
			pacingHeight = std::max(pacingHeight, fm.boundingRect(bounds, flags, message).height());
		return 24 + pacingHeight + patternHeight(textWidth);
	}

	static constexpr int patternSlots = FRAME_PRESENT_HISTORY_SLOTS;
	int boxSize() const { return std::max(8, fontMetrics().height() - 2); }
	static constexpr int boxGap = 3;
	int boxesPerRow(int textWidth) const
	{
		return std::max(1, std::min(patternSlots, (textWidth + boxGap) / (boxSize() + boxGap)));
	}
	int patternHeight(int textWidth) const
	{
		const int perRow = boxesPerRow(textWidth);
		const int boxRows = (patternSlots + perRow - 1) / perRow;
		const int lineHeight = fontMetrics().height();
		return lineHeight + 4 + boxRows * (boxSize() + boxGap) + 2 + lineHeight;
	}
	QColor presentColor(char kind) const
	{
		QColor color = framePresentColor(kind);
		if (!color.isValid())
			return color;
		if (!stats.enabled)
		{
			const QColor base = palette().color(QPalette::Base);
			color = QColor((color.red() + 2 * base.red()) / 3, (color.green() + 2 * base.green()) / 3,
			               (color.blue() + 2 * base.blue()) / 3);
		}
		return color;
	}
	void paintBox(QPainter &painter, const QRect &box, char kind) const
	{
		const QColor fill = presentColor(kind);
		if (fill.isValid())
			painter.fillRect(box, fill);
		painter.setPen(palette().color(stats.enabled ? QPalette::Active : QPalette::Disabled, QPalette::Mid));
		painter.drawRect(box.adjusted(0, 0, -1, -1));
	}
	void paintPattern(QPainter &painter, int x, int y, int textWidth) const
	{
		const QFontMetrics fm(font());
		const QPalette::ColorGroup group = stats.enabled ? palette().currentColorGroup() : QPalette::Disabled;
		const QColor textColor = palette().color(group, QPalette::Text);
		const int lineHeight = fm.height();
		painter.setPen(textColor);
		painter.drawText(QRect(x, y, textWidth, lineHeight), Qt::AlignLeft | Qt::AlignVCenter,
		                 fm.elidedText(label("Recent frame outcomes, oldest to newest:"), Qt::ElideRight, textWidth));
		y += lineHeight + 4;

		// Right-align the history so the newest frame stays in the last slot while it fills.
		const QByteArray kinds = patternText.toLatin1().right(patternSlots);
		const int offset = patternSlots - kinds.size();
		const int box = boxSize();
		const int perRow = boxesPerRow(textWidth);
		for (int slot = 0; slot < patternSlots; ++slot)
		{
			const QRect rect(x + (slot % perRow) * (box + boxGap), y + (slot / perRow) * (box + boxGap), box, box);
			paintBox(painter, rect, slot >= offset ? kinds[slot - offset] : '\0');
		}
		y += ((patternSlots + perRow - 1) / perRow) * (box + boxGap) + 2;

		int legendX = x;
		const struct { char kind; const char *text; } legend[] = {
			{ 'N', QT_TRANSLATE_NOOP("FrameTimingDialog_t", "New") },
			{ 'R', QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Repeated") },
			{ 'D', QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Dropped") }
		};
		const int legendBox = std::max(6, lineHeight - 6);
		for (const auto &entry : legend)
		{
			paintBox(painter, QRect(legendX, y + (lineHeight - legendBox) / 2, legendBox, legendBox), entry.kind);
			legendX += legendBox + 4;
			const QString text = label(entry.text);
			painter.setPen(textColor);
			painter.drawText(QRect(legendX, y, fm.horizontalAdvance(text), lineHeight),
			                 Qt::AlignLeft | Qt::AlignVCenter, text);
			legendX += fm.horizontalAdvance(text) + 14;
		}
	}
	QRect columnRect(int col, int y, int parameterWidth, int valueWidth, int height) const
	{
		if (col == 0)
			return QRect(0, y, parameterWidth, height);
		const int x = parameterWidth + (col - 1) * valueWidth;
		return QRect(x, y, col == 5 ? width() - x : valueWidth, height);
	}

	const std::array<const char *, 6> headerNames = {{
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Parameter"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Target"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Average"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Std. Dev."),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Minimum"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Maximum")
	}};
	const std::array<const char *, 11> rowNames = {{
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Frame Period ms"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Frame Delta ms"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Frame Work ms"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Frame Idle ms"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Frame Work %"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Frame Idle %"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Video Period ms"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "EMU Signal Delay ms"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Frame Late Count"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Frames Repeated"),
		QT_TRANSLATE_NOOP("FrameTimingDialog_t", "Frames Dropped")
	}};
	frameTimingStat_t stats = {};
	Rows rows = {};
	bool haveStats = false;
	mutable bool layoutValid = false;
	mutable int cachedParameterWidth = 0;
	mutable int cachedStatusHeight = 0;
	mutable QSize cachedSizeHint;
	mutable std::array<QString, 6> cachedHeaders;
	mutable std::array<QString, 11> cachedRowLabels;
	QString pacingText;
	QString patternText;
};

static FrameTimingDialog_t *frameTimingWin = nullptr;

int openFrameTimingWindow(QWidget *parent)
{
	if (frameTimingWin != nullptr)
	{
		frameTimingWin->activateWindow();
		frameTimingWin->raise();
		return -1;
	}
	frameTimingWin = new FrameTimingDialog_t(parent);
	frameTimingWin->show();
	return 0;
}

FrameTimingDialog_t::FrameTimingDialog_t(QWidget *parent) : QDialog(parent)
{
	frameTimingStat_t stats;
	getFrameTimingStats(&stats);
	QSettings settings;

	setWindowTitle("Frame Timing Statistics");
	resize(512, 512);

	QVBoxLayout *mainLayout = new QVBoxLayout(this);
	QHBoxLayout *controls = new QHBoxLayout();
	timingEnable = new QCheckBox(tr("Enable Timing Statistics Calculations"));
	timingEnable->setToolTip(tr("Enable statistics collection and refresh this display five times per second."));
	QPushButton *resetBtn = new QPushButton(tr("Reset"));
	resetBtn->setIcon(style()->standardIcon(QStyle::SP_DialogResetButton));
	timingEnable->setChecked(stats.enabled);
	controls->addWidget(timingEnable);
	controls->addWidget(resetBtn);
	mainLayout->addLayout(controls);

	QHBoxLayout *sampleControls = new QHBoxLayout();
	QLabel *sampleLabel = new QLabel(tr("Samples per average:"));
	QSpinBox *sampleCount = new QSpinBox();
	sampleCount->setRange(2, 10000);
	sampleCount->setKeyboardTracking(false);
	bool validCount = false;
	const int savedCount = settings.value("frameTimingWindow/sampleCount", 60).toInt(&validCount);
	if (!validCount || savedCount < 2 || savedCount > 10000)
	{
		std::fprintf(stderr, "Invalid saved frame timing sample count; using 60.\n");
		sampleCount->setValue(60);
	}
	else
	{
		sampleCount->setValue(savedCount);
	}
	setFrameTimingSampleCount(static_cast<unsigned int>(sampleCount->value()));
	sampleLabel->setBuddy(sampleCount);
	sampleCount->setToolTip(tr("Number of samples per average and population standard deviation. Changing it starts new batches."));
	sampleControls->addWidget(sampleLabel);
	sampleControls->addWidget(sampleCount);
	sampleControls->addStretch();
	mainLayout->addLayout(sampleControls);
	connect(sampleCount, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int value) {
		setFrameTimingSampleCount(static_cast<unsigned int>(value));
		QSettings().setValue("frameTimingWindow/sampleCount", value);
		updatePeriodic();
	});

	QScrollArea *scroll = new QScrollArea();
	scroll->setWidgetResizable(true);
	statsDisplay = new FrameTimingDisplay();
	scroll->setWidget(statsDisplay);
	mainLayout->addWidget(scroll);

	QPushButton *closeButton = new QPushButton(tr("Close"));
	closeButton->setIcon(style()->standardIcon(QStyle::SP_DialogCloseButton));
	QHBoxLayout *buttons = new QHBoxLayout();
	buttons->addStretch(5);
	buttons->addWidget(closeButton, 1);
	mainLayout->addLayout(buttons);

	updateTimer = new QTimer(this);
	updateTimer->setInterval(200);
	connect(updateTimer, &QTimer::timeout, this, &FrameTimingDialog_t::updatePeriodic);
	connect(timingEnable, &QCheckBox::toggled, this, &FrameTimingDialog_t::timingEnableChanged);
	connect(resetBtn, &QPushButton::clicked, this, &FrameTimingDialog_t::resetTimingClicked);
	connect(closeButton, &QPushButton::clicked, this, &FrameTimingDialog_t::closeWindow);

	updatePeriodic();
	if (stats.enabled)
		updateTimer->start();

	WindowLayoutManager *layoutMgr = WindowLayoutManager::instance();
	layoutMgr->registerWindow(this, "FrameTiming");
	if (!layoutMgr->restorePendingLayout(this))
		restoreGeometry(settings.value("frameTimingWindow/geometry").toByteArray());
	connect(this, &QDialog::rejected, this, &QObject::deleteLater);
}

FrameTimingDialog_t::~FrameTimingDialog_t(void)
{
	QSettings settings;
	WindowLayoutManager::instance()->unregisterWindow(this);
	if (frameTimingWin == this)
		frameTimingWin = nullptr;
	updateTimer->stop();
	settings.setValue("frameTimingWindow/geometry", saveGeometry());
}

bool FrameTimingDialog_t::event(QEvent *event)
{
	if (event->type() == QEvent::UpdateRequest)
	{
		FCEU_PROFILE_FUNC("Frame Timing Dialog Flush");
		return QDialog::event(event);
	}
	if (event->type() == QEvent::LayoutRequest)
	{
		FCEU_PROFILE_FUNC("Frame Timing Dialog Layout");
		return QDialog::event(event);
	}
	return QDialog::event(event);
}

void FrameTimingDialog_t::closeEvent(QCloseEvent *event)
{
	done(0);
	deleteLater();
	event->accept();
}

void FrameTimingDialog_t::closeWindow(void)
{
	done(0);
	deleteLater();
}

void FrameTimingDialog_t::updatePeriodic(void)
{
	FCEU_PROFILE_FUNC("Frame Timing Dialog update");
	frameTimingStat_t stats;
	getFrameTimingStats(&stats);
	char pattern[64];
	getFramePresentPattern(pattern, sizeof(pattern));
	statsDisplay->setStats(stats, pacingText(), QString::fromLatin1(pattern));
}

QString FrameTimingDialog_t::pacingText(void) const
{
	QString text;
	double period = videoVsyncRefreshPeriod();
	switch (getFramePacingState())
	{
		case PACING_VSYNC_LOCKED:
			text = tr("Frame pacing: Video VSync, locked to the display");
			if (vsyncMonitorActive())
				text += tr(" vblank");
			if (period > 0.0)
				text += tr(" (%1 Hz)").arg(1.0 / period, 0, 'f', 3);
			break;
		case PACING_VSYNC_MEASURING:
			text = tr("Frame pacing: Video VSync, measuring the display refresh (sleep timer paced)");
			break;
		case PACING_VSYNC_NO_SWAPS:
			if (vsyncMonitorSupported())
				text = tr("Frame pacing: sleep timer fallback. Video VSync is selected but no display vblanks arrive; "
				          "the display may be asleep or disconnected.");
			else
				text = tr("Frame pacing: sleep timer fallback. Video VSync is selected but no video swaps arrive; "
				          "it needs the OpenGL or Vulkan driver with Enable Vertical Sync turned on.");
			break;
		default:
			text = tr("Frame pacing: sleep timer");
			break;
	}
	return text;
}

void FrameTimingDialog_t::timingEnableChanged(bool state)
{
	setFrameTimingEnable(state);
	if (state)
		updateTimer->start();
	else
		updateTimer->stop();
	updatePeriodic();
}

void FrameTimingDialog_t::resetTimingClicked(void)
{
	resetFrameTiming();
	updatePeriodic();
}
