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


#include "WidgetAttributeText.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <string>
#include <ctype.h>
#include <stdlib.h>
#include <strings.h>

#include <fs_attr.h>
#include <parsedate.h>

#include <Alert.h>
#include <Button.h>
#include <Directory.h>
#include <AppFileInfo.h>
#include <Catalog.h>
#include <sen/SenAccess.h>
#include <sen/SenAttrValues.h>
#include <sen/SenAttributes.h>
#include <MimeType.h>
#include <Locker.h>
#include <Autolock.h>
#include <DateTime.h>
#include <DateFormat.h>
#include <DateTimeFormat.h>
#include <Debug.h>
#include <Locale.h>
#include <NodeInfo.h>
#include <NumberFormat.h>
#include <Path.h>
#include <Roster.h>
#include <StringFormat.h>
#include <StringForSize.h>
#include <SupportDefs.h>
#include <TextView.h>
#include <Volume.h>
#include <VolumeRoster.h>

#include "Attributes.h"
#include "FSUtils.h"
#include "Model.h"
#include "OpenWithWindow.h"
#include "MimeTypes.h"
#include "PoseView.h"
#include "SettingsViews.h"
#include "Utilities.h"
#include "ViewState.h"

#include <sen/SenMimeTypes.h>
#include <sen/SenRecurrence.h>
#include <sen/SenTimeAttributes.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "WidgetAttributeText"


const int32 kGenericReadBufferSize = 1024;


bool NameAttributeText::sSortFolderNamesFirst = false;
bool RealNameAttributeText::sSortFolderNamesFirst = false;


template <class View>
float
TruncFileSizeBase(BString* outString, int64 value, const View* view,
	float width)
{
	// format file size value
	if (value == kUnknownSize) {
		*outString = "-";
		return view->StringWidth("-");
	}

	char sizeBuffer[128];
	BString buffer = string_for_size(value, sizeBuffer, sizeof(sizeBuffer));

	if (value < kKBSize) {
		if (view->StringWidth(buffer.String()) > width) {
			buffer.SetToFormat(B_TRANSLATE_COMMENT("%lld B", "The filesize symbol for byte"),
				(long long int)value);
		}
	} else {
		// strip off an insignificant zero so we don't get readings
		// such as 1.00
		BNumberFormat numberFormat;
		BString separator(numberFormat.GetSeparator(B_DECIMAL_SEPARATOR));
		if (!separator.IsEmpty()) {
			int32 position = buffer.FindFirst(separator);
			if (position != B_ERROR && buffer.ByteAt(position + 2) == '0')
				buffer.Remove(position + 2, 1);
		}
		float resultWidth = view->StringWidth(buffer);
		if (resultWidth <= width) {
			*outString = buffer.String();
			return resultWidth;
		}
	}

	return TruncStringBase(outString, buffer.String(), buffer.Length(), view,
		width, (uint32)B_TRUNCATE_END);
}


template <class View>
float
TruncStringBase(BString* outString, const char* inString, int32 length,
	const View* view, float width, uint32 truncMode = B_TRUNCATE_MIDDLE)
{
	// we are using a template version of this call to make sure
	// the right StringWidth gets picked up for BView x BPoseView
	// for max speed and flexibility

	// a standard ellipsis inserting fitting algorithm
	if (view->StringWidth(inString, length) <= width)
		*outString = inString;
	else {
		const char* source[1];
		char* results[1];

		source[0] = inString;
		results[0] = outString->LockBuffer(length + 3);

		BFont font;
		view->GetFont(&font);

		font.GetTruncatedStrings(source, 1, truncMode, width, results);
		outString->UnlockBuffer();
	}

	return view->StringWidth(outString->String(), outString->Length());
}


// The width of the widest text that a format of date and time can make with the font of a view: the longest month name and weekday, at the widest time of day. It does not change while the
// font and the locale do not, so it is kept (the file manager asks for it for every row that it draws).
template <class View>
static float
WidestTimeText(BDateTimeFormat& formatter, BDateFormatStyle dateStyle, BTimeFormatStyle timeStyle, const View* view)
{
	BFont font;
	view->GetFont(&font);
	font_family family;
	font_style style;
	font.GetFamilyAndStyle(&family, &style);
	BString key;
	key.SetToFormat("%s/%s/%.2f/%d/%d/%s", family, style, font.Size(), (int)dateStyle, (int)timeStyle, BLocale::Default() != NULL ? "l" : "-");
	static std::map<std::string, float> kept;
	auto found = kept.find(key.String());
	if (found != kept.end())
		return found->second;

	float widest = 0;
	BString text;
	// (a day in each month, and several in a week: the longest names)
	for (int month = 1; month <= 12; month++) {
		for (int day = 21; day <= 27; day += 2) {
			struct tm parts;
			memset(&parts, 0, sizeof(parts));
			parts.tm_year = 126;
			parts.tm_mon = month - 1;
			parts.tm_mday = day;
			parts.tm_hour = 20;
			parts.tm_min = 38;
			parts.tm_sec = 38;
			parts.tm_isdst = -1;
			const time_t sample = mktime(&parts);
			if (sample != (time_t)-1 && formatter.Format(text, sample, dateStyle, timeStyle) == B_OK)
				widest = std::max(widest, view->StringWidth(text.String(), text.Length()));
		}
	}
	kept[key.String()] = widest;
	return widest;
}


template <class View>
float
TruncTimeBase(BString* outString, int64 value, const View* view, float width)
{
	float resultWidth = width + 1;

	time_t timeValue = (time_t)value;

	// Find the longest possible format that will fit the available space
	struct {
		BDateFormatStyle dateStyle;
		BTimeFormatStyle timeStyle;
	} formats[] = {
		{ B_LONG_DATE_FORMAT, B_MEDIUM_TIME_FORMAT },
		{ B_LONG_DATE_FORMAT, B_SHORT_TIME_FORMAT },
		{ B_MEDIUM_DATE_FORMAT, B_SHORT_TIME_FORMAT },
		{ B_SHORT_DATE_FORMAT, B_SHORT_TIME_FORMAT },
	};

	BString date;
	BDateTimeFormat formatter;
	for (unsigned int i = 0; i < B_COUNT_OF(formats); ++i) {
		// SEN: the format is chosen by the widest text that the format can make (the longest month, the widest digits), not by this value: every row of a column then has the
		// same format. The value that fits ("5. Mai 1939 um 00:00") would be shown beside the ones that do not ("28.11.2024, 00:00")
		const float widest = WidestTimeText(formatter, formats[i].dateStyle, formats[i].timeStyle, view);
		if (widest > width && i + 1 < B_COUNT_OF(formats))
			continue;
		if (formatter.Format(date, timeValue, formats[i].dateStyle,
				formats[i].timeStyle) == B_OK) {
			resultWidth = view->StringWidth(date.String(), date.Length());
			if (resultWidth <= width || i + 1 == B_COUNT_OF(formats)) {
				// Found a format that fits the available space, stop searching
				break;
			}
		}
	}

	// If we couldn't fit the date, try with just the time
	// TODO we could use only the time for "today" dates
	if (resultWidth > width
		&& BDateFormat().Format(date, timeValue,
			B_SHORT_DATE_FORMAT) == B_OK) {
		resultWidth = view->StringWidth(date.String(), date.Length());
	}

	if (resultWidth > width) {
		// even the shortest format string didn't do it, insert ellipsis
		resultWidth = TruncStringBase(outString, date.String(),
			(ssize_t)date.Length(), view, width);
	} else
		*outString = date;

	return resultWidth;
}


// #pragma mark - WidgetAttributeText base class


WidgetAttributeText*
WidgetAttributeText::NewWidgetText(const Model* model,
	const BColumn* column, const BPoseView* view)
{
	// call this to make the right WidgetAttributeText type for a
	// given column

	const char* attrName = column->AttrName();

	if (strcmp(attrName, kAttrPath) == 0)
		return new PathAttributeText(model, column);

	if (strcmp(attrName, kAttrMIMEType) == 0)
		return new KindAttributeText(model, column);

	if (strcmp(attrName, kAttrStatName) == 0)
		return new NameAttributeText(model, column);

	if (strcmp(attrName, kAttrRealName) == 0)
		return new RealNameAttributeText(model, column);

	if (strcmp(attrName, kAttrStatSize) == 0)
		return new SizeAttributeText(model, column);

	if (strcmp(attrName, kAttrStatModified) == 0)
		return new ModificationTimeAttributeText(model, column);

	if (strcmp(attrName, kAttrStatCreated) == 0)
		return new CreationTimeAttributeText(model, column);

#ifdef OWNER_GROUP_ATTRIBUTES
	if (strcmp(attrName, kAttrStatOwner) == 0)
		return new OwnerAttributeText(model, column);

	if (strcmp(attrName, kAttrStatGroup) == 0)
		return new GroupAttributeText(model, column);
#endif
	if (strcmp(attrName, kAttrStatMode) == 0)
		return new ModeAttributeText(model, column);

	if (strcmp(attrName, kAttrOpenWithRelation) == 0)
		return new OpenWithRelationAttributeText(model, column, view);

	if (strcmp(attrName, kAttrAppVersion) == 0)
		return new AppShortVersionAttributeText(model, column);

	if (strcmp(attrName, kAttrSystemVersion) == 0)
		return new SystemShortVersionAttributeText(model, column);

	if (strcmp(attrName, kAttrOriginalPath) == 0)
		return new OriginalPathAttributeText(model, column);

	if (column->DisplayAs() != NULL) {
		if (!strncmp(column->DisplayAs(), "checkbox", 8))
			return new CheckboxAttributeText(model, column);

		if (!strncmp(column->DisplayAs(), "duration", 8))
			return new DurationAttributeText(model, column);

		if (!strncmp(column->DisplayAs(), "rating", 6))
			return new RatingAttributeText(model, column);
	}

	return new GenericAttributeText(model, column);
}


