/*
 * SPDX-License-Identifier: MIT
 * SPDX-FileCopyrightText: 2026 SEN Labs e.U.
 */
#define DEBUG 1

#include "ContainerWindow.h"

#include "Attributes.h"
#include "AutoLock.h"
#include "Commands.h"
#include "FSUtils.h"
#include "IconMenuItem.h"
#include "OpenRelationTargetsMenu.h"
#include "RelationContext.h"
#include "SpinnerMenuItem.h"
#include <sen/Sen.h>
#include <sen/SenContexts.h>
#include <sen/Sensei.h>
#include "MimeTypes.h"
#include "StopWatch.h"
#include "Tracker.h"
#include "TemplateUtils.h"
#include "TrackerSenRelations.h"

#include <Alert.h>
#include <Bitmap.h>
#include <Button.h>
#include <Catalog.h>
#include <Debug.h>
#include <GroupView.h>
#include <GridView.h>
#include <Locale.h>
#include <MessageRunner.h>
#include <Mime.h>
#include <NodeInfo.h>
#include <Path.h>
#include <Roster.h>
#include <SpaceLayoutItem.h>
#include <Volume.h>
#include <VolumeRoster.h>

#include <algorithm>
#include <map>
#include <stdlib.h>
#include <stdio.h>
#include <thread>
#include <utility>
#include <strings.h>
#include <vector>
#include <vector>

/** set on the nodes below the top level of a self relation: they are not grouped by kind again */
static const char* const kNestedLevel = "SEN:nestedLevel";


namespace {

/** the most targets of an association that are listed, of the current context and of the others each; the rest is in "More..." */
static const size_t kMaxAssociations = 30;

/** a classification that a file can be associated with, and the context that it is kept in (of a context: itself) */
struct AssociationChoice {
	std::string	name;
	std::string	context;
	std::string	type;
	entry_ref	ref;
};

/** asks the server for the classifications of a type, in the context that the request names; B_OK with none if the context has none */
static status_t
FindClassifications(BMessenger& server, const BString& type, const char* context, std::vector<AssociationChoice>* choices)
{
	BMessage find(sen::cmd::kClassificationFind);
	find.AddString(sen::key::kType, type);
	if (context != NULL)
		find.AddString(sen::key::kContext, context);

	BMessage reply;
	status_t result = server.SendMessage(&find, &reply, 5000000, 5000000);
	if (result != B_OK)
		return result;

	entry_ref ref;
	for (int32 index = 0; reply.FindRef("refs", index, &ref) == B_OK; index++) {
		const char* found = reply.GetString("types", index, "");
		if (*found == '\0')
			continue;
		AssociationChoice choice;
		choice.name = ref.name;
		choice.context = context != NULL ? context : ref.name;
		choice.type = found;
		choice.ref = ref;
		choices->push_back(choice);
	}
	return B_OK;
}

/** those of the current context, and those of all others, each in the order of their names */
static void
CollectAssociationChoices(BMessenger& server, const BString& type, std::vector<AssociationChoice>* current,
	std::vector<AssociationChoice>* others)
{
	std::vector<std::string> contexts;
	std::string currentContext;
	sen::contexts::List(&contexts, &currentContext);

	std::vector<AssociationChoice> all;
	if (type == sen::mime::kContext) {
		// (the contexts are no classifications that are kept in a context: they are asked for once)
		FindClassifications(server, type, NULL, &all);
		// (the default context means everything: nothing is ever associated with it)
		all.erase(std::remove_if(all.begin(), all.end(), [](const AssociationChoice& choice) {
			return choice.name == sen::config::kContextDefault;
		}), all.end());
	} else {
		for (const std::string& context : contexts) {
			// (a server that does not answer is not asked again for every context)
			if (FindClassifications(server, type, context.c_str(), &all) != B_OK)
				break;
		}
	}

	std::sort(all.begin(), all.end(), [](const AssociationChoice& a, const AssociationChoice& b) {
		const int order = strcasecmp(a.name.c_str(), b.name.c_str());
		return order != 0 ? order < 0 : strcasecmp(a.context.c_str(), b.context.c_str()) < 0;
	});
	for (const AssociationChoice& choice : all)
		(choice.context == currentContext ? current : others)->push_back(choice);
}

}	// namespace


/** the label of a target: a title can be a whole entry of a reference list, which would make the menu as wide as the screen */
static BString
TargetLabel(const BString& name)
{
	BString label(name);
	// (the mark of a retracted work stays at the end of a label that is cut)
	BString mark(" (retracted)");
	if (label.EndsWith(mark))
		label.Truncate(label.Length() - mark.Length());
	else
		mark = "";
	be_plain_font->TruncateString(&label, B_TRUNCATE_END, be_plain_font->Size() * 32 - be_plain_font->StringWidth(mark.String()));
	return label << mark;
}


/** the name of a type of classification for the targets of it, "Topics": the types have no plural of their own (the same as the menus of SEN in the Deskbar) */
static BString
TypeGroupName(const char* type)
{
	char shortName[B_MIME_TYPE_LENGTH];
	BString name(BMimeType(type).GetShortDescription(shortName) == B_OK && shortName[0] != '\0' ? shortName : type);
	if (name.EndsWith("s") || name.EndsWith("x"))
		name << "es";
	else if (name.EndsWith("y") && name.Length() > 1)
		name.Truncate(name.Length() - 1).Append("ies");
	else
		name << "s";
	return name;
}

