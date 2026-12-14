/*
 * SPDX-License-Identifier: MIT
 * SPDX-FileCopyrightText: 2026 SEN Labs e.U.
 */

#include "RelationFolders.h"

#include <Alert.h>
#include <Autolock.h>
#include <Debug.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <Messenger.h>
#include <NodeMonitor.h>
#include <NodeInfo.h>
#include <FindDirectory.h>
#include <Path.h>
#include <Volume.h>

#include <string.h>

#include <algorithm>
#include <thread>
#include <vector>

#include <sen/Sen.h>

#include "TrackerSenLog.h"
#include "TrackerSenRelations.h"

namespace {

/** the server answers within this time, a Tracker window must not hang for longer */
const bigtime_t kServerTimeout = 5000000;
/** a folder of a relation that a plugin works out asks again when it is opened later than this after its last fetch (the plugin keeps the answers of the web services for its own time) */
const bigtime_t kFetchAgainAfter = 5 * 60 * 1000000LL;
/** the attributes that our own writing of a new file causes are ignored for this time */
const bigtime_t kSettleTime = 1500000;

bool
IsIdentityAttribute(const char* name)
{
	return strcmp(name, sen::attr::kRelationSource) == 0
		|| strcmp(name, sen::attr::kRelationTarget) == 0
		|| strcmp(name, sen::attr::kRelationSourceRef) == 0
		|| strcmp(name, sen::attr::kRelationTargetRef) == 0
		|| strcmp(name, sen::key::kRelationId) == 0
		|| strcmp(name, sen::key::kTargetMissing) == 0
		|| strcmp(name, sen::attr::kTo) == 0;
}

/**
 * The source of a folder or entry as it is called now: one that was renamed since (an enrichment names a paper after its title) is found by its SEN:ID.
 */
entry_ref
CurrentSource(const entry_ref& source, const BString& sourceId)
{
	if (BEntry(&source).Exists() || sourceId.IsEmpty())
		return source;
	BMessage ask(sen::cmd::kQueryRefForId), reply;
	ask.AddString(sen::attr::kId, sourceId);
	entry_ref found;
	if (BMessenger(sen::kServerSignature).SendMessage(&ask, &reply, kServerTimeout, kServerTimeout) == B_OK && reply.FindRef("ref", &found) == B_OK)
		return found;
	return source;
}

/**
 * Whether the SEN server offers the relation between two files: the types of the relation name the types of the files that it starts and ends at. Without an
 * answer (no server) it is not refused here: nothing is created then anyway.
 */
bool
Offers(const entry_ref& source, const entry_ref& target, const BString& relationType)
{
	BMessenger server(sen::kServerSignature);
	BMessage ask(sen::cmd::kRelationsGetCompatible), reply;
	ask.AddRef(sen::key::kSourceRef, &source);
	ask.AddRef(sen::key::kTargetRef, &target);
	ask.AddBool(sen::key::kWithConfigs, false);
	if (!server.IsValid() || server.SendMessage(&ask, &reply, 5000000, 5000000) != B_OK)
		return true;
	const char* type;
	for (int32 index = 0; reply.FindString(sen::key::kRelations, index, &type) == B_OK; index++) {
		if (relationType == type)
			return true;
	}
	return false;
}

}	// namespace


/** The node monitor messages of the registered folders, turned into the events of RelationFolders. */
class RelationFolders::Watcher : public BLooper {
public:
	Watcher(RelationFolders* folders)
		:
		BLooper("relation folder watcher"),
		fFolders(folders)
	{
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what != B_NODE_MONITOR) {
			BLooper::MessageReceived(message);
			return;
		}

		node_ref node;
		message->FindInt32("device", &node.device);
		message->FindInt64("node", (int64*) &node.node);