WidgetAttributeText::WidgetAttributeText(const Model* model,
	const BColumn* column)
	:
	fModel(const_cast<Model*>(model)),
	fColumn(column),
	fOldWidth(-1.0f),
	fTruncatedWidth(-1.0f),
	fDirty(true),
	fValueIsDefined(false)
{
	ASSERT(fColumn != NULL);

	if (fColumn == NULL)
		return;

	ASSERT(fColumn->Width() > 0);
}


WidgetAttributeText::~WidgetAttributeText()
{
}


const char*
WidgetAttributeText::FittingText(const BPoseView* view)
{
	bool widthChanged = view->ViewMode() == kListMode ? fColumn->Width() != fOldWidth : false;
	if (fDirty || widthChanged || CheckSettingsChanged())
		CheckViewChanged(view);

	ASSERT(!fDirty);
	return fText.String();
}


bool
WidgetAttributeText::CheckViewChanged(const BPoseView* view)
{
	BString newText;
	FitValue(&newText, view);
	if (newText == fText)
		return false;

	fText = newText;
	return true;
}


bool
WidgetAttributeText::CheckSettingsChanged()
{
	return false;
}


float
WidgetAttributeText::TruncString(BString* outString, const char* inString,
	int32 length, const BPoseView* view, float width, uint32 truncMode)
{
	return TruncStringBase(outString, inString, length, view, width, truncMode);
}


float
WidgetAttributeText::TruncFileSize(BString* outString, int64 value,
	const BPoseView* view, float width)
{
	return TruncFileSizeBase(outString, value, view, width);
}


float
WidgetAttributeText::TruncTime(BString* outString, int64 value,
	const BPoseView* view, float width)
{
	return TruncTimeBase(outString, value, view, width);
}


float
WidgetAttributeText::CurrentWidth() const
{
	return fTruncatedWidth;
}


float
WidgetAttributeText::Width(const BPoseView* pose)
{
	FittingText(pose);
	return CurrentWidth();
}


void
WidgetAttributeText::SetupEditing(BTextView*)
{
	ASSERT(fColumn->Editable());
}


bool
WidgetAttributeText::CommitEditedText(BTextView*)
{
	// can't do anything here at this point
	TRESPASS();
	return false;
}


status_t
WidgetAttributeText::AttrAsString(const Model* model, BString* outString,
	const char* attrName, int32 attrType, float width, BView* view,
	int64* resultingValue)
{
	int64 value;

	status_t error = model->InitCheck();
	if (error != B_OK)
		return error;

	switch (attrType) {
		case B_TIME_TYPE:
			if (strcmp(attrName, kAttrStatModified) == 0)
				value = model->StatBuf()->st_mtime;
			else if (strcmp(attrName, kAttrStatCreated) == 0)
				value = model->StatBuf()->st_crtime;
			else {
				TRESPASS();
				// not yet supported
				return B_ERROR;
			}
			TruncTimeBase(outString, value, view, width);
			if (resultingValue)
				*resultingValue = value;

			return B_OK;

		case B_STRING_TYPE:
			if (strcmp(attrName, kAttrPath) == 0) {
				BEntry entry(model->EntryRef());
				BPath path;
				BString tmp;

				if (entry.InitCheck() == B_OK
					&& entry.GetPath(&path) == B_OK) {
					tmp = path.Path();
					TruncateLeaf(&tmp);
				} else
					tmp = "-";

				if (width > 0) {
					TruncStringBase(outString, tmp.String(), tmp.Length(), view,
						width);
				} else
					*outString = tmp.String();

				return B_OK;
			}
			break;

		case kSizeType:
//			TruncFileSizeBase(outString, model->StatBuf()->st_size, view,
//				width);
			return B_OK;
			break;

		default:
			TRESPASS();
			// not yet supported
			return B_ERROR;

	}

	TRESPASS();
	return B_ERROR;
}


bool
WidgetAttributeText::IsEditable() const
{
	return fColumn->Editable();
}


void
WidgetAttributeText::SetDirty(bool value)
{
	fDirty = value;
}


// #pragma mark - StringAttributeText


StringAttributeText::StringAttributeText(const Model* model,
	const BColumn* column)
	:
	WidgetAttributeText(model, column),
	fValueDirty(true)
{
}


const char*
StringAttributeText::ValueAsText(const BPoseView* /*view*/)
{
	if (fValueDirty)
		ReadValue(&fFullValueText);

	return fFullValueText.String();
}


bool
StringAttributeText::CheckAttributeChanged()
{
	BString newString;
	ReadValue(&newString);

	if (newString == fFullValueText)
		return false;

	fFullValueText = newString;
	fDirty = true;		// have to redo fitted string
	return true;
}


void
StringAttributeText::FitValue(BString* outString, const BPoseView* view)
{
	if (fValueDirty)
		ReadValue(&fFullValueText);
	fOldWidth = fColumn->Width();

	fTruncatedWidth = TruncString(outString, fFullValueText.String(),
		fFullValueText.Length(), view, fOldWidth);
	fDirty = false;
}


float
StringAttributeText::PreferredWidth(const BPoseView* pose) const
{
	return pose->StringWidth(fFullValueText.String());
}


int
StringAttributeText::Compare(WidgetAttributeText& attr, BPoseView* view)
{
	StringAttributeText* compareTo = dynamic_cast<StringAttributeText*>(&attr);
	ThrowOnAssert(compareTo != NULL);

	if (fValueDirty)
		ReadValue(&fFullValueText);

	return NaturalCompare(fFullValueText.String(),
		compareTo->ValueAsText(view));
}


bool
StringAttributeText::CommitEditedText(BTextView* textView)
{
	ASSERT(fColumn->Editable());
	const char* text = textView->Text();

	if (fFullValueText == text) {
		// no change
		return false;
	}

	if (textView->TextLength() == 0) {
		// cannot do an empty name
		return false;
	}

	// cause re-truncation
	fDirty = true;

	if (!CommitEditedTextFlavor(textView))
		return false;

	// update text and width in this widget
	fFullValueText = text;

	return true;
}


// #pragma mark - ScalarAttributeText


ScalarAttributeText::ScalarAttributeText(const Model* model,
	const BColumn* column)
	:
	WidgetAttributeText(model, column),
	fValue(0),
	fValueDirty(true)
{
}


int64
ScalarAttributeText::Value()
{
	if (fValueDirty)
		fValue = ReadValue();

	return fValue;
}


bool
ScalarAttributeText::CheckAttributeChanged()
{
	int64 newValue = ReadValue();
	if (newValue == fValue)
		return false;

	fValue = newValue;
	fDirty = true;
		// have to redo fitted string

	return true;
}


float
ScalarAttributeText::PreferredWidth(const BPoseView* pose) const
{
	BString widthString;
	widthString << fValue;
	return pose->StringWidth(widthString.String());
}


int
ScalarAttributeText::Compare(WidgetAttributeText& attr, BPoseView*)
{
	ScalarAttributeText* compareTo = dynamic_cast<ScalarAttributeText*>(&attr);
	ThrowOnAssert(compareTo != NULL);

	if (fValueDirty)
		fValue = ReadValue();

	return fValue >= compareTo->Value()
		? (fValue == compareTo->Value() ? 0 : 1) : -1;
}


// #pragma mark - PathAttributeText


PathAttributeText::PathAttributeText(const Model* model, const BColumn* column)
	:
	StringAttributeText(model, column)
{
}


void
PathAttributeText::ReadValue(BString* outString)
{
	// get the path
	BEntry entry(fModel->EntryRef());
	BPath path;

	if (entry.InitCheck() == B_OK && entry.GetPath(&path) == B_OK) {
		*outString = path.Path();
		TruncateLeaf(outString);
		fValueIsDefined = true;
	} else {
		*outString = "-";
		fValueIsDefined = false;
	}

	fValueDirty = false;
}


// #pragma mark - OriginalPathAttributeText


OriginalPathAttributeText::OriginalPathAttributeText(const Model* model,
	const BColumn* column)
	:
	StringAttributeText(model, column)
{
}


void
OriginalPathAttributeText::ReadValue(BString* outString)
{
	BEntry entry(fModel->EntryRef());
	BPath path;

	// get the original path
	if (entry.InitCheck() == B_OK && FSGetOriginalPath(&entry, &path) == B_OK) {
		*outString = path.Path();
		fValueIsDefined = true;
	} else {
		*outString = "-";
		fValueIsDefined = false;
	}

	fValueDirty = false;
}