OpenRelationTargetsMenu::OpenRelationTargetsMenu(const char* label, const BMessage* entriesToOpen,
	BWindow* parentWindow, const BMessenger &messenger)
	:
	BSlowMenu(label),
	fEntriesToOpen(*entriesToOpen),
	fMessenger(messenger),
	fSenMessenger(NULL),
	fParentWindow(parentWindow),
	fRelationTargetsReply(&fOwnReply),
	fFetchingItem(NULL),
	fFetchFailed(false),
	fPending(false),
	fSpinnerRunner(NULL)
{
	InitIconPreloader();

	SetFont(be_plain_font);
	SetTriggersEnabled(false);

	if (be_roster->IsRunning(sen::kServerSignature)) {
		fSenMessenger = new BMessenger(sen::kServerSignature);
		if (! fSenMessenger->IsValid()) {
			PRINT(("failed to set up messenger for SEN server!\n"));
		}
	}

}

OpenRelationTargetsMenu::~OpenRelationTargetsMenu()
{
	delete fSpinnerRunner;
	if (fSenMessenger)
		delete fSenMessenger;
}

bool
OpenRelationTargetsMenu::StartBuildingItemList()
{
	switch(fEntriesToOpen.what) {
		case sensei::cmd::kResult:	// we are a sub menu of self relations
		{
			PRINT(("  > building self relations submenu from sensei::cmd::kResult in existing sub item msg...\n"));
			fRelationTargetsReply = &fEntriesToOpen;
			return true;
		}
		case sen::cmd::kRelationsGetSelf:
		{
			PRINT(("building self relations submenu from sen::cmd::kRelationsGetSelf relation reply...\n"));
			break;
		}
		case sen::cmd::kRelationsGetCompatibleTypes:
		{
			PRINT(("building relation targets submenu for compatible targets...\n"));
			break;
		}
		case sen::cmd::kRelationsGet:
		{
			PRINT(("building relation targets submenu for existing targets...\n"));
			break;
		}
		default:
		{
			PRINT(("relation targets submenu: UNKNOWN/UNEXPECTED type, start building items...\n"));
		}
	}

	if (fSenMessenger == NULL || !fSenMessenger->IsValid()) {
		PRINT(("failed to reach the SEN server.\n"));
		return false;
	}

	// prepare items with relation targets result from SEN
	BMessage request(fEntriesToOpen);
	// (the menu lists the pending items of a lazy relation, too: the works that a paper cites that are no entities yet)
	if (request.what == sen::cmd::kRelationsGet)
		request.AddBool(sen::key::kResolvePending, true);
	// (a menu that is only looked at asks nothing: what is restricted or private is looked up when the relation is opened)
	request.AddBool(sen::key::kNoQuestion, true);
	RelationContextRef context = RelationContexts::Find(&fEntriesToOpen);
	if (context != NULL && fEntriesToOpen.what == sen::cmd::kRelationsGetSelf && !context->pluginConfig.IsEmpty()) {
		// the server need not look for the plugins again
		request.AddMessage(sensei::key::kPluginConfig, &context->pluginConfig);
	}
	// A menu that is made by BSlowMenu does not show before its items are there (BMenu::_AddDynamicItems waits for them), and a navigator can take half a minute (a web service).
	// So the question is asked in a thread of its own; if the answer is there soon the menu is made as usual, else it opens with a placeholder, "Fetching relations..." and a
	// spinner, and the items take its place when the thread says that the answer is in (kFetched). Meanwhile the menu can be left, and its item can be chosen.
	StopPending();
	fFetchFailed = false;
	fFetch = std::make_shared<Fetch>();
	fFetch->server = *fSenMessenger;
	fFetch->request = request;
	std::shared_ptr<Fetch> fetch = fFetch;
	BMessenger self(this);
	std::thread([fetch, self]() mutable {
		// (a navigator can take half a minute, the server gives up on it after 90 s: the thread does not wait for ever for a server that does not answer)
		fetch->result = fetch->server.SendMessage(&fetch->request, &fetch->reply, 100000000, 100000000);
		fetch->done = true;
		self.SendMessage(kFetched);
	}).detach();

	for (int32 i = 0; i < 25 && !fFetch->done; i++)
		snooze(10000);
	if (fFetch->done) {
		FinishFetch();
		fFetch.reset();
		return !fFetchFailed;
	}

	fPending = true;
	fFetchingItem = new SpinnerMenuItem("Fetching relations" B_UTF8_ELLIPSIS);
	fFetchingItem->SetEnabled(false);
	AddItem(fFetchingItem);
	fFetchingItem->StartSpinning();
	BMessage tick(kSpinnerTick);
	fSpinnerRunner = new BMessageRunner(self, &tick, 80000);
	return true;
}

void
OpenRelationTargetsMenu::StopPending()
{
	delete fSpinnerRunner;
	fSpinnerRunner = NULL;
	if (fFetchingItem != NULL) {
		fFetchingItem->StopSpinning();
		RemoveItem(fFetchingItem);
		delete fFetchingItem;
		fFetchingItem = NULL;
	}
	fPending = false;
	fFetch.reset();
}

void
OpenRelationTargetsMenu::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kSpinnerTick:
			if (fPending && fFetchingItem != NULL)
				fFetchingItem->NextFrame();
			return;
		case kFetched:
			// (not for the answer of an earlier question, or when the answer was there in time and the menu was made at once)
			if (fPending && fFetch != NULL && fFetch->done)
				PopulateAfterFetch();
			return;
	}
	_inherited::MessageReceived(message);
}

