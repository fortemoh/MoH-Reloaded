/*
===========================================================================
Copyright (C) 2015 the OpenMoHAA team

This file is part of OpenMoHAA source code.

OpenMoHAA source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenMoHAA source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenMoHAA source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

#include "ui_local.h"

Event W_Console_ChildSizeChanged
(
	"_console_childsizechanged",
	EV_DEFAULT,
	NULL,
	NULL,
	"Signal that the child area of the floating window has changed"
);

Event EV_Console_Print
(
	"print",
	EV_DEFAULT,
	"s",
	"string",
	"Print the string to the console"
);

CLASS_DECLARATION(UIWidget, UIConsole, NULL) {
	{&W_SizeChanged,    &UIConsole::OnSizeChanged},
	{&EV_Console_Print, &UIConsole::Print        },
	{NULL,              NULL                     }
};

UIConsole::UIConsole()
{
	m_historyposition = NULL;
	m_consolehandler  = NULL;
	m_firstitem       = 0;
	m_numitems        = 0;
	m_caret           = 0;

	m_scroll = new UIVertScroll();
	AllowActivate(true);

	m_maxitems = MAX_CONSOLE_ITEMS;
	m_items    = new item[m_maxitems];
}

UIConsole::~UIConsole()
{
	delete[] m_items;
}

void UIConsole::setMaxItems(int count)
{
	if (count < 1 || count == m_maxitems) {
		return;
	}

	delete[] m_items;
	m_maxitems = count;
	m_items    = new item[m_maxitems];
	Clear();
}

void UIConsole::DrawBottomLine(void)
{
	int        promptwidth;
	static str prompt = ">";
	int        top;
	float      topScaled;
	int        iXPos;
	int        iMaxStringWidth;
	int        widthbeforecaret;

	promptwidth = m_font->getWidth(prompt.c_str(), -1);
	top         = m_frame.size.height - m_font->getHeight(getHighResScale());
	topScaled   = top / getHighResScale()[1];
	m_font->Print(0.0, topScaled, prompt.c_str(), -1, getHighResScale());

	iXPos           = promptwidth + 1;
	iMaxStringWidth = m_frame.size.width - iXPos - m_scroll->getSize().width;

	if (m_caret > m_currentline.length()) {
		// Make sure to not overflow
		m_caret = m_currentline.length();
	}

	widthbeforecaret = promptwidth + m_font->getWidth(m_currentline.c_str(), m_caret);

	static const char *indicator = "...";
	const char        *pString;
	int                indicatorwidth;
	int                iChar;
	int                iCharLength;
	int                iStringLength;

	if (widthbeforecaret < iMaxStringWidth) {
		m_font->Print(iXPos, topScaled, m_currentline.c_str(), -1, getHighResScale());
	} else {
		indicatorwidth = m_font->getWidth(indicator, -1);
		m_font->Print(iXPos, topScaled, indicator, -1, getHighResScale());

		iXPos += indicatorwidth;
		iMaxStringWidth -= indicatorwidth;

		if (m_caret > 0) {
			pString       = &m_currentline[m_caret - 1];
			iStringLength = 0;
			iCharLength   = m_font->getCharWidth(pString[0]);

			for (iChar = m_caret; iChar > 1 && iStringLength + iCharLength < iMaxStringWidth; iChar--) {
				iCharLength = m_font->getCharWidth(*pString);
				iStringLength += iCharLength;
				pString--;
			}

			m_font->Print(iXPos, topScaled, pString + 1, -1, getHighResScale());
			widthbeforecaret = iXPos + m_font->getWidth(pString + 1, m_caret - iChar);
		}
	}

	//
	// Make the caret blink
	//
	if ((uid.time % 750) > 375 && IsActive()) {
		DrawBox(
			UIRect2D(widthbeforecaret * getHighResScale()[0], top, 1.0, m_font->getHeight(getHighResScale())),
			m_foreground_color,
			1.0
		);
	}
}

void UIConsole::AddHistory(void)
{
	if (m_history.IterateFromTail()) {
		if (m_history.getCurrent() != m_currentline) {
			m_history.AddTail(m_currentline);
		}
	} else {
		m_history.AddTail(m_currentline);
	}

	while (m_history.getCount() > 20) {
		m_history.IterateFromHead();
		m_history.RemoveCurrentSetNext();
	}

	m_historyposition = NULL;
}

void UIConsole::Print(Event *ev)
{
	AddText(ev->GetString(1), NULL);
}

void UIConsole::KeyEnter(void)
{
	AddHistory();
	AddText(str(">") + m_currentline + "\n", NULL);

	if (m_consolehandler) {
		//
		// call the console handler
		//
		m_consolehandler((m_currentline + "\n").c_str());
	}

	// clear the console input
	m_currentline = "";
	m_caret       = 0;
}

void UIConsole::setConsoleHandler(consoleHandler_t handler)
{
	m_consolehandler = handler;
}

void UIConsole::AddText(const char *text, const UColor *pColor)
{
	const int  top      = m_scroll->getTopItem();
	const bool atbottom = top + m_scroll->getPageHeight() >= m_scroll->getNumItems();

	if (!m_numitems) {
		m_numitems         = 1;
		ItemAt(0).firstRow = 0;
		ItemAt(0).string   = "";
	}

	// Appending only changes the tail. Keep the row numbers of earlier items
	// stable even when the ring wraps, and subtract the rows that fell out.
	const uint64_t first = ItemAt(0).firstRow;
	item *tail = &ItemAt(m_numitems - 1);
	for (;;) {
		const char *nl = strchr(text, '\n');
		if (!nl) {
			if (*text) {
				tail->string.append(text);
			}
		} else if (nl > text) {
			size_t rem = (size_t)(nl - text);
			char   buf[256];
			while (rem > 0) {
				const size_t n = rem < sizeof(buf) - 1 ? rem : sizeof(buf) - 1;
				memcpy(buf, text, n);
				buf[n] = '\0';
				tail->string.append(buf);
				text += n;
				rem -= n;
			}
		}
		tail->pColor = pColor ? pColor : &m_foreground_color;
		CalcLineBreaks(*tail);
		if (!nl) {
			break;
		}
		text = nl + 1;

		const uint64_t next = tail->firstRow + tail->lines;
		if (m_numitems == m_maxitems) {
			m_firstitem = (m_firstitem + 1) % m_maxitems;
		} else {
			m_numitems++;
		}
		tail           = &ItemAt(m_numitems - 1);
		tail->firstRow = next;
		tail->string   = "";
	}

	const int dropped = (int)(ItemAt(0).firstRow - first);
	const int rows    = (int)(tail->firstRow - ItemAt(0).firstRow) + tail->lines;
	const int bottom  = rows - m_scroll->getPageHeight();
	m_scroll->setNumItems(rows);
	m_scroll->setTopItem(atbottom || top - dropped > bottom ? bottom : top - dropped);
}

void UIConsole::CalcLineBreaks(item& theItem)
{
	int         i;
	int         sofarLen, checkingLen;
	int         lensofar, lenchecking, len_of_space;
	const int   maxwidth = m_frame.size.width - m_scroll->getSize().width;
	const char *remaining;

	sofarLen      = 0;
	checkingLen   = 0;
	lensofar      = 0;
	lenchecking   = 0;
	len_of_space  = m_font->getCharWidth(' ');
	theItem.lines = 0;
	theItem.breaks.clear();
	remaining     = theItem.string.c_str();

	for (i = 0; remaining[i]; i++) {
		if (remaining[i] == ' ') {
			sofarLen += checkingLen + 1;
			checkingLen = 0;
			lensofar += lenchecking + len_of_space;
			lenchecking = 0;
		} else {
			int charlen = m_font->getCharWidth((unsigned char)remaining[i]);
			if (maxwidth < (charlen + lenchecking + lensofar)) {
				if (lensofar) {
					lensofar    = lenchecking;
					theItem.breaks.push_back(sofarLen);
					sofarLen    = checkingLen;
					lenchecking = charlen;
					checkingLen = 1;
				} else {
					lensofar    = charlen;
					theItem.breaks.push_back(checkingLen);
					sofarLen    = 1;
					lenchecking = 0;
					checkingLen = 0;
				}

				theItem.lines++;
			} else {
				checkingLen++;
				lenchecking += charlen;
			}
		}
	}

	if (lenchecking || lensofar) {
		theItem.breaks.push_back(-1);
		theItem.lines++;
	}

	theItem.begins.resize(theItem.lines);
	lensofar = 0;
	for (i = 0; i < theItem.lines; i++) {
		theItem.begins[i] = lensofar;
		if (theItem.breaks[i] != -1) {
			lensofar += theItem.breaks[i];
		}
	}
}

void UIConsole::Clear(void)
{
	m_numitems    = 0;
	m_firstitem   = 0;
	m_caret       = 0;
	m_currentline = "";

	if (m_scroll) {
		m_scroll->setNumItems(0);
		m_scroll->setTopItem(0);
	}
}

void UIConsole::FrameInitialized(void)
{
	Connect(this, W_SizeChanged, W_SizeChanged);
	OnSizeChanged(NULL);
}

void UIConsole::Draw(void)
{
	const UColor *pCurrColor;
	auto         *hiResScale = getHighResScale();
	const int     pageHeight = m_scroll->getPageHeight();

	m_font->setColor(m_foreground_color);
	m_font->setAlpha(m_alpha);
	pCurrColor = &m_foreground_color;

	m_scroll->setSolidBorderColor(m_background_color);
	m_scroll->setBackgroundColor(m_background_color, true);
	m_scroll->setBackgroundAlpha(m_alpha);
	m_scroll->setForegroundColor(m_foreground_color);

	if (m_numitems) {
		const int   lineHeight = m_font->getHeight(hiResScale);
		const float invScaleY  = 1.0f / hiResScale[1];
		int         top        = (int)(m_frame.size.height - lineHeight * (pageHeight + 2));
		// The partially visible row above the page is blank at the very top.
		const int row = m_scroll->getTopItem() - 1;
		int index = 0;
		int end = m_numitems;
		while (index + 1 < end) {
			const int mid = (index + end) / 2;
			if ((int)(ItemAt(mid).firstRow - ItemAt(0).firstRow) <= row) {
				index = mid;
			} else {
				end = mid;
			}
		}

		int line = row - (int)(ItemAt(index).firstRow - ItemAt(0).firstRow);
		for (int drawn = 0; drawn <= pageHeight && index < m_numitems; ) {
			const item& entry = ItemAt(index++);
			for (; line < entry.lines && drawn <= pageHeight; line++) {
				if (line >= 0) {
					if (entry.pColor != pCurrColor) {
						m_font->setColor(*entry.pColor);
						m_font->setAlpha(m_alpha);
						pCurrColor = entry.pColor;
					}
					m_font->Print(0.0, top * invScaleY, entry.string.c_str() + entry.begins[line],
					              entry.breaks[line], hiResScale);
				}
				top += lineHeight;
				drawn++;
			}
			line = 0;
		}
	}

	if (pCurrColor != &m_foreground_color) {
		m_font->setColor(m_foreground_color);
		m_font->setAlpha(m_alpha);
	}

	DrawBottomLine();
}

void UIConsole::CharEvent(int ch)
{
	if (ch <= 31) {
		// Not a valid char for the console
		return;
	}

	// Fixed: a letter past the fonts' 256 (€, ł, Russian) as '?'; char(ch) kept only its low byte, so ł came out
	// as 'B', some as control characters, л as ';' (the typed line then ran a second command)
	if (ch > 255) {
		ch = '?';
	}

	if (m_caret > m_currentline.length()) {
		m_caret = m_currentline.length();
	}

	if (m_currentline.length() == m_caret) {
		m_currentline.append(str(char(ch)));
		m_caret++;
	} else if (m_caret) {
		m_currentline = str(m_currentline, 0, m_caret) + str(char(ch)) + (m_currentline.c_str() + m_caret);
		m_caret++;
	} else {
		m_currentline = str(char(ch)) + m_currentline;
		m_caret++;
	}
}

// Added: the clipboard's text put in at the caret, its line breaks and tabs as spaces, the characters
// CharEvent would drop left out. Fixed: the clipboard is UTF-8 (SDL, AppKit); its letters 160 to 255 (é ü ß) are put
// in as typed, one byte each, the ones past 255 as '?' (all of them were dropped)
void UIConsole::Paste(void)
{
	const unsigned char *clip = (const unsigned char *)uii.Sys_GetClipboard();
	str                  text;

	if (!clip) {
		return;
	}

	while (*clip) {
		int c = *clip++;

		if (c >= 0xC0) {
			// a sequence's lead byte (2, 3 or 4 bytes): its code point, '?' if cut short
			int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;

			c &= 0x3F >> more;
			for (; more && (*clip & 0xC0) == 0x80; more--) {
				c = (c << 6) | (*clip++ & 0x3F);
			}
			if (more) {
				c = '?';
			}
		} else if (c >= 0x80) {
			// a stray continuation byte
			c = '?';
		}

		if (c == '\n' || c == '\t') {
			text += ' ';
		} else if ((c > 31 && c < 128) || (c >= 160 && c <= 255)) {
			text += char(c);
		} else if (c > 255) {
			text += '?';
		}
	}

	if (!text.length()) {
		return;
	}

	if (m_caret > m_currentline.length()) {
		m_caret = m_currentline.length();
	}

	m_currentline = str(m_currentline, 0, m_caret) + text + (m_currentline.c_str() + m_caret);
	m_caret += text.length();
}

// Added: Tab, the engine's completion of the whole line (cl_ui.cpp's UI_CompleteLine: the last word,
// the matches listed, a cvar's value)
void UIConsole::TabComplete(void)
{
	char line[MAX_STRING_CHARS];

	if (m_currentline.length() >= sizeof(line)) {
		return;
	}

	Q_strncpyz(line, m_currentline.c_str(), sizeof(line));
	uii.Cmd_CompleteLine(line, sizeof(line));
	m_currentline = line;
	m_caret       = m_currentline.length();
}

qboolean UIConsole::KeyEvent(int key, unsigned int time)
{
	switch (key) {
	case K_TAB:
		TabComplete();
		break;

	case K_ENTER:
	case K_KP_ENTER:
		if (m_currentline.length()) {
			KeyEnter();
		}
		break;

	case K_BACKSPACE:
		if (!m_caret) {
			break;
		}

		m_currentline = str(m_currentline, 0, m_caret - 1) + (m_currentline.c_str() + m_caret);
		m_caret--;
		break;

	case K_UPARROW:
		if (uii.Sys_IsKeyDown(K_CTRL)) {
			// scroll up using the arrow key
			if (m_scroll->getTopItem() > 0) {
				m_scroll->setTopItem(m_scroll->getTopItem() - 1);
			}
		} else {
			if (m_history.getCount()) {
				if (m_historyposition) {
					m_history.setPosition(m_historyposition);

					if (!m_history.IteratePrev()) {
						break;
					}
				} else {
					m_history.IterateFromTail();
				}

				m_historyposition = m_history.getPosition();
				m_currentline     = m_history.getCurrent();
				m_caret           = m_currentline.length();
			}
		}
		break;

	case K_DOWNARROW:
		if (uii.Sys_IsKeyDown(K_CTRL)) {
			// scroll down using the arrow key
			if (m_scroll->getTopItem() + m_scroll->getPageHeight() < m_scroll->getNumItems()) {
				m_scroll->setTopItem(m_scroll->getTopItem() + 1);
			}
		} else {
			if (m_history.getCount() && m_historyposition) {
				m_history.setPosition(m_historyposition);

				if (!m_history.IterateNext()) {
					m_currentline     = str();
					m_caret           = 0;
					m_historyposition = NULL;
					break;
				}

				m_historyposition = m_history.getPosition();
				m_currentline     = m_history.getCurrent();
				m_caret           = m_currentline.length();
			}
		}
		break;

	case K_LEFTARROW:
		if (m_caret > 0) {
			m_caret--;
		}
		break;

	case K_RIGHTARROW:
		if (m_caret < m_currentline.length()) {
			m_caret++;
		}
		break;

	case K_DEL:
		if (m_caret >= m_currentline.length()) {
			break;
		}

		m_currentline = str(m_currentline, 0, m_caret) + (m_currentline.c_str() + m_caret + 1);
		break;

	case K_PGDN:
		if (m_scroll->getNumItems() >= m_scroll->getPageHeight()) {
			unsigned int top = m_scroll->getNumItems() - m_scroll->getPageHeight();
			if (m_scroll->getPageHeight() + m_scroll->getTopItem() < top) {
				top = m_scroll->getPageHeight() + m_scroll->getTopItem();
			}
			m_scroll->setTopItem(top);
		}
		break;

	case K_PGUP:
		if (m_scroll->getNumItems() >= m_scroll->getPageHeight()) {
			m_scroll->setTopItem(m_scroll->getTopItem() - m_scroll->getPageHeight());
		}
		break;

	case K_HOME:
		if (uii.Sys_IsKeyDown(K_CTRL)) {
			m_scroll->setTopItem(0);
		} else {
			m_caret = 0;
		}
		break;

	case K_END:
		if (uii.Sys_IsKeyDown(K_CTRL)) {
			// Fixed: the last page (the last line was put at the top, blank rows under it)
			m_scroll->setTopItem(m_scroll->getNumItems() - m_scroll->getPageHeight());
		} else {
			m_caret = m_currentline.length();
		}
		break;

	case K_MWHEELDOWN:
		m_scroll->AttemptScrollTo(m_scroll->getTopItem() + 2);
		break;

	case 'v':
		// Added: Ctrl+V pastes
		if (uii.Sys_IsKeyDown(K_CTRL)) {
			Paste();
		}
		break;

	case K_MWHEELUP:
		m_scroll->AttemptScrollTo(m_scroll->getTopItem() - 2);
		break;
	}

	return true;
}

void UIConsole::OnSizeChanged(Event *ev)
{
	int  linesperpage;
	int  numscroll;
	int  item;
	int  topitem;
	int  topline;
	int  atscroll;
	bool attop;
	bool atbottom;

	numscroll = 0;
	topitem   = -1;
	topline   = 0;
	atscroll  = 0;
	attop     = false;
	atbottom  = false;

	linesperpage = (m_frame.size.height / (float)m_font->getHeight(getHighResScale()));
	m_scroll->InitFrameAlignRight(this, 0, 0);

	if (ev) {
		attop    = m_scroll->getTopItem() == 0;
		atbottom = m_scroll->getPageHeight() + m_scroll->getTopItem() >= m_scroll->getNumItems();
	}

	m_scroll->setPageHeight(linesperpage - 1);
	if (m_scroll->getPageHeight() < 1) {
		m_scroll->setPageHeight(1);
	}

	for (item = 0; item < m_numitems; item++) {
		atscroll += ItemAt(item).lines;
		if (atscroll >= m_scroll->getTopItem() && topitem == -1) {
			topitem = item;
		}

		ItemAt(item).firstRow = numscroll;
		CalcLineBreaks(ItemAt(item));

		numscroll += ItemAt(item).lines;
		if (topitem == -1 || topitem == item) {
			topline += ItemAt(item).lines;
		}
	}

	m_scroll->setNumItems(numscroll);

	if (topitem != -1) {
		if (topline > m_scroll->getNumItems() - m_scroll->getPageHeight()) {
			atbottom = true;
		}

		if (!atbottom) {
			if (attop) {
				m_scroll->setTopItem(0);
			} else {
				if (topline < 0) {
					topline = 0;
				}

				m_scroll->setTopItem(topline);
			}
		}
	}

	// Fixed: the bottom only for a console that was there (or has no lines); the place worked out above
	// was always overridden
	if (topitem == -1 || atbottom) {
		m_scroll->setTopItem(m_scroll->getNumItems() - m_scroll->getPageHeight());
	}
	if (m_scroll->getTopItem() < 0) {
		m_scroll->setTopItem(0);
	}
}

CLASS_DECLARATION(UIFloatingWindow, UIFloatingConsole, NULL) {
	{&W_Console_ChildSizeChanged,        &UIFloatingConsole::OnChildSizeChanged},
	{&UIFloatingConsole::W_ClosePressed, &UIFloatingConsole::OnClosePressed    },
	{NULL,                               NULL                                  }
};

UIFloatingConsole::UIFloatingConsole()
{
	m_status  = NULL;
	m_handler = NULL;
	setConsoleColor(UWhite);
	setConsoleBackground(UBlack, 1.0);
}

UIFloatingConsole::~UIFloatingConsole()
{
	if (m_console) {
		delete m_console;
	}
	if (m_status) {
		delete m_status;
	}
}

void UIFloatingConsole::FrameInitialized(void)
{
	// call the parent initialisation
	UIFloatingWindow::FrameInitialized();

	m_status = new UIStatusBar(alignment_t::WND_ALIGN_BOTTOM, 20.0 * getHighResScale()[1]);
	m_status->InitFrame(
		getChildSpace(), UIRect2D(0, 0, 20.0 * getHighResScale()[0], 20.0 * getHighResScale()[1]), 0, "verdana-12"
	);
	m_status->EnableSizeBox(this);
	m_status->setTitle(str());

	m_console = new UIConsole();
	m_console->InitFrame(
		getChildSpace(), UIRect2D(0, 0, 20.0 * getHighResScale()[0], 20.0 * getHighResScale()[1]), 0, "verdana-14"
	);
	setConsoleColor(m_consoleColor);
	setConsoleBackground(m_consoleBackground, m_consoleAlpha);
	m_console->setConsoleHandler(m_handler);

	getChildSpace()->Connect(this, W_SizeChanged, W_Console_ChildSizeChanged);
	getChildSpace()->AllowActivate(false);
	OnChildSizeChanged(NULL);

	m_background_color.a = 0.0;
	m_alpha              = 1.0;

	getChildSpace()->setBackgroundAlpha(1.0);
}

void UIFloatingConsole::OnChildSizeChanged(Event *ev)
{
	const UISize2D childSpaceSize = getChildSpace()->getSize();
	const UISize2D statusSize     = m_status->getSize();
	const UISize2D newSize(childSpaceSize.width, childSpaceSize.height - statusSize.height);

	m_console->setFrame(UIRect2D(UIPoint2D(0, 0), newSize));
}

void UIFloatingConsole::AddText(const char *text, const UColor *pColor)
{
	if (m_console) {
		m_console->AddText(text, pColor);
	}
}

void UIFloatingConsole::setConsoleHandler(consoleHandler_t handler)
{
	if (m_console) {
		m_console->setConsoleHandler(handler);
	} else {
		m_handler = handler;
	}
}

void UIFloatingConsole::setScrollback(int lines)
{
	if (m_console) {
		m_console->setMaxItems(lines);
	}
}

void UIFloatingConsole::Clear(void)
{
	if (m_console) {
		m_console->Clear();
	}
}

void UIFloatingConsole::OnClosePressed(Event *ev)
{
	SendSignal(UIFloatingWindow::W_ClosePressed);
}

void UIFloatingConsole::setConsoleBackground(const UColor& color, float alpha)
{
	m_alpha             = alpha;
	m_consoleBackground = color;
	m_consoleAlpha      = alpha;

	if (m_console) {
		m_console->setBackgroundAlpha(alpha);
		m_console->setBackgroundColor(color, true);
	}

	if (m_status) {
		m_status->setBackgroundAlpha(alpha);
		m_status->setBackgroundColor(color, true);
	}
}

void UIFloatingConsole::setConsoleColor(const UColor& color)
{
	m_consoleColor = color;

	if (m_console) {
		m_console->setForegroundColor(color);
	}

	if (m_status) {
		m_status->setForegroundColor(color);
	}
}

CLASS_DECLARATION(UIConsole, UIDMConsole, NULL) {
	{NULL, NULL}
};

UIDMConsole::UIDMConsole()
{
	m_bQuickMessageMode = qfalse;
	m_iMessageMode      = 100;
}

void UIDMConsole::KeyEnter(void)
{
	// Changed: the line sent as typed (no words that close the chat or change its mode: the chat window is All's)
	AddHistory();

	if (m_consolehandler) {
		m_consolehandler((m_currentline + "\n").c_str());
	} else {
		AddText(">" + m_currentline + "\n", NULL);
	}

	m_currentline = "";
	m_caret       = 0;

	if (GetQuickMessageMode()) {
		uii.UI_CloseDMConsole();
	}
}

void UIDMConsole::AddDMMessageText(const char *text, const UColor *pColor)
{
	AddText(text, NULL);

	if (com_target_game->integer >= TG_MOHTA) {
		uii.Snd_PlaySound("radio_click");
	} else {
		uii.Snd_PlaySound("objective_text");
	}
}

void UIDMConsole::Draw(void)
{
	if (!IsThisOrChildActive()) {
		SendSignal(W_Deactivated);
	}

	const bool wantEnabled = !GetQuickMessageMode();
	if (m_scroll->isEnabled() != wantEnabled) {
		m_scroll->ProcessEvent(wantEnabled ? EV_Widget_Enable : EV_Widget_Disable);
	}

	UIConsole::Draw();
}

qboolean UIDMConsole::KeyEvent(int key, unsigned int time)
{
	// Changed: the console's keys, but for Tab (a chat line isn't a command: nothing to complete) and Enter on an
	// empty line, which closes the chat
	if (key == K_TAB) {
		return true;
	}
	if ((key == K_ENTER || key == K_KP_ENTER) && !m_currentline.length()) {
		uii.UI_CloseDMConsole();
		return true;
	}

	return UIConsole::KeyEvent(key, time);
}

qboolean UIDMConsole::GetQuickMessageMode(void)
{
	return m_bQuickMessageMode;
}

void UIDMConsole::SetQuickMessageMode(qboolean bQuickMessage)
{
	m_bQuickMessageMode = bQuickMessage;
}

int UIDMConsole::GetMessageMode(void)
{
	return m_iMessageMode;
}

void UIDMConsole::SetMessageMode(int iMode)
{
	m_iMessageMode = iMode;
}

CLASS_DECLARATION(UIFloatingConsole, UIFloatingDMConsole, NULL) {
	{&W_Console_ChildSizeChanged,        &UIFloatingDMConsole::OnChildSizeChanged},
	{&UIFloatingConsole::W_ClosePressed, &UIFloatingDMConsole::OnClosePressed    },
	{&W_Deactivated,                     &UIFloatingDMConsole::OnClosePressed    },
	{NULL,                               NULL                                    }
};

UIFloatingDMConsole::UIFloatingDMConsole()
	: m_status(NULL)
	, m_handler(NULL)
	, m_consoleColor(0, 0, 0, 1)
	, m_consoleBackground(0, 0, 0, 1)
{
	setConsoleColor(UWhite);
	setConsoleBackground(UBlack, 1);
}

UIFloatingDMConsole::~UIFloatingDMConsole()
{
	if (m_console) {
		delete m_console;
	}
	if (m_status) {
		delete m_status;
	}
}

void UIFloatingDMConsole::FrameInitialized(void)
{
	// call the parent initialisation
	UIFloatingWindow::FrameInitialized();

	m_console = new UIDMConsole();
	m_console->InitFrame(
		getChildSpace(), UIRect2D(0, 0, 20.0 * getHighResScale()[0], 20.0 * getHighResScale()[1]), 0, "facfont-20"
	);

	m_console->Connect(this, W_Deactivated, W_Deactivated);
	setConsoleColor(m_consoleColor);
	setConsoleBackground(m_consoleBackground, m_consoleAlpha);
	getChildSpace()->Connect(this, W_SizeChanged, W_Console_ChildSizeChanged);
	m_console->setConsoleHandler(m_handler);

	getChildSpace()->AllowActivate(false);
	OnChildSizeChanged(NULL);

	m_background_color.a = 1.0;
	m_alpha              = 1.0;

	getChildSpace()->setBackgroundAlpha(1.0);
}

void UIFloatingDMConsole::OnChildSizeChanged(Event *ev)
{
	const UISize2D childSpaceSize = getChildSpace()->getSize();
	if (m_status) {
		const UISize2D statusSize = m_status->getSize();
		const UISize2D newSize(childSpaceSize.width, childSpaceSize.height - statusSize.height);

		m_console->setFrame(UIRect2D(UIPoint2D(0, 0), newSize));
	} else {
		m_console->setFrame(UIRect2D(UIPoint2D(0, 0), childSpaceSize));
	}
}

void UIFloatingDMConsole::AddText(const char *text, const UColor *pColor)
{
	if (m_console) {
		m_console->AddText(text, pColor);
	}
}

void UIFloatingDMConsole::AddDMMessageText(const char *text, const UColor *pColor)
{
	if (m_console) {
		m_console->AddDMMessageText(text, pColor);
	}
}

void UIFloatingDMConsole::setConsoleHandler(consoleHandler_t handler)
{
	if (m_console) {
		m_console->setConsoleHandler(handler);
	}
}

void UIFloatingDMConsole::Clear(void)
{
	if (m_console) {
		m_console->Clear();
	}
}

void UIFloatingDMConsole::OnClosePressed(Event *ev)
{
	SendSignal(UIFloatingWindow::W_ClosePressed);
}

void UIFloatingDMConsole::setConsoleBackground(const UColor& color, float alpha)
{
	m_consoleBackground = color;
	m_consoleAlpha      = alpha;

	if (m_console) {
		m_console->setBackgroundAlpha(alpha);
		m_console->setBackgroundColor(color, true);
	}

	if (m_status) {
		m_status->setBackgroundAlpha(alpha);
		m_status->setBackgroundColor(color, true);
	}
}

void UIFloatingDMConsole::setConsoleColor(const UColor& color)
{
	m_consoleColor = color;

	if (m_console) {
		m_console->setForegroundColor(color);
	}

	if (m_status) {
		m_status->setForegroundColor(color);
	}
}

qboolean UIFloatingDMConsole::GetQuickMessageMode(void)
{
	if (m_console) {
		return m_console->GetQuickMessageMode();
	}

	return qfalse;
}

void UIFloatingDMConsole::SetQuickMessageMode(qboolean bQuickMessage)
{
	if (m_console) {
		return m_console->SetQuickMessageMode(bQuickMessage);
	}
}

int UIFloatingDMConsole::GetMessageMode(void)
{
	if (m_console) {
		return m_console->GetMessageMode();
	}

	return qfalse;
}

void UIFloatingDMConsole::SetMessageMode(int iMode)
{
	if (m_console) {
		return m_console->SetMessageMode(iMode);
	}
}
