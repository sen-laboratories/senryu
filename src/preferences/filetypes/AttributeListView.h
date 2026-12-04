/*
 * Copyright 2006-2007, Axel Dörfler, axeld@pinc-software.de. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef ATTRIBUTE_LIST_VIEW_H
#define ATTRIBUTE_LIST_VIEW_H


#include <ListView.h>
#include <Mime.h>
#include <String.h>


// SEN: the field of the attribute info that says that an attribute is indexed (not in the "attr:" namespace of Haiku)
#define kSenSearchable "SEN:searchable"
// SEN: the value of the attribute is a list in one string ("Andy Hunt,Dave Thomas"): a program that knows it shows the values one by one. The separator is
// one character (empty if the attribute is no list), it is "," unless the schema says otherwise (the groups of a person in People use it)
#define kSenIsList "SEN:is_list"
#define kSenListSeparator "SEN:list_separator"
// SEN: what the attribute is, in a sentence for the user (the description of its slot in the ontology): programs show it as the help of a field
#define kSenDescription "SEN:description"

// SEN: a separator is one character that has no other meaning in a list: not a quote, a backslash, or the end of a line (sento's SenList.h has the same rule)
inline bool
is_valid_list_separator(char separator)
{
	return separator != '\0' && separator != '"' && separator != '\'' && separator != '\\'
		&& separator != '\n' && separator != '\r';
}


class AttributeItem : public BStringItem {
	public:
		AttributeItem(const char* name, const char* publicName, type_code type,
			const char* displayAs, int32 alignment, int32 width, bool visible,
			bool editable, bool searchable = false, bool isList = false,
			char listSeparator = ',', const char* description = NULL);
		AttributeItem();
		AttributeItem(const AttributeItem& other);
		virtual ~AttributeItem();

		virtual void DrawItem(BView* owner, BRect itemRect,
			bool drawEverything = false);

		const char* Name() const { return fName.String(); }
		const char* PublicName() const { return Text(); }

		type_code Type() const { return fType; }
		const char* DisplayAs() const { return fDisplayAs.String(); }
		int32 Alignment() const { return fAlignment; }
		int32 Width() const { return fWidth; }
		bool Visible() const { return fVisible; }
		bool Editable() const { return fEditable; }
		// SEN: the attribute is indexed, so that it can be queried (SEN:searchable)
		bool Searchable() const { return fSearchable; }
		// SEN: the value is a list in one string (SEN:is_list), its values are separated by ListSeparator() (SEN:list_separator)
		bool IsList() const { return fIsList; }
		char ListSeparator() const { return fListSeparator; }
		// SEN: what the attribute is (SEN:description), empty if nothing is said
		const char* Description() const { return fDescription.String(); }

		AttributeItem& operator=(const AttributeItem& other);

		bool operator==(const AttributeItem& other) const;
		bool operator!=(const AttributeItem& other) const;

	private:
		BString		fName;
		type_code	fType;
		BString		fDisplayAs;
		int32		fAlignment;
		int32		fWidth;
		bool		fVisible;
		bool		fEditable;
		bool		fSearchable;
		bool		fIsList;
		char		fListSeparator;
		BString		fDescription;
};

class AttributeListView : public BListView {
	public:
		AttributeListView(const char* name);
		virtual ~AttributeListView();

		void SetTo(BMimeType* type);

		virtual void Draw(BRect updateRect);
		// SEN: the description of the attribute under the mouse is the tooltip
		virtual void MouseMoved(BPoint where, uint32 transit,
			const BMessage* dragMessage);

	private:
		void _DeleteItems();

		int32		fToolTipIndex;
};

struct type_map {
	const char*	name;
	type_code	type;
};

extern const struct type_map kTypeMap[];

struct display_as_map {
	const char* name;
	const char* identifier;
	type_code	supported[8];
};

extern const struct display_as_map kDisplayAsMap[];

AttributeItem* create_attribute_item(BMessage& attributes, int32 index);

#endif	// ATTRIBUTE_LIST_VIEW_H
