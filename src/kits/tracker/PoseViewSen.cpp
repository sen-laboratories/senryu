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

/**
 PoseView SEN integration.
*/

#include "Commands.h"
#define DEBUG 1

#include "Attributes.h"
#include "FSUtils.h"
#include "Utilities.h"
#include <Alert.h>
#include <Catalog.h>
#include <Directory.h>
#include <File.h>
#include <Entry.h>
#include <MimeType.h>
#include <Path.h>
#include <FindDirectory.h>
#include <NodeInfo.h>
#include <PopUpMenu.h>
#include <Notification.h>
#include <Query.h>
#include <Roster.h>
#include <VolumeRoster.h>

#include <stdlib.h>
#include <string.h>

#include "IconMenuItem.h"
#include "OpenRelationsRequest.h"
#include "CountView.h"
#include "PoseView.h"
#include "RelationContext.h"
#include "RelationFolders.h"
#include "RelationLabelWindow.h"
#include "TrackerSenRelations.h"
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include <sen/SenAccess.h>
#include <sen/SenContexts.h>
#include <sen/Sen.h>
#include <sen/SenLibrary.h>
#include <sen/SenLookup.h>
#include <sen/Sensei.h>

#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "PoseView"


/** the folder of the ontologies in the settings of SEN: a file for each ontology, of the type that has the attributes of an ontology */
static bool
IsOntologiesFolder(const Model* model)
{
	BPath expected, folder;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &expected) != B_OK || expected.Append("sen") != B_OK
			|| expected.Append(sen::config::kOntologiesDir) != B_OK)
		return false;
	return folder.SetTo(model->EntryRef()) == B_OK && strcmp(folder.Path(), expected.Path()) == 0;
}


/** whether the type declares the attribute, and what it says that the attribute is (may be nothing) */
static bool
Declares(const char* type, const char* attribute, BString* description)
{
	BMessage info;
	const char* name;
	if (BMimeType(type).GetAttrInfo(&info) != B_OK)
		return false;
	for (int32 index = 0; info.FindString("attr:name", index, &name) == B_OK; index++) {
		if (strcmp(name, attribute) == 0) {
			*description = info.GetString(sen::attr::kAttrInfoDescription, index, "");
			return true;
		}
	}
	return false;
}


/** a tool tip does not wrap its text: broken at the spaces */
static BString
WrapForToolTip(const BString& text)
{
	const int32 kLineLength = 60;
	BString wrapped(text);
	int32 lineStart = 0, space = -1;
	for (int32 i = 0; i < wrapped.Length(); i++) {
		if (wrapped[i] == '\n') {
			lineStart = i + 1;
			space = -1;
		} else if (wrapped[i] == ' ')
			space = i;
		if (i - lineStart >= kLineLength && space > lineStart) {
			wrapped.SetByteAt(space, '\n');
			lineStart = space + 1;
			space = -1;
		}
	}
	return wrapped;
}


BString
BPoseView::ColumnDescription(const BColumn* column) const
{
	// (name, size, dates... are no attributes of a type)
	if (column == NULL || column->StatField())
		return BString();

	// the types of the files that are shown (also what they are by their meaning, META:TYPE) say what the column means here. Of many files the
	// first ones are enough to know the types.
	const int32 kFilesLookedAt = 100;
	std::set<std::string> types;
	for (int32 i = 0; i < std::min(fPoseList->CountItems(), kFilesLookedAt); i++) {
		Model* model = fPoseList->ItemAt(i)->TargetModel();
		types.insert(model->MimeType());
		BString semanticType;
		BNode node(model->EntryRef());
		if (node.ReadAttrString(sen::attr::kType, &semanticType) == B_OK && !semanticType.IsEmpty())
			types.insert(semanticType.String());
	}

	BString description, said;
	bool declared = false;
	for (const std::string& type : types) {
		if (Declares(type.c_str(), column->AttrName(), &said)) {
			declared = true;
			if (!said.IsEmpty())
				return WrapForToolTip(said);
		}
	}

	// no file shown declares it (an empty folder): only what every type that declares it agrees on. The same name means the title of an event
	// in one type and that of a paper in another.
	BMessage installed;
	if (!declared && BMimeType::GetInstalledTypes(&installed) == B_OK) {
		const char* type;
		for (int32 i = 0; installed.FindString("types", i, &type) == B_OK; i++) {
			if (!Declares(type, column->AttrName(), &said))
				continue;
			if (said.IsEmpty() || (!description.IsEmpty() && description != said))
				return BString();
			description = said;
		}
	}

	return WrapForToolTip(description);
}


/** the columns for the attributes of an attribute info that are meant to be displayed (and not there yet) */
void
BPoseView::AddColumnsOfAttributeInfo(const BMessage& info, bool withoutTitle)
{
	const char* publicName;
	for (int32 index = 0; info.FindString("attr:public_name", index, &publicName) == B_OK; index++) {
		int32 type, align, width;
		bool editable;
		const char* attrName;
		if (!info.FindBool("attr:viewable", index)
				|| info.FindString("attr:name", index, &attrName) != B_OK
				|| info.FindInt32("attr:type", index, &type) != B_OK
				|| info.FindBool("attr:editable", index, &editable) != B_OK
				|| info.FindInt32("attr:width", index, &width) != B_OK
				|| info.FindInt32("attr:alignment", index, &align) != B_OK
				|| ColumnFor(AttrHashString(attrName, (uint32)type)) != NULL)
			continue;
		// (a file that is named after what it is: the name says the title already)
		if (withoutTitle && (strcmp(attrName, "dc:title") == 0 || strcmp(attrName, "foaf:name") == 0 || strcmp(attrName, "META:name") == 0))
			continue;

		const char* displayAs = NULL;
		info.FindString("attr:display_as", index, &displayAs);
		AddColumn(new BColumn(publicName, width, (alignment)align, attrName, type, displayAs, false, editable));
	}
}


/** whether the folder is one of a Library (the folder of the references, of the publications...) of any context */
static bool
IsFolderOfALibrary(const entry_ref& folder)
{
	BEntry entry(&folder), parent;
	node_ref parentNode;
	if (entry.GetParent(&parent) != B_OK || parent.GetNodeRef(&parentNode) != B_OK)
		return false;
	std::vector<std::string> names;
	std::string current;
	sen::contexts::List(&names, &current);
	for (const std::string& name : names) {
		BString path;
		if (sen::library::PathFor(NULL, &path, name.c_str()) != B_OK)
			continue;
		BDirectory library(path.String());
		node_ref libraryNode;
		if (library.InitCheck() == B_OK && library.GetNodeRef(&libraryNode) == B_OK && libraryNode == parentNode)
			return true;
	}
	return false;
}


/** Whether the folder holds the classifications of one type, and which: the contexts themselves (sen/contexts), or those in a context (contexts/<name>/classifications/<type>: the
 *  Labels, the Collections). */
static bool
IsClassificationFolder(const entry_ref& folder, BString* type)
{
	BPath path(&folder), classifications, contexts;
	if (path.InitCheck() == B_OK && strcmp(path.Leaf(), sen::config::kContextsDir) == 0 && path.GetParent(&contexts) == B_OK && strcmp(contexts.Leaf(), "sen") == 0) {
		*type = sen::mime::kContext;
		return true;
	}
	if (path.InitCheck() != B_OK || path.GetParent(&classifications) != B_OK || strcmp(classifications.Leaf(), sen::config::kClassificationsDir) != 0)
		return false;
	BPath context;
	if (classifications.GetParent(&context) != B_OK || context.GetParent(&contexts) != B_OK || strcmp(contexts.Leaf(), sen::config::kContextsDir) != 0)
		return false;
	*type = sen::mime::kClassificationPrefix;
	*type << path.Leaf();
	return true;
}