// #pragma mark - KindAttributeText


KindAttributeText::KindAttributeText(const Model* model, const BColumn* column)
	:
	StringAttributeText(model, column)
{
}


void
KindAttributeText::ReadValue(BString* outString)
{
	BMimeType mime;
	char desc[B_MIME_TYPE_LENGTH];

	// get the mime type
	if (mime.SetTo(fModel->MimeType()) != B_OK)
		*outString = B_TRANSLATE("Unknown");
	else if (mime.GetShortDescription(desc) == B_OK) {
		// get the short mime type description
		*outString = desc;
	} else
		*outString = fModel->MimeType();

	fValueDirty = false;
	fValueIsDefined = true;
}


// #pragma mark - NameAttributeText


NameAttributeText::NameAttributeText(const Model* model,
	const BColumn* column)
	:
	StringAttributeText(model, column)
{
}


int
NameAttributeText::Compare(WidgetAttributeText& attr, BPoseView* view)
{
	NameAttributeText* compareTo = dynamic_cast<NameAttributeText*>(&attr);
	ThrowOnAssert(compareTo != NULL);

	if (fValueDirty)
		ReadValue(&fFullValueText);

	if (NameAttributeText::sSortFolderNamesFirst)
		return fModel->CompareFolderNamesFirst(attr.TargetModel());

	return NaturalCompare(fFullValueText.String(),
		compareTo->ValueAsText(view));
}


void
NameAttributeText::ReadValue(BString* outString)
{
	*outString = fModel->Name();

	fValueDirty = false;
	fValueIsDefined = true;
}


void
NameAttributeText::FitValue(BString* outString, const BPoseView* view)
{
	if (fValueDirty)
		ReadValue(&fFullValueText);

	if (view->ViewMode() != kListMode)
		fOldWidth = view->StringWidth("M") * 30;
	else
		fOldWidth = fColumn->Width();

	fTruncatedWidth = TruncString(outString, fFullValueText.String(),
		fFullValueText.Length(), view, fOldWidth, B_TRUNCATE_MIDDLE);
	fDirty = false;
}


void
NameAttributeText::SetupEditing(BTextView* textView)
{
	DisallowFilenameKeys(textView);

	textView->SetMaxBytes(B_FILE_NAME_LENGTH);
	textView->SetText(fFullValueText.String(), fFullValueText.Length());
}


bool
NameAttributeText::CommitEditedTextFlavor(BTextView* textView)
{
	if (textView == NULL)
		return false;

	const char* name = textView->Text();
	size_t length = (size_t)textView->TextLength();

	BEntry entry(fModel->EntryRef());
	status_t result = entry.InitCheck();
	if (result == B_OK)
		result = EditModelName(fModel, name, length);

	return result == B_OK;
}


void
NameAttributeText::SetSortFolderNamesFirst(bool enabled)
{
	NameAttributeText::sSortFolderNamesFirst = enabled;
}


bool
NameAttributeText::IsEditable() const
{
	return StringAttributeText::IsEditable();
}


// #pragma mark - RealNameAttributeText


RealNameAttributeText::RealNameAttributeText(const Model* model,
	const BColumn* column)
	:
	NameAttributeText(model, column)
{
}


int
RealNameAttributeText::Compare(WidgetAttributeText& attr, BPoseView* view)
{
	RealNameAttributeText* compareTo
		= dynamic_cast<RealNameAttributeText*>(&attr);
	ThrowOnAssert(compareTo != NULL);

	if (fValueDirty)
		ReadValue(&fFullValueText);

	if (RealNameAttributeText::sSortFolderNamesFirst)
		return fModel->CompareFolderNamesFirst(attr.TargetModel());

	return NaturalCompare(fFullValueText.String(),
		compareTo->ValueAsText(view));
}


void
RealNameAttributeText::ReadValue(BString* outString)
{
	*outString = fModel->EntryRef()->name;

	fValueDirty = false;
	fValueIsDefined = true;
}


void
RealNameAttributeText::FitValue(BString* outString, const BPoseView* view)
{
	if (fValueDirty)
		ReadValue(&fFullValueText);

	fOldWidth = fColumn->Width();
	fTruncatedWidth = TruncString(outString, fFullValueText.String(),
		fFullValueText.Length(), view, fOldWidth, B_TRUNCATE_MIDDLE);
	fDirty = false;
}


void
RealNameAttributeText::SetupEditing(BTextView* textView)
{
	DisallowFilenameKeys(textView);

	textView->SetMaxBytes(B_FILE_NAME_LENGTH);
	textView->SetText(fFullValueText.String(), fFullValueText.Length());
}


void
RealNameAttributeText::SetSortFolderNamesFirst(bool enabled)
{
	RealNameAttributeText::sSortFolderNamesFirst = enabled;
}


// #pragma mark - owner/group


#ifdef OWNER_GROUP_ATTRIBUTES
OwnerAttributeText::OwnerAttributeText(const Model* model,
	const BColumn* column)
	:
	StringAttributeText(model, column)
{
}


void
OwnerAttributeText::ReadValue(BString* outString)
{
	uid_t nodeOwner = fModel->StatBuf()->st_uid;
	BString user;

	if (nodeOwner == 0) {
		if (getenv("USER") != NULL)
			user << getenv("USER");
		else
			user << "root";
	} else
		user << nodeOwner;

	*outString = user.String();

	fValueDirty = false;
	fValueIsDefined = true;
}


GroupAttributeText::GroupAttributeText(const Model* model,
	const BColumn* column)
	:
	StringAttributeText(model, column)
{
}


void
GroupAttributeText::ReadValue(BString* outString)
{
	gid_t nodeGroup = fModel->StatBuf()->st_gid;
	BString group;

	if (nodeGroup == 0) {
		if (getenv("GROUP") != NULL)
			group << getenv("GROUP");
		else
			group << "0";
	} else
		group << nodeGroup;

	*outString = group.String();

	fValueDirty = false;
	fValueIsDefined = true;
}
#endif  // OWNER_GROUP_ATTRIBUTES


//	#pragma mark - ModeAttributeText


ModeAttributeText::ModeAttributeText(const Model* model,
	const BColumn* column)
	:
	StringAttributeText(model, column)
{
}


void
ModeAttributeText::ReadValue(BString* outString)
{
	mode_t mode = fModel->StatBuf()->st_mode;
	mode_t baseMask = 00400;
	char buffer[11];

	char* scanner = buffer;

	if (S_ISDIR(mode))
		*scanner++ = 'd';
	else if (S_ISLNK(mode))
		*scanner++ = 'l';
	else if (S_ISBLK(mode))
		*scanner++ = 'b';
	else if (S_ISCHR(mode))
		*scanner++ = 'c';
	else
		*scanner++ = '-';

	for (int32 index = 0; index < 9; index++) {
		*scanner++ = (mode & baseMask) ? "rwx"[index % 3] : '-';
		baseMask >>= 1;
	}

	*scanner = 0;
	*outString = buffer;

	fValueDirty = false;
	fValueIsDefined = true;
}


//	#pragma mark - SizeAttributeText


SizeAttributeText::SizeAttributeText(const Model* model,
	const BColumn* column)
	:
	ScalarAttributeText(model, column)
{
}


int64
SizeAttributeText::ReadValue()
{
	fValueDirty = false;
	// get the size

	if (fModel->IsVolume()) {
		BVolume volume(fModel->NodeRef()->device);
		fValueIsDefined = volume.Capacity() != 0;
		return volume.Capacity();
	}

	if (fModel->IsDirectory() || fModel->IsQuery()
		|| fModel->IsQueryTemplate() || fModel->IsSymLink()
		|| fModel->IsVirtualDirectory()) {
		fValueIsDefined = false;
		return kUnknownSize;
	}

	fValueIsDefined = true;

	return fModel->StatBuf()->st_size;
}


void
SizeAttributeText::FitValue(BString* outString, const BPoseView* poseView)
{
	if (fValueDirty)
		fValue = ReadValue();

	fOldWidth = fColumn->Width();
	if (!fValueIsDefined) {
		*outString = "-";
		fTruncatedWidth = poseView->StringWidth("-");
	} else
		fTruncatedWidth = TruncFileSize(outString, fValue, poseView, fOldWidth);
	fDirty = false;
}


float
SizeAttributeText::PreferredWidth(const BPoseView* poseView) const
{
	if (!fValueIsDefined)
		return poseView->StringWidth("-");

	BString widthString;
	TruncFileSize(&widthString, fValue, poseView, 100000);

	return poseView->StringWidth(widthString.String());
}


// #pragma mark - TimeAttributeText


TimeAttributeText::TimeAttributeText(const Model* model,
	const BColumn* column)
	:
	ScalarAttributeText(model, column),
	fLastClockIs24(false),
	fLastDateOrder(kDateFormatEnd),
	fLastTimeFormatSeparator(kSeparatorsEnd)
{
}


float
TimeAttributeText::PreferredWidth(const BPoseView* pose) const
{
	BString widthString;
	TruncTimeBase(&widthString, fValue, pose, 100000);
	return pose->StringWidth(widthString.String());
}


