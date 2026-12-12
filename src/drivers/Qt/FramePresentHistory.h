#pragma once

#include <QColor>

static constexpr int FRAME_PRESENT_HISTORY_SLOTS = 32;

inline QColor framePresentColor(char kind)
{
	switch (kind)
	{
		case 'N': return QColor(40, 170, 60);
		case 'R': return QColor(235, 195, 20);
		case 'D': return QColor(215, 45, 45);
		default: return QColor();
	}
}
