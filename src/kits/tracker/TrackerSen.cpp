/*
 * SPDX-License-Identifier: MIT
 * SPDX-FileCopyrightText: 2026 SEN Labs e.U.
 */

#define DEBUG 1

#include <AppFileInfo.h>
#include <Debug.h>
#include <Autolock.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <Locker.h>
#include <Message.h>
#include <MessageRunner.h>
#include <NodeInfo.h>
#include <Query.h>
#include <Roster.h>
#include <StringList.h>
#include <Volume.h>
#include <VolumeRoster.h>
#include <fs_attr.h>

#include "Commands.h"
#include "FSUtils.h"
#include "OpenRelationsRequest.h"
#include "TrackerSenRelations.h"

#include <sen/Sen.h>
#include <sen/SenContexts.h>
#include <sen/SenOntoCore.h>
#include <sen/Sensei.h>
#include "AutoLock.h"
#include "ContainerWindow.h"
#include "Model.h"
#include "Pose.h"
#include "PoseView.h"
#include "Tracker.h"
#include <vector>

#include "TrackerSenLog.h"
#include "TrackerSenSelection.h"
#include "TrackerSettings.h"
#include <string>
#include "OpenRelationsRequest.h"
#include "RelationContext.h"
#include "RelationFolders.h"
#include "RelationLabelWindow.h"

// ---- the selection, observed (sen::cmd::kSelectionNotice)

static BLocker sSelectionLock("SEN selection");
static BMessenger sUsedWindow;		// the folder window that was used last: what an observer is told about while no window of Akita is active
static int32 sCheckPending = 0;
static std::string sReported;		// what the observers were told last


void
BPrivate::SenFolderWindowUsed(BContainerWindow* window)
{
	// (the windows of this class are also the file panels of other applications, which have their own Tracker code)
	TTracker* tracker = dynamic_cast<TTracker*>(be_app);
	if (tracker == NULL || !window->IsActive() || window->PoseView() == NULL || window->PoseView()->IsFilePanel())
		return;
	{
		BAutolock lock(sSelectionLock);
		sUsedWindow = BMessenger(window);
	}
	if (tracker->IsWatched() && atomic_test_and_set(&sCheckPending, 1, 0) == 0) {
		// after a moment: a burst of messages (a rubber band, a folder that is read) is looked at once
		BMessage check(kSenCheckSelection);
		if (BMessageRunner::StartSending(be_app_messenger, &check, 200000, 1) != B_OK)
			atomic_set(&sCheckPending, 0);
	}
}


void
TTracker::SenReportSelection(bool always)
{
	BMessenger used;
	{
		BAutolock lock(sSelectionLock);
		used = sUsedWindow;
	}

	BMessage notice(sen::cmd::kSelectionNotice);
	{
		AutoLock<WindowList> lock(&fWindowList);
		// the active window, else the one that was used last, else the newest folder window
		BContainerWindow* window = NULL;
		BContainerWindow* fallback = NULL;
		for (int32 i = 0; i < fWindowList.CountItems(); i++) {
			BContainerWindow* each = dynamic_cast<BContainerWindow*>(fWindowList.ItemAt(i));
			if (each == NULL)
				continue;
			if (each->IsActive()) {
				window = each;
				break;
			}
			if (BMessenger(each) == used)
				window = each;
			fallback = each;
		}
		if (window == NULL)
			window = fallback;
		if (window == NULL)
			return;

		AutoLock<BWindow> windowLock(window);
		if (!windowLock.IsLocked() || window->PoseView() == NULL || window->TargetModel() == NULL)
			return;
		BPoseView* view = window->PoseView();
		notice.AddRef("folder", window->TargetModel()->EntryRef());
		PoseList* selection = view->SelectionList();
		for (int32 i = 0; selection != NULL && i < selection->CountItems(); i++) {
			BPose* pose = selection->ItemAt(i);
			if (pose != NULL && pose->TargetModel() != NULL)
				notice.AddRef("refs", pose->TargetModel()->EntryRef());
		}
		if (!notice.HasRef("refs")) {
			const int32 count = std::min(view->CountItems(), (int32)2000);
			for (int32 i = 0; i < count; i++) {
				BPose* pose = view->PoseAtIndex(i);
				if (pose != NULL && pose->TargetModel() != NULL)
					notice.AddRef("shown", pose->TargetModel()->EntryRef());
			}
		}
	}

	std::string state(notice.FlattenedSize(), '\0');
	if (notice.Flatten(&state[0], state.size()) != B_OK || (!always && state == sReported))
		return;
	sReported = state;
	SendNotices(sen::cmd::kSelectionNotice, &notice);
}


/** The observer that asked for a file is told when it is selected: its window may not be the active one, and the folder may still be read. */
void
TTracker::SenAwaitShown(const BMessage* message)
{
	entry_ref file;
	node_ref node;
	if (message->FindRef("refs", &file) != B_OK || BEntry(&file).GetNodeRef(&node) != B_OK)
		return;

	bool shown = false;
	{
		AutoLock<WindowList> lock(&fWindowList);
		for (int32 i = 0; !shown && i < fWindowList.CountItems(); i++) {
			BContainerWindow* window = dynamic_cast<BContainerWindow*>(fWindowList.ItemAt(i));
			if (window == NULL)
				continue;
			AutoLock<BWindow> windowLock(window);
			PoseList* selection = windowLock.IsLocked() && window->PoseView() != NULL ? window->PoseView()->SelectionList() : NULL;
			for (int32 j = 0; selection != NULL && j < selection->CountItems(); j++) {
				BPose* pose = selection->ItemAt(j);
				if (pose != NULL && pose->TargetModel() != NULL && *pose->TargetModel()->NodeRef() == node) {
					BAutolock used(sSelectionLock);
					sUsedWindow = BMessenger(window);
					shown = true;
				}
			}
		}
	}

	if (shown) {
		SenReportSelection(true);
		return;
	}
	const int32 tries = message->GetInt32("tries", 0);
	if (tries > 0) {
		BMessage again(*message);
		again.ReplaceInt32("tries", tries - 1);
		BMessageRunner::StartSending(be_app_messenger, &again, 200000, 1);
	}
}