void
OpenRelationTargetsMenu::PopulateAfterFetch()
{
	std::shared_ptr<Fetch> fetch = fFetch;
	StopPending();
	fFetch = fetch;
	FinishFetch();
	fFetch.reset();
	if (fFetchFailed) {
		BMenuItem* item = new BMenuItem("Couldn't load relations.", NULL);
		item->SetEnabled(false);
		AddItem(item);
	} else {
		DoneBuildingItemList();
	}
	InvalidateLayout();
}

void
OpenRelationTargetsMenu::FinishFetch()
{
	RelationContextRef context = RelationContexts::Find(&fEntriesToOpen);
	if (fFetch->result != B_OK) {
		PRINT(("failed to communicate with SEN server: %s\n", strerror(fFetch->result)));
		fFetchFailed = true;
		return;
	}
	fOwnReply = fFetch->reply;
	if (context != NULL && fEntriesToOpen.what == sen::cmd::kRelationsGetSelf) {
		// (the children of a node of a view, not the whole tree of the document)
		context->RestrictToNode(fRelationTargetsReply);
		// the whole tree of the contained relations, for the views that the items of this menu open
		context->SetRoot(*fRelationTargetsReply);
	}
	#ifdef DEBUG
		PRINT(("< got relation targets reply:\n"));
		fRelationTargetsReply->PrintToStream();
	#endif
}

bool OpenRelationTargetsMenu::AddNextItem()
{
	// the items are all added in DoneBuildingItemList(), or later, when the answer of a slow navigator is in (PopulateAfterFetch)
	return false;
}

void OpenRelationTargetsMenu::ClearMenuBuildingState()
{
	// (nothing: a menu that waits for the answer stays as it is; it is made again when it is attached again)
}

void
OpenRelationTargetsMenu::DoneBuildingItemList()
{
	if (fFetchFailed || fPending)
		return;
	// target the menu
	SetTargetForItems(fMessenger);

	uint32 targets = 0;
	status_t result;

	switch(fRelationTargetsReply->what) {
		// fixme: this should be handled as sen::cmd::kReplyRelations but check there for self relation!
		case sensei::cmd::kResult:
		{
			// resolve self relations from SENSEI reply
			result = AddSelfRelationTargetItems(&targets);
			break;
		}
		case sen::cmd::kReplyRelations:
		{
			if (fEntriesToOpen.what == sen::cmd::kRelationsGetCompatibleTypes)
				result = AddCompatibleRelationTargetItems(&targets);
			else
				result = AddRelationTargetItems(&targets);
			break;
		}
		default:
		{
			PRINT(("relation RESULT: unsupported message type %u\n", fRelationTargetsReply->what));
			result = B_ERROR;
			break;
		}
	}
	// (something was not looked up, as the file is restricted or private: the menu does not ask; opening the relation does)
	const bool heldBack = fRelationTargetsReply->GetBool(sen::key::kHeldBack, false);
	if (result != B_OK && result != B_NAME_NOT_FOUND && !heldBack) {	// ignore empty replies / missing relation items
		PRINT(("error buiding relations menu: %s\n", strerror(result) ));
		return;
	}

	if (heldBack && targets > 0) {
		AddSeparatorItem();
		BMenuItem* item = new BMenuItem("Not looked up: restricted or private", 0);
		item->SetEnabled(false);
		AddItem(item);
	}
	if (targets == 0) {
		PRINT(("no relation targets added.\n"));
		BMenuItem* item = new BMenuItem(heldBack ? "Not looked up: restricted or private" : "No targets found", 0);
		item->SetEnabled(false);
		AddItem(item);
	} else {
		PRINT(("%u targets added.\n", targets));
	}
}