		switch (message->GetInt32("opcode", 0)) {
			case B_ENTRY_REMOVED:
				fFolders->EntryRemoved(node);
				break;

			case B_ENTRY_MOVED:
			{
				int64 from = 0, to = 0;
				message->FindInt64("from directory", &from);
				message->FindInt64("to directory", &to);
				const entry_ref renamed(node.device, (ino_t) to, message->GetString("name", ""));
				fFolders->SourceChanged(node, &renamed);
				if (from == to) {
					fFolders->EntryRenamed(node, message->GetString("name", ""));
				} else {
					node_ref directory(node.device, (ino_t) to);
					fFolders->EntryMoved(node, directory);
				}
				break;
			}

			case B_ATTR_CHANGED:
			{
				const char* attribute = message->GetString("attr", NULL);
				if (attribute != NULL && (strcmp(attribute, "dc:title") == 0 || strcmp(attribute, "META:S:DESC") == 0
						|| strcmp(attribute, "bibo:status") == 0))
					fFolders->SourceChanged(node, NULL);
				fFolders->AttributesChanged(node, attribute);
				break;
			}
		}
	}

private:
	RelationFolders*	fFolders;
};


RelationFolders::RelationFolders()
	:
	fWatcher(NULL),
	fLock("relation folders")
{
}


RelationFolders&
RelationFolders::Instance()
{
	static RelationFolders instance;
	return instance;
}


void
RelationFolders::RegisterFolder(const FolderInfo& folder)
{
	{
		BAutolock lock(fLock);
		fFolders[folder.node] = folder;
	}
	StartWatching(folder.node);
	if (!folder.common && folder.sourceRef.name != NULL)
		FollowSource(folder.node, folder.ref, folder.sourceRef);
}


void
RelationFolders::FollowSource(const node_ref& folder, const entry_ref& folderRef, const entry_ref& source)
{
	BNode node(&source);
	node_ref sourceNode;
	if (node.InitCheck() != B_OK || node.GetNodeRef(&sourceNode) != B_OK)
		return;
	const TitledFolder titled = {folder, folderRef, source, TrackerSenRelations::DisplayNameOf(source)};

	BAutolock lock(fLock);
	_StopFollowing(folder);
	if (fWatcher == NULL) {
		fWatcher = new Watcher(this);
		fWatcher->Run();
	}
	if (fTitled.count(sourceNode) == 0 && watch_node(&sourceNode, B_WATCH_NAME | B_WATCH_ATTR, BMessenger(fWatcher)) != B_OK)
		return;
	fTitled.insert(std::make_pair(sourceNode, titled));
}


void
RelationFolders::SourceChanged(const node_ref& source, const entry_ref* renamedTo)
{
	BAutolock lock(fLock);
	auto range = fTitled.equal_range(source);
	for (auto each = range.first; each != range.second; ++each) {
		TitledFolder& titled = each->second;
		if (renamedTo != NULL)
			titled.source = *renamedTo;
		const BString name = TrackerSenRelations::DisplayNameOf(titled.source);
		if (name == titled.name)
			continue;
		BNode folder(&titled.ref);
		BString title;
		if (folder.ReadAttrString(sen::attr::kFolderName, &title) == B_OK) {
			// the old name stands at the start ("x → Citation relations") or at the end ("All relations of x")
			if (title.StartsWith(titled.name))
				title.Remove(0, titled.name.Length()).Prepend(name);
			else if (title.EndsWith(titled.name))
				title.Truncate(title.Length() - titled.name.Length()).Append(name);
			folder.WriteAttrString(sen::attr::kFolderName, &title);
		}
		titled.name = name;
	}
}


void
RelationFolders::_StopFollowing(const node_ref& folder)
{
	for (auto each = fTitled.begin(); each != fTitled.end();) {
		if (!(each->second.folder == folder)) {
			++each;
			continue;
		}
		const node_ref source = each->first;
		each = fTitled.erase(each);
		if (fTitled.count(source) == 0 && fWatched.find(source) == fWatched.end() && fWatcher != NULL)
			watch_node(&source, B_STOP_WATCHING, BMessenger(fWatcher));
	}
}