void
TimeAttributeText::FitValue(BString* outString, const BPoseView* view)
{
	if (fValueDirty)
		fValue = ReadValue();

	fOldWidth = fColumn->Width();
	fTruncatedWidth = TruncTime(outString, fValue, view, fOldWidth);
	fDirty = false;
}


bool
TimeAttributeText::CheckSettingsChanged(void)
{
	// TODO : check against the actual locale settings
	return false;
}


//	#pragma mark - CreationTimeAttributeText


CreationTimeAttributeText::CreationTimeAttributeText(const Model* model,
	const BColumn* column)
	:
	TimeAttributeText(model, column)
{
}


int64
CreationTimeAttributeText::ReadValue()
{
	fValueDirty = false;
	fValueIsDefined = true;
	return fModel->StatBuf()->st_crtime;
}


//	#pragma mark - ModificationTimeAttributeText


ModificationTimeAttributeText::ModificationTimeAttributeText(
	const Model* model, const BColumn* column)
	:
	TimeAttributeText(model, column)
{
}


int64
ModificationTimeAttributeText::ReadValue()
{
	fValueDirty = false;
	fValueIsDefined = true;
	return fModel->StatBuf()->st_mtime;
}


//	#pragma mark - GenericAttributeText


// SEN: the attributes that the types of a file define (the attribute infos of its type and of its semantic type META:TYPE, with those of the supertype), by type, kept for a few seconds (the
// types change when ontologies are installed). A type that defines none says nothing about the attribute: the cell is edited as before.
namespace {

struct TypeAttributes {
	bigtime_t				read;
	std::set<std::string>	names;
};

static BLocker sTypeAttributesLock("type attributes");
static std::map<std::string, TypeAttributes> sTypeAttributes;
static const bigtime_t kTypeAttributesLifetime = 10 * 1000000LL;

void
AddAttributeNames(BMimeType& type, std::set<std::string>* names)
{
	BMessage info;
	if (type.GetAttrInfo(&info) != B_OK)
		return;
	const char* name;
	for (int32 i = 0; info.FindString("attr:name", i, &name) == B_OK; i++)
		names->insert(name);
}

// the attributes of the type and of its supertype
std::set<std::string>
AttributesOfType(const char* typeName)
{
	BAutolock locker(sTypeAttributesLock);
	const bigtime_t now = system_time();
	auto found = sTypeAttributes.find(typeName);
	if (found != sTypeAttributes.end() && now - found->second.read < kTypeAttributesLifetime)
		return found->second.names;

	TypeAttributes entry;
	entry.read = now;
	BMimeType type(typeName);
	if (type.InitCheck() == B_OK) {
		AddAttributeNames(type, &entry.names);
		BMimeType super;
		if (type.GetSupertype(&super) == B_OK)
			AddAttributeNames(super, &entry.names);
	}
	sTypeAttributes[typeName] = entry;
	return entry.names;
}

}	// namespace


// Whether the attribute is part of what the file is: false if the types of the file (its type and META:TYPE) define attributes but not this one. A type that defines no attributes, and the
// properties of a relation (SEN:REL:...), which belong to the relation and not to the type of the file, leave the cell as it was.
static bool
AttributeBelongsToFile(Model* model, const char* attribute)
{
	if (model == NULL || attribute == NULL || strncmp(attribute, "SEN:REL:", 8) == 0)
		return true;

	std::set<std::string> types;
	if (model->MimeType() != NULL && model->MimeType()[0] != '\0')
		types.insert(model->MimeType());
	if (model->Node() != NULL) {
		BString semanticType;
		if (model->Node()->ReadAttrString(::sen::attr::kType, &semanticType) == B_OK && !semanticType.IsEmpty())
			types.insert(semanticType.String());
	}

	bool typesDefineAttributes = false;
	for (const std::string& type : types) {
		const std::set<std::string> names = AttributesOfType(type.c_str());
		if (names.count(attribute) > 0)
			return true;
		typesDefineAttributes = typesDefineAttributes || !names.empty();
	}
	return !typesDefineAttributes;
}


// SEN: the name of an access level (Public, Restricted, Private), as the ontology has it in the list of values that the field offers
static std::string
AccessName(const char* key)
{
	static ::sen::attrvalues::Values values;
	static const bool loaded = ::sen::attrvalues::Load("entity", ::sen::access::kAttribute, &values);
	return loaded ? ::sen::attrvalues::ShownText(values, key) : std::string(key);
}


// SEN: a level that was given to a folder can go to what is in it, too: asked, not done by itself, since a folder made public would publish what is private in it.
// The work is that of "Set Access to..." (sen_access of sen_core), with its progress and Stop.
struct ContentsAccess {
	entry_ref			folder;
	::sen::access::Level	level;
	bool				opens;	// (less is held back than before)
};


static int32
AskForContents(void* data)
{
	ContentsAccess* request = static_cast<ContentsAccess*>(data);

	BString text(B_TRANSLATE("Set everything in \"%name\" to \"%level\", too?"));
	text.ReplaceFirst("%name", request->folder.name);
	text.ReplaceFirst("%level", AccessName(::sen::access::Key(request->level)).c_str());
	if (request->opens)
		text << "\n\n" << B_TRANSLATE("Files in it that are held back more strictly now won't be anymore.");

	BAlert* alert = new BAlert("", text.String(), B_TRANSLATE("Only the folder"), B_TRANSLATE("Include contents"), NULL, B_WIDTH_AS_USUAL,
		request->opens ? B_WARNING_ALERT : B_IDEA_ALERT);
	alert->SetShortcut(0, B_ESCAPE);
	// (Enter takes the side on which nothing private gets out)
	alert->ButtonAt(request->opens ? 0 : 1)->MakeDefault(true);
	if (alert->Go() == 1) {
		BPath path(&request->folder);
		const char* args[] = {"--level", ::sen::access::Key(request->level), "--recursive", path.Path()};
		const status_t status = be_roster->Launch("application/x-vnd.sen-labs.sen-access", 4, args);
		if (status != B_OK && status != B_ALREADY_RUNNING) {
			BString error(B_TRANSLATE("Couldn't set the access rights of the contents: %error"));
			error.ReplaceFirst("%error", strerror(status));
			(new BAlert("", error.String(), B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT))->Go(NULL);
		}
	}
	delete request;
	return 0;
}


static void
OfferForContents(const Model* model, ::sen::access::Level before, ::sen::access::Level level)
{
	if (!model->IsDirectory())
		return;
	// (the things in a context are not in its folder: nothing to offer there)
	BString type;
	BNode node(model->EntryRef());
	if (node.ReadAttrString(::sen::attr::kType, &type) != B_OK || type.IsEmpty())
		type = model->MimeType();
	BDirectory folder(model->EntryRef());
	if (type == ::sen::mime::kContext || folder.InitCheck() != B_OK || folder.CountEntries() == 0)
		return;

	ContentsAccess* request = new ContentsAccess{*model->EntryRef(), level, level < before};
	const thread_id thread = spawn_thread(AskForContents, "access of the contents", B_NORMAL_PRIORITY, request);
	if (thread < 0 || resume_thread(thread) != B_OK)
		delete request;
}


// The start and the end of a thing (`schema:startDate`, `schema:endDate`) keep the text of a fuzzy value beside the time; they are shown and edited through sen::timeattr (SenTimeAttributes.h),
// as in Shoji. Other times are edited as `YYYY-MM-DD hh:mm[:ss]`; what parsedate() makes of a text it does not know (a year before 1970 or after 2037, a month alone) is wrong, so it is
// only the way to read what people write in words (12 Nov 2026 9:30), and the result is taken only if its year is the year in the text.
static bool
IsSenTime(const BColumn* column)
{
	return column->AttrType() == B_TIME_TYPE && sen::timeattr::Find(column->AttrName()) != NULL;
}


// A day is stored as the moment that it begins at in UTC (as Shoji does); it is shown as that day in the locale, whatever the zone of the clock is.
static void
DayText(BString* text, time_t stored)
{
	struct tm parts;
	if (gmtime_r(&stored, &parts) == NULL) {
		*text = "-";
		return;
	}
	BDateFormat format;
	if (format.Format(*text, BDate(parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday), B_MEDIUM_DATE_FORMAT) != B_OK)
		text->SetToFormat("%04d-%02d-%02d", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday);
}


// The room that the check box of a boolean needs (the text that is fitted under it is "[x]" or "[ ]", which can be narrower than the box when a font is narrow or the column is)
static float
CheckboxWidth(const BPoseView* view)
{
	if (view == NULL)
		return 0;
	const font_height height = view->FontInfo();
	return ceilf(height.ascent + height.descent) + 4;
}


static bool
ParseTimeInWords(const char* text, time_t* result)
{
	const time_t parsed = parsedate(text, time(NULL));
	if (parsed <= 0)
		return false;

	struct tm parts;
	if (localtime_r(&parsed, &parts) == NULL)
		return false;

	for (const char* at = text; *at != '\0'; at++) {
		if (isdigit((unsigned char)at[0]) && isdigit((unsigned char)at[1]) && isdigit((unsigned char)at[2]) && isdigit((unsigned char)at[3])
				&& !isdigit((unsigned char)at[4]) && (at == text || !isdigit((unsigned char)at[-1]))) {
			if (atoi(at) != parts.tm_year + 1900)
				return false;
		}
	}
	*result = parsed;
	return true;
}