bool
BPoseView::SetupLibraryColumns()
{
	if (TargetModel() == NULL || !TargetModel()->IsDirectory())
		return false;

	// the classifications have their attributes from their type and from what all of them have (the supertype), also when there is none yet
	BString classification;
	if (IsClassificationFolder(*TargetModel()->EntryRef(), &classification)) {
		BMessage common, own;
		BMimeType(sen::mime::kClassificationSupertype).GetAttrInfo(&common);
		BMimeType(classification.String()).GetAttrInfo(&own);
		fColumnList->MakeEmpty();
		if (fTitleView != NULL)
			fTitleView->Reset();
		AddColumn(new BColumn(B_TRANSLATE("Name"), 280, B_ALIGN_LEFT, kAttrStatName, B_STRING_TYPE, true, true));
		AddColumnsOfAttributeInfo(common, true);
		AddColumnsOfAttributeInfo(own, true);
		return true;
	}

	// what the folder holds: the entities, or the documents of one semantic type. Files that say neither (the Markdown file of an abstract) do not count, a mix of
	// types has no columns of its own. A look at some of the files is enough, and the server is only asked about a folder that has such files at all.
	BString shown;
	BDirectory folder(TargetModel()->EntryRef());
	entry_ref ref;
	for (int32 seen = 0; seen < 50 && folder.GetNextRef(&ref) == B_OK; seen++) {
		BNode node(&ref);
		char technical[B_MIME_TYPE_LENGTH] = "";
		if (node.InitCheck() != B_OK || node.IsDirectory() || BNodeInfo(&node).GetType(technical) != B_OK)
			continue;
		BString type(technical);
		if (type.StartsWith(sen::mime::kRelationPrefix))
			return false;
		if (!type.StartsWith("entity/") && type != "application/x-person"
				&& (node.ReadAttrString("META:TYPE", &type) != B_OK || type.IsEmpty()))
			continue;
		if (shown.IsEmpty())
			shown = type;
		else if (shown != type)
			return false;
	}
	BMessage info;
	if (shown.IsEmpty() || BMimeType(shown.String()).GetAttrInfo(&info) != B_OK || !IsFolderOfALibrary(*TargetModel()->EntryRef()))
		return false;

	fColumnList->MakeEmpty();
	if (fTitleView != NULL)
		fTitleView->Reset();
	AddColumn(new BColumn(B_TRANSLATE("Name"), 280, B_ALIGN_LEFT, kAttrStatName, B_STRING_TYPE, true, true));
	// (no size and no date of change: entities are empty files, what they are is in their attributes)
	AddColumnsOfAttributeInfo(info, true);
	return true;
}


bool
BPoseView::HasStockColumns() const
{
	return CountColumns() == 3 && ColumnFor(AttrHashString(kAttrStatName, B_STRING_TYPE)) != NULL
		&& ColumnFor(AttrHashString(kAttrStatSize, B_OFF_T_TYPE)) != NULL && ColumnFor(AttrHashString(kAttrStatModified, B_TIME_TYPE)) != NULL;
}


bool
BPoseView::SetupRelationColumns()
{
	if (TargetModel() == NULL)
		return false;

	auto addColumnsOf = [this](const BMessage& info) { AddColumnsOfAttributeInfo(info); };

	// the folder of all the relations of a file: its items are the folders of the relation types, named after the relation. Only the name
	// and when it changed: the folders have no size, and none of the properties of the relations are theirs.
	if (RelationFolders::Instance().IsTopLevelFolder(*TargetModel()->NodeRef())) {
		AddColumn(new BColumn(B_TRANSLATE("Name"), 200, B_ALIGN_LEFT, kAttrStatName, B_STRING_TYPE, true, true));
		AddColumn(new BColumn(B_TRANSLATE("Modified"), 150, B_ALIGN_LEFT, kAttrStatModified, B_TIME_TYPE, true, false));
		return true;
	}

	// the folder of all the relations of a file: the targets of the relations of all types in one folder. The properties of the types that are in
	// it (and of the generic reference, which a dropped file becomes), then when it changed, as in the folder of one type.
	if (RelationFolders::Instance().IsAllRelationsFolder(*TargetModel()->NodeRef())) {
		AddColumn(new BColumn(B_TRANSLATE("Name"), 240, B_ALIGN_LEFT, kAttrStatName, B_STRING_TYPE, true, true));
		std::set<std::string> relationTypes;
		BDirectory all(TargetModel()->EntryRef());
		BEntry each;
		while (all.GetNextEntry(&each) == B_OK) {
			BNode eachNode(&each);
			char eachType[B_MIME_TYPE_LENGTH];
			if (eachNode.InitCheck() == B_OK && BNodeInfo(&eachNode).GetType(eachType) == B_OK
					&& strncmp(eachType, sen::mime::kRelationPrefix, strlen(sen::mime::kRelationPrefix)) == 0)
				relationTypes.insert(eachType);
		}
		relationTypes.insert(sen::mime::kReferenceRelation);
		for (const std::string& relationType : relationTypes) {
			BMessage typeInfo;
			if (TrackerSenRelations::GetRelationAttributeInfo(relationType.c_str(), &typeInfo) == B_OK)
				addColumnsOf(typeInfo);
		}
		AddColumn(new BColumn(B_TRANSLATE("Modified"), 150, B_ALIGN_LEFT, kAttrStatModified, B_TIME_TYPE, true, false));
		return true;
	}

	// the ontologies: the name, then what an ontology is about (the attributes of its type in the order of the schema: version, description,
	// author...), and when it changed
	if (IsOntologiesFolder(TargetModel())) {
		AddColumn(new BColumn(B_TRANSLATE("Name"), 120, B_ALIGN_LEFT, kAttrStatName, B_STRING_TYPE, true, true));
		BMessage ontologyInfo;
		if (BMimeType(sen::mime::kOntology).GetAttrInfo(&ontologyInfo) == B_OK)
			addColumnsOf(ontologyInfo);
		AddColumn(new BColumn(B_TRANSLATE("Modified"), 150, B_ALIGN_LEFT, kAttrStatModified, B_TIME_TYPE, true, false));
		return true;
	}

	// the folder of a relation type, or a folder in it (a nested relation, e.g. a chapter): the type of the folder is the
	// relation type
	BNode node(TargetModel()->EntryRef());
	char relationType[B_MIME_TYPE_LENGTH];
	BMessage attrInfo;
	if (node.InitCheck() != B_OK || BNodeInfo(&node).GetType(relationType) != B_OK
			|| strncmp(relationType, sen::mime::kRelationPrefix, strlen(sen::mime::kRelationPrefix)) != 0
			|| TrackerSenRelations::GetRelationAttributeInfo(relationType, &attrInfo) != B_OK)
		return false;

	AddColumn(new BColumn(B_TRANSLATE("Name"), 240, B_ALIGN_LEFT, kAttrStatName, B_STRING_TYPE, true, true));

	// what the folder contains can be of another type than the relation, e.g. what a type contains are its attributes: the
	// properties of those come first, then the ones of the relation type (and of the relation supertype)
	std::set<std::string> itemTypes;
	BDirectory folder(TargetModel()->EntryRef());
	BEntry item;
	while (folder.GetNextEntry(&item) == B_OK) {
		BNode itemNode(&item);
		char itemType[B_MIME_TYPE_LENGTH];
		if (itemNode.InitCheck() == B_OK && BNodeInfo(&itemNode).GetType(itemType) == B_OK
				&& strcmp(itemType, relationType) != 0)
			itemTypes.insert(itemType);
	}
	for (const std::string& itemType : itemTypes) {
		BMessage itemInfo;
		if (BMimeType(itemType.c_str()).GetAttrInfo(&itemInfo) == B_OK)
			addColumnsOf(itemInfo);
	}
	addColumnsOf(attrInfo);

	// no size (the files of a relation are empty: the properties are attributes, which are not counted), and the time of the
	// last change after the properties
	AddColumn(new BColumn(B_TRANSLATE("Modified"), 150, B_ALIGN_LEFT, kAttrStatModified, B_TIME_TYPE, true, false));
	return true;
}