void
RelationFolders::FolderOpened(const node_ref& folder, const entry_ref& ref)
{
	FolderInfo info;
	bool adopt = false;
	{
		BAutolock lock(fLock);
		auto found = fFolders.find(folder);
		if (found == fFolders.end()) {
			// not ours (yet): a kept folder of a relation (copied from the folders of Akita to the Desktop) says in its attributes what it is
			if (fAdopting.find(folder) != fAdopting.end() || !TrackerSenRelations::LooksLikeKeptFolder(ref))
				return;
			fAdopting.insert(folder);
			adopt = true;
		} else {
			if (!found->second.lazy)
				return;
			found->second.ref = ref;	// (it may have been moved)
			if (found->second.fetching)
				return;
			if (found->second.fetchedAt != 0 && system_time() - found->second.fetchedAt < kFetchAgainAfter)
				return;		// (what was fetched a short while ago is still good)
			found->second.fetching = true;
			info = found->second;
		}
	}

	if (adopt) {
		// (the server is asked: not in the thread of the window)
		std::thread([this, folder, ref]() {
			bool adopted = TrackerSenRelations::AdoptKeptFolder(ref);
			FolderInfo adoptedInfo;
			bool known = false;
			{
				BAutolock lock(fLock);
				fAdopting.erase(folder);
				auto found = fFolders.find(folder);
				if (adopted && found != fFolders.end() && !found->second.fetching) {
					found->second.fetching = true;
					adoptedInfo = found->second;
					known = true;
				}
			}
			if (known) {
				TrackerSenRelations::FetchInto(CurrentSource(adoptedInfo.sourceRef, adoptedInfo.sourceId), adoptedInfo.viewId.String(), adoptedInfo.relationType.String(), adoptedInfo.relationConfig,
					adoptedInfo.sourceId.String(), adoptedInfo.ref);
			}
		}).detach();
		return;
	}
	TrackerSenRelations::FetchInto(CurrentSource(info.sourceRef, info.sourceId), info.viewId.String(), info.relationType.String(), info.relationConfig, info.sourceId.String(), info.ref);
}


void
RelationFolders::FetchStarted(const node_ref& folder)
{
	{
		BAutolock lock(fLock);
		auto found = fFolders.find(folder);
		if (found != fFolders.end())
			found->second.fetching = true;
	}
	_TellFetchWatchers(folder, true);
}


void
RelationFolders::FetchFinished(const node_ref& folder)
{
	{
		BAutolock lock(fLock);
		auto found = fFolders.find(folder);
		if (found != fFolders.end()) {
			found->second.fetching = false;
			found->second.fetchedAt = system_time();
		}
	}
	_TellFetchWatchers(folder, false);
}


bool
RelationFolders::IsFetching(const node_ref& folder) const
{
	BAutolock lock(fLock);
	auto found = fFolders.find(folder);
	return found != fFolders.end() && found->second.fetching;
}


void
RelationFolders::WatchFetches(const node_ref& folder, const BMessenger& target)
{
	BAutolock lock(fLock);
	std::vector<BMessenger>& watchers = fFetchWatchers[folder];
	if (std::find(watchers.begin(), watchers.end(), target) == watchers.end())
		watchers.push_back(target);
}


void
RelationFolders::StopWatchingFetches(const node_ref& folder, const BMessenger& target)
{
	BAutolock lock(fLock);
	auto found = fFetchWatchers.find(folder);
	if (found == fFetchWatchers.end())
		return;
	found->second.erase(std::remove(found->second.begin(), found->second.end(), target), found->second.end());
	if (found->second.empty())
		fFetchWatchers.erase(found);
}


// (the messages are sent outside of the lock: a window that handles one asks for the state again)
void
RelationFolders::_TellFetchWatchers(const node_ref& folder, bool fetching)
{
	std::vector<BMessenger> watchers;
	{
		BAutolock lock(fLock);
		auto found = fFetchWatchers.find(folder);
		if (found != fFetchWatchers.end())
			watchers = found->second;
	}
	for (BMessenger& watcher : watchers) {
		BMessage message(kFetchStateChanged);
		message.AddBool("fetching", fetching);
		if (watcher.SendMessage(&message) != B_OK)
			StopWatchingFetches(folder, watcher);
	}
}


void
RelationFolders::StartWatching(const node_ref& folder)
{
	BAutolock lock(fLock);
	if (fWatched.find(folder) != fWatched.end())
		return;

	if (fWatcher == NULL) {
		fWatcher = new Watcher(this);
		fWatcher->Run();
	}

	// one watch for the folder reports what happens to its entries and the attributes of all of them, also the ones that
	// are created later (B_WATCH_CHILDREN); the entries of folders below it are not reported
	status_t status = watch_node(&folder, B_WATCH_DIRECTORY | B_WATCH_CHILDREN | B_WATCH_ATTR, BMessenger(fWatcher));
	if (status != B_OK) {
		ERROR("could not watch the relation folder: %s\n", strerror(status));
		return;
	}
	fWatched[folder] = true;
}


