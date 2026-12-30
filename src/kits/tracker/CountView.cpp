/*
Open Tracker License

Terms and Conditions

Copyright (c) 1991-2000, Be Incorporated. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:

The above copyright notice and this permission notice applies to all licensees
and shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF TITLE, MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
BE INCORPORATED BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN
AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF, OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

Except as contained in this notice, the name of Be Incorporated shall not be
used in advertising or otherwise to promote the sale, use or other dealings in
this Software without prior written authorization from Be Incorporated.

Tracker(TM), Be(R), BeOS(R), and BeIA(TM) are trademarks or registered trademarks
of Be Incorporated in the United States and other countries. Other brand product
names are registered trademarks or trademarks of their respective holders.
All rights reserved.
*/

// defines the status area drawn in the bottom left corner of a Tracker window


#include "CountView.h"

#include <Application.h>
#include <Catalog.h>
#include <ControlLook.h>
#include <Locale.h>
#include <StringFormat.h>

#include <BarberPole.h>

#include "AutoLock.h"
#include "Bitmaps.h"
#include "ContainerWindow.h"
#include "DirMenu.h"
#include "Model.h"
#include "PoseView.h"
#include "RelationFolders.h"
#include "Utilities.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "CountView"


const bigtime_t kBarberPoleDelay = 500000;
// the barber pole that goes with "Resolving relations..." (BarberPole of the shared kit), and what is left around it
const float kResolvePoleWidth = 80;

static BString
ResolvingText()
{
	BString text(B_TRANSLATE("Resolving relations" B_UTF8_ELLIPSIS));
	return text;
}
static const float kMinFontSize = 8.0f;


//	#pragma mark - BCountView