status_t
BPoseView::RequestOpenRelations(uint32 what, OpenRelationsRequest* request)
{
	// the selected files (a file in a view of relations stands for its target), or else the folder that the window shows
	std::vector<entry_ref> sources;
	if (CountSelected() > 0) {
		std::vector<entry_ref> items;
		std::vector<size_t> itemAt;
		for (int32 index = 0; index < CountSelected(); index++) {
			BPose* pose = fSelectionList->ItemAt(index);
			const entry_ref* ref = pose->TargetModel()->ResolveIfLink()->EntryRef();
			sources.push_back(TrackerSenRelations::RelationTargetOrSelf(ref));
			if (what != kOpenSelfRelations && TrackerSenRelations::IsMaterialisableItem(*ref)) {
				items.push_back(*ref);
				itemAt.push_back(sources.size() - 1);
			}
		}
		// an item of a relation whose items are entities (an event of a calendar) is about its entity (the target stays what it is if the entity cannot be made)
		if (!items.empty()) {
			std::vector<entry_ref> entities;
			TrackerSenRelations::MaterialiseItems(items, &entities);
			for (size_t i = 0; i < items.size(); i++) {
				if (entities[i].name != NULL)
					sources[itemAt[i]] = entities[i];
			}
		}
	} else if (TargetModel() != NULL) {
		sources.push_back(*TargetModel()->EntryRef());
	} else
		return B_ENTRY_NOT_FOUND;

	return RequestOpenRelationsOf(what, sources, request);
}


void
ShowRelationsInTracker(const entry_ref& source)
{
	OpenRelationsRequest request;
	if (RequestOpenRelationsOf(kOpenRelations, source, &request) != B_OK)
		return;
	BMessage open;
	request.ToMessage(kOpenRelations, &open);
	be_app->PostMessage(&open);
}


status_t
RequestOpenRelationsOf(uint32 what, const entry_ref& source, OpenRelationsRequest* request)
{
	return RequestOpenRelationsOf(what, std::vector<entry_ref>(1, source), request);
}


/** What the menus of the files keep, see RequestOpenRelations(): asked of the SEN server for the files (for several: what fits all of them). */
status_t
RequestOpenRelationsOf(uint32 what, const std::vector<entry_ref>& allSources, OpenRelationsRequest* request)
{
	// (a file that cannot have relations is no source: the others are)
	std::vector<entry_ref> sources;
	for (const entry_ref& each : allSources) {
		if (!TrackerSenRelations::HasNoRelations(&each))
			sources.push_back(each);
	}
	if (sources.empty())
		return B_NOT_ALLOWED;
	const entry_ref& source = sources[0];

	bool self = what == kOpenSelfRelations;
	// what a document contains is that of one document
	if (self && sources.size() > 1)
		return B_NOT_ALLOWED;

	BMessenger server(sen::kServerSignature);
	if (!server.IsValid())
		return B_NOT_INITIALIZED;

	BMessage ask(self ? sen::cmd::kRelationsGetAllSelf : sen::cmd::kRelationsGetAll);
	for (const entry_ref& each : sources)
		ask.AddRef(sen::key::kSourceRef, &each);
	BMessage reply;
	status_t result = server.SendMessage(&ask, &reply, 5000000, 5000000);
	if (result != B_OK)
		return result;

	// what the menus of the file keep: the relation types of the answer and their configs (and the plugins of the contained ones)
	BString sourceId(reply.GetString(sen::key::kSourceId, ""));
	RelationContextRef context = std::make_shared<RelationContext>(source, sourceId);
	reply.FindMessage(sen::key::kRelationConfigMap, &context->relationConfigs);
	if (self)
		reply.FindMessage(sensei::key::kPluginConfig, &context->pluginConfig);
	reply.FindStrings(sen::key::kRelations, &context->relations);
	if (context->relations.IsEmpty())
		return B_NAME_NOT_FOUND;

	request->sourceRef = source;
	request->sources = sources;
	request->sourceId = sourceId;
	request->contextId = RelationContexts::Add(context);
	return B_OK;
}


bool
BPoseView::HandleSenMessage(BMessage* message)
{
	// filter for SEN messages
	switch(message->what) {
		case kOpenRelations:
		case kOpenSelfRelations:
		case kCopyToLibrary:
		case kMoveToContext:
		case kRevealLocation:
		case kRevealSource:
		case kRevealTarget:
		case sensei::cmd::kExtract:
		case sensei::cmd::kEnrich:
		case sensei::cmd::kIdentify:
		case sensei::cmd::kNavigate: { // fallthrough
			PRINT(("SEN msg detected.\n"));
			break;	// ok, go on below
		}
		default:
			// not a SEN command message, handle as normal
			return false;
	}

	// dispatch SENSEI messages
	BMessage reply(sensei::cmd::kResult);
	status_t result = B_OK;

	switch (message->what) {
		case kOpenRelations:
		case kOpenSelfRelations: {
			// the menu item says which file and which menu (see OpenRelationsRequest); the application opens the folder
			OpenRelationsRequest request;
			BString error;
			result = OpenRelationsRequest::Parse(*message, &request, &error);
			if (result != B_OK) {
				// not from a menu that was built (a shortcut, or the item of a menu that was not opened yet): the selection of the window
				result = RequestOpenRelations(message->what, &request);
				if (result != B_OK)
					error.SetTo(strerror(result));
			}
			if (result == B_OK) {
				BMessage open;
				request.ToMessage(message->what, &open);
				be_app->PostMessage(&open);
			} else {
				PRINT(("cannot open the relations: %s\n", error.String()));
			}
			break;
		}
		case kCopyToLibrary:
			// (no context: the current one; the submenu of the item names one. The default context is the generic catch-all, adding to it changes nothing)
			if (!message->HasString(sen::key::kContext)) {
				std::vector<std::string> names;
				std::string current;
				sen::contexts::List(&names, &current);
				if (current == sen::config::kContextDefault)
					break;
			}
			result = AddSelectionToLibrary(message->GetString(sen::key::kContext, (const char*)NULL));
			break;

		case kMoveToContext:
			// (the submenu names the context; the item itself has nothing to move to)
			if (message->HasString(sen::key::kContext))
				result = MoveSelectionToContext(message->GetString(sen::key::kContext, ""));
			break;

		case kRevealLocation:
			result = RevealSelectionLocation();
			break;

		case kRevealSource:
			result = RevealSelectionSource();
			break;

		case kRevealTarget:
			result = RevealSelectionTarget();
			break;

		case sensei::cmd::kExtract:
			PRINT(("PoseView::SENSEI extract called.\n"));
			break;

		case sensei::cmd::kEnrich: {
			PRINT(("PoseView::SENSEI enrich called.\n"));
			message->PrintToStream();
			result = EnrichRefsFromSelection(message->GetBool("wipe", true));
			break;
		}
		case sensei::cmd::kIdentify:
			PRINT(("PoseView::SENSEI identify called.\n"));
			break;

		case sensei::cmd::kNavigate:
			PRINT(("PoseView::SENSEI navigate called.\n"));
			break;

		default:
			PRINT(("PoseView::SENSEI unknown message received.\n"));
			result = B_NOT_SUPPORTED;
			break;
	}

	if (result != B_OK) {
		PRINT(("ERROR handling SENSEI msg: %s\n", strerror(result) ));
	}

	// done handling message, send a reply and finish
	reply.AddInt32("status", result);
	message->SendReply(&reply);

	return true;
}