void
RelationFolders::RegisterFile(const node_ref& file, const FileInfo& info)
{
	BAutolock lock(fLock);
	fFiles[file] = info;
	fFiles[file].registeredAt = system_time();
}


void
RelationFolders::Forget(const node_ref& folder)
{
	BAutolock lock(fLock);
	fFolders.erase(folder);
	for (auto file = fFiles.begin(); file != fFiles.end();) {
		if (file->second.folder == folder)
			file = fFiles.erase(file);
		else
			++file;
	}
	auto watched = fWatched.find(folder);
	if (watched != fWatched.end()) {
		if (fWatcher != NULL)
			watch_node(&folder, B_STOP_WATCHING, BMessenger(fWatcher));
		fWatched.erase(watched);
	}
	fFetchWatchers.erase(folder);
	fAdopting.erase(folder);
	_StopFollowing(folder);
}


void
RelationFolders::Clear()
{
	BAutolock lock(fLock);
	if (fWatcher != NULL) {
		for (auto& watched : fWatched)
			watch_node(&watched.first, B_STOP_WATCHING, BMessenger(fWatcher));
	}
	if (fWatcher != NULL) {
		for (auto& titled : fTitled)
			watch_node(&titled.first, B_STOP_WATCHING, BMessenger(fWatcher));
	}
	fTitled.clear();
	fWatched.clear();
	fFolders.clear();
	fFiles.clear();
}


bool
RelationFolders::IsRelationFolder(const node_ref& node) const
{
	BAutolock lock(fLock);
	return fFolders.find(node) != fFolders.end();
}


bool
RelationFolders::IsTopLevelFolder(const node_ref& node) const
{
	BAutolock lock(fLock);
	auto found = fFolders.find(node);
	return found != fFolders.end() && found->second.relationType.IsEmpty() && !found->second.all;
}


bool
RelationFolders::IsAllRelationsFolder(const node_ref& node) const
{
	BAutolock lock(fLock);
	auto found = fFolders.find(node);
	return found != fFolders.end() && found->second.all;
}


bool
RelationFolders::IsRelationFile(const node_ref& node) const
{
	BAutolock lock(fLock);
	return fFiles.find(node) != fFiles.end();
}


status_t
RelationFolders::Send(BMessage* message, BMessage* reply) const
{
	BMessenger server(sen::kServerSignature);
	if (!server.IsValid()) {
		ERROR("SEN server is not running, the relation is not changed.\n");
		return B_ERROR;
	}

	status_t status = server.SendMessage(message, reply, kServerTimeout, kServerTimeout);
	if (status != B_OK) {
		ERROR("could not reach the SEN server: %s\n", strerror(status));
		return status;
	}

	status = reply->GetInt32(sen::key::kResult, B_ERROR);
	if (status != B_OK) {
		ERROR("SEN server: %s (status %d)\n", reply->GetString(sen::key::kDetail, strerror(status)),
			(int) reply->GetInt32(sen::key::kStatus, 0));
	}
	return status;
}


bool
RelationFolders::EntryRemoved(const node_ref& file)
{
	FileInfo info;
	{
		BAutolock lock(fLock);
		auto found = fFiles.find(file);
		if (found == fFiles.end())
			return false;
		info = found->second;
		fFiles.erase(found);
	}

	info.sourceRef = CurrentSource(info.sourceRef, info.sourceId);
	BMessage remove(sen::cmd::kRelationRemove);
	remove.AddRef(sen::key::kSourceRef, &info.sourceRef);
	remove.AddString(sen::key::kRelationType, info.relationType);
	remove.AddString(sen::key::kTargetId, info.targetId);
	if (!info.relationId.IsEmpty())
		remove.AddString(sen::key::kRelationId, info.relationId);

	BMessage reply;
	Send(&remove, &reply);
	return true;
}