GenericAttributeText::GenericAttributeText(const Model* model,
	const BColumn* column)
	:
	StringAttributeText(model, column),
	fReadOnlyFile(false),
	fNotApplicable(false)
{
}


bool
GenericAttributeText::CheckAttributeChanged()
{
	GenericValueStruct tmpValue = fValue;
	BString tmpString(fFullValueText);
	ReadValue(&fFullValueText);

	// fDirty could already be true, in that case we mustn't set it to
	// false, even if the attribute text hasn't changed
	bool changed = fValue.int64t != tmpValue.int64t || tmpString != fFullValueText;
	if (changed)
		fDirty = true;

	return fDirty;
}


float
GenericAttributeText::PreferredWidth(const BPoseView* pose) const
{
	return pose->StringWidth(fFullValueText.String());
}


void
GenericAttributeText::ReadValue(BString* outString)
{
	BModelOpener opener(const_cast<Model*>(fModel));

	ssize_t length = 0;
	fFullValueText = "-";
	fFuzzyText = "";
	fReadOnlyFile = false;
	fNotApplicable = false;
	if (fModel->NodeRef() != NULL) {
		BVolume volume(fModel->NodeRef()->device);
		fReadOnlyFile = volume.InitCheck() == B_OK && volume.IsReadOnly();
	}
	fValue.int64t = 0;
	fValueIsDefined = false;
	fValueDirty = false;

	if (!fModel->Node())
		return;

	switch (fColumn->AttrType()) {
		case B_STRING_TYPE:
		{
			char buffer[kGenericReadBufferSize];
			length = fModel->Node()->ReadAttr(fColumn->AttrName(),
				fColumn->AttrType(), 0, buffer, kGenericReadBufferSize - 1);

			if (length > 0) {
				buffer[length] = '\0';
				// make sure the buffer is null-terminated even if we
				// didn't read the whole attribute in or it wasn't to
				// begin with

				*outString = buffer;
				fValueIsDefined = true;
			}
			break;
		}

		case B_SSIZE_T_TYPE:
		case B_TIME_TYPE:
		case B_OFF_T_TYPE:
		case B_FLOAT_TYPE:
		case B_BOOL_TYPE:
		case B_CHAR_TYPE:
		case B_INT8_TYPE:
		case B_INT16_TYPE:
		case B_INT32_TYPE:
		case B_INT64_TYPE:
		case B_UINT8_TYPE:
		case B_UINT16_TYPE:
		case B_UINT32_TYPE:
		case B_UINT64_TYPE:
		case B_DOUBLE_TYPE:
		{
			// read in the numerical bit representation and attach it
			// with a type, depending on the bytes that could be read
			attr_info info;
			GenericValueStruct tmp;
			if (fModel->Node()->GetAttrInfo(fColumn->AttrName(), &info)
					== B_OK) {
				if (info.size && info.size <= (off_t)sizeof(int64)) {
					length = fModel->Node()->ReadAttr(fColumn->AttrName(),
						fColumn->AttrType(), 0, &tmp, (size_t)info.size);
				}

				// We used tmp as a block of memory, now set the
				// correct fValue:

				if (length == info.size) {
					if (fColumn->AttrType() == B_FLOAT_TYPE
						|| fColumn->AttrType() == B_DOUBLE_TYPE) {
						// filter out special float/double types
						switch (info.size) {
							case sizeof(float):
								fValueIsDefined = true;
								fValue.floatt = tmp.floatt;
								break;

							case sizeof(double):
								fValueIsDefined = true;
								fValue.doublet = tmp.doublet;
								break;

							default:
								TRESPASS();
								break;
						}
					} else {
						// handle the standard data types
						switch (info.size) {
							case sizeof(char):
								// Takes care of bool too.
								fValueIsDefined = true;
								fValue.int8t = tmp.int8t;
								break;

							case sizeof(int16):
								fValueIsDefined = true;
								fValue.int16t = tmp.int16t;
								break;

							case sizeof(int32):
								// Takes care of time_t too.
								fValueIsDefined = true;
								if (fColumn->AttrType() == B_TIME_TYPE)
									fValue.int64t = tmp.int32t;
								else
									fValue.int32t = tmp.int32t;
								break;

							case sizeof(int64):
								// Takes care of off_t too.
								fValueIsDefined = true;
								fValue.int64t = tmp.int64t;
								break;

							default:
								TRESPASS();
								break;
						}
					}
				}
			}
			break;
		}
	}

	if (IsAccessColumn()) {
		const ::sen::access::Level level = fValueIsDefined ? ::sen::access::Parse(outString->String()) : ::sen::access::kPublic;
		*outString = ::sen::access::Key(level);
		fValueIsDefined = true;
		return;
	}

	// no value, and the type of the file does not have the attribute: n/a (the Event Type of a calendar), not a "-" that looks as if it could be set
	if (!fValueIsDefined && !AttributeBelongsToFile(fModel, fColumn->AttrName())) {
		fNotApplicable = true;
		fFullValueText = B_TRANSLATE_COMMENT("n/a", "not applicable: the attribute of the column is none of the file's type");
	}

	// a start or an end that was said fuzzily (1994-05~) is shown as it was said, not as the moment that is stored for it
	if (fValueIsDefined && IsSenTime(fColumn)) {
		std::string said;
		if (sen::timeattr::FuzzyText(*fModel->Node(), fColumn->AttrName(), fValue.int64t, &said))
			fFuzzyText = said.c_str();
	}
}


void
GenericAttributeText::FitValue(BString* outString, const BPoseView* view)
{
	if (fValueDirty)
		ReadValue(&fFullValueText);

	fOldWidth = fColumn->Width();

	if (IsAccessColumn()) {
		// (the value is the key that is stored; the cell shows its name, as the list does)
		const std::string name = AccessName(fFullValueText.String());
		fTruncatedWidth = TruncString(outString, name.c_str(), name.size(), view, fOldWidth);
		fDirty = false;
		return;
	}

	if (!fValueIsDefined) {
		*outString = IsCheckbox() ? "[ ]" : "-";	// (a check box that is not checked: the control is drawn over it)
		fTruncatedWidth = TruncString(outString, fFullValueText.String(),
			fFullValueText.Length(), view, fOldWidth);
		if (IsCheckbox())
			fTruncatedWidth = std::max(fTruncatedWidth, CheckboxWidth(view));
		fDirty = false;
		return;
	}

	char buffer[256];

	switch (fColumn->AttrType()) {
		case B_SIZE_T_TYPE:
			TruncFileSizeBase(outString, fValue.int32t, view, fOldWidth);
			return;

		case B_SSIZE_T_TYPE:
			if (fValue.int32t > 0) {
				TruncFileSizeBase(outString, fValue.int32t, view, fOldWidth);
				return;
			}
			sprintf(buffer, "%s", strerror(fValue.int32t));
			fFullValueText = buffer;
			break;

		case B_STRING_TYPE:
			fTruncatedWidth = TruncString(outString, fFullValueText.String(),
				fFullValueText.Length(), view, fOldWidth);
			fDirty = false;
			return;

		case B_OFF_T_TYPE:
			// As a side effect update the fFullValueText to the string
			// representation of value
			TruncFileSize(&fFullValueText, fValue.off_tt, view, 100000);
			fTruncatedWidth = TruncFileSize(outString, fValue.off_tt, view,
				fOldWidth);
			fDirty = false;
			return;

		case B_TIME_TYPE:
			if (fFuzzyText.Length() > 0) {
				fFullValueText = fFuzzyText;
				fTruncatedWidth = TruncString(outString, fFullValueText.String(),
					fFullValueText.Length(), view, fOldWidth);
				fDirty = false;
				return;
			}
			if (TimeKind() == 1) {
				// a day (the ontology says the attribute is a date): the day that is stored, without a time of day
				DayText(&fFullValueText, fValue.time_tt);
				fTruncatedWidth = TruncString(outString, fFullValueText.String(),
					fFullValueText.Length(), view, fOldWidth);
				fDirty = false;
				return;
			}
			// As a side effect update the fFullValueText to the string
			// representation of value
			TruncTime(&fFullValueText, fValue.time_tt, view, 100000);
			fTruncatedWidth = TruncTime(outString, fValue.time_tt, view,
				fOldWidth);
			fDirty = false;
			return;

		case B_BOOL_TYPE:
			// For now use true/false, would be nice to be able to set
			// the value text

 			sprintf(buffer, "%s", fValue.boolt ? "true" : "false");
			fFullValueText = buffer;
			// (the text that is fitted is "[x]" or "[ ]", so that a change of the value changes the text and the cell is drawn again; BTextWidget draws a check box over it)
			strcpy(buffer, fValue.boolt ? "[x]" : "[ ]");
			break;

		case B_CHAR_TYPE:
			// Make sure no non-printable characters are displayed:
			if (!isprint(fValue.uint8t)) {
				*outString = "-";
				fTruncatedWidth = TruncString(outString, fFullValueText.String(),
					fFullValueText.Length(), view, fOldWidth);
				fDirty = false;
				return;
			}

			sprintf(buffer, "%c", fValue.uint8t);
			fFullValueText = buffer;
			break;

		case B_INT8_TYPE:
			sprintf(buffer, "%d", fValue.int8t);
			fFullValueText = buffer;
			break;

		case B_UINT8_TYPE:
			sprintf(buffer, "%d", fValue.uint8t);
			fFullValueText = buffer;
			break;

		case B_INT16_TYPE:
			sprintf(buffer, "%d", fValue.int16t);
			fFullValueText = buffer;
			break;

		case B_UINT16_TYPE:
			sprintf(buffer, "%d", fValue.uint16t);
			fFullValueText = buffer;
			break;

		case B_INT32_TYPE:
			sprintf(buffer, "%" B_PRId32, fValue.int32t);
			fFullValueText = buffer;
			break;

		case B_UINT32_TYPE:
			sprintf(buffer, "%" B_PRId32, fValue.uint32t);
			fFullValueText = buffer;
			break;

		case B_INT64_TYPE:
			sprintf(buffer, "%" B_PRId64, fValue.int64t);
			fFullValueText = buffer;
			break;

		case B_UINT64_TYPE:
			sprintf(buffer, "%" B_PRId64, fValue.uint64t);
			fFullValueText = buffer;
			break;

		case B_FLOAT_TYPE:
			snprintf(buffer, sizeof(buffer), "%g", fValue.floatt);
			fFullValueText = buffer;
			break;

		case B_DOUBLE_TYPE:
			snprintf(buffer, sizeof(buffer), "%g", fValue.doublet);
			fFullValueText = buffer;
			break;

		default:
			*outString = "-";
			fTruncatedWidth = TruncString(outString, fFullValueText.String(),
				fFullValueText.Length(), view, fOldWidth);
			fDirty = false;
			return;
	}
	fTruncatedWidth = TruncString(outString, buffer, (ssize_t)strlen(buffer),
		view, fOldWidth);
	if (IsCheckbox())
		fTruncatedWidth = std::max(fTruncatedWidth, CheckboxWidth(view));
	fDirty = false;
}