BCountView::BCountView(BPoseView* view)
	:
	BView("CountVw", B_PULSE_NEEDED | B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
	fLastCount(-1),
	fLastCountSelected(-1),
	fPoseView(view),
	fShowingBarberPole(false),
	fBarberPoleMap(NULL),
	fLastBarberPoleOffset(5),
	fStartSpinningAfter(0),
	fTypeAheadString(""),
	fFilterString(""),
	fResolving(false),
	fLastHidden(0),
	fResolvePole(NULL),
	fWatchingFetches(false)
{
	GetTrackerResources()->GetBitmapResource(B_MESSAGE_TYPE, R_BarberPoleBitmap, &fBarberPoleMap);

	SetFont(be_plain_font);
	SetFontSize(std::max(kMinFontSize, ceilf(be_plain_font->Size() * 0.75f)));

	SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	SetLowUIColor(ViewUIColor());
}


BCountView::~BCountView()
{
	if (fWatchingFetches)
		RelationFolders::Instance().StopWatchingFetches(fWatchedFolder, BMessenger(this));
	delete fBarberPoleMap;
}


void
BCountView::TrySpinningBarberPole()
{
	if (!fShowingBarberPole)
		return;

	if (fStartSpinningAfter && system_time() < fStartSpinningAfter)
		return;

	// When the barber pole just starts spinning we need to invalidate
	// the whole rectangle of text and barber pole.
	// After this the text needs no updating since only the pole changes.
	if (fStartSpinningAfter) {
		fStartSpinningAfter = 0;
		Invalidate();
	} else
		Invalidate(BarberPoleInnerRect());
}


void
BCountView::Pulse()
{
	TrySpinningBarberPole();
	// (the window may show another folder now: the one that it shows is the one that is watched)
	_UpdateResolving();
}


void
BCountView::EndBarberPole()
{
	if (!fShowingBarberPole)
		return;

	fShowingBarberPole = false;
	Invalidate();
}


void
BCountView::StartBarberPole()
{
	AutoLock<BWindow> lock(Window());
	if (fShowingBarberPole)
		return;

	fShowingBarberPole = true;
	fStartSpinningAfter = system_time() + kBarberPoleDelay;
		// wait a bit before showing the barber pole
}


BRect
BCountView::BarberPoleInnerRect() const
{
	BRect result = Bounds();
	result.InsetBy(3, 4);
	result.left = result.right - 7;
	result.bottom = result.top + 7;
	return result;
}


BRect
BCountView::BarberPoleOuterRect() const
{
	BRect result(BarberPoleInnerRect());
	result.InsetBy(-1, -1);
	return result;
}


BRect
BCountView::TextRect() const
{
	BRect result = Bounds();
	result.InsetBy(be_control_look->ComposeSpacing(B_USE_SMALL_SPACING) / 2,
		floorf(result.Height() * 0.25f));

	if (fShowingBarberPole)
		result.right -= 10;

	return result;
}


void
BCountView::CheckCount()
{
	bool invalidate = false;

	if (fLastCount != fPoseView->CountItems()) {
		fLastCount = fPoseView->CountItems();
		invalidate = true;
	}

	if (fLastCountSelected != fPoseView->CountSelected()) {
		fLastCountSelected = fPoseView->CountSelected();
		invalidate = true;
	}

	if (fLastHidden != fPoseView->CountHiddenPrivate()) {
		fLastHidden = fPoseView->CountHiddenPrivate();
		invalidate = true;
		// (the status bar is as wide as the text needs, see MinSize)
		InvalidateLayout();
	}

	if (invalidate)
		Invalidate();
}


void
BCountView::Draw(BRect updateRect)
{
	BRect bounds(Bounds());

	rgb_color color = ViewColor();
	if (IsTypingAhead())
		color = ui_color(B_DOCUMENT_BACKGROUND_COLOR);

	SetLowColor(color);
	be_control_look->DrawBorder(this, bounds, updateRect,
		color, B_PLAIN_BORDER, 0,
		BControlLook::B_BOTTOM_BORDER | BControlLook::B_LEFT_BORDER);
	be_control_look->DrawMenuBarBackground(this, bounds, updateRect, color);

	BString itemString;
	if (IsTypingAhead())
		itemString << TypeAhead();
	else if (fResolving)
		itemString << ResolvingText();
	else if (IsFiltering()) {
		BString lastCountStr;
		fNumberFormat.Format(lastCountStr, fLastCount);

		if (fLastCountSelected != 0) {
			static BStringFormat selectedFilteredFormat(B_TRANSLATE_COMMENT(
				"{0, plural, other{#/%total %filter}}",
				"Number of selected items from a filtered set: \"10/30 view\""));

			selectedFilteredFormat.Format(itemString, fLastCountSelected);
			itemString.ReplaceFirst("%total", lastCountStr);
			itemString.ReplaceFirst("%filter", Filter());
		} else
			itemString << lastCountStr << " " << Filter();
	} else {
		if (fLastCount == 0)
			itemString << B_TRANSLATE("no items");
		else if (fLastCountSelected == 0) {
			static BStringFormat itemFormat(B_TRANSLATE_COMMENT(
				"{0, plural, one{# item} other{# items}}",
				"Number of selected items: \"1 item\" or \"2 items\""));
			itemFormat.Format(itemString, fLastCount);
		} else {
			static BStringFormat selectedFormat(B_TRANSLATE_COMMENT(
				"{0, plural, other{#/%total selected}}",
				"Number of selected items out of a total: \"10/30 selected\""));

			BString lastCountStr;
			fNumberFormat.Format(lastCountStr, fLastCount);

			selectedFormat.Format(itemString, fLastCountSelected);
			itemString.ReplaceFirst("%total", lastCountStr);
		}
	}

	if (!IsTypingAhead() && !fResolving && fLastHidden > 0)
		itemString << _HiddenText();

	BRect textRect(TextRect());

	// leave room for pop up indicator
	float popUpWidth = be_control_look->DefaultItemSpacing();
	bool popsUp = ShouldHaveDirectoryPopUpMenu();
	if (popsUp)
		textRect.right -= popUpWidth;

	int32 truncateMode;
	if (IsTypingAhead())
		truncateMode = B_TRUNCATE_BEGINNING;
	else if (IsFiltering())
		truncateMode = B_TRUNCATE_MIDDLE;
	else
		truncateMode = B_TRUNCATE_END;

	TruncateString(&itemString, truncateMode, textRect.Width());

	// use a muted gray for typeahead filtering
	if (IsTypingAhead())
		SetHighUIColor(B_DOCUMENT_TEXT_COLOR);
	else
		SetHighUIColor(B_PANEL_TEXT_COLOR);

	MovePenTo(textRect.LeftBottom());
	DrawString(itemString.String());
	if (fResolving)
		_PlaceResolvePole(textRect, StringWidth(itemString.String()));

	// draw pop up indicator
	if (popsUp) {
		BRect arrowRect(bounds);
		arrowRect.left = bounds.right - popUpWidth;
		float fgTint = (color.IsLight() ? B_DARKEN_4_TINT : 2.f - B_DARKEN_4_TINT);
		be_control_look->DrawArrowShape(this, arrowRect, updateRect, color,
			BControlLook::B_DOWN_ARROW, 0, fgTint);
	}

	bounds.top++;

	rgb_color light = tint_color(ViewColor(), B_LIGHTEN_MAX_TINT);
	rgb_color shadow = tint_color(ViewColor(), B_DARKEN_2_TINT);

	BeginLineArray(fShowingBarberPole && !fStartSpinningAfter ? 9 : 5);

	if (!fShowingBarberPole || fStartSpinningAfter) {
		EndLineArray();
		return;
	}

	BRect barberPoleRect(BarberPoleOuterRect());

	AddLine(barberPoleRect.LeftTop(), barberPoleRect.RightTop(), shadow);
	AddLine(barberPoleRect.LeftTop(), barberPoleRect.LeftBottom(), shadow);
	AddLine(barberPoleRect.LeftBottom(), barberPoleRect.RightBottom(), light);
	AddLine(barberPoleRect.RightBottom(), barberPoleRect.RightTop(), light);
	EndLineArray();

	barberPoleRect.InsetBy(1, 1);

	BRect destRect(fBarberPoleMap
		? fBarberPoleMap->Bounds() : BRect(0, 0, 0, 0));
	destRect.OffsetTo(barberPoleRect.LeftTop()
		- BPoint(0, fLastBarberPoleOffset));
	fLastBarberPoleOffset -= 1;
	if (fLastBarberPoleOffset < 0)
		fLastBarberPoleOffset = 5;

	BRegion region;
	region.Set(BarberPoleInnerRect());
	ConstrainClippingRegion(&region);

	if (fBarberPoleMap)
		DrawBitmap(fBarberPoleMap, destRect);
}


void
BCountView::MouseDown(BPoint)
{
	BContainerWindow* window = dynamic_cast<BContainerWindow*>(Window());
	ThrowOnAssert(window != NULL);

	window->Activate();
	window->UpdateIfNeeded();

	if (fPoseView->TargetModel() == NULL || !ShouldHaveDirectoryPopUpMenu())
		return;

	BDirMenu menu(NULL, be_app, B_REFS_RECEIVED);
	BEntry entry;
	if (entry.SetTo(window->TargetModel()->EntryRef()) == B_OK)
		menu.Populate(&entry, Window(), false, false, true, false, true);
	else
		menu.Populate(NULL, Window(), false, false, true, false, true);

	BPoint point = Bounds().LeftBottom();
	point.y += 3;
	ConvertToScreen(&point);
	BRect clickToOpenRect(Bounds());
	ConvertToScreen(&clickToOpenRect);
	menu.Go(point, true, true, clickToOpenRect);
}


void
BCountView::AttachedToWindow()
{
	CheckCount();
	_UpdateResolving();
}


void
BCountView::DetachedFromWindow()
{
	if (fWatchingFetches) {
		RelationFolders::Instance().StopWatchingFetches(fWatchedFolder, BMessenger(this));
		fWatchingFetches = false;
	}
	BView::DetachedFromWindow();
}


void
BCountView::MessageReceived(BMessage* message)
{
	if (message->what == RelationFolders::kFetchStateChanged)
		_UpdateResolving();
	else
		BView::MessageReceived(message);
}


BString
BCountView::_HiddenText() const
{
	BString text;
	if (fLastHidden > 0) {
		text << ", ";
		BString count;
		count << fLastHidden;
		BString hidden(B_TRANSLATE_COMMENT("%count private hidden", "after the number of items: \"3 items, 2 private hidden\""));
		hidden.ReplaceFirst("%count", count);
		text << hidden;
	}
	return text;
}


BSize
BCountView::MinSize()
{
	BSize size = BView::MinSize();
	if (fLastHidden > 0) {
		const float gap = be_control_look->ComposeSpacing(B_USE_SMALL_SPACING);
		BString widest;
		widest << "000 items" << _HiddenText();
		size.width = std::max(size.width, gap * 3 + StringWidth(widest.String()) + be_control_look->DefaultItemSpacing());
	}
	if (fResolving) {
		// (it is not set as the explicit size: the window sets that when it is laid out, also after the folder began to be fetched)
		const float gap = be_control_look->ComposeSpacing(B_USE_SMALL_SPACING);
		const float needed = gap * 2 + StringWidth(ResolvingText().String()) + gap + kResolvePoleWidth + gap;
		size.width = std::max(size.width, needed);
	}
	return size;
}


void
BCountView::_UpdateResolving()
{
	node_ref folder;
	bool relationFolder = false;
	const Model* model = fPoseView->TargetModel();
	if (model != NULL && model->NodeRef() != NULL) {
		folder = *model->NodeRef();
		relationFolder = RelationFolders::Instance().IsRelationFolder(folder);
	}

	if (fWatchingFetches && (!relationFolder || folder != fWatchedFolder)) {
		RelationFolders::Instance().StopWatchingFetches(fWatchedFolder, BMessenger(this));
		fWatchingFetches = false;
	}
	if (relationFolder && !fWatchingFetches) {
		RelationFolders::Instance().WatchFetches(folder, BMessenger(this));
		fWatchedFolder = folder;
		fWatchingFetches = true;
	}

	const bool resolving = relationFolder && RelationFolders::Instance().IsFetching(folder);
	if (resolving == fResolving)
		return;
	fResolving = resolving;

	// (the status bar is narrow: while the text and the pole are there it is as wide as they need, see MinSize)
	InvalidateLayout();

	if (resolving) {
		if (fResolvePole == NULL) {
			fResolvePole = new BarberPole("resolving relations");
			fResolvePole->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
			AddChild(fResolvePole);
			fResolvePole->Hide();
		}
		fResolvePole->Start();
		if (fResolvePole->IsHidden())
			fResolvePole->Show();
	} else if (fResolvePole != NULL) {
		fResolvePole->Stop();
		if (!fResolvePole->IsHidden())
			fResolvePole->Hide();
	}
	Invalidate();
}


// next to the text: as wide as there is room for, up to a width of its own
void
BCountView::_PlaceResolvePole(const BRect& textRect, float textWidth)
{
	if (fResolvePole == NULL)
		return;
	const float gap = be_control_look->ComposeSpacing(B_USE_SMALL_SPACING);
	BRect pole(textRect.left + textWidth + gap, Bounds().top + 4, 0, Bounds().bottom - 4);
	pole.right = std::min(pole.left + kResolvePoleWidth, Bounds().right - gap);
	if (pole.Width() < 24) {
		// (no room: the text is all that is shown)
		if (!fResolvePole->IsHidden())
			fResolvePole->Hide();
		return;
	}
	if (fResolving && fResolvePole->IsHidden())
		fResolvePole->Show();
	if (fResolvePole->Frame() != pole) {
		fResolvePole->MoveTo(pole.LeftTop());
		fResolvePole->ResizeTo(pole.Width(), pole.Height());
	}
}


bool
BCountView::ShouldHaveDirectoryPopUpMenu()
{
	return !(fPoseView->TargetModel()->IsRoot() || fPoseView->IsFilePanel()
		|| fPoseView->IsOpenWithView());
}


void
BCountView::SetTypeAhead(const char* string)
{
	fTypeAheadString = string;
	Invalidate();
}


const char*
BCountView::TypeAhead() const
{
	return fTypeAheadString.String();
}


bool
BCountView::IsTypingAhead() const
{
	return fTypeAheadString.Length() != 0;
}


void
BCountView::AddFilterCharacter(const char* character)
{
	fFilterString.AppendChars(character, 1);
	Invalidate();
}


void
BCountView::RemoveFilterCharacter()
{
	fFilterString.TruncateChars(fFilterString.CountChars() - 1);
	Invalidate();
}


void
BCountView::CancelFilter()
{
	fFilterString.Truncate(0);
	Invalidate();
}


const char*
BCountView::Filter() const
{
	return fFilterString.String();
}


bool
BCountView::IsFiltering() const
{
	return fFilterString.Length() > 0;
}