/** whether the folder is the Trash of its volume or in it */
static bool
IsInTrash(const node_ref& directory)
{
	BDirectory folder(&directory);
	BEntry entry;
	BPath path, trash;
	BVolume volume(directory.device);
	if (folder.InitCheck() != B_OK || folder.GetEntry(&entry) != B_OK || entry.GetPath(&path) != B_OK
			|| find_directory(B_TRASH_DIRECTORY, &trash, false, &volume) != B_OK)
		return false;
	size_t length = strlen(trash.Path());
	return strncmp(path.Path(), trash.Path(), length) == 0 && (path.Path()[length] == '\0' || path.Path()[length] == '/');
}


bool
RelationFolders::EntryMoved(const node_ref& file, const node_ref& newDirectory)
{
	FileInfo info;
	FolderInfo target;
	bool toRelationFolder = false;
	{
		BAutolock lock(fLock);
		auto found = fFiles.find(file);
		if (found == fFiles.end())
			return false;
		if (found->second.folder == newDirectory)
			return true;	// our own move, or no move at all
		info = found->second;

		auto folder = fFolders.find(newDirectory);
		if (folder != fFolders.end()) {
			target = folder->second;
			toRelationFolder = true;
		}
	}

	if (toRelationFolder && !target.relationType.IsEmpty() && target.sourceId == info.sourceId
			&& target.relationType != info.relationType) {
		// moved by hand to the folder of another type of the same source
		return MoveRelation(info, target, file) == B_OK;
	}

	// into the Trash: the relation is gone
	if (IsInTrash(newDirectory))
		return EntryRemoved(file);

	// into any other folder: the file is a link to the target of the relation, which stays (it is not a file of the folder any more)
	BAutolock lock(fLock);
	fFiles.erase(file);
	return true;
}


bool
RelationFolders::EntryRenamed(const node_ref& file, const char* name)
{
	BAutolock lock(fLock);
	auto found = fFiles.find(file);
	if (found == fFiles.end())
		return false;
	found->second.ref.set_name(name);
	return true;
}


status_t
RelationFolders::ReadProperties(const entry_ref& file, BMessage* properties)
{
	BMessage all;
	status_t status = TrackerSenRelations::ConvertAttributesToMessage(&file, &all);
	if (status != B_OK)
		return status;

	char* name;
	type_code type;
	int32 count;
	for (int32 i = 0; all.GetInfo(B_ANY_TYPE, i, &name, &type, &count) == B_OK; i++) {
		if (IsIdentityAttribute(name))
			continue;
		const void* data;
		ssize_t size;
		if (all.FindData(name, type, &data, &size) == B_OK)
			properties->AddData(name, type, data, size);
	}
	return B_OK;
}


bool
RelationFolders::AttributesChanged(const node_ref& file, const char* attribute)
{
	FileInfo info;
	{
		BAutolock lock(fLock);
		auto found = fFiles.find(file);
		if (found == fFiles.end())
			return false;
		info = found->second;
	}

	// the identity of the relation is not a property; our own writing of the file is not an edit
	if ((attribute != NULL && IsIdentityAttribute(attribute)) || system_time() - info.registeredAt < kSettleTime)
		return true;

	BMessage properties;
	if (ReadProperties(info.ref, &properties) != B_OK)
		return true;

	info.sourceRef = CurrentSource(info.sourceRef, info.sourceId);
	BMessage update(sen::cmd::kRelationUpdate);
	update.AddRef(sen::key::kSourceRef, &info.sourceRef);
	update.AddString(sen::key::kRelationType, info.relationType);
	update.AddString(sen::key::kTargetId, info.targetId);
	if (!info.relationId.IsEmpty())
		update.AddString(sen::key::kRelationId, info.relationId);
	update.AddMessage(sen::key::kRelationProperties, &properties);

	BMessage reply;
	Send(&update, &reply);
	return true;
}