void
TTracker::SenShowFile(const entry_ref* file)
{
	BEntry entry(file), parent;
	entry_ref folder;
	node_ref node, folderNode;
	if (entry.GetNodeRef(&node) != B_OK || entry.GetParent(&parent) != B_OK || parent.GetRef(&folder) != B_OK || parent.GetNodeRef(&folderNode) != B_OK)
		return;

	BMessage await(kSenAwaitShown);
	await.AddRef("refs", file);
	await.AddInt32("tries", 25);
	BMessageRunner::StartSending(be_app_messenger, &await, 200000, 1);

	BMessenger used;
	{
		BAutolock lock(sSelectionLock);
		used = sUsedWindow;
	}

	// With "single window browse" the window that is used shows the folder; else a folder has its own window (opened, or the open one comes forward)
	if (TrackerSettings().SingleWindowBrowse()) {
		AutoLock<WindowList> lock(&fWindowList);
		if (FindContainerWindow(&folderNode) == NULL) {
			for (int32 i = fWindowList.CountItems() - 1; i >= 0; i--) {
				BContainerWindow* window = dynamic_cast<BContainerWindow*>(fWindowList.ItemAt(i));
				// (a plain folder window: not the Desktop, not a query or an Open With window)
				if (window == NULL || !(BMessenger(window) == used))
					continue;
				AutoLock<BWindow> windowLock(window);
				Model* model = windowLock.IsLocked() ? window->TargetModel() : NULL;
				if (model == NULL || model->IsDesktop() || !model->IsDirectory())
					break;
				BMessage show(kSwitchDirectory);
				show.AddRef("refs", &folder);
				window->PostMessage(&show);
				window->Activate();
				node_ref none;
				SelectChildInParentSoon(&folder, &node, &none);
				return;
			}
		}
	}

	BMessage open(B_REFS_RECEIVED);
	open.AddRef("refs", &folder);
	open.AddData("nodeRefToSelect", B_RAW_TYPE, &node, sizeof(node_ref));
	PostMessage(&open);
}


