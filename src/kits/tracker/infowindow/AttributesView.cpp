/*
 * Copyright (C) 2019-2020 Adrien Destugues <pulkomandy@pulkomandy.tk>
 *
 * Distributed under terms of the MIT license.
 */

#include "AttributesView.h"

#include <Catalog.h>
#include <ScrollBar.h>
#include <algorithm>
#include <math.h>
#include <ColumnListView.h>
#include <ColumnTypes.h>
#include <DateTimeFormat.h>
#include <FormattingConventions.h>
#include <fs_attr.h>
#include <fs_index.h>
#include <Node.h>
#include <StringFormat.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "AttributesView"

int kValueColumn = 1;
int kTypeColumn = 2;


namespace {

/**
 * The list of the attributes: its columns share the width of the list as they did before it was resized. The user can still drag a column to another width (the
 * new proportions are kept), and a window that is made larger or smaller spreads or squeezes all of them, so that nothing is cut off at the right (the list has no
 * horizontal scroll bar) and no room stays unused.
 */
class AttributesList : public BColumnListView {
public:
	AttributesList(const char* name)
		:
		BColumnListView(name, 0, B_PLAIN_BORDER, false)
	{
	}

	virtual void FrameResized(float width, float height)
	{
		BColumnListView::FrameResized(width, height);
		_SpreadColumns();
	}

private:
	void _SpreadColumns()
	{
		// the room of the columns: the list without its border and the vertical scroll bar (which is there when there are more rows than fit)
		const float room = Bounds().Width() - 2 - B_V_SCROLL_BAR_WIDTH - 1;
		const int32 count = CountColumns();
		if (count == 0 || room < count * 8)
			return;

		float current = 0;
		for (int32 i = 0; i < count; i++)
			current += ColumnAt(i)->Width();
		if (current <= 0 || fabs(room - current) < 1)
			return;

		// scale every column by the same factor; a column that reaches its limit leaves the rest to the others
		float left = room;
		float scalable = current;
		for (int32 i = 0; i < count; i++) {
			BColumn* column = ColumnAt(i);
			const float width = column->Width();
			float wanted = width * left / scalable;
			wanted = std::max(column->MinWidth(), std::min(column->MaxWidth(), wanted));
			column->SetWidth(wanted);
			left -= wanted;
			scalable -= width;
			if (scalable <= 0)
				break;
		}

		// (a column that changes its width does not redraw the parts of the list that it did not know to be affected: the title and the rows are drawn again)
		_InvalidateAll(this);
	}

	static void _InvalidateAll(BView* view)
	{
		view->Invalidate();
		for (int32 i = 0; i < view->CountChildren(); i++)
			_InvalidateAll(view->ChildAt(i));
	}
};


/** the name of an attribute, and whether the volume of the file has an index for it (the attribute can be searched for: shown in bold, as in FileTypes) */
class AttributeNameField : public BStringField {
public:
	AttributeNameField(const char* name, bool indexed)
		:
		BStringField(name),
		fIndexed(indexed)
	{
	}

	bool Indexed() const { return fIndexed; }

private:
	bool fIndexed;
};


class AttributeNameColumn : public BStringColumn {
public:
	AttributeNameColumn(const char* title, float width, float minWidth, float maxWidth)
		:
		BStringColumn(title, width, minWidth, maxWidth, 0)
	{
	}

	virtual void DrawField(BField* field, BRect rect, BView* parent)
	{
		AttributeNameField* name = dynamic_cast<AttributeNameField*>(field);
		if (name == NULL || !name->Indexed()) {
			BStringColumn::DrawField(field, rect, parent);
			return;
		}
		// (the name is shortened to the width in the bold font, as it is drawn)
		BFont font;
		parent->GetFont(&font);
		BFont bold(font);
		bold.SetFace(B_BOLD_FACE);
		parent->SetFont(&bold, B_FONT_FACE);
		BStringColumn::DrawField(field, rect, parent);
		parent->SetFont(&font, B_FONT_FACE);
	}
};

}	// namespace