const char*
GenericAttributeText::ValueAsText(const BPoseView* view)
{
	// TODO: redesign this - this is to make sure the value is valid
	bool oldDirty = fDirty;
	BString outString;
	FitValue(&outString, view);
	fDirty = oldDirty;

	return fFullValueText.String();
}


int
GenericAttributeText::Compare(WidgetAttributeText& attr, BPoseView*)
{
	GenericAttributeText* compareTo
		= dynamic_cast<GenericAttributeText*>(&attr);
	ThrowOnAssert(compareTo != NULL);

	if (fValueDirty)
		ReadValue(&fFullValueText);

	if (compareTo->fValueDirty)
		compareTo->ReadValue(&compareTo->fFullValueText);

	// (from public to private, not by the letters)
	if (IsAccessColumn()) {
		return static_cast<int>(::sen::access::Parse(fFullValueText.String()))
			- static_cast<int>(::sen::access::Parse(compareTo->fFullValueText.String()));
	}

	// sort undefined values last, regardless of the other value
	if (!fValueIsDefined)
		return compareTo->fValueIsDefined ? 1 : 0;

	if (!compareTo->fValueIsDefined)
		return -1;

	switch (fColumn->AttrType()) {
		case B_STRING_TYPE:
			return fFullValueText.ICompare(compareTo->fFullValueText);

		case B_CHAR_TYPE:
		{
			char vStr[2] = { static_cast<char>(fValue.uint8t), 0 };
			char cStr[2] = { static_cast<char>(compareTo->fValue.uint8t), 0};

			BString valueStr(vStr);
			BString compareToStr(cStr);

			return valueStr.ICompare(compareToStr);
		}

		case B_FLOAT_TYPE:
			return fValue.floatt >= compareTo->fValue.floatt ?
				(fValue.floatt == compareTo->fValue.floatt ? 0 : 1) : -1;

		case B_DOUBLE_TYPE:
			return fValue.doublet >= compareTo->fValue.doublet ?
				(fValue.doublet == compareTo->fValue.doublet ? 0 : 1) : -1;

		case B_BOOL_TYPE:
			return fValue.boolt >= compareTo->fValue.boolt ?
				(fValue.boolt == compareTo->fValue.boolt ? 0 : 1) : -1;

		case B_UINT8_TYPE:
			return fValue.uint8t >= compareTo->fValue.uint8t ?
				(fValue.uint8t == compareTo->fValue.uint8t ? 0 : 1) : -1;

		case B_INT8_TYPE:
			return fValue.int8t >= compareTo->fValue.int8t ?
					(fValue.int8t == compareTo->fValue.int8t ? 0 : 1) : -1;

		case B_UINT16_TYPE:
			return fValue.uint16t >= compareTo->fValue.uint16t ?
				(fValue.uint16t == compareTo->fValue.uint16t ? 0 : 1) : -1;

		case B_INT16_TYPE:
			return fValue.int16t >= compareTo->fValue.int16t ?
				(fValue.int16t == compareTo->fValue.int16t ? 0 : 1) : -1;

		case B_UINT32_TYPE:
			return fValue.uint32t >= compareTo->fValue.uint32t ?
				(fValue.uint32t == compareTo->fValue.uint32t ? 0 : 1) : -1;

		case B_TIME_TYPE:
			// (the value is read as 64 bits: a time before 1902 or after 2037 does not fit 32)
			return fValue.int64t >= compareTo->fValue.int64t ?
				(fValue.int64t == compareTo->fValue.int64t ? 0 : 1) : -1;

		case B_INT32_TYPE:
			return fValue.int32t >= compareTo->fValue.int32t ?
				(fValue.int32t == compareTo->fValue.int32t ? 0 : 1) : -1;

		case B_OFF_T_TYPE:
			// off_t typedef'd to a long long, i.e. a int64
		case B_INT64_TYPE:
			return fValue.int64t >= compareTo->fValue.int64t ?
				(fValue.int64t == compareTo->fValue.int64t ? 0 : 1) : -1;

		case B_UINT64_TYPE:
		default:
			return fValue.uint64t >= compareTo->fValue.uint64t ?
				(fValue.uint64t == compareTo->fValue.uint64t ? 0 : 1) : -1;
	}

	return 0;
}


bool
GenericAttributeText::CommitEditedText(BTextView* textView)
{
	ASSERT(fColumn->Editable());
	const char* text = textView->Text();

	if (fFullValueText == text)
		// no change
		return false;

	if (IsAccessColumn()) {
		// only the three levels; public is the file without the attribute (as "Set Access to..." leaves it)
		const ::sen::access::Level level = ::sen::access::Parse(text);
		if (strcasecmp(text, ::sen::access::Key(level)) != 0)
			return false;
		const ::sen::access::Level before = ::sen::access::Parse(fFullValueText.String());
		if (level == ::sen::access::kPublic) {
			BNode node(fModel->EntryRef());
			const status_t removed = node.RemoveAttr(::sen::access::kAttribute);
			if (removed != B_OK && removed != B_ENTRY_NOT_FOUND) {
				// (not dropped without a word: the file is still held back)
				BString error(B_TRANSLATE("Couldn't change the access rights of \"%name\": %error"));
				error.ReplaceFirst("%name", fModel->Name());
				error.ReplaceFirst("%error", strerror(removed));
				(new BAlert("", error.String(), B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT))->Go(NULL);
				return false;
			}
			// (the text of the field is gone with the edit: keep the key)
			fFullValueText = ::sen::access::Key(level);
			fDirty = true;
			fValueDirty = true;
			OfferForContents(fModel, before, level);
			return true;
		}
		if (!CommitEditedTextFlavor(textView))
			return false;
		fFullValueText = ::sen::access::Key(level);
		fDirty = true;
		fValueDirty = true;
		OfferForContents(fModel, before, level);
		return true;
	}

	if (!CommitEditedTextFlavor(textView))
		return false;

	// update text and width in this widget
	fFullValueText = text;
	// cause re-truncation
	fDirty = true;
	fValueDirty = true;

	return true;
}


bool
GenericAttributeText::IsEditable() const
{
	return !fNotApplicable && StringAttributeText::IsEditable();
}


bool
GenericAttributeText::IsAccessColumn() const
{
	return fColumn->AttrType() == B_STRING_TYPE && strcmp(fColumn->AttrName(), ::sen::access::kAttribute) == 0;
}


bool
GenericAttributeText::IsCheckbox() const
{
	return !fNotApplicable && fColumn->AttrType() == B_BOOL_TYPE;
}


bool
GenericAttributeText::IsChecked() const
{
	return fValueIsDefined && fValue.boolt;
}


bool
GenericAttributeText::IsReadOnlyFile() const
{
	return fReadOnlyFile;
}


int32
GenericAttributeText::TimeKind() const
{
	if (fNotApplicable || fColumn->AttrType() != B_TIME_TYPE)
		return 0;

	const char* displayAs = fColumn->DisplayAs();
	return displayAs != NULL && strncmp(displayAs, "date", 4) == 0 ? 1 : 2;
}