status_t
RelationFolders::AddRelation(const FolderInfo& folder, const entry_ref& target, bool reverse)
{
	const entry_ref sourceRef = CurrentSource(folder.sourceRef, folder.sourceId);
	BMessage add(sen::cmd::kRelationAdd);
	add.AddRef(sen::key::kSourceRef, reverse ? &target : &sourceRef);
	add.AddString(sen::key::kRelationType, folder.relationType);
	add.AddRef(sen::key::kTargetRef, reverse ? &sourceRef : &target);

	BMessage reply;
	status_t status = Send(&add, &reply);
	if (status != B_OK)
		return status;

	// a relation that exists already is not shown twice
	if (reply.GetInt32(sen::key::kStatus, 0) != sen::status::kCreated)
		return B_OK;

	BNode targetNode(&target);
	BString targetId;
	targetNode.ReadAttrString(sen::attr::kId, &targetId);

	BMessage properties;
	properties.AddString(sen::attr::kTo, targetId);
	properties.AddString(sensei::key::kName, target.name);
	BMessage relationConfig;
	folder.relationConfig.FindMessage(sen::conf::kRelation, &relationConfig);
	const char* label = relationConfig.GetString(sen::attr::kRelationLabel, "");
	if (label[0] != '\0')
		properties.AddString(sen::attr::kRelationLabel, label);
	if (reply.HasString(sen::key::kRelationId))
		properties.AddString(sen::key::kRelationId, reply.GetString(sen::key::kRelationId, ""));

	BMessage relations;
	relations.AddMessage(sen::key::kRelations, &properties);

	BMessage config(folder.relationConfig);
	config.RemoveName(sen::key::kSourceId);
	config.AddString(sen::key::kSourceId, folder.sourceId);
	config.RemoveName(sen::key::kSourceRef);
	config.AddRef(sen::key::kSourceRef, &sourceRef);
	config.RemoveName(sen::key::kRelationType);
	config.AddString(sen::key::kRelationType, folder.relationType);

	entry_ref folderRef(folder.ref), openRef(folder.ref);
	return TrackerSenRelations::WriteTargetRelations(&relations, &config, &folderRef, &openRef);
}


status_t
RelationFolders::MoveRelation(const FileInfo& info, const FolderInfo& to, const node_ref& fileNode)
{
	const entry_ref sourceRef = CurrentSource(info.sourceRef, info.sourceId);
	BMessage update(sen::cmd::kRelationUpdate);
	update.AddRef(sen::key::kSourceRef, &sourceRef);
	update.AddString(sen::key::kRelationType, info.relationType);
	update.AddString(sen::key::kTargetId, info.targetId);
	if (!info.relationId.IsEmpty())
		update.AddString(sen::key::kRelationId, info.relationId);
	update.AddString(sen::key::kNewRelationType, to.relationType);

	BMessage reply;
	status_t status = Send(&update, &reply);
	if (status != B_OK)
		return status;

	// the relation has the type of its new folder now (and a new relation id, if it is not alone with its target any more)
	FileInfo moved(info);
	moved.relationType = to.relationType;
	moved.folder = to.node;
	moved.relationId.SetTo(reply.GetString(sen::key::kRelationId, ""));
	{
		BAutolock lock(fLock);
		fFiles[fileNode] = moved;
		fFiles[fileNode].registeredAt = system_time();
	}

	// the file follows: its type, its relation id and its folder (if the user did not move it there already)
	BEntry entry(&info.ref);
	BDirectory directory(&to.ref);
	if (entry.InitCheck() == B_OK && directory.InitCheck() == B_OK) {
		BNode node(&info.ref);
		BNodeInfo(&node).SetType(to.relationType);
		if (moved.relationId.IsEmpty())
			node.RemoveAttr(sen::key::kRelationId);
		else
			node.WriteAttrString(sen::key::kRelationId, &moved.relationId);

		BEntry parent;
		node_ref parentNode;
		if (entry.GetParent(&parent) == B_OK && parent.GetNodeRef(&parentNode) == B_OK && !(parentNode == to.node)) {
			entry.MoveTo(&directory);
			entry_ref currentRef;
			entry.GetRef(&currentRef);
			BAutolock lock(fLock);
			fFiles[fileNode].ref = currentRef;
		}
	}
	return B_OK;
}