bool
TTracker::HandleSenMessage(BMessage* message)
{
	if (message->what == kSenCheckSelection) {
		atomic_set(&sCheckPending, 0);
		SenReportSelection(false);
		return true;
	}
	if (message->what == kSenAwaitShown) {
		SenAwaitShown(message);
		return true;
	}
	if (message->what == sen::cmd::kReportSelection) {
		SenReportSelection(true);
		return true;
	}
	if (message->what == sen::cmd::kShowFile) {
		entry_ref file;
		if (message->FindRef("refs", &file) == B_OK)
			SenShowFile(&file);
		return true;
	}

	if (message->what == sen::cmd::kGetSelection) {
		// the files that are selected in the window of Tracker that is active (the graph of SEN is centred on the first)
		BMessage reply(B_REPLY);
		{
			AutoLock<WindowList> lock(&fWindowList);
			for (int32 i = 0; i < fWindowList.CountItems(); i++) {
				BContainerWindow* window = dynamic_cast<BContainerWindow*>(fWindowList.ItemAt(i));
				if (window == NULL || !window->IsActive())
					continue;
				AutoLock<BWindow> windowLock(window);
				if (!windowLock.IsLocked() || window->PoseView() == NULL)
					continue;
				PoseList* selection = window->PoseView()->SelectionList();
				for (int32 j = 0; selection != NULL && j < selection->CountItems(); j++) {
					BPose* pose = selection->ItemAt(j);
					if (pose != NULL && pose->TargetModel() != NULL)
						reply.AddRef("refs", pose->TargetModel()->EntryRef());
				}
				break;
			}
		}
		message->SendReply(&reply);
		return true;
	}

	// "Open related..." itself (the menu, or its shortcut) opens all the relations of the file in one folder, as the menu of a folder opens the folder
	// with everything in it; the menus of the types open one type
	if (message->what == kOpenRelations && message->HasRef(sen::key::kSourceRef))
		message->what = sen::cmd::kOpenAllRelationsView;

	if (message->what == sen::cmd::kOpenAllRelationsView) {
		// all outgoing relations of the file in one folder
		entry_ref source, folderRef;
		status_t result = message->FindRef(sen::key::kSourceRef, &source);
		if (result == B_OK) {
			// (with a group: only the relations of that group, the ones of the submenu of the same name; the menu path names the view)
			const char* group = message->GetString(sen::conf::kGroup, NULL);
			BString menuPath("all");
			if (group != NULL && group[0] != '\0')
				menuPath << "/" << group;
			BString viewId;
			TrackerSenRelations::ViewId(source, menuPath.String(), &viewId);
			result = TrackerSenRelations::MaterializeAll(source, viewId.String(), &folderRef, message->GetString(sen::conf::kGroup, NULL));
		}
		if (result == B_OK) {
			BMessage* open = new BMessage(B_REFS_RECEIVED);
			open->AddRef("refs", &folderRef);
			be_app_messenger.SendMessage(open);
		} else {
			PRINT(("could not show all relations: %s\n", strerror(result)));
		}
		return true;
	}

	if (message->what == sen::cmd::kOpenRelationsOfType) {
		// from the SEN server (a classification was chosen in its menu): the folder of the relations of one type of a file, without a menu that
		// made it; the answer says whether it is open
		entry_ref source, typeDir;
		BString relationType;
		status_t result = message->FindRef(sen::key::kSourceRef, &source);
		if (result == B_OK && !message->HasString(sen::key::kRelationType)) {
			// no type: the folder of all the relation types of the file, as "Open related..." opens it
			ShowRelationsInTracker(source);
			BMessage reply(B_REPLY);
			reply.AddInt32(sen::key::kResult, B_OK);
			message->SendReply(&reply);
			return true;
		}
		if (result == B_OK)
			result = message->FindString(sen::key::kRelationType, &relationType);
		if (result == B_OK) {
			BString viewId;
			TrackerSenRelations::ViewId(source, relationType.String(), &viewId);
			result = TrackerSenRelations::MaterializeFilesWith(source, viewId.String(), relationType.String(), &typeDir);
			if (result == B_NOT_SUPPORTED)
				result = TrackerSenRelations::MaterializeType(source, viewId.String(), relationType.String(), &typeDir);
		}
		if (result == B_OK) {
			BMessage* open = new BMessage(B_REFS_RECEIVED);
			open->AddRef("refs", &typeDir);
			be_app_messenger.SendMessage(open);
		}
		BMessage reply(B_REPLY);
		reply.AddInt32(sen::key::kResult, result);
		message->SendReply(&reply);
		return true;
	}

	if (message->what == sen::cmd::kOpenRelationTargetView) {
		// Note: we need to differentiate between invoking the menu (to open targets in a Tracker relation view)
		//       vs invoking the relation from the menu itself
		if ((modifiers() & B_OPTION_KEY) != 0) {
			// handle as normal ref to be opened through sen::cmd::kOpenRelationTarget
			// (intercepted to be enriched with SEN relation properties as args)
			message->what = sen::cmd::kOpenRelationTarget;
			PRINT(("TrackerSen: switch from open menu -> open target.\n"));
		}
	}

	switch (message->what) {
		case kNewAssociation:
			PRINT(("TrackerSen::AssociateWith()  called\n"));
			break;
		case kOpenRelations:				// menu itself was invoked, adjust command for later processing below
		case kOpenSelfRelations: {			// fallthrough
			PRINT(("TrackerSen::Open top-level relation view.\n"));
			message->what = sen::cmd::kOpenRelationView;
			break;
		}
		case sen::cmd::kOpenRelationTarget: {
			PRINT(("TrackerSen::sen::cmd::kOpenRelationTarget\n"));

			// get SEN relation type, if the msg comes from SEN it is required.
			BString relationType;
			status_t result = message->FindString(sen::key::kRelationType, &relationType);

			if (result != B_OK) {
				PRINT(("could not find SEN relationType, aborting: %s",
					strerror(result) ));

				return true;	// we are done
			}

			entry_ref srcRef;
			entry_ref targetRef;
			entry_ref senHandlerRef;

			result = message->FindRef(sen::key::kSourceRef, &srcRef);
			if (result != B_OK) {
				PRINT(("could not find source ref, aborting: %s",
					strerror(result) ));

				return true;	// we are done
			}

			BMessage relationProperties;

			// relation properties act as arguments for launch app
			result = message->FindMessage(sen::key::kRelationProperties, &relationProperties);
			if (result != B_OK) {
				if (result != B_NAME_NOT_FOUND) {
					PRINT(("error getting relation properties from refs msg: %s\n", strerror(result)));
					return true;
				}
			}

			PRINT(("got relation properties:\n"));
			relationProperties.PrintToStream();

			// the config of the relation: in the context of the menu that this item was made in (and so are all the others of the menu),
			// or, for an item that has no context, brought by the item
			BMessage relationConfig;

			RelationContextRef context = RelationContexts::Find(message);
			if (context != NULL && context->FindConfig(relationType.String(), &relationConfig))
				result = B_OK;
			else
				result = message->FindMessage(sen::key::kRelationConfig, &relationConfig);
			if (result != B_OK) {
				PRINT(("could not get relation config for type %s: %s\n", relationType.String(), strerror(result) ));
				return true;	// abort
			}

			// a pending item of a lazy relation (a cited work that is no entity yet): its entity is made and opened (the source is the file of the menu)
			if (message->GetBool(TrackerSenRelations::kPendingItem, false)) {
				TrackerSenRelations::OpenItemAsEntity(srcRef, relationType.String(), relationProperties);
				return true;
			}

			// (an item of a list of targets that a menu made from the answer of the server is the target itself, whatever the relation says about itself: Composition)
			bool selfRelation = relationConfig.GetBool(sen::conf::kSelf, false) && !message->GetBool(TrackerSenRelations::kTargetItem, false);

			PRINT(("got relation config for type %s (is %s)\n",
				relationType.String(), (selfRelation ? "SELF" : "NORMAL") ));

			PRINT(("relationConfig is:\n"));
			relationConfig.PrintToStream();

			// an item of a relation whose items stand for entities (an event of a calendar) is opened as that entity, as the item of a relation folder is: not the calendar that it is a part of
			// (the relation type says what its items stand for, or the item does: a work that a bibliography lists)
			BString materialiseAs(relationProperties.GetString(sen::conf::kMaterialiseAs, relationConfig.GetString(sen::conf::kMaterialiseAs, "")));
			if (selfRelation && !materialiseAs.IsEmpty()) {
				TrackerSenRelations::OpenItemAsEntity(srcRef, relationType.String(), relationProperties);
				return true;
			}

			if (selfRelation) {
				PRINT(("resolving SELF relation...\n"));

				// get SEN relation handler for navigation from relation type's default app
				BMimeType senHandlerMime(relationType);
				if (! senHandlerMime.IsValid()) {
					PRINT(("error accessing MIME type for relation %s, opening as normal ref.\n", relationType.String()));
					return true;
				}

				char prefAppSig[B_MIME_TYPE_LENGTH];
				result = senHandlerMime.GetPreferredApp(prefAppSig);
				if (result != B_OK) {
					//todo: have SEN search for supporting plugins and let user choose, then set as preferred app
					//      like OpenWith behavior.
					PRINT(("could not find preferred app for handling relation %s: %s\n",
							relationType.String(), strerror(result)));

					return true;
				}

				result = be_roster->FindApp(prefAppSig, &senHandlerRef);
				if (result != B_OK) {
					PRINT(("could not resolve relation handler with signature %s, falling back to normal launch.\n",
							relationType.String()));

					return true;
				}

				// self relation has target == source ref
				targetRef = srcRef;
			} else {	// normal relation
				// and pass on parameters from attribute properties
				BString srcId, targetId;

				if (TrackerSenRelations::ResolveRelation(&srcRef, &srcId, &targetId)) {
					// the file of a relation in a relation view: it knows its target
					PRINT(("resolved SEN Relation target %s for ref %s\n", targetId.String(), srcRef.name));

					result = PrepareLaunchTarget(&srcRef, targetId.String(), &targetRef, &relationProperties);
					if (result != B_OK) {
						PRINT(("failed to resolve relation target for ref %s: %s\n", srcRef.name, strerror(result)));
						return true;
					}
				} else {
					// an item of the menu of the relation: its ref is the target itself (no file of a relation), what is known of the relation
					// is in the properties of the item
					PRINT(("no relation file, %s is the target itself.\n", srcRef.name));
					targetRef = srcRef;
				}

				// The type of the target: what the relation says its items stand for (SEN:materialiseAs), else the one that the file of the relation carries in META:TYPE (its technical
				// type is the relation, it carries the properties; its META:TYPE is the type of the target, see WriteTargetRelations), else the target says it itself. It is passed on, so
				// that the navigator opens the target as that type, not as the format of its file.
				BString targetType;
				if (relationConfig.FindString(sen::conf::kMaterialiseAs, &targetType) != B_OK || targetType.IsEmpty()) {
					targetType.SetTo("");
					BNode fileOfRelation(&srcRef);
					char srcType[B_MIME_TYPE_LENGTH];
					if (fileOfRelation.InitCheck() == B_OK && BNodeInfo(&fileOfRelation).GetType(srcType) == B_OK && strncmp(srcType, "relation/", 9) == 0)
						fileOfRelation.ReadAttrString(sen::attr::kType, &targetType);
				}
				if (!targetType.IsEmpty()) {
					message->RemoveName(sen::key::kTargetType);
					message->AddString(sen::key::kTargetType, targetType);
				}

				// the navigator of the relation type if it has one (not Tracker: that is what opens any file),
				// else the default app of the target, of the type that it is opened as
				char navigatorSig[B_MIME_TYPE_LENGTH];
				result = B_ERROR;
				if (BMimeType(relationType.String()).GetPreferredApp(navigatorSig) == B_OK
						&& strcasecmp(navigatorSig, kTrackerSignature) != 0) {
					result = be_roster->FindApp(navigatorSig, &senHandlerRef);
				}
				if (result != B_OK && !targetType.IsEmpty() && BMimeType(targetType.String()).IsInstalled())
					result = be_roster->FindApp(targetType.String(), &senHandlerRef);
				if (result != B_OK)
					result = be_roster->FindApp(&targetRef, &senHandlerRef);
				if (result != B_OK) {
					PRINT(("failed to find default app for ref %s: %s\n", targetRef.name, strerror(result)));
					return true;
				}
			}

			PRINT(("opening relation target %s for srcRef %s with SEN navigator %s\n",
				targetRef.name, srcRef.name, senHandlerRef.name));

			// open as normal refs with SEN relation handler and pass in targetRef as argument
			message->what = B_REFS_RECEIVED;
			message->RemoveName(sen::key::kSourceRef);
			message->AddRef("refs", &targetRef);

			TrackerLaunch(&senHandlerRef, message, true);

			return true;
		}
		case sen::cmd::kOpenRelationTargetView:	{ // coming from the (sub)menu actions
			PRINT(("TrackerSen::Open (Self) Relations as target view.\n"));
			break;
		}
		case sen::cmd::kRelationsGetNewTarget:
			PRINT(("TrackerSen::get NEW target template called.\n"));
			break;

		case sensei::cmd::kExtract:
			PRINT(("TrackerSen::SENSEI extract called.\n"));
			break;

		case sensei::cmd::kEnrich:
			PRINT(("TrackerSen::SENSEI enrich called.\n"));
			break;

		case sensei::cmd::kIdentify:
			PRINT(("TrackerSen::SENSEI identify called.\n"));
			break;

		case sensei::cmd::kNavigate:
			PRINT(("TrackerSen::SENSEI navigate called.\n"));
			break;

		default:
			// not a SEN command message, handle as normal
			return false;
	}

	// a selection of several files: the folder of each of them (what the menu showed fits all of them)
	if (message->what == sen::cmd::kOpenRelationView || message->what == sen::cmd::kOpenRelationTargetView) {
		int32 sourceCount = 0;
		message->GetInfo(sen::key::kSourceRef, NULL, &sourceCount);
		if (sourceCount > 1) {
			OpenRelationFoldersOfSelection(message);
			return true;
		}
	}

	// handle SEN command messages
	status_t result = B_OK;
	entry_ref relationDirRef;

	switch (message->what) {
		case sen::cmd::kOpenRelationView:
		{
			result = PrepareRelationFolder(message, &relationDirRef);
			break;
		}
		case sen::cmd::kOpenRelationTargetView:
		{
			result = PrepareRelationTargetFolder(message, &relationDirRef);
			break;
		}
		case sen::cmd::kRelationsGetNewTarget:
		{
			BString relationType;
			result = message->FindString(sen::key::kRelationType, &relationType);
			if (result != B_OK) {
				PRINT(("could not find relation type: %s\n", strerror(result) ));
				return true;	// abort
			}

			BString targetType;
			result = message->FindString(sen::key::kTargetType, &targetType);
			if (result != B_OK) {
				PRINT(("could not find target type: %s\n", strerror(result) ));
				return true;	// abort
			}

			entry_ref sourceRef;
			result = message->FindRef(sen::key::kSourceRef, &sourceRef);
			if (result != B_OK) {
				PRINT(("could not get source ref: %s\n", strerror(result) ));
				return true;	// abort
			}
			// (a selection of several files: the relation is made at each of them, to the same new target)
			std::vector<entry_ref> allSources;
			entry_ref eachSource;
			for (int32 index = 0; message->FindRef(sen::key::kSourceRef, index, &eachSource) == B_OK; index++)
				allSources.push_back(eachSource);

			entry_ref targetRef;
			result = message->FindRef(sen::key::kTargetRef, &targetRef);

			if (result != B_OK) {
				if (result == B_NAME_NOT_FOUND && targetType.StartsWith(sen::mime::kClassificationPrefix)) {
					result = CreateNewAssociationEntity(targetType.String(), &targetRef);

					if (result == B_OK) {
						PRINT(("adding new association entity instance '%s' for association '%s' of type '%s'\n",
						BPath(&targetRef).Path(), relationType.String(), targetType.String() ));

						// show in target location (SEN context config) in Tracker for editing name
						EditNewEntity(&targetRef);

						// add a relation to new or existing association meta entity
						PRINT(("adding relation '%s' to entity instance '%s' of type %s\n",
							relationType.String(), BPath(&targetRef).Path(), targetType.String() ));

						// send as SEN scripting message to add relation of desired type
						BMessenger senMsgr(sen::kServerSignature);
						for (const entry_ref& source : allSources) {
							BMessage addRelationMsg(sen::cmd::kRelationAdd);
							addRelationMsg.AddString(sen::key::kRelationType, relationType);
							addRelationMsg.AddString(sen::key::kTargetType, targetType);
							addRelationMsg.AddRef(sen::key::kSourceRef, &source);
							addRelationMsg.AddRef(sen::key::kTargetRef, &targetRef);

							addRelationMsg.PrintToStream();

							if (senMsgr.IsValid()) {
								senMsgr.SendMessage(&addRelationMsg);
							} else {
								PRINT(("could not reach sen_server.\n"));
							}
						}
					} else {
						return true;	// bail out
					}
				} else {
					PRINT(("could not get target ref: %s\n", strerror(result) ));
					return true;	// abort
				}
			} else { // new from template with existing targetRef
				// with Shift held the relation gets a label (as when files are dropped on others): asked for before the file is made
				if ((modifiers() & B_SHIFT_KEY) != 0) {
					BString relationName(relationType);
					RelationContextRef context = RelationContexts::Find(message);
					BMessage relationConfig;
					if (context != NULL && context->FindConfig(relationType.String(), &relationConfig))
						relationName = relationConfig.GetString(sen::key::kRelationName, relationType.String());
					BString label;
					if (!PromptForRelationLabel(relationName.String(), &label))
						return true;	// cancelled: nothing is created
					if (!label.IsEmpty()) {
						BMessage properties;
						properties.AddString(sen::attr::kRelationLabel, label);
						message->AddMessage(sen::key::kRelationProperties, &properties);
					}
				}

				// forward to Tracker like "New from Template"
				message->what = kNewEntryFromTemplate;
				message->AddRef("refs_template", &targetRef);

				// redirect new templates message and finish processing
				if (message->what == kNewEntryFromTemplate) {
					BMessenger poseViewMsgr;
					result = message->FindMessenger("TrackerViewToken", &poseViewMsgr);
					if (result == B_OK) {
						// redirect back to original PoseView to create new
						// relation target just like new file from Template
						// Note: relation has to be added there, as our targetRef
						//       is copied to a new file first.
						poseViewMsgr.SendMessage(message);
					} else {
						PRINT(("could not get PostView messenger, cannot forward as 'create new from temmplate': %s\n",
						strerror(result) ));
					}
				}
			}
			// done
			return true;
		}
		default:
		{
			PRINT(("unknown SEN message %u, ignoring.\n", message->what));
			return false;
		}
	}
	if (result == B_OK) {
		// done handling message, send as refs to Tracker for opening relation view
		BMessage* trackerOpenDir = new BMessage(B_REFS_RECEIVED);
		trackerOpenDir->AddRef("refs", &relationDirRef);

		PRINT(("open Tracker relation dir:\n"));
		trackerOpenDir->PrintToStream();

		be_app_messenger.SendMessage(trackerOpenDir);
	} else {
		PRINT(("error opening relation view: %s\n", strerror(result)));
	}

	// just indicates we are done and no further processing by the caller is needed.
	return true;
}