// used for associations and creating new relation targets
status_t OpenRelationTargetsMenu::AddCompatibleRelationTargetItems(uint32* targetCount)
{
	status_t result;
	entry_ref srcRef;

	result = fEntriesToOpen.FindRef(sen::key::kSourceRef, &srcRef);
	if (result != B_OK) {
		PRINT(("failed to retrieve relation source ref: %s\n", strerror(result)));
		return result;
	}

	BString relationType;
	result = fEntriesToOpen.FindString(sen::key::kRelationType, &relationType);
	if (result != B_OK) {
		PRINT(("failed to retrieve relation type: %s\n", strerror(result)));
		return result;
	}

	// get matching meta template types and refs
	BMessage 	senAddRelationMsg;
	BMessenger  targetMessenger;
	BMessage 	matchingRefs;
	BStringList targetTypes;
	// for filtering out meta types / generic entitiy types below
	BStringList mimeIncludes;
	BStringList mimeExcludes;

	PRINT(("collecting compatible target types for relation %s...\n", relationType.String() ));

	// handle meta relations for associations
	// relation type is the classification relation and targetType is some classification type
	if (relationType == sen::mime::kAssociationRelation) {
		BString targetType;
		result = fEntriesToOpen.FindString(sen::key::kTargetType, &targetType);

		if (result != B_OK) {
			// targetType param is optional
			if (result != B_NAME_NOT_FOUND) {
				PRINT(("failed to retrieve target type: %s\n", strerror(result)));
				return result;
			}
		} else {
			targetTypes.Add(targetType);
		}

		PRINT(("collecting association targets for type %s...\n", targetType.String() ));

		// add a shortcut New <AssociationType> on top
		BMessage* newAssociationMsg = new BMessage(sen::cmd::kRelationsGetNewTarget);
		newAssociationMsg->AddRef(sen::key::kSourceRef, &srcRef);
		newAssociationMsg->AddString(sen::key::kRelationType, relationType);
		newAssociationMsg->AddString(sen::key::kTargetType, targetType);
		newAssociationMsg->AddMessenger("TrackerViewToken", fMessenger);

		BString newAssocLabel("New" B_UTF8_ELLIPSIS);

		// (no icon: it is not a classification, it makes one)
		BMenuItem* newAssociationItem = new BMenuItem(newAssocLabel.String(), newAssociationMsg);

		newAssociationItem->SetTarget(be_app_messenger);
		AddItem(newAssociationItem);

		AddSeparatorItem();

		senAddRelationMsg.what = sen::cmd::kRelationAdd;
		targetMessenger = BMessenger(sen::kServerSignature);

		// the classifications of the current context first, then those of all the others
		std::vector<AssociationChoice> current, others;
		CollectAssociationChoices(*fSenMessenger, targetType, &current, &others);

		// (the same name in two contexts: those of the others say which one they are)
		std::map<std::string, int> uses;
		for (const AssociationChoice& choice : current)
			uses[choice.name]++;
		for (const AssociationChoice& choice : others)
			uses[choice.name]++;

		auto add = [&](BMenu* menu, const AssociationChoice& choice, bool nameContext) {
			BMessage* itemMsg = new BMessage(senAddRelationMsg);
			itemMsg->AddRef(sen::key::kSourceRef, &srcRef);
			itemMsg->AddRef(sen::key::kTargetRef, &choice.ref);
			itemMsg->AddString(sen::key::kRelationType, relationType);
			itemMsg->AddString(sen::key::kTargetType, choice.type.c_str());

			BString label(choice.name.c_str());
			if (nameContext)
				label << " (" << choice.context.c_str() << ")";

			IconMenuItem* item = new IconMenuItem(label.String(), itemMsg, choice.type.c_str());
			item->SetTarget(targetMessenger);
			menu->AddItem(item);
			(*targetCount)++;
		};

		// one of the two parts of the menu: what is over the limit is in a submenu "More..." at its end
		auto addPart = [&](const std::vector<AssociationChoice>& part, bool others) {
			BMenu* more = NULL;
			for (size_t i = 0; i < part.size(); i++) {
				if (i == kMaxAssociations) {
					more = new BMenu("More" B_UTF8_ELLIPSIS);
					more->SetFont(be_plain_font);
					AddSeparatorItem();
					AddItem(more);
				}
				add(more != NULL ? more : this, part[i],
					others && targetType != sen::mime::kContext && uses[part[i].name] > 1);
			}
		};

		addPart(current, false);
		if (!current.empty() && !others.empty())
			AddSeparatorItem();
		addPart(others, true);
	} else {
		// else, handle new relations from compatible templates
		PRINT(("%s is a normal relation, collecting all compatible templates except for META entities for relation.\n",
			relationType.String() ));

		senAddRelationMsg.what = sen::cmd::kRelationsGetNewTarget;
		senAddRelationMsg.AddMessenger("TrackerViewToken", fMessenger);
		targetMessenger = be_app_messenger;

		mimeExcludes.Add(sen::mime::kClassificationSupertype);

		// the server says which types the relation can end at (the templates of other types are not offered) and which it cannot
		BStringList serverExcludes;
		if (fRelationTargetsReply->FindStrings(sen::key::kExcludeTypes, &serverExcludes) == B_OK)
			mimeExcludes.Add(serverExcludes);

		// here we got a list of compatible target types (they are filled in before they are used as the filter)
		result = fRelationTargetsReply->FindStrings(sen::key::kTargetType, &targetTypes);
		if (result != B_OK) {
			if (result != B_NAME_NOT_FOUND) {	// param is optional
				PRINT(("failed to retrieve target types for relation: %s\n", strerror(result)));
				return result;
			}
		}
		mimeIncludes.Add(targetTypes);

		int32 templatesCount = TemplateUtils::GetInstalledTemplates(NULL, &mimeIncludes, &mimeExcludes, &matchingRefs);

		if (templatesCount >= 0) {	// ok to find nothing
			PRINT(("got %d matching templates for relation %s:\n", templatesCount, relationType.String()));
			matchingRefs.PrintToStream();
		} else {
			PRINT(("failed to retrieve relation target refs for type %s: %s\n",
				relationType.String(), strerror(result)));

			return result;
		}
	}

	// the templates of the types that the relation can end at (the targets of an association are added above)
	entry_ref destRef;
	int32	  refCount;
	char*     targetType;

	PRINT(("adding %d refs to OpenRelated target items...\n", matchingRefs.CountNames(B_REF_TYPE) ));

	for (int32 i = 0; i < matchingRefs.CountNames(B_REF_TYPE); i++) {
		result = matchingRefs.GetInfo(B_REF_TYPE, i, &targetType, NULL, &refCount);

		if (result == B_OK) {
			for (int32 r = 0; r < refCount; r++) {
				matchingRefs.FindRef(targetType, r, &destRef);

				PRINT(("adding ref %s for type %s at %d\n", destRef.name, targetType, r));

				BMessage* itemMsg = new BMessage(senAddRelationMsg);
				itemMsg->AddRef(sen::key::kSourceRef, &srcRef);
				itemMsg->AddRef(sen::key::kTargetRef, &destRef);
				itemMsg->AddString(sen::key::kRelationType, relationType);
				itemMsg->AddString(sen::key::kTargetType, targetType);

				IconMenuItem* item = new IconMenuItem(destRef.name,
													  itemMsg,
													  targetType);

				item->SetTarget(targetMessenger);
				AddItem(item);

				(*targetCount)++;
			}
		} else {
			PRINT(("could not resolve type #%d for source type %s: %s\n",
				i, targetType, strerror(result) ));
		}
	}
	return result;
}