AttributesView::AttributesView(Model* model)
	:
	BGroupView(B_VERTICAL, 0),
	fListView(new AttributesList("attrs"))
{
	SetName(B_TRANSLATE("Attributes"));
	AddChild(fListView);
	GroupLayout()->SetInsets(-1, -1, -1, -1);

	// every column can be resized by the user: the width that fits the usual content is only where it starts, the limits are generous
	// (a long value, a long name such as "SEN:REL:x-vnd.sen-labs.relation.source-institution")
	float em = StringWidth("W");
	float nameWidth = StringWidth("SYS:PACKAGE_FILE") + 16;
	float nameMaxWidth = em * 80;
	float typeMaxWidth = em * 64;
	float typeWidth = StringWidth(B_TRANSLATE("64-bit unsigned integer")) + 16;
	float valueMaxWidth = em * 256;
	float valueWidth = StringWidth("(94.00, 95.00) (1920, 1080)") + 16;
	BStringColumn* nameColumn = new AttributeNameColumn(B_TRANSLATE("Name"),
		nameWidth, em * 4, nameMaxWidth);
	BStringColumn* typeColumn = new BStringColumn(B_TRANSLATE("Type"),
		typeWidth, em * 4, typeMaxWidth, 0);
	BStringColumn* valueColumn = new BStringColumn(B_TRANSLATE("Value"),
		valueWidth, em * 4, valueMaxWidth, 0);

	fListView->AddColumn(nameColumn, 0);
	fListView->AddColumn(valueColumn, 1);
	fListView->AddColumn(typeColumn, 2);

	// (the window is not made wider than it needs to be by this tab: the columns scroll)
	SetExplicitMinSize(BSize(em * 24, B_SIZE_UNSET));

	BNode* node = model->Node();

	node->RewindAttrs();
	char name[B_ATTR_NAME_LENGTH];

	// Initialize formatters only once for all attributes
	BDateTimeFormat dateTimeFormatter;
	BStringFormat multiValueFormat(B_TRANSLATE(
		"{0, plural, other{<# values>}}"));

	while (node->GetNextAttrName(name) == B_OK) {
		// Skip well-known attributes already shown elsewhere in the window
		if (strcmp(name, "BEOS:TYPE") == 0)
			continue;

		attr_info info;
		node->GetAttrInfo(name, &info);
		BRow* row = new BRow;
		index_info indexInfo;
		const bool indexed = model->NodeRef() != NULL
			&& fs_stat_index(model->NodeRef()->device, name, &indexInfo) == 0;
		row->SetField(new AttributeNameField(name, indexed), 0);

		BString representation;
		switch(info.type) {
			case B_STRING_TYPE:
			case B_MIME_STRING_TYPE:
			case 'MSIG':
			case 'MSDC':
			case 'MPTH':
			{
				// Use a small buffer, long strings will be truncated
				char buffer[64];
				ssize_t size = node->ReadAttr(name, info.type, 0, buffer,
					sizeof(buffer));
				if (size > 0)
					representation.SetTo(buffer, size);
				break;
			}
			case B_BOOL_TYPE:
			{
				if (info.size == sizeof(bool)) {
					bool value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					representation = value ? B_TRANSLATE("yes")
						: B_TRANSLATE("no");
				} else {
					multiValueFormat.Format(representation,
						info.size / sizeof(bool));
				}
				break;
			}
			case B_INT16_TYPE:
			{
				if (info.size == sizeof(int16)) {
					int16 value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					representation.SetToFormat("%" B_PRId16, value);
				} else {
					multiValueFormat.Format(representation,
						info.size / sizeof(int16));
				}
				break;
			}
			case B_INT32_TYPE:
			{
				if (info.size == sizeof(int32)) {
					int32 value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					representation.SetToFormat("%" B_PRId32, value);
				} else {
					multiValueFormat.Format(representation,
						info.size / sizeof(int32));
				}
				break;
			}
			case B_INT64_TYPE:
			{
				if (info.size == sizeof(int64)) {
					int64 value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					representation.SetToFormat("%" B_PRId64, value);
				} else {
					multiValueFormat.Format(representation,
						info.size / sizeof(int64));
				}
				break;
			}
			case B_INT8_TYPE:
			{
				if (info.size == sizeof(int8)) {
					int8 value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					representation.SetToFormat("%" B_PRId8, value);
				} else {
					multiValueFormat.Format(representation,
						info.size / sizeof(int8));
				}
				break;
			}
			case B_RECT_TYPE:
			{
				if (info.size == sizeof(BRect)) {
					BRect value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					representation.SetToFormat("(%g,%g) (%g,%g)", value.left,
						value.top, value.right, value.bottom);
				} else {
					BStringFormat multiRectFormat(B_TRANSLATE(
						"{0, plural, other{<# rectangles>}}"));
					multiRectFormat.Format(representation,
						info.size / sizeof(BRect));
				}
				break;
			}
			case B_DOUBLE_TYPE:
			{
				if (info.size == sizeof(double)) {
					double value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					representation.SetToFormat("%f", value);
				} else {
					multiValueFormat.Format(representation,
						info.size / sizeof(double));
				}
				break;
			}
			case B_FLOAT_TYPE:
			{
				if (info.size == sizeof(float)) {
					float value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					representation.SetToFormat("%f", value);
				} else {
					multiValueFormat.Format(representation,
						info.size / sizeof(float));
				}
				break;
			}
			case B_TIME_TYPE:
			{
				// Try to handle attributes written on both 32 and 64bit systems
				if (info.size == sizeof(int32)) {
					int32 value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					dateTimeFormatter.Format(representation, value,
						B_SHORT_DATE_FORMAT, B_SHORT_TIME_FORMAT);
				} else if (info.size == sizeof(int64)) {
					int64 value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					dateTimeFormatter.Format(representation, value,
						B_SHORT_DATE_FORMAT, B_SHORT_TIME_FORMAT);
				} else {
					BStringFormat multiDateFormat(B_TRANSLATE(
						"{0, plural, other{<# dates>}}"));
					multiDateFormat.Format(representation,
						info.size / sizeof(time_t));
				}
				break;
			}
			case B_UINT16_TYPE:
			{
				if (info.size == sizeof(uint16)) {
					uint16 value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					representation.SetToFormat("%" B_PRIu16, value);
				} else {
					multiValueFormat.Format(representation,
						info.size / sizeof(uint16));
				}
				break;
			}
			case B_UINT32_TYPE:
			{
				if (info.size == sizeof(uint32)) {
					uint32 value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					representation.SetToFormat("%" B_PRIu32, value);
				} else {
					multiValueFormat.Format(representation,
						info.size / sizeof(uint32));
				}
				break;
			}
			case B_UINT64_TYPE:
			{
				if (info.size == sizeof(uint64)) {
					uint64 value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					representation.SetToFormat("%" B_PRIu64, value);
				} else {
					multiValueFormat.Format(representation,
						info.size / sizeof(uint64));
				}
				break;
			}
			case B_UINT8_TYPE:
			{
				if (info.size == sizeof(uint8)) {
					uint8 value;
					node->ReadAttr(name, info.type, 0, &value, sizeof(value));
					representation.SetToFormat("%" B_PRIu8, value);
				} else {
					multiValueFormat.Format(representation,
						info.size / sizeof(uint8));
				}
				break;
			}
			default:
			{
				BStringFormat sizeFormat(B_TRANSLATE(
					"{0, plural, one{<# data byte>} other{<# bytes of data>}}"));
				sizeFormat.Format(representation, info.size);
				break;
			}
		}
		row->SetField(new BStringField(representation), kValueColumn);

		switch(info.type) {
			case B_AFFINE_TRANSFORM_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Affine transform")),
					kTypeColumn);
				break;
			case B_ALIGNMENT_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Alignment")),
					kTypeColumn);
				break;
			case B_ANY_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Any")),
					kTypeColumn);
				break;
			case B_ATOM_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Atom")),
					kTypeColumn);
				break;
			case B_ATOMREF_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Atom reference")),
					kTypeColumn);
				break;
			case B_BOOL_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Boolean")),
					kTypeColumn);
				break;
			case B_CHAR_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Character")),
					kTypeColumn);
				break;
			case B_COLOR_8_BIT_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"Palette-indexed picture")), kTypeColumn);
				break;
			case B_DOUBLE_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"Double-precision floating point number")), kTypeColumn);
				break;
			case B_FLOAT_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"Floating point number")), kTypeColumn);
				break;
			case B_GRAYSCALE_8_BIT_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"Grayscale picture")), kTypeColumn);
				break;
			case B_INT16_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("16-bit integer")),
					kTypeColumn);
				break;
			case B_INT32_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("32-bit integer")),
					kTypeColumn);
				break;
			case B_INT64_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("64-bit integer")),
					kTypeColumn);
				break;
			case B_INT8_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("8-bit integer")),
					kTypeColumn);
				break;
			case B_LARGE_ICON_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Bitmap icon")),
					kTypeColumn);
				break;
			case B_MEDIA_PARAMETER_GROUP_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"Media parameter group")), kTypeColumn);
				break;
			case B_MEDIA_PARAMETER_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Media parameter")),
					kTypeColumn);
				break;
			case B_MEDIA_PARAMETER_WEB_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"Media parameter web")), kTypeColumn);
				break;
			case B_MESSAGE_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Message")),
					kTypeColumn);
				break;
			case B_MESSENGER_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Messenger")),
					kTypeColumn);
				break;
			case B_MIME_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("MIME Type")),
					kTypeColumn);
				break;
			case B_MINI_ICON_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"Small bitmap icon")), kTypeColumn);
				break;
			case B_MONOCHROME_1_BIT_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"Monochrome picture")), kTypeColumn);
				break;
			case B_OBJECT_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Object")),
					kTypeColumn);
				break;
			case B_OFF_T_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("File offset")),
					kTypeColumn);
				break;
			case B_PATTERN_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Drawing pattern")),
					kTypeColumn);
				break;
			case B_POINTER_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Memory pointer")),
					kTypeColumn);
				break;
			case B_POINT_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Point")),
					kTypeColumn);
				break;
			case B_PROPERTY_INFO_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Property info")),
					kTypeColumn);
				break;
			case B_RAW_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Raw data")),
					kTypeColumn);
				break;
			case B_RECT_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Rectangle")),
					kTypeColumn);
				break;
			case B_REF_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Entry ref")),
					kTypeColumn);
				break;
			case B_NODE_REF_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Node ref")),
					kTypeColumn);
				break;
			case B_RGB_32_BIT_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"True-color picture")), kTypeColumn);
				break;
			case B_RGB_COLOR_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Color")),
					kTypeColumn);
				break;
			case B_SIZE_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Geometric size")),
					kTypeColumn);
				break;
			case B_SIZE_T_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Memory size")),
					kTypeColumn);
				break;
			case B_SSIZE_T_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"Signed memory size")), kTypeColumn);
				break;
			case B_STRING_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Plain text")),
					kTypeColumn);
				break;
			case B_STRING_LIST_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Text list")),
					kTypeColumn);
				break;
			case B_TIME_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Time")),
					kTypeColumn);
				break;
			case B_UINT16_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"16-bit unsigned integer")), kTypeColumn);
				break;
			case B_UINT32_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"32-bit unsigned integer")), kTypeColumn);
				break;
			case B_UINT64_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"64-bit unsigned integer")), kTypeColumn);
				break;
			case B_UINT8_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"8-bit unsigned integer")), kTypeColumn);
				break;
			case B_VECTOR_ICON_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Icon")),
					kTypeColumn);
				break;
			case B_XATTR_TYPE:
				row->SetField(new BStringField(B_TRANSLATE(
					"Extended attribute")), kTypeColumn);
				break;
			case B_NETWORK_ADDRESS_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("Network address")),
					kTypeColumn);
				break;
			case B_MIME_STRING_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("MIME String")),
					kTypeColumn);
				break;
			case 'MSIG':
				row->SetField(new BStringField(B_TRANSLATE("MIME Signature")),
					kTypeColumn);
				break;
			case 'MSDC':
				row->SetField(new BStringField(B_TRANSLATE("MIME Description")),
					kTypeColumn);
				break;
			case 'MPTH':
				row->SetField(new BStringField(B_TRANSLATE("MIME Path")),
					kTypeColumn);
				break;
			case B_ASCII_TYPE:
				row->SetField(new BStringField(B_TRANSLATE("ASCII Text")),
					kTypeColumn);
				break;
			default:
				row->SetField(new BStringField(B_TRANSLATE("(unknown)")),
					kTypeColumn);
				break;
		}
		fListView->AddRow(row);
	}

	// the columns start as wide as what they show (a long value or name within limits: the rest is cut, the column can be dragged wider), and the list
	// asks for that width: the window opens wide enough to read the attributes
	BFont plain;
	fListView->GetFont(&plain);
	BFont bold(plain);
	bold.SetFace(B_BOLD_FACE);
	const float padding = em * 2;
	float widest[3];
	BStringColumn* columns[3] = { nameColumn, valueColumn, typeColumn };
	for (int32 column = 0; column < 3; column++) {
		BString title;
		columns[column]->Title(&title);
		widest[column] = plain.StringWidth(title.String()) + padding;
	}
	const float limit[3] = { em * 18, em * 28, em * 12 };
	const int32 rows = fListView->CountRows(NULL);
	for (int32 i = 0; i < rows; i++) {
		BRow* row = fListView->RowAt(i, NULL);
		for (int32 column = 0; column < 3; column++) {
			BStringField* field = row != NULL ? dynamic_cast<BStringField*>(row->GetField(column)) : NULL;
			if (field == NULL)
				continue;
			AttributeNameField* attributeName = dynamic_cast<AttributeNameField*>(field);
			const BFont& font = attributeName != NULL && attributeName->Indexed() ? bold : plain;
			widest[column] = std::max(widest[column], font.StringWidth(field->String()) + padding);
		}
	}
	nameColumn->SetWidth(std::min(widest[0], limit[0]));
	valueColumn->SetWidth(std::min(widest[1], limit[1]));
	typeColumn->SetWidth(std::min(widest[2], limit[2]));
	const float width = nameColumn->Width() + valueColumn->Width() + typeColumn->Width() + B_V_SCROLL_BAR_WIDTH + 3;

	// the window is not made taller than the rows need (more room would stay empty): the title of the columns, the rows and the border. (The list draws a row as high as
	// BRow::Height() and a line, its title as the font size times 1.4: ColumnListView.cpp)
	const float lineHeight = std::max(16.0f, ceilf(plain.Size() * 1.4f));
	BRow* first = fListView->RowAt(0, NULL);
	const float rowPitch = (first != NULL ? first->Height() : lineHeight) + 1;
	const float height = rowPitch * std::max<int32>(rows, 1) + lineHeight + 1 + 4;
	SetExplicitPreferredSize(BSize(width, height));
	SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, height));
}