/** whether a file has relations of a type (the answer of the SEN server for that file alone) */
static bool
HasRelationsOfType(const entry_ref& source, const char* relationType)
{
	BMessenger server(sen::kServerSignature);
	BMessage ask(sen::cmd::kRelationsGet), reply;
	ask.AddRef(sen::key::kSourceRef, &source);
	ask.AddString(sen::key::kRelationType, relationType);
	ask.AddBool(sen::key::kNoQuestion, true);
	return server.IsValid() && server.SendMessage(&ask, &reply, 5000000, 5000000) == B_OK && reply.GetInt32("count", 0) > 0;
}


/**
 * "Open related (common)": one folder for the selection, with what the files have in common (the relation type that was chosen: the targets of all the files,
 * each once; for all the types: a folder for each type that fits all of them). The types fit all the files by the sourceTypes and targetTypes that their
 * definitions name: the SEN server filtered the menu with them and answers for several files with the union of the targets.
 */
static status_t
PrepareCommonRelationFolder(BMessage* message, entry_ref* folderRef)
{
	std::vector<entry_ref> sources;
	entry_ref source;
	for (int32 index = 0; message->FindRef(sen::key::kSourceRef, index, &source) == B_OK; index++)
		sources.push_back(source);

	BString viewId;

	if (message->what == sen::cmd::kOpenRelationTargetView) {
		const char* relationType = NULL;
		if (message->FindString(sen::key::kRelationType, &relationType) != B_OK)
			return B_BAD_VALUE;
		TrackerSenRelations::ViewIdOfSelection(sources, relationType, &viewId);
		return TrackerSenRelations::MaterializeTypeOfSelection(sources, viewId.String(), relationType, folderRef);
	}
	TrackerSenRelations::ViewIdOfSelection(sources, "types", &viewId);

	// the folder of all the types: the types that the menu showed, each as a folder of its own in the folder of the view
	RelationContextRef context = RelationContexts::Find(message);
	if (context == NULL)
		return B_NAME_NOT_FOUND;
	entry_ref typeFolder;
	bool any = false;
	for (int32 index = 0; index < context->relations.CountStrings(); index++) {
		// (not the remote ones: each file would ask a service on the internet)
		BMessage typeConfig;
		if (context->FindConfig(context->relations.StringAt(index).String(), &typeConfig) && typeConfig.GetBool(sen::conf::kRemote, false))
			continue;
		if (TrackerSenRelations::MaterializeTypeOfSelection(sources, viewId.String(), context->relations.StringAt(index).String(), &typeFolder) == B_OK)
			any = true;
	}
	if (!any)
		return B_NAME_NOT_FOUND;

	BEntry typeEntry(&typeFolder), root;
	status_t result = typeEntry.GetParent(&root);
	if (result == B_OK)
		result = root.GetRef(folderRef);
	if (result != B_OK)
		return result;

	BString title = TrackerSenRelations::RelationTypesTitle(TrackerSenRelations::FilesInCommon(sources.size()));
	BNode(&root).WriteAttrString(sen::attr::kFolderName, &title);

	RelationFolders::FolderInfo info;
	if (root.GetNodeRef(&info.node) == B_OK) {
		info.ref = *folderRef;
		info.viewId = viewId;
		info.common = true;
		RelationFolders::Instance().RegisterFolder(info);
	}
	return B_OK;
}