/** the submenu of a direction or kind in this menu (made, with its item, when the first target of it is added) */
BMenu*
OpenRelationTargetsMenu::_DirectionMenu(std::vector<std::pair<BString, BMenu*>>* menus, const BString& kind, const BString& relationType)
{
	for (const auto& each : *menus) {
		if (each.first == kind)
			return each.second;
	}
	BMenu* menu = new BMenu(kind.String());
	menus->push_back(std::make_pair(kind, menu));
	// (the icon of the folder of the relation, as its item in the menu above)
	BBitmap* icon = TrackerSenRelations::FolderIconBitmap(relationType.String(), B_MINI_ICON);
	BMenuItem* item = icon != NULL ? new IconMenuItem(menu, NULL, icon, B_MINI_ICON) : new IconMenuItem(menu, NULL, relationType.String());
	delete icon;
	AddItem(item);
	return menu;
}


status_t OpenRelationTargetsMenu::AddRelationTargetItems(uint32* targetCount)
{
	status_t result;
	PRINT(("adding relation menu target items...\n"));

	BString relationType;
	result = fEntriesToOpen.FindString(sen::key::kRelationType, &relationType);
	if (result != B_OK) {
		PRINT(("failed to retrieve relation type: %s\n", strerror(result)));
		return result;
	}

	BMessage relations;
	result = fRelationTargetsReply->FindMessage(sen::key::kRelations, &relations);
	if (result == B_NAME_NOT_FOUND) {
		// nothing to show: a document without bookmarks has no contained relations, that is not an error
		PRINT(("no relation targets in the result.\n"));
		return B_OK;
	}
	if (result != B_OK) {
		PRINT(("failed to retrieve relations from result: %s\n", strerror(result)));
		return result;
	}

	BMessage idToRef;
	result = fRelationTargetsReply->FindMessage(sen::key::kIdToRefMap, &idToRef);
	if (result != B_OK) {
		PRINT(("failed to retrieve ID/ref mapping for relations: %s\n", strerror(result)));
		return result;
	}
	// the names to show for the targets (optional: else the names of the files)
	BMessage idToName;
	fRelationTargetsReply->FindMessage(sen::key::kIdToNameMap, &idToName);

	// the items name the context of the menus, which has the config of the relation (kept once): if it is gone (it cannot be, the menu was
	// built from it a moment ago) the item brings its own
	BMessage 	relationConfigMap, relationConfig;
	int64 contextId = 0;
	bool hasContext = fEntriesToOpen.FindInt64(sen::key::kRelationContext, &contextId) == B_OK
		&& RelationContexts::Find(contextId) != NULL;
	if (!hasContext) {
		result = fRelationTargetsReply->FindMessage(sen::key::kRelationConfigMap, &relationConfigMap);
		if (result == B_OK)
			result = relationConfigMap.FindMessage(relationType.String(), &relationConfig);
	}

	// The relation is the level of the menu, what it says the next one when it goes both ways: Composition is "contains" for the parts of a file and "contained in" for what the file
	// is a part of. The targets of a direction are in a submenu of its name, as the relations of a group (spatial, temporal) are in the one of their name.
	BMessage directionConfig;
	if (hasContext) {
		RelationContextRef context = RelationContexts::Find(contextId);
		if (context != NULL)
			context->FindConfig(relationType.String(), &directionConfig);
	} else {
		directionConfig = relationConfig;
	}
	std::vector<std::pair<BString, BMenu*>> directions;	// kind, menu
	// the associations of a file are of several types (labels, topics, projects...): a submenu for each
	const bool byType = relationType == sen::mime::kAssociationRelation;
	struct TypeGroup {
		BString					iconType;
		BMenu*					menu = NULL;
		std::vector<BString>	ids;
	};
	std::map<BString, TypeGroup> typeMenus;	// by the name of the group

	char*       idKey;
    type_code   typeCode;
    int32       refCount;
	entry_ref 	ref;

	for (int i = 0; i < idToRef.CountNames(B_REF_TYPE); i++) {
		result = idToRef.GetInfo(B_REF_TYPE, i, &idKey, &typeCode, &refCount);
        if (result == B_OK && typeCode == B_REF_TYPE) {
			result = idToRef.FindRef(idKey, &ref);
			if (result == B_OK) {
				// this will create a menu item similar to folder items and launch with the preferred app,
				// which in this case is the associated relation handler.

				// add message with target ref and relation properties for the given ID
				BMessage itemMessage(sen::cmd::kOpenRelationTarget);
				itemMessage.AddRef(sen::key::kSourceRef, &ref);
				itemMessage.AddString(sen::key::kRelationType, relationType);
				// (the item is the target itself, also if the relation says that it is a self relation: Composition)
				itemMessage.AddBool(TrackerSenRelations::kTargetItem, true);

				// the config applicable to this item
				if (hasContext)
					RelationContexts::Tag(&itemMessage, contextId);
				else
					itemMessage.AddMessage(sen::key::kRelationConfig, &relationConfig);

				BMessage itemProps;
				result = relations.FindMessage(idKey, &itemProps);
				if (result == B_OK) {
					// add as arguments like with ARGV_RECEIVED but typed
					itemMessage.AddMessage(sen::key::kRelationProperties, &itemProps);
				}

				PRINT(("adding item message for relationt target with ID %s:\n", idKey));
				itemMessage.PrintToStream();

				BString name;
				if (idToName.FindString(idKey, &name) != B_OK || name.IsEmpty())
					name = ref.name;
				BString kind(itemProps.GetString(sen::attr::kRelationKind, ""));
				BMenu* itemMenu = TrackerSenRelations::IsDirectionKind(directionConfig, kind.String())
					? _DirectionMenu(&directions, kind, relationType) : this;

				// (the item makes its own copy of the model, which throws when the file is not there: it can be gone, or be a link that leads nowhere, since the answer was made)
				Model model(&ref, true, true);
				if (model.InitCheck() != B_OK) {
					PRINT(("target of relation vanished: %s\n", strerror(model.InitCheck())));
					IconMenuItem* goneItem = new IconMenuItem(TargetLabel(name).String(), new BMessage(), B_LINK_MIMETYPE);
					goneItem->SetEnabled(false);
					itemMenu->AddItem(goneItem);
					(*targetCount)++;
					continue;
				}

				if (byType && itemMenu == this) {
					const BString group = TypeGroupName(model.MimeType());
					TypeGroup& typeMenu = typeMenus[group];
					if (typeMenu.menu == NULL) {
						typeMenu.iconType = model.MimeType();
						typeMenu.menu = new BMenu(group.String());
					}
					typeMenu.ids.push_back(BString(idKey));
					itemMenu = typeMenu.menu;
				}

				ModelMenuItem* item = new ModelMenuItem(&model, TargetLabel(name).String(), new BMessage(itemMessage));
				item->SetTarget(be_app_messenger);
				itemMenu->AddItem(item);

				(*targetCount)++;
			}
		}
		if (result != B_OK) {
			PRINT(("error adding target ref for relation: %s\n", strerror(result) ));
		}
	}	// for id_ref ...

	for (const auto& each : typeMenus)
		AddItem(new IconMenuItem(each.second.menu, NULL, each.second.iconType.String()));

	// the targets that have no file (any more) are in the menu as well, with the icon of a broken link: they are in the folder of the relation
	// (where they can be deleted), so the menu does not leave them out. There is nothing to open, so the items are disabled.
	char* missingId;
	type_code missingCode;
	int32 missingSets;
	for (int32 i = 0; relations.GetInfo(B_MESSAGE_TYPE, i, &missingId, &missingCode, &missingSets) == B_OK; i++) {
		if (idToRef.HasRef(missingId))
			continue;
		for (int32 set = 0; set < missingSets; set++) {
			BMessage properties;
			if (relations.FindMessage(missingId, set, &properties) != B_OK)
				continue;
			BString name(properties.GetString(sen::attr::kRelationLabel, ""));
			if (name.IsEmpty())
				name = "Missing file";
			const char* role = properties.GetString("SEN:REL:Role", "");
			if (role[0] != '\0')
				name << " (" << role << ")";
			IconMenuItem* item = new IconMenuItem(TargetLabel(name).String(), new BMessage(), B_LINK_MIMETYPE);
			item->SetEnabled(false);
			AddItem(item);
			(*targetCount)++;
		}
	}

	// The pending items of a lazy relation (the works that a paper cites that are no entities yet): listed by their name, with the icon of the entity that they stand for. Choosing one
	// makes the entity (the server asks the plugin of the relation) and opens it; the relation folder makes all of them.
	entry_ref menuSource;
	const bool hasSource = fEntriesToOpen.FindRef(sen::key::kSourceRef, &menuSource) == B_OK;
	const char* entityType = directionConfig.GetString(sen::conf::kMaterialiseAs, B_FILE_MIMETYPE);
	BMessage pendingItem;
	for (int32 i = 0; hasSource && fRelationTargetsReply->FindMessage(sen::key::kPendingItems, i, &pendingItem) == B_OK; i++) {
		const char* key = pendingItem.GetString(sen::key::kItemId, "");
		if (key[0] == '\0')
			continue;
		if (i == 0 && *targetCount > 0)
			AddSeparatorItem();
		BMessage itemMessage(sen::cmd::kOpenRelationTarget);
		itemMessage.AddRef(sen::key::kSourceRef, &menuSource);
		itemMessage.AddString(sen::key::kRelationType, relationType);
		itemMessage.AddBool(TrackerSenRelations::kPendingItem, true);
		if (hasContext)
			RelationContexts::Tag(&itemMessage, contextId);
		else
			itemMessage.AddMessage(sen::key::kRelationConfig, &relationConfig);
		BMessage properties;
		properties.AddString(sen::key::kItemId, key);
		itemMessage.AddMessage(sen::key::kRelationProperties, &properties);

		BString name(pendingItem.GetString(sensei::key::kName, ""));
		if (name.IsEmpty())
			name = pendingItem.GetString("dc:title", key);
		// (a relation whose items are of different kinds - a book or a film that a work is based on - says the type in each item)
		IconMenuItem* item = new IconMenuItem(TargetLabel(name).String(), new BMessage(itemMessage), pendingItem.GetString(sen::conf::kMaterialiseAs, entityType));
		item->SetTarget(be_app_messenger);
		AddItem(item);
		(*targetCount)++;
	}

	// cache relations in parent open relations menu item message itself,
	// so we can reuse it for the relation target view
	// (the item of this menu: FindItem() by the command would find the first of all relation types)
	BMenuItem* openRelationTargetsItem = Superitem();
	BMessage* openRelationTargetsItemMsg = openRelationTargetsItem != NULL ? openRelationTargetsItem->Message() : NULL;
	if (openRelationTargetsItemMsg != NULL) {
		// (the whole answer, as for the self relations, whose tree the context keeps: the folder of a relation that asks a service on the internet is made of it, not of another question)
		openRelationTargetsItemMsg->RemoveName(sen::key::kRelations);	// the menu is reused
		openRelationTargetsItemMsg->RemoveName(sen::key::kIdToRefMap);
		openRelationTargetsItemMsg->RemoveName(sen::key::kIdToNameMap);
		openRelationTargetsItemMsg->AddMessage(sen::key::kRelations, &relations);
		openRelationTargetsItemMsg->AddMessage(sen::key::kIdToRefMap, &idToRef);
		openRelationTargetsItemMsg->AddMessage(sen::key::kIdToNameMap, &idToName);
		// (with pending items the folder asks the server again: it makes their entities first)
		openRelationTargetsItemMsg->RemoveName(sen::key::kPendingItems);
		BMessage pendingCopy;
		for (int32 i = 0; fRelationTargetsReply->FindMessage(sen::key::kPendingItems, i, &pendingCopy) == B_OK; i++)
			openRelationTargetsItemMsg->AddMessage(sen::key::kPendingItems, &pendingCopy);

		// the item of a direction opens the folder of that direction, below the folder of the relation (it has what the item of the relation has, and says which one)
		for (const auto& each : directions) {
			BMenuItem* directionItem = each.second->Superitem();
			if (directionItem == NULL)
				continue;
			BMessage* openDirection = new BMessage(*openRelationTargetsItemMsg);
			openDirection->AddString(sen::key::kItemId, each.first);
			directionItem->SetMessage(openDirection);
			directionItem->SetTarget(be_app_messenger);
		}

		// the item of a type ("References") opens what is of that type: it gets the part of the answer that is. For one file: what several have is no folder of one of them.
		int32 sourceCount = 0;
		openRelationTargetsItemMsg->GetInfo(sen::key::kSourceRef, NULL, &sourceCount);
		for (const auto& each : typeMenus) {
			BMenuItem* typeItem = each.second.menu->Superitem();
			if (typeItem == NULL || sourceCount != 1)
				continue;
			BMessage* openType = new BMessage(*openRelationTargetsItemMsg);
			openType->RemoveName(sen::key::kRelations);
			openType->RemoveName(sen::key::kIdToRefMap);
			openType->RemoveName(sen::key::kPendingItems);
			openType->AddString(TrackerSenRelations::kTypeGroup, each.first);

			BMessage typeRelations, typeRefs;
			for (const BString& id : each.second.ids) {
				entry_ref target;
				if (idToRef.FindRef(id.String(), &target) == B_OK)
					typeRefs.AddRef(id.String(), &target);
				BMessage properties;
				for (int32 set = 0; relations.FindMessage(id.String(), set, &properties) == B_OK; set++)
					typeRelations.AddMessage(id.String(), &properties);
			}
			openType->AddMessage(sen::key::kRelations, &typeRelations);
			openType->AddMessage(sen::key::kIdToRefMap, &typeRefs);
			typeItem->SetMessage(openType);
			typeItem->SetTarget(be_app_messenger);
		}

		PRINT(("openRelationTargetsItemMsg is:\n"));
		openRelationTargetsItemMsg->PrintToStream();
	}

	return result;
}