/**
 * Where an entity is to be shown: the file itself if it is in a Library, else the entity of its name and type in the Library of a context (the current one first, then the default
 * one, then the others), else the file itself. Any other file is shown where it is.
 */
static entry_ref
LocationToReveal(const entry_ref& file)
{
	BString type;
	if (!TrackerSenRelations::IsEntityFile(file, &type))
		return file;

	std::vector<std::string> names;
	std::string current;
	sen::contexts::List(&names, &current);
	names.erase(std::remove(names.begin(), names.end(), current), names.end());
	const std::string defaultContext(sen::config::kContextDefault);
	std::stable_partition(names.begin(), names.end(), [&defaultContext](const std::string& name) { return name == defaultContext; });
	names.insert(names.begin(), current);

	BEntry parent;
	node_ref parentNode;
	if (BEntry(&file).GetParent(&parent) != B_OK || parent.GetNodeRef(&parentNode) != B_OK)
		return file;

	entry_ref inLibrary;
	bool found = false;
	for (const std::string& name : names) {
		BString path;
		if (sen::library::PathFor(type.String(), &path, name.c_str()) != B_OK)
			continue;
		BDirectory folder(path.String());
		node_ref folderNode;
		if (folder.InitCheck() != B_OK || folder.GetNodeRef(&folderNode) != B_OK)
			continue;
		if (folderNode == parentNode)
			return file;
		BEntry entry(&folder, file.name);
		entry_ref ref;
		BString foundType;
		if (!found && entry.GetRef(&ref) == B_OK && TrackerSenRelations::IsEntityFile(ref, &foundType) && foundType == type) {
			inLibrary = ref;
			found = true;
		}
	}
	return found ? inLibrary : file;
}


/** opens the folder of each of the files with it selected; a folder is opened once, with the first of its files selected */
static void
ShowInFolders(const std::vector<entry_ref>& files)
{
	std::vector<node_ref> opened;
	for (const entry_ref& file : files) {
		BEntry entry(&file), parent;
		entry_ref folder;
		node_ref node, folderNode;
		if (entry.GetNodeRef(&node) != B_OK || entry.GetParent(&parent) != B_OK || parent.GetRef(&folder) != B_OK || parent.GetNodeRef(&folderNode) != B_OK)
			continue;
		if (std::find(opened.begin(), opened.end(), folderNode) != opened.end())
			continue;
		opened.push_back(folderNode);
		BMessage open(B_REFS_RECEIVED);
		open.AddRef("refs", &folder);
		open.AddData("nodeRefToSelect", B_RAW_TYPE, &node, sizeof(node_ref));
		be_app->PostMessage(&open);
	}
}


bool
BPoseView::CanRevealSelection() const
{
	node_ref shown;
	if (TargetModel() != NULL)
		shown = *TargetModel()->NodeRef();

	// (only a few are looked at: a menu must be quick, also for everything selected)
	for (int32 index = 0; index < CountSelected() && index < 8; index++) {
		const entry_ref* ref = fSelectionList->ItemAt(index)->TargetModel()->ResolveIfLink()->EntryRef();
		const entry_ref file = TrackerSenRelations::RelationTargetOrSelf(ref);
		// (an entry of a relation has two ends, "Reveal source" and "Reveal target": a third place would only confuse)
		if (file != *ref || TrackerSenRelations::HasRelationSource(*ref))
			continue;
		if (!TrackerSenRelations::IsEntityFile(file))
			continue;
		BEntry entry(&file), parent;
		node_ref parentNode;
		if (entry.GetParent(&parent) != B_OK || parent.GetNodeRef(&parentNode) != B_OK)
			continue;
		if (parentNode != shown)
			return true;		// (a list of a query)
		const entry_ref location = LocationToReveal(file);
		if (location != file)
			return true;		// (it is in a Library, too)
	}
	return false;
}


bool
BPoseView::CanRevealSelectionSource() const
{
	// (only a few are looked at, as above)
	for (int32 index = 0; index < CountSelected() && index < 8; index++) {
		if (TrackerSenRelations::HasRelationSource(*fSelectionList->ItemAt(index)->TargetModel()->ResolveIfLink()->EntryRef()))
			return true;
	}
	return false;
}


status_t
BPoseView::RevealSelectionSource()
{
	std::vector<entry_ref> entries;
	for (int32 index = 0; index < CountSelected(); index++)
		entries.push_back(*fSelectionList->ItemAt(index)->TargetModel()->ResolveIfLink()->EntryRef());
	if (entries.empty())
		return B_BAD_VALUE;

	// the server may be asked: not in the thread of the window
	std::thread([entries]() {
		std::vector<entry_ref> sources;
		for (const entry_ref& entry : entries) {
			entry_ref source;
			if (TrackerSenRelations::RelationSource(entry, &source))
				sources.push_back(source);
		}
		RevealFiles(sources);
	}).detach();
	return B_OK;
}


bool
BPoseView::CanRevealSelectionTarget() const
{
	// (only a few are looked at, as above)
	for (int32 index = 0; index < CountSelected() && index < 8; index++) {
		const entry_ref* ref = fSelectionList->ItemAt(index)->TargetModel()->ResolveIfLink()->EntryRef();
		if (TrackerSenRelations::RelationTargetOrSelf(ref) != *ref || TrackerSenRelations::HasDefaultTarget(*ref))
			return true;
	}
	return false;
}