/**
 * "Open related" for a selection of several files: the folder of each of them, in a window of its own (a folder is the relations of one file, and a file can
 * be dropped into it to relate it). A file that has no relations of the chosen type gets no window.
 */
void TTracker::OpenRelationFoldersOfSelection(BMessage* message)
{
	// with Shift ("Open related (common)"): one folder for all of them
	if ((modifiers() & B_SHIFT_KEY) != 0) {
		entry_ref folder;
		status_t result = PrepareCommonRelationFolder(message, &folder);
		if (result != B_OK) {
			PRINT(("error opening the common relation view: %s\n", strerror(result)));
			return;
		}
		BMessage* open = new BMessage(B_REFS_RECEIVED);
		open->AddRef("refs", &folder);
		be_app_messenger.SendMessage(open);
		return;
	}

	const char* relationType = NULL;
	bool ofType = message->what == sen::cmd::kOpenRelationTargetView && message->FindString(sen::key::kRelationType, &relationType) == B_OK;

	entry_ref source;
	for (int32 index = 0; message->FindRef(sen::key::kSourceRef, index, &source) == B_OK; index++) {
		if (ofType && !HasRelationsOfType(source, relationType))
			continue;

		BMessage single(*message);
		single.RemoveName(sen::key::kSourceRef);
		single.AddRef(sen::key::kSourceRef, &source);
		// (the ID of the message is that of the first file)
		single.RemoveName(sen::key::kSourceId);
		BString id;
		if (BNode(&source).ReadAttrString(sen::attr::kId, &id) == B_OK && !id.IsEmpty())
			single.AddString(sen::key::kSourceId, id);

		entry_ref folder;
		status_t result = message->what == sen::cmd::kOpenRelationView ? PrepareRelationFolder(&single, &folder)
			: PrepareRelationTargetFolder(&single, &folder);
		if (result != B_OK) {
			PRINT(("error opening the relation view of %s: %s\n", source.name, strerror(result)));
			continue;
		}
		BMessage* open = new BMessage(B_REFS_RECEIVED);
		open->AddRef("refs", &folder);
		be_app_messenger.SendMessage(open);
	}
}


status_t TTracker::CreateNewAssociationEntity(const char* associationEntityType, entry_ref* targetRef)
{
	// create a new association/meta entity instance for the given target (association) type
	BMessage msgGetClassEntity(sen::cmd::kClassificationAdd);
	msgGetClassEntity.AddString(sen::key::kType, associationEntityType);

	BString newClass("New ");
	BMimeType classMime(associationEntityType);
	status_t result = classMime.InitCheck();
	if (result == B_OK) {
		char label[B_MIME_TYPE_LENGTH];
		classMime.GetShortDescription(label);
		newClass << label;
	} else {
		PRINT(("could not get MIME type for target type %s: %s\n", associationEntityType, strerror(result) ));
		newClass << "(Unknown classification type)";
	}
	msgGetClassEntity.AddString(sen::key::kName, newClass);

	// it is made where the work is done: in the current context
	std::vector<std::string> contexts;
	std::string currentContext;
	sen::contexts::List(&contexts, &currentContext);
	msgGetClassEntity.AddString(sen::key::kContext, currentContext.c_str());

	BMessage msgClassReply;
	BMessenger senMsgr(sen::kServerSignature);

	// (every call to the server has a timeout: a server that is quitting or stuck must not hold up the thread of this one, which would then not answer the request to quit)
	result = senMsgr.SendMessage(&msgGetClassEntity, &msgClassReply, 5000000, 5000000);
	status_t status = msgClassReply.GetInt32(sen::key::kResult, B_OK);

	if (result != B_OK || status != B_OK) {
		PRINT(("error creating new ref from type %s: %s, return status was: %s\n",
			associationEntityType, strerror(result), strerror(status) ));

		return true;
	}

	PRINT(("got reply from create classification:\n"));
	msgClassReply.PrintToStream();

	result = msgClassReply.FindRef("refs", targetRef);
	if (result == B_OK) {
		PRINT(("got new meta entity instance '%s' of type '%s' in %s.\n",
			targetRef->name, associationEntityType, BPath(targetRef).Path() ));
	} else {
		PRINT(("could not find ref for new classification entity in reply: %s\n", strerror(result) ));
	}

	return result;
}