status_t
OpenRelationTargetsMenu::AddSelfRelationTargetItems(uint32* targetCount)
{
	status_t result;

	// the relation configs and the plugin config (for the default property type, with the attr mapping) are in the context that the parent
	// menu made; the items only name it
	RelationContextRef context = RelationContexts::Find(&fEntriesToOpen);
	if (context == NULL) {
		PRINT(("the context of the menu is gone, no relations to show.\n"));
		return B_NAME_NOT_FOUND;
	}
	int64 contextId;
	fEntriesToOpen.FindInt64(sen::key::kRelationContext, &contextId);

	BMessage relationConfigs(context->relationConfigs);
	BMessage pluginConfig(context->pluginConfig);

	if (pluginConfig.IsEmpty()) {
		// at least the attrMapping msg with common label mapping must be there
		PRINT(("could not get plugin config required for resolving self relations.\n"));
		return B_NAME_NOT_FOUND;
	}

	// get optional default type from pluginConfig
	BString defaultType;
	result = pluginConfig.FindString(sensei::key::kDefaultType, &defaultType);

	if (result != B_OK) {
		if (result != B_NAME_NOT_FOUND) {
			PRINT(("error reading message from OpenRelationsMenu: %s\n", strerror(result)));
			return result;
		}	// still continue and hope we get the type from items
	} else {
		PRINT(("adding SELF relation menu target items with default type %s...\n", defaultType.String()));
		fDefaultType = defaultType;
	}

	// check for expected relation nodes
	if (! fRelationTargetsReply->HasMessage(sen::key::kRelations)) {
		PRINT(("could not find any items in reply, skipping.\n"));
		return result;
	}

	// get ref to self from original refs received (source of relation)
	// Note: we expect only 1 ref for self relations, but let's keep it consistent across all relation types
	entry_ref ref;
	result = fEntriesToOpen.FindRef(sen::key::kSourceRef, &ref);
	if (result != B_OK) {
		PRINT(("failed to resolve self relation to source: %s\n", strerror(result)));
		return result;
	}

    // get number of data (i.e. relation) items in this message
	int32 relationCount;
	result = fRelationTargetsReply->GetInfo(sen::key::kRelations, NULL, &relationCount);

	PRINT(("* building self relation target menu items for %d relations...\n", relationCount));

	// The relation is the level of the menu, what it says is the next one: the items that the server gave a kind (the label of the relation: "contains"
	// for the parts of a file, "contained in" for what a file is a part of) are in a submenu of their kind, as the relations of a group (spatial, temporal)
	// are in the one of their name. Only the top level is: the nodes below it (the sections of a document) have the kind of their parent.
	// (and only if the items say more than one: what a file contains, the events of a calendar, is all "contains", and the menu says "contains" already)
	bool groupKinds = false;
	if (!fEntriesToOpen.GetBool(kNestedLevel, false)) {
		BString firstKind;
		for (int32 itemIndex = 0; itemIndex < relationCount; itemIndex++) {
			BMessage each;
			if (fRelationTargetsReply->FindMessage(sen::key::kRelations, itemIndex, &each) != B_OK)
				continue;
			BString kind(each.GetString(sen::attr::kRelationKind, ""));
			if (kind.IsEmpty())
				continue;
			if (firstKind.IsEmpty())
				firstKind = kind;
			else if (kind != firstKind)
				groupKinds = true;
		}
	}
	std::vector<std::pair<BString, BMenu*>> kinds;	// kind, menu

	// process all items of this level
	for (int32 itemIndex = 0; itemIndex < relationCount; itemIndex++) {
		BString label, type;

		BMessage relationProperties;
		result = fRelationTargetsReply->FindMessage(sen::key::kRelations, itemIndex, &relationProperties);
		if (result != B_OK) {
			PRINT(("  x could not display item %d, skipping.\n", itemIndex));
			continue;	// try next
		}

		result = relationProperties.FindString(sen::attr::kRelationLabel, &label);
		if (result == B_OK || result == B_NAME_NOT_FOUND) {
			if (label.IsEmpty()) {
				PRINT(("could not get label for item %d: %s\n", itemIndex, strerror(result) ));
				label = "<no label>";	// should always be present but allow easier debugging
			}

			result  = relationProperties.FindString(sen::key::kRelationType, &type);	// optional
			if (result == B_OK || result == B_NAME_NOT_FOUND) {
				if (type.IsEmpty())
					type = fDefaultType;
			}

			result = B_OK;
		}

		IconMenuItem* item;

		// An item can be of a type of its own (the attributes that a type contains are of the type of an attribute), which is
		// not a relation and has no config: the relation is the one of the menu, the type only gives the icon.
		BString relationOfItem = relationConfigs.HasMessage(type.String()) || fDefaultType.IsEmpty() ? type : fDefaultType;

		// build menu item msg
		BMessage openRelationItemMsg;

		// add common relation properties
		openRelationItemMsg.AddRef(sen::key::kSourceRef, &ref);	// use standard refs as expected by Tracker
		openRelationItemMsg.AddString(sen::key::kRelationType, relationOfItem);
		RelationContexts::Tag(&openRelationItemMsg, contextId);

		// add as menu if there is a child node, else add as a plain menu item
		if (! relationProperties.HasMessage(sen::key::kRelations)) {
			PRINT(("    > adding self relation item [%d] '%s' of type '%s' with %d properties.\n",
					itemIndex, label.String(), type.String(), relationProperties.CountNames(B_ANY_TYPE) ));

			// will open the target item as SEN enriched ref in Tracker
			openRelationItemMsg.what = sen::cmd::kOpenRelationTarget;

			// (the config that is needed is the one of relationOfItem in the context: TrackerSen::HandleSenMessage looks it up)

			// add all properties of this relation item to be used as potential args by receiver
			openRelationItemMsg.AddMessage(sen::key::kRelationProperties, &relationProperties);

			item = new IconMenuItem(label.String(), new BMessage(openRelationItemMsg), type.String());

		} else {

			PRINT(("  * adding self relation menu [%d] '%s' of type '%s' with %d properties.\n",
					itemIndex, label.String(), type.String(), relationProperties.CountNames(B_ANY_TYPE) ));

			openRelationItemMsg.what = sen::cmd::kOpenRelationTargetView;

			// (the tree of all the relations that the view of this one is made from is in the context, found by its id)

			// get child node
			BMessage childNode;
			result = relationProperties.FindMessage(sen::key::kRelations, &childNode);
			ASSERT(result == B_OK);		// already checked above

			// conveniently add selected item from properties directly, too
			// TODO: handle sen::key::kItemId, too
			openRelationItemMsg.AddString(sen::key::kItemId, relationProperties.GetString(sensei::key::kItemId));

			// add all properties of this relation menu item to be used as potential args by receiver
			openRelationItemMsg.AddMessage(sen::key::kRelationProperties, &relationProperties);

			// now adapt childMsg for adding to menu below:
			// transparently handle just like a normal message result above, but for the subtree
			// so the submenu will have a SEN:relations and sen::key::kRelations from the childMsg subtree
			childNode.what = sensei::cmd::kResult;
			childNode.AddRef(sen::key::kSourceRef, &ref);
			childNode.AddString(sen::key::kRelationType, relationOfItem.String());
			childNode.AddBool(kNestedLevel, true);
			// the configs and the tree are in the context, whatever the depth: a sub menu is only a node of the tree
			RelationContexts::Tag(&childNode, contextId);

			item = new IconMenuItem(
				new OpenRelationTargetsMenu(
					label.String(),
					new BMessage(childNode),
					fParentWindow,
					be_app_messenger),
				new BMessage(openRelationItemMsg),
				type.String()	// this is the MIME type of the relation, so take its icon
			);
		}  // for

		item->SetTarget(be_app_messenger);

		BString kind(groupKinds ? relationProperties.GetString(sen::attr::kRelationKind, "") : "");
		if (kind.IsEmpty())
			AddItem(item);
		else
			_DirectionMenu(&kinds, kind, fDefaultType)->AddItem(item);

		(*targetCount)++;
	}	// for

	return B_OK;
}