status_t
BPoseView::RevealSelectionTarget()
{
	std::vector<entry_ref> files, items;
	for (int32 index = 0; index < CountSelected(); index++) {
		const entry_ref* ref = fSelectionList->ItemAt(index)->TargetModel()->ResolveIfLink()->EntryRef();
		if (TrackerSenRelations::IsMaterialisableItem(*ref))
			items.push_back(*ref);
		else
			files.push_back(TrackerSenRelations::RelationTargetOrSelf(ref));
	}
	if (files.empty() && items.empty())
		return B_BAD_VALUE;

	// the server is asked, and a plugin may have to make an entity: not in the thread of the window
	std::thread([files, items]() {
		std::vector<entry_ref> targets(files);
		if (!items.empty()) {
			// (opening such an item opens its entity: it is made, or found)
			std::vector<entry_ref> entities;
			TrackerSenRelations::MaterialiseItems(items, &entities);
			for (const entry_ref& entity : entities) {
				if (entity.name != NULL)
					targets.push_back(entity);
			}
		}
		for (entry_ref& target : targets) {
			entry_ref leadsTo;
			if (TrackerSenRelations::DefaultTarget(target, &leadsTo))
				target = leadsTo;
		}
		RevealFiles(targets);
	}).detach();
	return B_OK;
}


status_t
BPoseView::RevealSelectionLocation()
{
	std::vector<entry_ref> files;
	for (int32 index = 0; index < CountSelected(); index++) {
		const entry_ref* ref = fSelectionList->ItemAt(index)->TargetModel()->ResolveIfLink()->EntryRef();
		files.push_back(TrackerSenRelations::RelationTargetOrSelf(ref));
	}
	if (files.empty())
		return B_BAD_VALUE;

	RevealFiles(files);
	return B_OK;
}


void
RevealFiles(const std::vector<entry_ref>& files)
{
	// the server is asked for the folders of the Libraries: not in the thread of the caller
	std::thread([files]() {
		std::vector<entry_ref> locations;
		for (const entry_ref& file : files)
			locations.push_back(LocationToReveal(file));
		ShowInFolders(locations);
	}).detach();
}


/** a file of a relation: it stands for its target, there is nothing of its own to look up */
static bool
IsRelationFile(const entry_ref& ref)
{
	BNode node(&ref);
	char type[B_MIME_TYPE_LENGTH] = "";
	return node.InitCheck() == B_OK && !node.IsDirectory() && BNodeInfo(&node).GetType(type) == B_OK
		&& strncmp(type, sen::mime::kRelationPrefix, strlen(sen::mime::kRelationPrefix)) == 0;
}


bool
BPoseView::SelectionHasRelationFiles() const
{
	for (int32 index = 0; index < CountSelected(); index++) {
		if (IsRelationFile(*fSelectionList->ItemAt(index)->TargetModel()->EntryRef()))
			return true;
	}
	return false;
}


/** copies an entity file into a folder, with its attributes (the SEN server gives the copy an identity of its own); B_FILE_EXISTS if there is a file of that name there */
static status_t
CopyEntityInto(const entry_ref& entity, const entry_ref& folder, entry_ref* copy)
{
	BDirectory directory(&folder);
	BFile source(&entity, B_READ_ONLY);
	if (directory.InitCheck() != B_OK || source.InitCheck() != B_OK)
		return B_ERROR;
	if (directory.Contains(entity.name))
		return B_FILE_EXISTS;

	BFile target;
	status_t result = directory.CreateFile(entity.name, &target, true);
	if (result != B_OK)
		return result;
	char buffer[16384];
	for (;;) {
		const ssize_t read = source.Read(buffer, sizeof(buffer));
		if (read < 0)
			result = (status_t)read;
		if (read <= 0)
			break;
		if (target.Write(buffer, (size_t)read) != read) {
			result = B_IO_ERROR;
			break;
		}
	}
	if (result == B_OK)
		result = FSCopyAttributesAndStats(&source, &target, true);
	if (result != B_OK) {
		BEntry partial(&directory, entity.name);
		partial.Remove();
		return result;
	}
	BEntry made(&directory, entity.name);
	return made.GetRef(copy);
}


status_t
BPoseView::AddSelectionToLibrary(const char* context)
{
	std::vector<entry_ref> items, entities;
	for (int32 index = 0; index < CountSelected(); index++) {
		const entry_ref* ref = fSelectionList->ItemAt(index)->TargetModel()->ResolveIfLink()->EntryRef();
		if (TrackerSenRelations::IsMaterialisableItem(*ref)) {
			items.push_back(*ref);
			continue;
		}
		// (a file in a view of relations stands for its relation: it is the target that is added)
		const entry_ref target = TrackerSenRelations::RelationTargetOrSelf(ref);
		if (TrackerSenRelations::IsEntityFile(target))
			entities.push_back(target);
	}
	if (items.empty() && entities.empty())
		return B_NOT_SUPPORTED;
	if (!be_roster->IsRunning(sen::kServerSignature))
		return B_NOT_ALLOWED;

	// the plugin is started and the files are made: not in the thread of the window
	const BString contextName(context != NULL ? context : "");
	std::thread([items, entities, contextName]() {
		const char* named = contextName.IsEmpty() ? NULL : contextName.String();
		BString used, folderPath;
		int32 added = 0, already = 0, failed = 0;
		const int32 total = (int32)(items.size() + entities.size());

		// the events of a calendar and the like are made as files of their type in the Library: the server puts them into the current context, a folder says where else
		std::map<std::string, std::vector<entry_ref> > byType;
		for (const entry_ref& item : items) {
			BString type;
			TrackerSenRelations::IsMaterialisableItem(item, &type);
			byType[type.String()].push_back(item);
		}
		for (const auto& group : byType) {
			std::vector<entry_ref> made;
			status_t result = B_OK;
			if (named == NULL) {
				result = TrackerSenRelations::MaterialiseItems(group.second, &made);
			} else {
				entry_ref folder;
				result = sen::library::FolderFor(group.first.c_str(), &folder, named, true, &used);
				if (result == B_OK)
					result = TrackerSenRelations::MaterialiseItems(group.second, &made, &folder);
			}
			int32 groupAdded = 0;
			for (const entry_ref& entity : made) {
				if (entity.name == NULL)
					continue;
				groupAdded++;
				if (folderPath.IsEmpty()) {
					BPath path(&entity);
					if (path.GetParent(&path) == B_OK)
						folderPath = path.Path();
				}
			}
			added += groupAdded;
			failed += (int32)group.second.size() - groupAdded;
		}

		// an entity is copied into the folder of its type, unless it is there (or a file of that name is)
		for (const entry_ref& entity : entities) {
			BString type;
			TrackerSenRelations::IsEntityFile(entity, &type);
			entry_ref folder;
			if (sen::library::FolderFor(type.String(), &folder, named, true, &used) != B_OK) {
				failed++;
				continue;
			}
			BEntry parent;
			BEntry(&entity).GetParent(&parent);
			entry_ref parentRef;
			if (parent.GetRef(&parentRef) == B_OK && parentRef == folder) {
				already++;
				continue;
			}
			entry_ref copy;
			const status_t result = CopyEntityInto(entity, folder, &copy);
			if (result == B_FILE_EXISTS) {
				already++;
			} else if (result == B_OK) {
				added++;
				if (folderPath.IsEmpty()) {
					BPath path(&folder);
					folderPath = path.Path();
				}
			} else {
				failed++;
			}
		}

		BNotification notification(failed == 0 ? B_INFORMATION_NOTIFICATION : B_ERROR_NOTIFICATION);
		notification.SetGroup("Akita");
		notification.SetTitle(B_TRANSLATE("Add to Library"));
		BString text;
		if (added > 0) {
			text.SetToFormat(B_TRANSLATE("%d of %d added to %s."), (int)added, (int)total, folderPath.String());
			if (already > 0) {
				BString more;
				more.SetToFormat(B_TRANSLATE(" %d already in Library."), (int)already);
				text << more;
			}
		} else if (already > 0 && failed == 0) {
			text = already == 1 ? B_TRANSLATE("This item is already in that Library.") : B_TRANSLATE("These items are already in that Library.");
		} else {
			text = B_TRANSLATE("Couldn't add the items.");
		}
		notification.SetContent(text);
		notification.Send();
	}).detach();
	return B_OK;
}