/** Turns a boolean attribute over (an attribute that is not there yet becomes true). */
bool
GenericAttributeText::ToggleValue()
{
	if (!IsCheckbox() || fReadOnlyFile || !fColumn->Editable())
		return false;

	BNode node(fModel->EntryRef());
	if (node.InitCheck() != B_OK)
		return false;

	bool value = false;
	if (node.ReadAttr(fColumn->AttrName(), B_BOOL_TYPE, 0, &value, sizeof(bool)) != (ssize_t)sizeof(bool))
		value = false;
	value = !value;
	return node.WriteAttr(fColumn->AttrName(), B_BOOL_TYPE, 0, &value, sizeof(bool)) == (ssize_t)sizeof(bool);
}


void
GenericAttributeText::SetupEditing(BTextView* textView)
{
	textView->SetMaxBytes(kGenericReadBufferSize - 1);

	if (fColumn->AttrType() == B_TIME_TYPE) {
		// a time is edited as `YYYY-MM-DD hh:mm` (or the fuzzy text that was said), which reads back the same in every locale; no time yet: an empty field
		BString text;
		if (fValueIsDefined && TimeKind() == 1) {
			struct tm parts;
			time_t stored = fValue.time_tt;
			if (gmtime_r(&stored, &parts) != NULL)
				text.SetToFormat("%04d-%02d-%02d", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday);
		} else if (fValueIsDefined) {
			BNode node(fModel->EntryRef());
			text = sen::timeattr::EditText(node, fColumn->AttrName(), fValue.int64t).c_str();
		}
		textView->SetText(text.String(), text.Length());
		return;
	}

	textView->SetText(fFullValueText.String(), fFullValueText.Length());
}


/**
 * Commits an edited time. A start or an end goes through sen::timeattr (a day, a time, a fuzzy value; the end is never before the start); another time must be exact. An empty text takes the
 * attribute away. A text that is none of these is read as words (12 Nov 2026 9:30) or refused: nothing is written then.
 */