status_t TTracker::EditNewEntity(const entry_ref* ref)
{
	// get parent dir of association entity in SEN config path
	BEntry classEntry(ref);
	BEntry classDirEntry;

	status_t result = classEntry.GetParent(&classDirEntry);

	if (result == B_OK) {
		// switch to new PoseView in context config of the newly created item
		if (result == B_OK) {
			entry_ref classDirRef;
			result = classDirEntry.GetRef(&classDirRef);

			node_ref nodeToSelect;
			if (result == B_OK)
				result = classEntry.GetNodeRef(&nodeToSelect);

			if (result == B_OK) {
				// send to Tracker and open the relevant context config directory
				BMessage message(B_REFS_RECEIVED);
				message.AddRef("refs", &classDirRef);

				// select and start editing the newly created item
				result = message.AddData("nodeRefToSelect", B_RAW_TYPE,
										(const void*) &nodeToSelect, sizeof(node_ref));
				// same node, easier to work with existing Tracker OpenRef this way
				if (result == B_OK)
					result = message.AddData("nodeRefToEdit", B_RAW_TYPE,
										(const void*) &nodeToSelect, sizeof(node_ref));

				if (result == B_OK) {
					// post to Tracker as refs_received
					return be_app->PostMessage(&message);
				}
			}
		}
	}

	return result;
}

/**
 * An ontology (a file of its own type, in the folder of the ontologies of SEN) is shown as a folder, that of its Dependency relations: what it defines
 * and what it needs. That is what opening it does, instead of what its type is for (FileTypes, with one of the types that it defines). For now every
 * ontology is shown so, it is a type of our own; what a type shows when it is opened could be a setting of its own later.
 * Returns false (nothing is done) for any other file, and when the relations cannot be shown (no SEN server): it is opened as any file then.
 */
bool
TTracker::OpenOntologyAsFolder(const entry_ref* ref)
{
	char type[B_MIME_TYPE_LENGTH];
	BNode node(ref);
	if (node.InitCheck() != B_OK || BNodeInfo(&node).GetType(type) != B_OK
			|| strcasecmp(type, sen::mime::kOntology) != 0) {
		return false;
	}

	BString viewId;
	TrackerSenRelations::ViewId(*ref, sen::onto::core::mime::kDependency, &viewId);
	entry_ref folderRef;
	status_t result = TrackerSenRelations::MaterializeType(*ref, viewId.String(), sen::onto::core::mime::kDependency, &folderRef);
	if (result != B_OK) {
		PRINT(("could not show the relations of the ontology %s: %s\n", ref->name, strerror(result)));
		return false;
	}

	BMessage* open = new BMessage(B_REFS_RECEIVED);
	open->AddRef("refs", &folderRef);
	be_app_messenger.SendMessage(open);
	return true;
}


/**
 * A file of an entity type of SEN (its semantic type in META:TYPE, entity/x-vnd.sen-labs.entity.person) opens with the application of that type, also when its file type is another one:
 * a person that was made by the People of Haiku is application/x-person, and People shows its own attributes only, none of those of SEN. Returns false (nothing is done) for any other
 * file, for one that has the same type in both, for the file of a relation (its navigator opens the target), and for a type that has no application: it is opened as any file then.
 */
bool
TTracker::OpenBySemanticType(const entry_ref* ref)
{
	BNode node(ref);
	BString semanticType;
	if (node.InitCheck() != B_OK || node.ReadAttrString(sen::attr::kType, &semanticType) != B_OK || !semanticType.StartsWith("entity/"))
		return false;
	char fileType[B_MIME_TYPE_LENGTH];
	if (BNodeInfo(&node).GetType(fileType) == B_OK && (strcasecmp(fileType, semanticType.String()) == 0 || strncmp(fileType, "relation/", 9) == 0))
		return false;		// (the file of a relation has the type of its target in META:TYPE, but it is opened by the navigator of the relation, which opens the target)

	// (the application that the roster finds for the type: its preferred one, else one that says it handles the type: the type of an entity has no preferred application, Shoji handles it)
	BMimeType type(semanticType.String());
	entry_ref application;
	if (!type.IsInstalled() || be_roster->FindApp(semanticType.String(), &application) != B_OK)
		return false;
	char signature[B_MIME_TYPE_LENGTH] = "";
	BFile applicationFile(&application, B_READ_ONLY);
	BAppFileInfo(&applicationFile).GetSignature(signature);
	if (strcasecmp(signature, kTrackerSignature) == 0)
		return false;		// (Tracker itself: nothing better than the normal way)

	BMessage refs(B_REFS_RECEIVED);
	refs.AddRef("refs", ref);
	return TrackerLaunch(&application, &refs, true) == B_OK;
}


status_t TTracker::PrepareLaunchTarget(
	const entry_ref* srcRef, const char* targetId, entry_ref* targetRef, BMessage* params)
{
	// get relation target by ID from SEN server
	BMessenger senMessenger(sen::kServerSignature);
	BMessage queryTargetRefMsg(sen::cmd::kQueryRefForId);
	queryTargetRefMsg.AddString(sen::attr::kId, targetId);

	BMessage reply;
	senMessenger.SendMessage(&queryTargetRefMsg, &reply, 5000000, 5000000);

	status_t result = reply.FindRef("ref", targetRef);
	if (result == B_OK) {
		PRINT(("got target ref %s\n", targetRef->name));
		result = TrackerSenRelations::ConvertAttributesToMessage(srcRef, params);
	} else {
		ERROR("failed to get ref from reply: %s\n", strerror(result));
	}
	return result;
}