/** The folder of a context in the settings and its `SEN:ID` (empty if it has none: nothing is associated with it yet). */
static bool
ContextFolder(const std::string& name, entry_ref* ref, BString* id)
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK || path.Append("sen") != B_OK || path.Append(sen::config::kContextsDir) != B_OK
			|| path.Append(name.c_str()) != B_OK || get_ref_for_path(path.Path(), ref) != B_OK)
		return false;
	id->SetTo("");
	BNode node(path.Path());
	node.ReadAttrString(sen::attr::kId, id);
	return true;
}


status_t
BPoseView::MoveSelectionToContext(const char* context)
{
	if (context == NULL || context[0] == '\0' || strcmp(context, sen::config::kContextDefault) == 0)
		return B_BAD_VALUE;

	std::vector<entry_ref> entities;
	for (int32 index = 0; index < CountSelected(); index++) {
		const entry_ref* ref = fSelectionList->ItemAt(index)->TargetModel()->ResolveIfLink()->EntryRef();
		// (a file in a view of relations stands for its relation: it is the target that is moved)
		const entry_ref target = TrackerSenRelations::RelationTargetOrSelf(ref);
		if (TrackerSenRelations::IsEntityFile(target))
			entities.push_back(target);
	}
	if (entities.empty())
		return B_NOT_SUPPORTED;
	if (!be_roster->IsRunning(sen::kServerSignature))
		return B_NOT_ALLOWED;

	const BString contextName(context);
	std::thread([entities, contextName]() {
		std::vector<std::string> names;
		std::string current;
		sen::contexts::List(&names, &current);

		// the contexts by their ids: what an entity is associated with is a list of ids
		std::map<std::string, std::string> contextOfId;
		for (const std::string& name : names) {
			entry_ref folder;
			BString id;
			if (name != sen::config::kContextDefault && ContextFolder(name, &folder, &id) && !id.IsEmpty())
				contextOfId[id.String()] = name;
		}
		entry_ref contextRef;
		BString contextId;
		if (!ContextFolder(contextName.String(), &contextRef, &contextId)) {
			BNotification notification(B_ERROR_NOTIFICATION);
			notification.SetGroup("Akita");
			notification.SetTitle(B_TRANSLATE("Move to context"));
			notification.SetContent(B_TRANSLATE("That context no longer exists."));
			notification.Send();
			return;
		}

		BMessenger server(sen::kServerSignature);
		int32 moved = 0, already = 0, failed = 0;
		const int32 total = (int32)entities.size();

		for (const entry_ref& entity : entities) {
			BString type;
			TrackerSenRelations::IsEntityFile(entity, &type);

			// the contexts that it is associated with now
			BNode node(&entity);
			std::vector<std::string> ids;
			sen::lookup::TargetIds(node, &ids, sen::attr::kMeta);
			bool associated = false;
			std::vector<std::string> others;
			for (const std::string& id : ids) {
				const auto found = contextOfId.find(id);
				if (found == contextOfId.end())
					continue;		// (a label, a topic: not ours to change)
				if (found->second == contextName.String())
					associated = true;
				else
					others.push_back(id);
			}

			// where it is: a file in a Library (of any context, the default one too) goes into the folder of its type in the Library of the context
			entry_ref targetFolder;
			if (sen::library::FolderFor(type.String(), &targetFolder, contextName.String(), true) != B_OK) {
				failed++;
				continue;
			}
			BEntry entry(&entity);
			BEntry parent;
			entry_ref parentRef;
			if (entry.GetParent(&parent) != B_OK || parent.GetRef(&parentRef) != B_OK) {
				failed++;
				continue;
			}
			const bool inTarget = parentRef == targetFolder;
			bool inLibrary = inTarget;
			for (size_t at = 0; !inLibrary && at < names.size(); at++) {
				entry_ref folder;
				inLibrary = sen::library::FolderFor(type.String(), &folder, names[at].c_str(), false) == B_OK && folder == parentRef;
			}

			entry_ref now(entity);
			if (inLibrary && !inTarget) {
				BDirectory directory(&targetFolder);
				status_t result = entry.MoveTo(&directory);		// (a file of that name that is there stays: nothing changes then)
				if (result == B_FILE_EXISTS) {
					already++;
					continue;
				}
				if (result != B_OK || entry.GetRef(&now) != B_OK) {
					failed++;
					continue;
				}
			}

			// the association: with the context, and no longer with the others
			bool done = true;
			if (!associated) {
				BMessage add(sen::cmd::kRelationAdd), answer;
				add.AddString(sen::key::kRelationType, sen::mime::kAssociationRelation);
				add.AddRef(sen::key::kSourceRef, &now);
				add.AddRef(sen::key::kTargetRef, &contextRef);
				done = server.SendMessage(&add, &answer, 10000000, 10000000) == B_OK && answer.GetInt32(sen::key::kStatus, 0) < 400;
			}
			for (const std::string& id : others) {
				BMessage remove(sen::cmd::kRelationRemove), answer;
				remove.AddRef(sen::key::kSourceRef, &now);
				remove.AddString(sen::key::kRelationType, sen::mime::kAssociationRelation);
				remove.AddString(sen::key::kTargetId, id.c_str());
				if (server.SendMessage(&remove, &answer, 10000000, 10000000) != B_OK || answer.GetInt32(sen::key::kStatus, 0) >= 400)
					done = false;
			}
			if (!done)
				failed++;
			else if (inTarget && associated && others.empty())
				already++;
			else
				moved++;
		}

		BNotification notification(failed == 0 ? B_INFORMATION_NOTIFICATION : B_ERROR_NOTIFICATION);
		notification.SetGroup("Akita");
		notification.SetTitle(B_TRANSLATE("Move to context"));
		BString text;
		if (moved > 0) {
			text.SetToFormat(B_TRANSLATE("%d of %d moved to %s."), (int)moved, (int)total, contextName.String());
			if (already > 0) {
				BString more;
				more.SetToFormat(B_TRANSLATE(" %d already in Library."), (int)already);
				text << more;
			}
			if (failed > 0) {
				BString more;
				more.SetToFormat(B_TRANSLATE(" %d couldn't be moved."), (int)failed);
				text << more;
			}
		} else if (already > 0 && failed == 0) {
			text = already == 1 ? B_TRANSLATE("This item is already in that context.") : B_TRANSLATE("These items are already in that context.");
		} else {
			text = B_TRANSLATE("Couldn't move the items.");
		}
		notification.SetContent(text);
		notification.Send();
	}).detach();
	return B_OK;
}