bool
GenericAttributeText::CommitEditedTime(BTextView* textView)
{
	BNode node(fModel->EntryRef());
	if (node.InitCheck() != B_OK)
		return false;

	const char* name = fColumn->AttrName();
	const std::string text(textView->Text());
	const bool senTime = IsSenTime(fColumn);
	status_t status = B_BAD_VALUE;
	time_t parsed;

	if (text.find_first_not_of(" \t") == std::string::npos) {
		status = node.RemoveAttr(name);
		if (status == B_ENTRY_NOT_FOUND)
			status = B_OK;
		if (status == B_OK && senTime)
			node.RemoveAttr(sen::timeattr::Find(name)->edtf);
		if (status == B_OK)
			fValueIsDefined = false;
	} else {
		if (senTime)
			status = sen::timeattr::StoreKeepingOrder(node, name, text);
		else {
			// (an exact time, or a day: the moment that the day begins at in UTC, as the date control of Shoji stores it)
			sen::edtf::Value value;
			if (sen::edtf::Parse(text, &value, sen::timeattr::LocalOffsetAt)
					&& (value.IsExact() || (value.IsPeriod() && value.precision == sen::edtf::Precision::Day && !value.uncertain
						&& !value.approximate && !value.unspecified))) {
				const time_t moment = (time_t)value.earliest;
				status = node.WriteAttr(name, B_TIME_TYPE, 0, &moment, sizeof(moment)) == (ssize_t)sizeof(moment) ? B_OK : B_IO_ERROR;
			}
		}

		if (status == B_BAD_VALUE && ParseTimeInWords(text.c_str(), &parsed)) {
			if (senTime)
				status = sen::timeattr::StoreKeepingOrder(node, name, sen::timeattr::EditText(node, name, parsed));
			else
				status = node.WriteAttr(name, B_TIME_TYPE, 0, &parsed, sizeof(parsed)) == (ssize_t)sizeof(parsed) ? B_OK : B_IO_ERROR;
		}
		if (status == B_OK)
			fValueIsDefined = true;
	}

	if (status == B_OK)
		return true;

	BAlert* alert = new BAlert("",
		status == B_BAD_VALUE
			? (senTime
				? B_TRANSLATE("That doesn't look like a valid date or time. Try a format like 2026-11-12 09:30, or an "
					"approximate date like 1994-05~.")
				: B_TRANSLATE("That doesn't look like a valid date or time. Try a format like 2026-11-12 09:30."))
			: B_TRANSLATE("Couldn't save the attribute."),
		B_TRANSLATE("Cancel"), 0, 0, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
	alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
	alert->Go();
	return false;
}


bool
GenericAttributeText::CommitEditedTextFlavor(BTextView* textView)
{
	BNode node(fModel->EntryRef());

	if (node.InitCheck() != B_OK)
		return false;

	uint32 type = fColumn->AttrType();

	if (type == B_TIME_TYPE)
		return CommitEditedTime(textView);

	if (type != B_STRING_TYPE
		&& type != B_UINT64_TYPE
		&& type != B_UINT32_TYPE
		&& type != B_UINT16_TYPE
		&& type != B_UINT8_TYPE
		&& type != B_INT64_TYPE
		&& type != B_INT32_TYPE
		&& type != B_INT16_TYPE
		&& type != B_INT8_TYPE
		&& type != B_OFF_T_TYPE
		&& type != B_TIME_TYPE
		&& type != B_FLOAT_TYPE
		&& type != B_DOUBLE_TYPE
		&& type != B_CHAR_TYPE
		&& type != B_BOOL_TYPE) {
		BAlert* alert = new BAlert("",
			B_TRANSLATE("Sorry, you cannot edit that attribute."),
			B_TRANSLATE("Cancel"),
			0, 0, B_WIDTH_AS_USUAL, B_STOP_ALERT);
		alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
		alert->Go();
		return false;
	}

	const char* columnName = fColumn->AttrName();
	ssize_t size = 0;

	switch (type) {
		case B_STRING_TYPE:
			size = fModel->WriteAttr(columnName, type, 0, textView->Text(),
				(size_t)textView->TextLength() + 1);
			// how a thing repeats is said in words (Repeats) and as a rule that programs read: the rule follows the words (SenRecurrence.h)
			if (size >= 0 && sen::recurrence::IsWordsAttribute(columnName))
				sen::recurrence::SyncFromText(node, textView->Text());
			break;

		case B_BOOL_TYPE:
		{
			bool value = strncasecmp(textView->Text(), "0", 1) != 0
				&& strncasecmp(textView->Text(), "off", 2) != 0
				&& strncasecmp(textView->Text(), "no", 3) != 0
				&& strncasecmp(textView->Text(), "false", 4) != 0
				&& strlen(textView->Text()) != 0;

			size = fModel->WriteAttr(columnName, type, 0, &value, sizeof(bool));
			break;
		}

		case B_CHAR_TYPE:
		{
			char ch;
			sscanf(textView->Text(), "%c", &ch);
			//Check if we read the start of a multi-byte glyph:
			if (!isprint(ch)) {
				BAlert* alert = new BAlert("",
					B_TRANSLATE("Sorry, the 'Character' "
					"attribute cannot store a multi-byte glyph."),
					B_TRANSLATE("Cancel"),
					0, 0, B_WIDTH_AS_USUAL, B_STOP_ALERT);
				alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
				alert->Go();
				return false;
			}

			size = fModel->WriteAttr(columnName, type, 0, &ch, sizeof(char));
			break;
		}

		case B_FLOAT_TYPE:
		{
			float floatVal;

			if (sscanf(textView->Text(), "%f", &floatVal) == 1) {
				fValueIsDefined = true;
				fValue.floatt = floatVal;
				size = fModel->WriteAttr(columnName, type, 0, &floatVal,
					sizeof(float));
			} else {
				// If the value was already defined, it's on disk.
				// Otherwise not.
				return fValueIsDefined;
			}
			break;
		}

		case B_DOUBLE_TYPE:
		{
			double doubleVal;

			if (sscanf(textView->Text(), "%lf", &doubleVal) == 1) {
				fValueIsDefined = true;
				fValue.doublet = doubleVal;
				size = fModel->WriteAttr(columnName, type, 0, &doubleVal,
					sizeof(double));
			} else {
				// If the value was already defined, it's on disk.
				// Otherwise not.
				return fValueIsDefined;
			}
			break;
		}

		case B_TIME_TYPE:
		case B_OFF_T_TYPE:
		case B_UINT64_TYPE:
		case B_UINT32_TYPE:
		case B_UINT16_TYPE:
		case B_UINT8_TYPE:
		case B_INT64_TYPE:
		case B_INT32_TYPE:
		case B_INT16_TYPE:
		case B_INT8_TYPE:
		{
			GenericValueStruct tmp;
			size_t scalarSize = 0;

			switch (type) {
				case B_TIME_TYPE:
					tmp.time_tt = parsedate(textView->Text(), time(0));
					scalarSize = sizeof(time_t);
					break;

				// do some size independent conversion on builtin types
				case B_OFF_T_TYPE:
					tmp.off_tt = StringToScalar(textView->Text());
					scalarSize = sizeof(off_t);
					break;

				case B_UINT64_TYPE:
				case B_INT64_TYPE:
					tmp.int64t = StringToScalar(textView->Text());
					scalarSize = sizeof(int64);
					break;

				case B_UINT32_TYPE:
				case B_INT32_TYPE:
					tmp.int32t = (int32)StringToScalar(textView->Text());
					scalarSize = sizeof(int32);
					break;

				case B_UINT16_TYPE:
				case B_INT16_TYPE:
					tmp.int16t = (int16)StringToScalar(textView->Text());
					scalarSize = sizeof(int16);
					break;

				case B_UINT8_TYPE:
				case B_INT8_TYPE:
					tmp.int8t = (int8)StringToScalar(textView->Text());
					scalarSize = sizeof(int8);
					break;

				default:
					TRESPASS();
			}

			size = fModel->WriteAttr(columnName, type, 0, &tmp, scalarSize);
			break;
		}
	}

	if (size < 0) {
		BAlert* alert = new BAlert("",
			B_TRANSLATE("There was an error writing the attribute."),
			B_TRANSLATE("Cancel"),
			0, 0, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
		alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
		alert->Go();

		fValueIsDefined = false;
		return false;
	}

	fValueIsDefined = true;
	return true;
}


// #pragma mark - DurationAttributeText (display as: duration)


DurationAttributeText::DurationAttributeText(const Model* model,
	const BColumn* column)
	:
	GenericAttributeText(model, column)
{
}


// TODO: support editing!


void
DurationAttributeText::FitValue(BString* outString, const BPoseView* view)
{
	if (fValueDirty)
		ReadValue(&fFullValueText);

	fOldWidth = fColumn->Width();
	fDirty = false;

	if (!fValueIsDefined) {
		*outString = "-";
		fTruncatedWidth = TruncString(outString, fFullValueText.String(),
			fFullValueText.Length(), view, fOldWidth);
		return;
	}

	int64 time = 0;

	switch (fColumn->AttrType()) {
		case B_TIME_TYPE:
			time = fValue.time_tt * 1000000LL;
			break;

		case B_INT8_TYPE:
			time = fValue.int8t * 1000000LL;
			break;

		case B_INT16_TYPE:
			time = fValue.int16t * 1000000LL;
			break;

		case B_INT32_TYPE:
			time = fValue.int32t * 1000000LL;
			break;

		case B_INT64_TYPE:
			time = fValue.int64t;
			break;
	}

	// TODO: ignores micro seconds for now
	int32 seconds = time / 1000000LL;

	bool negative = seconds < 0;
	if (negative)
		seconds = -seconds;

	int32 hours = seconds / 3600;
	seconds -= hours * 3600;
	int32 minutes = seconds / 60;
	seconds = seconds % 60;

	char buffer[256];
	if (hours > 0) {
		snprintf(buffer, sizeof(buffer), "%s%" B_PRId32 ":%02" B_PRId32 ":%02"
			B_PRId32, negative ? "-" : "", hours, minutes, seconds);
	} else {
		snprintf(buffer, sizeof(buffer), "%s%" B_PRId32 ":%02" B_PRId32,
			negative ? "-" : "", minutes, seconds);
	}

	fFullValueText = buffer;

	fTruncatedWidth = TruncString(outString, fFullValueText.String(),
		fFullValueText.Length(), view, fOldWidth);
}


// #pragma mark - CheckboxAttributeText (display as: checkbox)


CheckboxAttributeText::CheckboxAttributeText(const Model* model,
	const BColumn* column)
	:
	GenericAttributeText(model, column),
	fOnChar("✖"),
	fOffChar("-")
{
	// TODO: better have common data in the column object!
	if (const char* separator = strchr(column->DisplayAs(), ':')) {
		BString chars(separator + 1);
		int32 length;
		const char* c = chars.CharAt(0, &length);
		fOnChar.SetTo(c, length);
		if (c[length]) {
			c = chars.CharAt(1, &length);
			fOffChar.SetTo(c, length);
		}
	}
}


void
CheckboxAttributeText::SetupEditing(BTextView* view)
{
	// TODO: support editing for real!
	BString outString;
	GenericAttributeText::FitValue(&outString, NULL);
	GenericAttributeText::SetupEditing(view);
}


void
CheckboxAttributeText::FitValue(BString* outString, const BPoseView* view)
{
	if (fValueDirty)
		ReadValue(&fFullValueText);

	fOldWidth = fColumn->Width();
	fDirty = false;

	if (!fValueIsDefined) {
		*outString = fOffChar;
		fTruncatedWidth = TruncString(outString, fFullValueText.String(),
			fFullValueText.Length(), view, fOldWidth);
		return;
	}

	bool checked = false;

	switch (fColumn->AttrType()) {
		case B_BOOL_TYPE:
			checked = fValue.boolt;
			break;

		case B_INT8_TYPE:
		case B_UINT8_TYPE:
			checked = fValue.int8t != 0;
			break;

		case B_INT16_TYPE:
		case B_UINT16_TYPE:
			checked = fValue.int16t != 0;
			break;

		case B_INT32_TYPE:
		case B_UINT32_TYPE:
			checked = fValue.int32t != 0;
			break;
	}

	fFullValueText = checked ? fOnChar : fOffChar;

	fTruncatedWidth = TruncString(outString, fFullValueText.String(),
		fFullValueText.Length(), view, fOldWidth);
}


// #pragma mark - RatingAttributeText (display as: rating)


RatingAttributeText::RatingAttributeText(const Model* model,
	const BColumn* column)
	:
	GenericAttributeText(model, column),
	fCount(5),
	fMax(10)
{
	// TODO: support different star counts/max via specifier
}


void
RatingAttributeText::SetupEditing(BTextView* view)
{
	// TODO: support editing for real!
	BString outString;
	GenericAttributeText::FitValue(&outString, NULL);
	GenericAttributeText::SetupEditing(view);
}


void
RatingAttributeText::FitValue(BString* ratingString, const BPoseView* view)
{
	if (fValueDirty)
		ReadValue(&fFullValueText);

	fOldWidth = fColumn->Width();
	fDirty = false;

	int64 rating;
	if (fValueIsDefined) {
		switch (fColumn->AttrType()) {
			case B_INT8_TYPE:
				rating = fValue.int8t;
				break;

			case B_INT16_TYPE:
				rating = fValue.int16t;
				break;

			case B_INT32_TYPE:
				rating = fValue.int32t;
				break;

			default:
				rating = 0;
				break;
		}
	} else
		rating = 0;

	if (rating > fMax)
		rating = fMax;

	if (rating < 0)
		rating = 0;

	int32 steps = fMax / fCount;
	fFullValueText = "";

	for (int32 i = 0; i < fCount; i++) {
		int64 n = i * steps;
		if (rating > n + steps / 2)
			fFullValueText += "★";
		else if (rating > n)
			fFullValueText += "⯪";
		else
			fFullValueText += "☆";
	}

	fTruncatedWidth = TruncString(ratingString, fFullValueText.String(),
		fFullValueText.Length(), view, fOldWidth);
}


// #pragma mark - OpenWithRelationAttributeText


OpenWithRelationAttributeText::OpenWithRelationAttributeText(const Model* model,
	const BColumn* column, const BPoseView* view)
	:
	ScalarAttributeText(model, column),
	fPoseView(view)
{
}


int64
OpenWithRelationAttributeText::ReadValue()
{
	fValueDirty = false;

	const OpenWithPoseView* view
		= dynamic_cast<const OpenWithPoseView*>(fPoseView);
	if (view != NULL) {
		fValue = view->OpenWithRelation(fModel);
		fValueIsDefined = true;
	}

	return fValue;
}


float
OpenWithRelationAttributeText::PreferredWidth(const BPoseView* pose) const
{
	BString widthString;
	TruncString(&widthString, fRelationText.String(), fRelationText.Length(),
		pose, 500, B_TRUNCATE_END);
	return pose->StringWidth(widthString.String());
}


void
OpenWithRelationAttributeText::FitValue(BString* outString,
	const BPoseView* view)
{
	if (fValueDirty)
		ReadValue();

	ASSERT(view == fPoseView);
	const OpenWithPoseView* launchWithView
		= dynamic_cast<const OpenWithPoseView*>(view);
	if (launchWithView != NULL)
		launchWithView->OpenWithRelationDescription(fModel, &fRelationText);

	fOldWidth = fColumn->Width();
	fTruncatedWidth = TruncString(outString, fRelationText.String(),
		fRelationText.Length(), view, fOldWidth, B_TRUNCATE_END);
	fDirty = false;
}


// #pragma mark - VersionAttributeText


VersionAttributeText::VersionAttributeText(const Model* model,
	const BColumn* column, bool app)
	:
	StringAttributeText(model, column),
	fAppVersion(app)
{
}


void
VersionAttributeText::ReadValue(BString* outString)
{
	fValueDirty = false;

	BModelOpener opener(fModel);
	BFile* file = dynamic_cast<BFile*>(fModel->Node());
	if (file != NULL) {
		BAppFileInfo info(file);
		version_info version;
		if (info.InitCheck() == B_OK
			&& info.GetVersionInfo(&version, fAppVersion
				? B_APP_VERSION_KIND : B_SYSTEM_VERSION_KIND) == B_OK) {
			*outString = version.short_info;
			fValueIsDefined = true;
			return;
		}
	}

	*outString = "-";
	fValueIsDefined = false;
}