status_t
TTracker::PrepareRelationFolder(BMessage *message, entry_ref* relationDirRef)
{
	entry_ref srcRef;

	status_t result = message->FindRef(sen::key::kSourceRef, &srcRef);
	if (result != B_OK) {
		PRINT(("missing required parameter %s !\n", sen::key::kSourceRef ));
		return result;
	}

	// the relation types and their configs were kept by the menu that made this item (see RelationContext)
	RelationContextRef context = RelationContexts::Find(message);
	if (context == NULL) {
		PRINT(("the context of the menu is gone: open the menu again.\n"));
		return B_NAME_NOT_FOUND;
	}

	// check relations
	BStringList relations(context->relations);
	if (relations.IsEmpty()) {
		// TODO: add default relations from MIME DB so users can add targets!
		PRINT(("no relations to show.\n"));
		return B_OK;
	}

	int32 countRelations = relations.CountStrings();
	PRINT(("got %d relations\n", countRelations) );

	BMessage relationConfigs(context->relationConfigs);

	// every view has its own folder, below the SEN:ID of the file (the inode of the source is not unique across volumes): the same view of the same file
	// is the same folder, it is not made twice
	BString viewId;
	TrackerSenRelations::ViewId(srcRef, "types", &viewId);

	// the source is known by its SEN:ID, files without one by their inode
	BString srcId;
	BNode srcNode(&srcRef);
	if (srcNode.ReadAttrString(sen::attr::kId, &srcId) != B_OK || srcId.IsEmpty()) {
		result = TrackerSenRelations::GetInodeForRef(&srcRef, &srcId);
		if (result != B_OK) {
			PRINT(("failed to create relation folder: %s\n", strerror(result) ));
			return result;
		}
	}

	// create SEN relation folders of relation type, relations are expected to be unique here
	BMessage relationConf;

	for (int rel = 0; rel < countRelations; rel++) {
		const char* relationType = relations.StringAt(rel).String();

		// set name and possibly label from config
		result = relationConfigs.FindMessage(relationType, &relationConf);
		if (result != B_OK) {
			PRINT(("could not find relation config for type %s, skipping.\n", relationType));
			continue;
		}
		// the relations are shown as files, one per relation (stored or worked out when asked for). Not those that ask a service on the internet
		// (remote): their folder stays a placeholder here, the one of the relation itself asks for them
		result = relationConf.GetBool(sen::conf::kRemote, false) ? B_NOT_SUPPORTED
			: TrackerSenRelations::MaterializeType(srcRef, viewId.String(), relationType, relationDirRef);
		if (result == B_NOT_SUPPORTED) {
			result = TrackerSenRelations::CreateRelationDirectory(viewId.String(), srcId.String(), TrackerSenRelations::DisplayNameOf(srcRef).String(), relationType,
				&relationConf, relationDirRef);
			// the folder of a relation that asks a service on the internet (remote: a spatial one) is empty until it is entered: it is fetched then, as the relations of a document
			// are extracted when its folder is made, but later
			if (result == B_OK && relationConf.GetBool(sen::conf::kRemote, false) && !relationConf.GetBool(sen::conf::kSelf, false))
				TrackerSenRelations::RegisterTypeFolder(srcRef, viewId.String(), relationType, relationConf, srcId.String(), *relationDirRef, true);
		}
		if ((result != B_OK)) {
			PRINT(("could not create directory for relation %s: %s\n", relationType, strerror(result)));
			return result;
		}
		// a self relation (what a document contains) is extracted by its plugin now, so that its folder has the structure to enter (it is not
		// extracted when a folder is entered)
		if (relationConf.GetBool(sen::conf::kSelf, false))
			TrackerSenRelations::MaterializeSelfRelations(srcRef, srcId, relationDirRef);
	}

	// return parent dir that holds all relations
	BEntry relationDirEntry(relationDirRef);
	BEntry rootRelationDirEntry;

	result = relationDirEntry.GetParent(&rootRelationDirEntry);
	if (result == B_OK) {
		result = rootRelationDirEntry.GetRef(relationDirRef);
	}

	// the title of the window of all the types: what the menu shows (the folders are the relation types)
	if (result == B_OK) {
		BNode root(&rootRelationDirEntry);
		BString title = TrackerSenRelations::RelationTypesTitle(TrackerSenRelations::DisplayNameOf(srcRef));
		root.WriteAttrString(sen::attr::kFolderName, &title);
	}

	// the folder of all types takes dropped files as generic relations to them
	if (result == B_OK) {
		RelationFolders::FolderInfo root;
		if (rootRelationDirEntry.GetNodeRef(&root.node) == B_OK) {
			root.ref = *relationDirRef;
			root.sourceRef = srcRef;
			root.sourceId = srcId;
			root.viewId = viewId;
			RelationFolders::Instance().RegisterFolder(root);
		}
	}

	return result;
}