void
BPoseView::MaterialiseItemsInto(const std::vector<entry_ref>& items, const entry_ref& folder)
{
	if (items.empty())
		return;
	std::thread([items, folder]() {
		std::vector<entry_ref> entities;
		TrackerSenRelations::MaterialiseItems(items, &entities, &folder);
		int32 made = 0;
		for (const entry_ref& entity : entities) {
			if (entity.name != NULL)
				made++;
		}
		if (made == (int32)items.size())
			return;		// (the files are there: nothing to tell)
		BNotification notification(B_ERROR_NOTIFICATION);
		notification.SetGroup("Akita");
		notification.SetTitle(B_TRANSLATE("Add to Library"));
		BString text;
		text.SetToFormat(B_TRANSLATE("%d of %d couldn't be added."), (int)(items.size() - made), (int)items.size());
		notification.SetContent(text);
		notification.Send();
	}).detach();
}


status_t
BPoseView::ExtractRefsFromSelection(BMessage* refs) {
	status_t    result = B_OK;

	for (int32 index = 0; index < CountSelected(); index++) {
		BPose* pose = fSelectionList->ItemAt(index);
		const entry_ref* ref = pose->TargetModel()->ResolveIfLink()->EntryRef();
		if (ref != NULL) {
			result = refs->AddRef(sen::key::kSourceRef, ref);
			if (result != B_OK)
				break;
		}
	}
	return result;
}


status_t
BPoseView::EnrichRefsFromSelection(bool wipe) {
	BMessage refs;
	status_t result = ExtractRefsFromSelection(&refs);
	if (result != B_OK)
		return result;

	if (!be_roster->IsRunning(sen::kServerSignature)) {
		PRINT(("the SEN server is not running, cannot enrich the selection.\n"));
		return B_NOT_ALLOWED;
	}

	// One request for all the files: the SEN server chooses the plugin for each of them and runs them one after the other (a plugin that asks the user
	// must not be asked for several files at once).
	BMessage request(sen::cmd::kEnrichRefs);
	entry_ref ref;
	for (int32 index = 0; refs.FindRef(sen::key::kSourceRef, index, &ref) == B_OK; index++) {
		// (no plugin enriches a relation: the plugin that opens one would take it as that)
		if (!IsRelationFile(ref))
			request.AddRef("refs", &ref);
	}
	if (!request.HasRef("refs"))
		return B_NOT_SUPPORTED;
	request.AddBool("wipe", wipe);

	PRINT(("asking the SEN server to enrich %d file(s).\n", (int) CountSelected()));
	return BMessenger(sen::kServerSignature).SendMessage(&request);
}


status_t
BPoseView::EnrichRefWithPlugin(const entry_ref* ref, bool wipe) {
	// The SEN server chooses the plugin (the enrichment plugins that declare the type of the file, wherever they are installed) and tells the user
	// what is not possible: all clients ask it, none looks for plugins itself.
	if (!be_roster->IsRunning(sen::kServerSignature)) {
		PRINT(("the SEN server is not running, cannot enrich %s.\n", ref->name));
		return B_NOT_ALLOWED;
	}

	BMessage request(sen::cmd::kEnrichRefs);
	request.AddRef("refs", ref);
	request.AddBool("wipe", wipe);

	PRINT(("asking the SEN server to enrich %s.\n", ref->name));
	return BMessenger(sen::kServerSignature).SendMessage(&request);
}