bool
RelationFolders::HandleDrop(const BMessage& drop, const node_ref& folderNode)
{
	FolderInfo folder;
	{
		BAutolock lock(fLock);
		auto found = fFolders.find(folderNode);
		if (found == fFolders.end())
			return false;
		folder = found->second;
	}

	// the common view of several files is a filter, it belongs to none of them: nothing is related by a drop into it
	if (folder.common) {
		BAlert* alert = new BAlert("", "You cannot add a relation to this folder, it only contains relations common to their sources.", "OK",
			NULL, NULL, B_WIDTH_AS_USUAL, B_INFO_ALERT);
		alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
		alert->Go(NULL);
		return true;
	}

	// the files that do not fit the relation of the folder: they are said at the end, the others are related
	std::vector<BString> refused;
	BString relationName;

	entry_ref dropped;
	for (int32 i = 0; drop.FindRef("refs", i, &dropped) == B_OK; i++) {
		node_ref droppedNode;
		BEntry droppedEntry(&dropped, true);
		if (droppedEntry.InitCheck() != B_OK || droppedEntry.GetNodeRef(&droppedNode) != B_OK)
			continue;

		FolderInfo target(folder);
		target.sourceRef = CurrentSource(target.sourceRef, target.sourceId);

		// dropped on the top level: a generic relation to the file, in the folder of that type
		if (target.relationType.IsEmpty()) {
			target.relationType.SetTo(sen::mime::kReferenceRelation);

			BMessage ask(sen::cmd::kRelationsGet);
			ask.AddRef(sen::key::kSourceRef, &target.sourceRef);
			ask.AddString(sen::key::kRelationType, target.relationType);
			BMessage answer, configs;
			if (Send(&ask, &answer) != B_OK || answer.FindMessage(sen::key::kRelationConfigMap, &configs) != B_OK
					|| configs.FindMessage(target.relationType, &target.relationConfig) != B_OK) {
				continue;
			}

			if (folder.all) {
				// the folder of all relations has them all in it: the new one is shown there, not in a folder of its type (which nobody has open)
				target.all = false;
			} else {
				// the folder of the type (it is named after the relation), made when it is not there yet
				BPath path;
				if (TrackerSenRelations::RelationDirectoryPath(folder.viewId, target.relationType, &target.relationConfig, &path) != B_OK)
					continue;
				BEntry typeFolder(path.Path());
				if (!typeFolder.Exists()) {
					entry_ref created;
					if (TrackerSenRelations::CreateRelationDirectory(folder.viewId, folder.sourceId, TrackerSenRelations::DisplayNameOf(folder.sourceRef).String(), target.relationType,
							&target.relationConfig, &created) != B_OK) {
						continue;
					}
				}
				typeFolder.SetTo(path.Path());
				typeFolder.GetRef(&target.ref);
				typeFolder.GetNodeRef(&target.node);
				RegisterFolder(target);
			}
		}

		FileInfo fileInfo;
		bool isRelationFile = false;
		{
			BAutolock lock(fLock);
			auto file = fFiles.find(droppedNode);
			if (file != fFiles.end()) {
				fileInfo = file->second;
				isRelationFile = true;
			}
		}

		if (isRelationFile) {
			// dragged from another relation folder: it moves, if it is a relation of the same source
			if (fileInfo.sourceId == target.sourceId && fileInfo.relationType != target.relationType)
				MoveRelation(fileInfo, target, droppedNode);
			continue;
		}

		// the relation has to fit the types of the two files, as the types of the relation say (SEN:sourceTypes and SEN:targetTypes, what the SEN server
		// answers for files that are dragged onto others): a file that does not is not related. A relation that the file can be the source of, with the
		// source of the folder as its target (the authors dropped on the authorships of a book), is made the other way round.
		bool reverse = false;
		if (!Offers(target.sourceRef, dropped, target.relationType)) {
			if (Offers(dropped, target.sourceRef, target.relationType)) {
				reverse = true;
			} else {
				refused.push_back(BString(dropped.name));
				if (relationName.IsEmpty())
					relationName.SetTo(target.relationConfig.GetString(sen::key::kRelationName, target.relationType.String()));
				continue;
			}
		}

		AddRelation(target, dropped, reverse);
	}

	if (!refused.empty()) {
		BString text("The relation \"");
		text << relationName << "\" does not fit ";
		for (size_t index = 0; index < refused.size() && index < 5; index++)
			text << (index > 0 ? ", " : "") << refused[index];
		if (refused.size() > 5)
			text << " and " << (int) (refused.size() - 5) << " more";
		text << ", by the types of the files that it is for.";
		BAlert* alert = new BAlert("", text.String(), "OK", NULL, NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
		alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
		alert->Go(NULL);	// (not waited for: the drop is done)
	}
	return true;
}