status_t
TTracker::PrepareRelationTargetFolder(BMessage *message, entry_ref* relationDirRef)
{
	entry_ref srcRef;

	status_t result = message->FindRef(sen::key::kSourceRef, &srcRef);
	if (result != B_OK) {
		PRINT(("missing required parameter %s !\n", sen::key::kSourceRef ));
		return result;
	}

	const char* relationType;
	result = message->FindString(sen::key::kRelationType, &relationType);
	if (result != B_OK) {
		PRINT(("missing required parameter %s !\n", sen::key::kRelationType ));
		return result;
	}

	BMessage relationProperties;
	message->FindMessage(sen::key::kRelationProperties, &relationProperties);

	PRINT(("PrepareRelationTargetFolder: got relation target view message:\n"));
	message->PrintToStream();

	// the configs of all relations of the menu, in its context (kept by the menu, see RelationContext), and the selected one
	RelationContextRef context = RelationContexts::Find(message);
	if (context == NULL) {
		PRINT(("the context of the menu is gone: open the menu again.\n"));
		return B_NAME_NOT_FOUND;
	}
	BMessage relationConf;
	if (!context->FindConfig(relationType, &relationConf)) {
		PRINT(("could not get relation config for type %s\n", relationType));
		return B_NAME_NOT_FOUND;
	}

	// the item of the targets of one type, in the menu of the relation
	if (message->HasString(TrackerSenRelations::kTypeGroup))
		return TrackerSenRelations::MaterializeTypeGroup(srcRef, relationType, relationConf, *message, relationDirRef);

	const char* relationName = relationConf.GetString(sen::key::kRelationName);
	// (a relation that says that it is a self relation, but that the menu "Open related" listed from the answer of the server, as Composition, is shown as that list)
	bool isSelf    = relationConf.GetBool(sen::conf::kSelf)
		&& !(message->HasMessage(sen::key::kRelations) && message->HasMessage(sen::key::kIdToRefMap));
	bool isDynamic = relationConf.GetBool(sen::conf::kDynamic);

	PRINT(("selected relation '%s' of type '%s' is %s and %s.\n",
		relationName,
		relationType,
		isSelf ? "reflexive" : "normal",
		isDynamic ? "dynamic": "static"));

	// get SEN:ID of source for normal relations, or the inode for self relations
	BString srcId;
	message->GetString(sen::key::kSourceId, srcId);

	if (srcId.IsEmpty()) {	// e.g. for self relations
		result = TrackerSenRelations::GetInodeForRef(&srcRef, &srcId);
		if (result != B_OK) {
			PRINT(("failed to create relation folder: %s\n", strerror(result) ));
			return result;
		}

		// save ref along with relation files later, since we have no way to lookup the source by inode alone
		relationConf.AddRef(sen::key::kSourceRef, &srcRef);

		if (isSelf) {	// add source as target ref, too, as they are the same
			relationConf.AddRef(sen::key::kTargetRef, &srcRef);
		}
	}
	// add to config for proccessing
	relationConf.AddString(sen::key::kSourceId, srcId);

	BMessage relations;

	if (isSelf) {
		// get all relations for creating complete relation structure, but open only selected relation view later.
		// The tree is in the context, set by the menu when the answer of the server arrived. A click can be faster than the menu (it is
		// built in a thread of its own): then the server is asked now.
		if (!context->GetRoot(&relations)) {
			BMessage request(sen::cmd::kRelationsGetSelf);
			request.AddRef(sen::key::kSourceRef, &srcRef);
			request.AddString(sen::key::kRelationType, relationType);
			const char* plugin;
			if (message->FindString(sensei::key::kPlugin, &plugin) == B_OK)
				request.AddString(sensei::key::kPlugin, plugin);
			if (!context->pluginConfig.IsEmpty())
				request.AddMessage(sensei::key::kPluginConfig, &context->pluginConfig);

			BMessenger server(sen::kServerSignature);
			BMessage answer;
			// (the plugin that works the tree out may take its time: the server gives up on it after 90 s)
			result = server.IsValid() ? server.SendMessage(&request, &answer, 100000000, 100000000) : B_ERROR;
			if (result != B_OK) {
				PRINT(("  X failed to get relation ROOT: %s\n", strerror(result) ));
				return result;
			}
			context->RestrictToNode(&answer);
			context->SetRoot(answer);
			relations = answer;
		}
		if (relations.IsEmpty()) {
			PRINT(("  ? no relations contained in result root.\n"));
			return B_OK;
		}

		PRINT(("  * got relation ROOT, generating self relation view....\n"));

		// get selected item ID from selected relation properties
		const char* itemId = relationProperties.GetString(sen::key::kItemId, "");
		if (strlen(itemId) == 0) {
			PRINT(("  x got no item ID from selection, check.\n"));
		} else {
			PRINT(("  * got item ID %s.\n", itemId));
		}

		relationConf.AddString(sen::key::kItemId, itemId);
		relationConf.AddString(sen::key::kRelationType, relationType);

	} else {
		// the view is made as for the menu of all relations (the files of the relations, which can be edited if they are stored), of the answer that the menu got:
		// it was asked for once (a relation that asks a service on the internet is slow), the menu has the answer. Not when it has pending items (a lazy relation: the works that a
		// paper cites that are no entities yet): the folder asks the server, which makes their entities first.
		BMessage answer;
		const BMessage* menuAnswer = NULL;
		if (message->FindMessage(sen::key::kRelations, &relations) == B_OK && message->HasMessage(sen::key::kIdToRefMap) && !message->HasMessage(sen::key::kPendingItems)) {
			answer.AddMessage(sen::key::kRelations, &relations);
			BMessage part;
			if (message->FindMessage(sen::key::kIdToRefMap, &part) == B_OK)
				answer.AddMessage(sen::key::kIdToRefMap, &part);
			if (message->FindMessage(sen::key::kIdToNameMap, &part) == B_OK)
				answer.AddMessage(sen::key::kIdToNameMap, &part);
			BMessage configs;
			configs.AddMessage(relationType, &relationConf);
			answer.AddMessage(sen::key::kRelationConfigMap, &configs);
			answer.AddString(sen::key::kSourceId, srcId);
			answer.AddInt32(sen::key::kResult, B_OK);
			menuAnswer = &answer;
		}
		BString storedViewId;
		TrackerSenRelations::ViewId(srcRef, relationType, &storedViewId);
		result = TrackerSenRelations::MaterializeType(srcRef, storedViewId.String(), relationType, relationDirRef, menuAnswer);
		if (result == B_OK) {
			// the item of a direction ("contains") opens its folder, which is in the folder of the relation
			const char* direction = message->GetString(sen::key::kItemId, "");
			BString directionName(direction);
			directionName.ReplaceAll('/', '\\');
			BDirectory relationDir(relationDirRef);
			BEntry directionEntry;
			entry_ref directionRef;
			if (direction[0] != '\0' && relationDir.InitCheck() == B_OK && relationDir.FindEntry(directionName.String(), &directionEntry) == B_OK
					&& directionEntry.IsDirectory() && directionEntry.GetRef(&directionRef) == B_OK)
				*relationDirRef = directionRef;
		}
		if (result != B_NOT_SUPPORTED)
			return result;
		// not made as a folder of files (the answer has the tree): as it is
		message->FindMessage(sen::key::kRelations, &relations);
		PRINT(("got relations for type %s for source %s:\n", relationType, srcRef.name));
	}

	// create top-level relation dir for src relation
	// TODO: pass in all configs and handle mixed types properly
	// (a self relation: the view is of the item that was chosen, too, so that two items of one document are two folders)
	BString viewPath(relationType);
	if (isSelf && relationConf.GetString(sen::key::kItemId, "")[0] != '\0')
		viewPath << "/" << relationConf.GetString(sen::key::kItemId, "");
	BString viewId;
	TrackerSenRelations::ViewId(srcRef, viewPath.String(), &viewId);
	result = TrackerSenRelations::CreateRelationDirectory(viewId.String(), srcId.String(), TrackerSenRelations::DisplayNameOf(srcRef).String(), relationType, &relationConf, relationDirRef);
	if ((result != B_OK)) {
		PRINT(("could not create relation target folder: %s\n", strerror(result)));
		return result;
	}

	node_ref folderNode;
	if (BEntry(relationDirRef).GetNodeRef(&folderNode) == B_OK)
		RelationFolders::Instance().FollowSource(folderNode, *relationDirRef, srcRef);

	// reusable optionally recursive part
	result = TrackerSenRelations::WriteTargetRelations(&relations, &relationConf, NULL, relationDirRef);
	if (result != B_OK) {
		PRINT(("could not write relation targets to folder %s: %s\n", relationDirRef->name, strerror(result) ));
		return result;
	}

	PRINT(("finished preparing relation targets folder (struct) with starting path '%s'.\n",
		BPath(relationDirRef).Path() ));

	return result;
}


#include "AkitaUpdateWatcher.h"
#include "SenPrivacyWatcher.h"

void
StartWatchingForPrivacy()
{
	static SenPrivacyWatcher* watcher = NULL;
	if (watcher != NULL)
		return;
	watcher = new SenPrivacyWatcher();
	watcher->Start();
}

void
StartWatchingForAkitaUpdate()
{
	static AkitaUpdateWatcher* watcher = NULL;
	if (watcher != NULL)
		return;
	watcher = new AkitaUpdateWatcher();
	watcher->Start();
}