// SEN key (Command) + drop: relate files
//
// The files that are dragged and the ones that they are dropped on are the two groups of files that are related. A file in a view of
// relations stands for its target, the Trash and the Desktop folder have no relations. If the pose that the files are dropped on is
// selected, the whole selection is the target, else just the pose. Which relations are offered is up to the SEN server (what fits all
// the files on both sides); what is chosen is created between every source and every target. The files are not copied, moved or
// opened, and stay where they are.
bool
BPoseView::HandleRelationDrop(const BMessage* dragMessage, BPose* targetPose, BPoint dropPoint)
{
	// Shift pressed with the drop (or later, when a relation is chosen) means that the relation gets a label: remembered, so that the menu
	// can be used with the keys released
	bool withLabel = (modifiers() & B_SHIFT_KEY) != 0;

	// (the cursor and the highlight of the target are reset by the caller of the drop)
	if (fDropTarget != NULL)
		HiliteDropTarget(false);
	fDropTarget = NULL;
	fSenDropMode = false;

	auto add = [](std::vector<entry_ref>* list, const entry_ref& ref) {
		if (TrackerSenRelations::HasNoRelations(&ref))
			return;
		for (const entry_ref& existing : *list) {
			if (existing == ref)
				return;
		}
		list->push_back(ref);
	};

	std::vector<entry_ref> sources, targets;
	entry_ref ref;
	for (int32 index = 0; dragMessage->FindRef("refs", index, &ref) == B_OK; index++)
		add(&sources, TrackerSenRelations::RelationTargetOrSelf(&ref));

	if (DragSelectionContains(targetPose, dragMessage))
		return true;	// dropped on itself: nothing to relate
	if (targetPose->IsSelected()) {
		for (int32 index = 0; index < CountSelected(); index++) {
			BPose* pose = fSelectionList->ItemAt(index);
			if (DragSelectionContains(pose, dragMessage))
				continue;
			add(&targets, TrackerSenRelations::RelationTargetOrSelf(pose->TargetModel()->ResolveIfLink()->EntryRef()));
		}
	} else {
		add(&targets, TrackerSenRelations::RelationTargetOrSelf(targetPose->TargetModel()->ResolveIfLink()->EntryRef()));
	}

	// a file is not related to itself
	for (auto it = targets.begin(); it != targets.end();) {
		bool isSource = false;
		for (const entry_ref& source : sources)
			isSource = isSource || source == *it;
		it = isSource ? targets.erase(it) : it + 1;
	}
	if (sources.empty() || targets.empty())
		return true;

	BMessenger server(sen::kServerSignature);
	BMessage reply;
	if (server.IsValid()) {
		BMessage ask(sen::cmd::kRelationsGetCompatible);
		for (const entry_ref& source : sources)
			ask.AddRef(sen::key::kSourceRef, &source);
		for (const entry_ref& target : targets)
			ask.AddRef(sen::key::kTargetRef, &target);
		ask.AddBool(sen::key::kWithConfigs, true);
		if (server.SendMessage(&ask, &reply, 5000000, 5000000) != B_OK)
			reply.MakeEmpty();
	}
	if (!server.IsValid()) {
		BAlert* alert = new BAlert("", B_TRANSLATE("The SEN server isn't running, so files can't be related right now."),
			B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
		alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
		alert->Go();
		return true;
	}

	// the menu of the relations that fit
	BMessage configs;
	reply.FindMessage(sen::key::kRelationConfigMap, &configs);
	BPopUpMenu menu("relations", false, false);
	std::vector<std::tuple<BString, BMenu*, BString>> groups;	// name, menu, a relation type of it (its icon is the icon of the group)
	const char* type;
	for (int32 index = 0; reply.FindString(sen::key::kRelations, index, &type) == B_OK; index++) {
		BMimeType mime(type);
		if (!mime.IsInstalled())
			continue;	// (Tracker could not show it)

		BMessage config;
		configs.FindMessage(type, &config);
		BString label = config.GetString(sen::key::kRelationName, "");
		if (label.IsEmpty()) {
			char shortName[B_MIME_TYPE_LENGTH];
			label = mime.GetShortDescription(shortName) == B_OK && shortName[0] != '\0' ? shortName : type;
		}

		BMessage* choice = new BMessage(sen::cmd::kRelationAdd);
		choice->AddString(sen::key::kRelationType, type);
		choice->AddString(sen::key::kRelationName, label);
		// (the ellipsis says that more is asked for, as in any menu)
		if (withLabel)
			label << B_UTF8_ELLIPSIS;
		IconMenuItem* item = new IconMenuItem(label.String(), choice, type);
		// the relations of a group (Personal, Professional...) are in a submenu of its name
		BString group(config.GetString(sen::conf::kGroup, ""));
		if (group.IsEmpty()) {
			menu.AddItem(item);
		} else {
			BMenu* groupMenu = NULL;
			for (const auto& each : groups) {
				if (std::get<0>(each) == group)
					groupMenu = std::get<1>(each);
			}
			if (groupMenu == NULL) {
				groupMenu = new BMenu(group.String());
				groups.push_back(std::make_tuple(group, groupMenu, BString(type)));
			}
			groupMenu->AddItem(item);
		}
	}
	if (!groups.empty() && menu.CountItems() > 0)
		menu.AddSeparatorItem();
	for (const auto& each : groups) {
		// (a group is a folder of relations: the icon of the folder of its type, the relations in it have the icons of their types)
		BBitmap* folder = TrackerSenRelations::FolderIconBitmap(std::get<2>(each).String(), B_MINI_ICON);
		menu.AddItem(folder != NULL ? new IconMenuItem(std::get<1>(each), NULL, folder, B_MINI_ICON)
			: new IconMenuItem(std::get<1>(each), NULL, std::get<2>(each).String()));
		delete folder;
	}
	if (menu.CountItems() == 0) {
		BMenuItem* none = new BMenuItem(B_TRANSLATE("No matching relation for these files"), NULL);
		none->SetEnabled(false);
		menu.AddItem(none);
	}

	CommitActivePose();
	BPoint where(dropPoint);
	ConvertToScreen(&where);
	// don't send the message, sticky menu, synchronous: Esc or a click outside end it
	BMenuItem* chosen = menu.Go(where, false, true, false);
	if (chosen == NULL || chosen->Message() == NULL)
		return true;

	// with Shift pressed when the files were dropped or the relation is chosen, the user can give it a label
	BMessage properties;
	if (withLabel || (modifiers() & B_SHIFT_KEY) != 0) {
		BString label;
		if (!PromptForRelationLabel(chosen->Message()->GetString(sen::key::kRelationName, ""), &label))
			return true;	// cancelled: nothing is created
		if (!label.IsEmpty())
			properties.AddString(sen::attr::kRelationLabel, label);
	}

	// the relation is created between every source and every target (the server also writes the opposite direction)
	const char* relationType = chosen->Message()->GetString(sen::key::kRelationType, "");
	int32 failed = 0;
	BString firstError;
	for (const entry_ref& source : sources) {
		for (const entry_ref& target : targets) {
			BMessage add(sen::cmd::kRelationAdd), answer;
			add.AddString(sen::key::kRelationType, relationType);
			add.AddRef(sen::key::kSourceRef, &source);
			add.AddRef(sen::key::kTargetRef, &target);
			if (!properties.IsEmpty())
				add.AddMessage(sen::key::kRelationProperties, &properties);
			status_t result = server.SendMessage(&add, &answer, 10000000, 10000000);
			int32 status = answer.GetInt32(sen::key::kStatus, 0);
			if (result != B_OK || status >= 400) {
				if (failed++ == 0) {
					firstError = answer.GetString(sen::key::kDetail, "");
					if (firstError.IsEmpty())
						firstError = result != B_OK ? strerror(result) : "";
				}
			}
		}
	}

	if (failed > 0) {
		BString text(B_TRANSLATE("%count% of the relations couldn't be created."));
		BString count;
		count << failed;
		text.ReplaceFirst("%count%", count);
		if (!firstError.IsEmpty())
			text << "\n\n" << firstError;
		BAlert* alert = new BAlert("", text.String(), B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
		alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
		alert->Go();
	}
	return true;
}


// #pragma mark - private files


bool
BPoseView::HidesPrivate(const Model* model) const
{
	// (the panels that other windows open a file with show all)
	if (fShowPrivate || model == NULL || model->EntryRef() == NULL || IsFilePanel())
		return false;
	entry_ref ref(*model->EntryRef());
	if (model->IsSymLink()) {
		// (a link to a private file says what the file is)
		BEntry entry(&ref, true);
		if (entry.InitCheck() != B_OK || entry.GetRef(&ref) != B_OK)
			return false;
	}
	return ::sen::contexts::LevelOf(ref) == ::sen::access::kPrivate;
}


void
BPoseView::NoteHidden(const node_ref& node, const entry_ref& ref)
{
	for (HiddenFile& file : fHiddenFiles) {
		if (file.node == node) {
			file.ref = ref;
			return;
		}
	}
	fHiddenFiles.push_back({node, ref});
}


bool
BPoseView::ForgetHidden(const node_ref& node)
{
	for (auto file = fHiddenFiles.begin(); file != fHiddenFiles.end(); ++file) {
		if (file->node == node) {
			fHiddenFiles.erase(file);
			return true;
		}
	}
	return false;
}


bool
BPoseView::HiddenMoved(const node_ref& node, const node_ref& folder, const char* name)
{
	for (HiddenFile& file : fHiddenFiles) {
		if (!(file.node == node))
			continue;
		// (it moved within what is shown here, or away)
		const Model* target = TargetModel();
		if (target != NULL && !target->IsQuery() && !target->IsVirtualDirectory() && *target->NodeRef() != folder) {
			ForgetHidden(node);
		} else {
			file.ref.device = folder.device;
			file.ref.directory = folder.node;
			file.ref.set_name(name);
		}
		return true;
	}
	return false;
}


bool
BPoseView::ApplyPrivacy(const node_ref& node)
{
	for (const HiddenFile& file : fHiddenFiles) {
		if (!(file.node == node))
			continue;
		if (::sen::contexts::LevelOf(file.ref) != ::sen::access::kPrivate) {
			const HiddenFile shown = file;
			ForgetHidden(node);
			const node_ref folder(shown.ref.device, shown.ref.directory);
			EntryCreated(&folder, &shown.node, shown.ref.name);
		}
		return true;
	}

	BPose* pose = fPoseList->FindPose(&node);
	if (pose == NULL || !HidesPrivate(pose->TargetModel()))
		return false;
	const node_ref hidden(node);
	const entry_ref ref(*pose->TargetModel()->EntryRef());
	DeletePose(&hidden);
	NoteHidden(hidden, ref);
	WatchNewNode(&hidden);
	return true;
}


void
BPoseView::SetShowPrivate(bool show)
{
	if (show == fShowPrivate)
		return;
	CommitActivePose();
	fShowPrivate = show;
	if (show) {
		std::vector<HiddenFile> hidden;
		hidden.swap(fHiddenFiles);
		for (const HiddenFile& file : hidden) {
			const node_ref folder(file.ref.device, file.ref.directory);
			EntryCreated(&folder, &file.node, file.ref.name);
		}
	} else {
		std::vector<node_ref> nodes;
		for (int32 index = 0; index < fPoseList->CountItems(); index++) {
			Model* model = fPoseList->ItemAt(index)->TargetModel();
			if (HidesPrivate(model))
				nodes.push_back(*model->NodeRef());
		}
		for (const node_ref& node : nodes)
			ApplyPrivacy(node);
	}
	if (CountView() != NULL)
		CountView()->CheckCount();
}
