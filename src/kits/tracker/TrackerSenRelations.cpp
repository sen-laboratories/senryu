/*
 * SPDX-License-Identifier: MIT
 * SPDX-FileCopyrightText: 2026 SEN Labs e.U.
 */

#include <filesystem>
#define DEBUG 1

#include <Debug.h>
#include <OS.h>
#include <stdlib.h>
#include <Directory.h>
#include <File.h>
#include <FindDirectory.h>
#include <MimeType.h>
#include <algorithm>
#include <map>
#include <set>
#include <Messenger.h>
#include <Node.h>
#include <NodeInfo.h>
#include <Path.h>
#include <StringList.h>
#include <Autolock.h>
#include <Bitmap.h>
#include <ControlLook.h>
#include <IconUtils.h>
#include <InterfaceDefs.h>
#include <Locker.h>
#include <Volume.h>
#include <fs_attr.h>
#include <time.h>

#include <sen/Sen.h>
#include <sen/SenOntoCore.h>
#include <sen/SenOntoTemporal.h>
#include <sen/SenIdList.h>
#include <sen/SenLookup.h>
#include <sen/SenRelationViews.h>
#include <sen/SenTrash.h>
#include <sen/Sensei.h>

#include <Alert.h>
#include <Catalog.h>
#include <Messenger.h>
#include <thread>
#include <string>
#include <sys/stat.h>
#include <utility>
#include <vector>
#include <limits.h>

#include "Attributes.h"
#include "MimeTypes.h"
#include "TrackerSenRelations.h"
#include "OpenRelationsRequest.h"
#include "RelationFolders.h"
#include "TrackerSenLog.h"

#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "TrackerSenRelations"

bool
TrackerSenRelations::ResolveRelation(const entry_ref* ref, BString* srcId,
	BString* targetId)
{
	status_t result;
	BNode relationNode(ref);
	BNodeInfo relationNodeInfo(&relationNode);

	result = relationNodeInfo.InitCheck();
	if (result != B_OK) {
		PRINT(("error accessing nodeInfo for relation target %s: %s\n", ref->name, strerror(result)));
		return false;
	}

	if (result == B_OK) result = relationNode.ReadAttrString(sen::attr::kRelationSource, srcId);
	if (result == B_NAME_NOT_FOUND) return false;

	if (result == B_OK) result = relationNode.ReadAttrString(sen::attr::kRelationTarget, targetId);
	if (result == B_NAME_NOT_FOUND) return false;

	return (result == B_OK);
}


/**
 * The file of a relation in a relation view stands for the target, so it looks like it: it gets the icon of the target (its own, else that of its type), whatever
 * the type of the relation is. A target of no icon leaves the file with the icon of the relation.
 */
/**
 * The icon of a relation to a file that is gone: the one of a broken symbolic link, which Tracker keeps as the icon of that type (and uses
 * for links that lead nowhere).
 */
static void
WriteBrokenLinkIcon(BNode& relationNode)
{
	uint8* data = NULL;
	size_t size = 0;
	if (BMimeType(B_LINK_MIMETYPE).GetIcon(&data, &size) == B_OK && data != NULL)
		relationNode.WriteAttr("BEOS:ICON", B_VECTOR_ICON_TYPE, 0, data, size);
	delete[] data;
}



/**
 * The type that the target of a relation is: what the relation says its items stand for (`SEN:materialiseAs`), else the semantic type that the target has (its META:TYPE), else the
 * technical type of its file: every relation file says what its target is.
 */
static BString
TypeOfTarget(const BMessage& relationConfig, const entry_ref& target)
{
	BString type;
	if (relationConfig.FindString(sen::conf::kMaterialiseAs, &type) == B_OK && !type.IsEmpty())
		return type;
	type.SetTo("");
	BNode node(&target);
	if (node.InitCheck() == B_OK && (node.ReadAttrString(sen::attr::kType, &type) != B_OK || type.IsEmpty())) {
		char fileType[B_MIME_TYPE_LENGTH];
		if (BNodeInfo(&node).GetType(fileType) == B_OK)
			type.SetTo(fileType);
	}
	return type;
}


static void
CopyTargetIcon(BNode& relationNode, const entry_ref& target, const BString& targetType)
{
	BNode targetNode(&target);
	if (targetNode.InitCheck() != B_OK)
		return;

	// a type of the MIME database (what an ontology defines, what a package depends on): the file is the entry of the type, whose icon is the one that the files of the type have, not its own.
	// All the relations to types look alike, with the icon of their relation (one type that has an icon of its own, or a supertype that has one, must not stand out among them)
	BPath targetPath(&target);
	if (targetPath.InitCheck() == B_OK && strstr(targetPath.Path(), "/mime_db/") != NULL)
		return;

	uint8* data = NULL;
	size_t size = 0;
	type_code type = 0;
	BNodeInfo info(&targetNode);
	// The file of a relation stands for its target, which is what its META:TYPE says it is (an event in a text/calendar file): the icon is the one of that type, unless the target has an icon or a
	// thumbnail of its own (the cover of a book, the picture of a person)
	attr_info ownIcon;
	if (!targetType.IsEmpty() && targetNode.GetAttrInfo("BEOS:ICON", &ownIcon) != B_OK && targetNode.GetAttrInfo(kAttrThumbnailCreationTime, &ownIcon) != B_OK
			&& BMimeType(targetType.String()).GetIcon(&data, &size) == B_OK) {
		type = B_VECTOR_ICON_TYPE;
	} else if (info.GetIcon(&data, &size, &type) != B_OK || type != B_VECTOR_ICON_TYPE) {
		delete[] data;
		data = NULL;
		char mimeType[B_MIME_TYPE_LENGTH];
		if (info.GetType(mimeType) != B_OK) {
			delete[] data;
			return;
		}
		// the icon of the type, else the one of its supertype (text/markdown has none of its own: Tracker shows the icon of text for it)
		BMimeType mime(mimeType);
		if (mime.GetIcon(&data, &size) != B_OK) {
			delete[] data;
			data = NULL;
			BMimeType super;
			if (mime.GetSupertype(&super) != B_OK || super.GetIcon(&data, &size) != B_OK) {
				delete[] data;
				return;
			}
		}
	}
	relationNode.WriteAttr("BEOS:ICON", B_VECTOR_ICON_TYPE, 0, data, size);
	delete[] data;

	// and its thumbnail (the picture of a place, the cover of a book), as the menus show it: Tracker shows the one of a file only while it is newer than the file, so it is made
	// newer than the file of the relation that was just made
	time_t modified;
	int64_t created;
	attr_info thumbnailInfo;
	if (targetNode.GetModificationTime(&modified) != B_OK
			|| targetNode.ReadAttr(kAttrThumbnailCreationTime, B_TIME_TYPE, 0, &created, sizeof(int64_t)) != sizeof(int64_t) || created <= modified
			|| targetNode.GetAttrInfo(kAttrThumbnail, &thumbnailInfo) != B_OK || thumbnailInfo.size <= 0)
		return;
	char* thumbnail = new char[thumbnailInfo.size];
	if (targetNode.ReadAttr(kAttrThumbnail, thumbnailInfo.type, 0, thumbnail, thumbnailInfo.size) == thumbnailInfo.size
			&& relationNode.WriteAttr(kAttrThumbnail, thumbnailInfo.type, 0, thumbnail, thumbnailInfo.size) == thumbnailInfo.size) {
		int64_t now = (int64_t)time(NULL) + 1;
		relationNode.WriteAttr(kAttrThumbnailCreationTime, B_TIME_TYPE, 0, &now, sizeof(int64_t));
	}
	delete[] thumbnail;
}


namespace {

/** the name of a relation file, from a title that can be a whole entry of a reference list: short enough that what tells two apart still shows */
BString
RelationFileName(const char* title)
{
	static const int32 kMaxChars = 100;
	BString name(title);
	// (the mark of a retracted work stays at the end of a name that is cut)
	BString mark(" (retracted)");
	if (name.EndsWith(mark))
		name.Truncate(name.Length() - mark.Length());
	else
		mark = "";
	if (name.CountChars() + mark.CountChars() > kMaxChars) {
		name.TruncateChars(kMaxChars - 1 - mark.CountChars());
		name.Trim();
		name << B_UTF8_ELLIPSIS;
	}
	name << mark;
	name.ReplaceAll('/', '\\');
	return name;
}


/** the place in the target that a relation is about, "pp. 46-48, Section 3.2": empty if it is about the target as a whole */
BString
PlaceInTarget(const BMessage& properties)
{
	BString place;
	const int32 first = properties.GetInt32("schema:pageStart", 0);
	const int32 last = properties.GetInt32("schema:pageEnd", 0);
	if (first > 0 && last > first)
		place << "pp. " << first << "-" << last;
	else if (first > 0)
		place << "p. " << first;
	BString section(properties.GetString("SEN:REL:section", ""));
	if (!section.IsEmpty()) {
		if (!place.IsEmpty())
			place << ", ";
		place << section;
	}
	place.ReplaceAll('/', '\\');
	return place;
}

/** where the source of the title of a folder is given, if it is not one file (in the config that the entries are written with) */
static const char* const kTitleSource = "akita:titleSource";


/** the plural of the name of a type (`People`), which the entity types have in the MIME database; empty for the others */
static BString
PluralOf(const char* type)
{
	BString plural;
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK && path.Append("mime_db") == B_OK && path.Append(type) == B_OK) {
		BNode mimeNode(path.Path());
		if (mimeNode.InitCheck() == B_OK)
			mimeNode.ReadAttrString(sen::attr::kPlural, &plural);
	}
	return plural;
}


/** whether all the relation files in a folder (and below it) say the same type of their target, which @p type then is; @p labels, if given, gets the labels that the files show */
static bool
HasOneTargetType(BDirectory& folder, BString* type, std::set<BString>* labels = NULL)
{
	BEntry entry;
	while (folder.GetNextEntry(&entry) == B_OK) {
		if (entry.IsDirectory()) {
			// (the folders of the directions of a relation, or of the items below an item)
			BDirectory below(&entry);
			if (below.InitCheck() != B_OK || !HasOneTargetType(below, type, labels))
				return false;
			continue;
		}
		BNode node(&entry);
		BString shown;
		if (labels != NULL && node.InitCheck() == B_OK && node.ReadAttrString(sen::attr::kRelationLabel, &shown) == B_OK && !shown.IsEmpty())
			labels->insert(shown);
		BString own;
		if (node.InitCheck() != B_OK || node.ReadAttrString(sen::attr::kType, &own) != B_OK || own.IsEmpty() || (!type->IsEmpty() && *type != own))
			return false;
		*type = own;
	}
	return true;
}


/**
 * The label of a relation in the title of its folder. The title reads from the targets to the source ("Labels associated with Reflection", "Works cited by Paper"), so it
 * takes the label of the OPPOSITE direction of what the items show ("cites"): the opposite one of the type (or of its kind, "lists" and "listed in"), the same where there is
 * none (associated with, friend of). Without items (the folder is just made) the label of the forward direction; then the name of the type.
 */
static BString
TitleLabel(const BMessage& config, const std::set<BString>& shown, const char* name)
{
	BMessage forward, inverse, kinds;
	config.FindMessage(sen::conf::kRelation, &forward);
	config.FindMessage(sen::conf::kInverse, &inverse);
	const BString forwardLabel(forward.GetString(sen::attr::kRelationLabel, ""));
	const BString inverseLabel(inverse.GetString(sen::attr::kRelationLabel, ""));
	if (shown.size() == 1) {
		const BString& one = *shown.begin();
		if (config.FindMessage(sen::conf::kKindLabels, &kinds) == B_OK && kinds.HasString(one.String()))
			return BString(kinds.GetString(one.String(), ""));
		if (one == forwardLabel && !inverseLabel.IsEmpty())
			return inverseLabel;
		if (one == inverseLabel && !forwardLabel.IsEmpty())
			return forwardLabel;
		return one;
	}
	return forwardLabel.IsEmpty() ? BString(name) : forwardLabel;
}


/**
 * The title of the folder of one relation: "→ Places nearby Stephansdom", "→ Labels associated with Reflection": the targets (the plural name of their type, if all of
 * them are of one type that has one), the label of the relation, the source. Without that, the targets are "Items". A label that names the targets like they are named
 * (Events, Source Institution) says their name once: "→ Events of X", "→ Source Institutions of X". A relation may name what a direction lists itself (@p listed, the
 * files of a Reference are its Publications, whatever their types are): "→ Publications of X".
 */
static BString
RelationTitle(const char* relation, const char* targetType, const BString& source, const char* listed = NULL)
{
	BString name(relation);
	BString targets;
	if (listed != NULL && listed[0] != '\0') {
		targets = listed;
		name = "";
	} else if (targetType != NULL && targetType[0] != '\0')
		targets = PluralOf(targetType);

	BString title;
	if (targets.IsEmpty()) {
		title = B_TRANSLATE("→ Items %relation% %source%");
	} else {
		bool named = false;	// the label ends with the name of the targets, which is left out of it
		char one[B_MIME_TYPE_LENGTH];
		one[0] = '\0';
		if (!name.IsEmpty())
			BMimeType(targetType).GetShortDescription(one);
		for (BString word : {targets, BString(one)}) {
			if (word.IsEmpty())
				continue;
			if (name.ICompare(word) == 0) {
				name = "";
				break;
			}
			BString last(" ");
			last << word;
			if (name.IEndsWith(last)) {
				name.Truncate(name.Length() - last.Length());
				named = true;
				break;
			}
		}
		if (name.IsEmpty())
			title = B_TRANSLATE("→ %targets% of %source%");
		else if (named)
			title = B_TRANSLATE("→ %relation% %targets% of %source%");
		else
			title = B_TRANSLATE("→ %targets% %relation% %source%");
	}
	title.ReplaceFirst("%relation%", name);
	title.ReplaceFirst("%targets%", targets);
	// (last: a name of a file may hold anything)
	title.ReplaceFirst("%source%", source);
	return title;
}


/** names the targets in the title of a folder of one relation, now that they are in it; another folder (all relations, a subfolder) is left as it is */
static void
UpdateRelationTitle(const entry_ref& folderRef, const BMessage& relationConf)
{
	BNode node(&folderRef);
	char folderType[B_MIME_TYPE_LENGTH];
	BString old;
	const char* relationType = relationConf.GetString(sen::key::kRelationType, "");
	if (node.InitCheck() != B_OK || BNodeInfo(&node).GetType(folderType) != B_OK || strcmp(folderType, relationType) != 0
			|| node.ReadAttrString(sen::attr::kFolderName, &old) != B_OK)
		return;

	BString source(relationConf.GetString(kTitleSource, ""));
	entry_ref sourceRef;
	if (source.IsEmpty() && relationConf.FindRef(sen::key::kSourceRef, &sourceRef) == B_OK)
		source = TrackerSenRelations::DisplayNameOf(sourceRef);
	if (source.IsEmpty())
		return;

	BDirectory folder(&folderRef);
	BString targetType;
	std::set<BString> shown;
	if (folder.InitCheck() != B_OK || !HasOneTargetType(folder, &targetType, &shown))
		targetType = "";

	const char* relationName = relationConf.GetString(sen::key::kRelationName, relationType);
	BString label(relationConf.GetString(sen::key::kRelationLabel, relationName));
	// (a label of its own, the part of a relation that a group of it shows, is kept)
	if (label == relationName)
		label = TitleLabel(relationConf, shown, relationName);
	// (the items show the opposite direction, which may say what it lists)
	BMessage inverse;
	const char* listed = NULL;
	if (relationConf.FindMessage(sen::conf::kInverse, &inverse) == B_OK && shown.count(BString(inverse.GetString(sen::attr::kRelationLabel, ""))) > 0)
		listed = inverse.GetString(sen::attr::kPlural, NULL);
	BString title = RelationTitle(label.String(), targetType.String(), source, listed);
	if (title != old)
		node.WriteAttrString(sen::attr::kFolderName, &title);
}

}	// namespace


BString
TrackerSenRelations::AllRelationsTitle(const char* group, const BString& source)
{
	const bool ofGroup = group != NULL && group[0] != '\0';
	BString title(ofGroup ? B_TRANSLATE("→ %group% relations of %source%") : B_TRANSLATE("→ All relations of %source%"));
	title.ReplaceFirst("%group%", ofGroup ? group : "");
	title.ReplaceFirst("%source%", source);
	return title;
}


BString
TrackerSenRelations::RelationTypesTitle(const BString& source)
{
	BString title(B_TRANSLATE("→ Relation types of %source%"));
	title.ReplaceFirst("%source%", source);
	return title;
}


BString
TrackerSenRelations::FilesInCommon(int32 count)
{
	BString files(B_TRANSLATE("%count% files (common)"));
	BString number;
	number << count;
	files.ReplaceFirst("%count%", number);
	return files;
}


status_t
TrackerSenRelations::WriteTargetRelations(
	BMessage  *relations,
	BMessage  *relationConf,
	entry_ref *workingDirRef,
	entry_ref *openDirRef)
{
	if (relations->IsEmpty()) {
		PRINT(("no relations found, skipping.\n"));
		return B_OK;
	}

	if (workingDirRef == NULL) {	// start at root relation dir created before
		PRINT(("WriteTargetRelations: starting at ROOT relation path: %s\n", openDirRef->name ));
		workingDirRef = new entry_ref(*openDirRef);
	}

	bool isDynamic = relationConf->GetBool(sen::conf::kDynamic);
	const char* shortName = relationConf->GetString(sen::key::kRelationName);
	// top-level relation type, may vary for individual relations (e.g. self / n-ary relations)
	const char* relationDefaultType = relationConf->GetString(sen::key::kRelationType);

	BDirectory relationDir(workingDirRef);
	BPath relationDirPath(workingDirRef);

	status_t result = relationDir.InitCheck();
	if (result == B_OK)
		result = relationDirPath.InitCheck();

	if (result != B_OK) {
		PRINT(("invalid directory for path %s: %s\n", relationDirPath.Path(), strerror(result) ));
		return result;
	}

	PRINT(("  * working dir is now: '%s'...\n", relationDirPath.Path() ));

	// the item that the user chose to open (of a dynamic relation): the view shows what is below it, as the folder of it would
	const char* selectedId = isDynamic ? relationConf->GetString(sen::key::kItemId, "") : "";

	const char* srcId = relationConf->GetString(sen::key::kSourceId);
	if (srcId == NULL) {
		PRINT(("  x missing relation source, expected inode or SEN:ID\n"));
		return B_BAD_VALUE;
	}

	int32 countRelations = 0;
	relations->GetInfo(sen::key::kRelations, NULL, &countRelations);

	PRINT(("  o processing relation dir '%s' with %d relations...\n", relationDirPath.Path(), countRelations ));

	// A target that has several relations here (a director who is also the writer, a work that is cited with two page ranges) would get the same name for each: all of
	// them are told apart by their role, "Ang Lee (Director)" and "Ang Lee (Writer)", or by the place in the target. Only what has the same name as another
	// gets this, so most entries are named after their target alone.
	std::vector<BString> baseNames;
	for (int32 relationIndex = 0; relationIndex < countRelations; relationIndex++) {
		BMessage properties;
		BString name;
		if (relations->FindMessage(sen::key::kRelations, relationIndex, &properties) == B_OK) {
			name = properties.GetString(sensei::key::kName, "");
			if (name.IsEmpty())
				name = properties.GetString(sen::attr::kRelationLabel, "");
		}
		if (name.IsEmpty())
			name = shortName;
		baseNames.push_back(RelationFileName(name.String()));
	}
	// which target a name was given to: a further relation to the same target is numbered, another target with the same name is not
	std::map<BString, BString> targetOfName;

	// iterate through all target relations and get relation properties for each, then populate relation targets dir
    // with matching target refs, creating files with relation properties in file attributes.
	// Note: there can be multiple relations for the same target with different properties
	for (int32 relationIndex = 0; relationIndex < countRelations; relationIndex++) {
		const char*	  targetId;
        BMessage  properties;
		BNode	  relationNode;
		BString   entryName;

		// create individual relation targets for each relation of the current target
		result = relations->FindMessage(sen::key::kRelations, relationIndex, &properties);

		if (result != B_OK) {
			PRINT(("  > could not get relation properties at %d: %s\n",
				relationIndex, strerror(result) ));
			continue;
		}

		PRINT(("got relation properties:\n"));
		properties.PrintToStream();

		targetId = properties.GetString(sen::attr::kTo);

		// used for self (and later also n-ary) relations
		bool hasRelations = properties.HasMessage(sen::key::kRelations);

		// skip intermediate nodes (only contain sub nodes)
		const char* relationType = properties.GetString(sen::key::kRelationType, relationDefaultType);

		// determine useful file name for relation
		// best fit: label, fallback: relation's shortname
		// a relation to a target is named after the target, else after the label of the relation
		const char* targetName = properties.GetString(sensei::key::kName, "");
		entryName = targetName;
		if (entryName.IsEmpty())
			entryName = properties.GetString(sen::attr::kRelationLabel, "");
		if (entryName.IsEmpty()) {
			PRINT(("  x WARN: expected label not found, falling back to short name.\n"));
			entryName = shortName;
		}

		// file/dir name must be valid
		entryName = RelationFileName(entryName.String());

		// the same name as another relation of the list: the role tells them apart, else the place in the target (all of them have it, not only the later ones)
		int32 sameName = 0;
		for (const BString& other : baseNames) {
			if (other == entryName)
				sameName++;
		}
		const char* role = properties.GetString(sen::onto::core::attr::kRelRole, "");
		if (sameName > 1) {
			BString apart(role);
			if (apart.IsEmpty())
				apart = PlaceInTarget(properties);
			apart.ReplaceAll('/', '\\');
			if (!apart.IsEmpty())
				entryName << " (" << apart << ")";
		}

		// ensure file/dir name is unique. Two targets with the same name (two schools called alike): the second is named like its file, which is unique in its folder and tells
		// them apart the way the Library does ("Volksschule X (Speisinger Straße 20)", else the number at OpenStreetMap)
		const BString wanted(entryName);
		if (BEntry(&relationDir, entryName.String()).Exists()) {
			entry_ref targetRef;
			const auto named = targetOfName.find(wanted);
			const bool sameTarget = named != targetOfName.end() && targetId != NULL && named->second == targetId;
			if (!sameTarget && properties.FindRef(sen::attr::kRelationTargetRef, &targetRef) == B_OK) {
				BString fileName(targetRef.name);
				fileName.ReplaceAll('/', '\\');
				if (fileName != entryName && !BEntry(&relationDir, fileName.String()).Exists())
					entryName = fileName;
			}
		}
		// (two relations with the same target that nothing else tells apart, or a target without a file: counted from 2)
		if (BEntry(&relationDir, entryName.String()).Exists()) {
			const BString base(entryName);
			for (int32 number = 2; BEntry(&relationDir, entryName.String()).Exists(); number++) {
				entryName = base;
				entryName << " #" << number;
			}
		}
		if (targetId != NULL)
			targetOfName[entryName] = targetId;

		// since dynamic relations are generated, they cannot be changed
		// Note: Haiku is single user so perms have to apply to root, too
		// TODO: there seems to be a bug in Haiku's storage kit or Tracker bc you can still delete read-only files!
		// a relation that is read-only (the relations of an ontology to its types) is shown like one of a plugin
		bool readOnly = isDynamic || properties.GetBool(sen::attr::kRelationReadOnly, false);
		mode_t readWriteMode;

		if (hasRelations) {
			readWriteMode = (readOnly ? 0555 : 0777);	// ugo=rx if read-only, else rwx
		} else {
			readWriteMode = (readOnly ? 0444 : 0644);	// ugo=r if read-only, else u=rw (never executable: a file that is would be taken for a program)
		}

		// create file or dir with appropriate permissions
		if (hasRelations) {
			BPath subDirLoc;
			BDirectory subDir;
			BEntry subDirEntry;
			entry_ref subDirRef;

			result = relationDir.CreateDirectory(entryName, &subDir);
			if (result != B_OK) {
				PRINT(("  > error creating relation subdir '%s'': %s\n",
						entryName.String(), strerror(result) ));
				return result;
			}

			subDir.GetEntry(&subDirEntry);
			subDirEntry.GetPath(&subDirLoc);
			subDirEntry.GetRef(&subDirRef);
			relationNode.SetTo(&subDirRef);

			// write relation dir icon if available
			void*  iconBuf;
			size_t iconSize;

			// a relation folder inside a relation folder is a "contains": it gets the icon of that relation, not of
			// the relation type of its content (e.g. a bookmark)
			result = GetSenIcon(sen::onto::core::mime::kContains, "META:ICON", &iconBuf, &iconSize);
			if (result == B_OK) {
				ssize_t sizeWritten = relationNode.WriteAttr("BEOS:ICON", B_VECTOR_ICON_TYPE, 0, iconBuf, iconSize);
				delete[] (char*)iconBuf;
				if (sizeWritten < 0) {	// can be interpreted as an error code
					PRINT(("  x error writing folder icon %s to %s: %s\n",
							sen::attr::kRelationFolderIcon, entryName.String(), strerror(sizeWritten) ));
					// keep on going, not tragic
				}
			}

			// recurse to create complete relation structure for dynamic relations
			if (isDynamic) {
				// the folder of the chosen item is the one to open (an item is found by its own id, not by the ones of its children)
				const char* itemId = properties.GetString(sen::key::kItemId, "");
				if (strlen(selectedId) > 0 && strcmp(itemId, selectedId) == 0) {
					PRINT(("  * found user selected relations path %s\n", relationDirPath.Path() ));
					*openDirRef = subDirRef;
				}

				result = subDirEntry.InitCheck();

				if (result == B_OK) {
					BMessage nestedRelations;
					result = properties.FindMessage(sen::key::kRelations, &nestedRelations);

					if (result == B_OK && ! nestedRelations.IsEmpty()) {
						PRINT(("  >> entering relation subdir %s...\n", subDirRef.name));

						// process nested relations in new subdir
						result = WriteTargetRelations(&nestedRelations, relationConf, &subDirRef, openDirRef);
						if (result != B_OK) {
							PRINT(("  x error writing target relations, aborting.\n"));
							return result;
						}

						PRINT(("  << leaving relation subdir %s...\n", subDirRef.name));
					}
				}
				if (result != B_OK) {
					PRINT(("  x error writing to relation subdir '%s': %s\n",
							subDirLoc.Path(), strerror(result) ));
					return result;
				}
			}
		} else {
			BFile relationTarget(&relationDir, entryName.String(), B_READ_WRITE | B_CREATE_FILE);
			// (the permissions are set below, on the node)
			relationNode.SetTo(&relationDir, entryName.String());

			PRINT(("  > writing to relation file %s...\n", entryName.String() ));
		}

		result = relationNode.InitCheck();
		if (result != B_OK) {
			PRINT(("  x error creating relation target file/dir '%s': %s\n", entryName.String(), strerror(result) ));
			return result;
		}

		relationNode.SetPermissions(readWriteMode);
		BNodeInfo relationNodeInfo(&relationNode);

		result = relationNodeInfo.SetType(relationType);

		// write relation src/target IDs
		BString srcIdStr(srcId);
		BString targetIdStr(targetId);
		if (result == B_OK)
			result = relationNode.WriteAttrString(sen::attr::kRelationSource, &srcIdStr);
		if (result == B_OK)
			result = relationNode.WriteAttrString(sen::attr::kRelationTarget, &targetIdStr);

		// write refs if any
		ssize_t sizeRead, sizeWritten;

		if (result == B_OK) {
			const void* buffer;

			// we deliberately don't use FindRef since we need the raw buffer and size for writing the attribute below
			result = relationConf->FindData(sen::key::kSourceRef, B_REF_TYPE, &buffer, &sizeRead);
			if (result == B_OK) {
				sizeWritten = relationNode.WriteAttr(sen::attr::kRelationSourceRef, B_REF_TYPE, 0, buffer, sizeRead);
				if (sizeWritten <= 0) {
					result = sizeWritten;
					ERROR("  x failed to write relation source ref: %s\n", strerror(result));
					return result;
				}
			} else if (result == B_NAME_NOT_FOUND) {
				result = B_OK;
			}
			// same for target ref
			result = relationConf->FindData(sen::key::kTargetRef, B_REF_TYPE, &buffer, &sizeRead);
			if (result == B_OK) {
				sizeWritten = relationNode.WriteAttr(sen::attr::kRelationTargetRef, B_REF_TYPE, 0, buffer, sizeRead);
				if (sizeWritten <= 0) {
					result = sizeWritten;
					ERROR("  x failed to write relation target ref: %s\n", strerror(result));
					return result;
				}
			} else if (result == B_NAME_NOT_FOUND) {
				result = B_OK;
			}
		}

		if (result != B_OK) {
			ERROR("  x error writing common relation file attributes: %s\n", strerror(result));
			return result;
		}

		int32 countProperties = properties.CountNames(B_ANY_TYPE);

		PRINT(("  * writing %d property attributes for relation #%d, target %s, into file %s:\n",
			   properties.CountNames(B_ANY_TYPE), relationIndex, targetId, entryName.String() ));

		// create a file for each set of properties for all targets
		for (int32 propertyIndex = 0; propertyIndex < countProperties; propertyIndex++) {
			// write out relation properties as file attributes according to message field type (== MIME attr type)
			char*        propertyName;
			type_code    propertyType;
			const void*  data;
			ssize_t	     size;

			result = properties.GetInfo(B_ANY_TYPE, propertyIndex, &propertyName, &propertyType, NULL);
			if (result != B_OK) {
				PRINT(("  x error retrieving propertyName #%d for relation %d of target %s: %s\n",
						propertyIndex, relationIndex, targetId, strerror(result) ));
				continue;
			}

			// the target is in SEN:REL:TO; as SEN:TO the file would be taken for a file that links to the target
			if (strcmp(propertyName, sen::attr::kTo) == 0)
				continue;

			// don't write attributes for internal properties (starting with "_"),
			// they are only temporary or have already been translated to full names.
			if (strncmp(propertyName, "_", 1) == 0) {
				PRINT(("  - skipping internal attribute %s.\n", propertyName));
				continue;
			}

			result = properties.FindData(propertyName, propertyType, &data, &size);
			if (result != B_OK) {
				PRINT(("  skipping property %s for relation %d of target %s, error: %s\n",
						propertyName, relationIndex, targetId, strerror(result) ));
				continue;
			}

			// relation property name and type == MIME type attr name and type
			PRINT(("  > writing relation property %s into attribute.\n", propertyName));

			sizeWritten = relationNode.WriteAttr(propertyName, propertyType, 0, data, size);
			if (sizeWritten < size) {
				if (result < 0)
					result = sizeWritten;
				else
					result = B_BAD_VALUE;

				ERROR(("  x failed to write relation property attribute %s: %s.\n"),
					propertyName, strerror(result));

				return result;
			}
		}   // properties loop
		// (a folder is a nested relation: it keeps the icon that it got above)
		entry_ref targetRef;
		const bool ofTarget = !hasRelations && properties.FindRef(sen::attr::kRelationTargetRef, &targetRef) == B_OK;
		// the item of a self relation is a place in the file of the source: that file is its target (see PrepareRelationTargetFolder)
		const bool inSource = !hasRelations && !ofTarget && relationConf->FindRef(sen::key::kTargetRef, &targetRef) == B_OK;
		if (ofTarget || inSource) {
			// The file has the type of the relation (it carries the properties of the relation as attributes), and says what its target is in META:TYPE, for every relation file whether the
			// relation is a self relation or not: the navigator opens the target as that type, and the icon and the column Type show it
			// (of a relation type that many plugins use, Composition, an item may say itself what it stands for: a work that a bibliography lists is a Reference)
			BString targetType(inSource ? properties.GetString(sen::conf::kMaterialiseAs, "") : "");
			const bool standsFor = !targetType.IsEmpty() || relationConf->HasString(sen::conf::kMaterialiseAs);
			if (targetType.IsEmpty())
				targetType = TypeOfTarget(*relationConf, targetRef);
			if (!targetType.IsEmpty())
				relationNode.WriteAttrString(sen::attr::kType, &targetType);
			// (the icon of what is in the source file is the one of the relation, but for what it stands for: an event of a calendar)
			if (ofTarget || standsFor)
				CopyTargetIcon(relationNode, targetRef, targetType);
		}
		else if (!hasRelations && properties.GetBool(sen::key::kTargetMissing, false))
			WriteBrokenLinkIcon(relationNode);

		// sync after finished writing attributes
		relationNode.Sync();

		// a stored relation can be edited by working with its file: delete, change attributes, move
		entry_ref storedSourceRef;
		if (!readOnly && !hasRelations && relationConf->FindRef(sen::key::kSourceRef, &storedSourceRef) == B_OK) {
			RelationFolders::FileInfo info;
			BEntry fileEntry(&relationDir, entryName.String());
			node_ref fileNode;
			if (fileEntry.GetRef(&info.ref) == B_OK && fileEntry.GetNodeRef(&fileNode) == B_OK
					&& relationDir.GetNodeRef(&info.folder) == B_OK) {
				info.sourceRef = storedSourceRef;
				info.sourceId = srcId;
				info.targetId = targetId;
				info.relationType = relationType;
				info.relationId = properties.GetString(sen::key::kRelationId, "");
				RelationFolders::Instance().RegisterFile(fileNode, info);
			}
		}

	} // relations loop

	UpdateRelationTitle(*workingDirRef, *relationConf);
	return B_OK;
}


status_t
TrackerSenRelations::GetRelationAttributeInfo(const char* relationType, BMessage* attrInfo) {
	// get defined attributes for MIME type of relation, same for all targets of this relation
	BMimeType relationMimeType(relationType);
	status_t result = relationMimeType.GetAttrInfo(attrInfo);
	if (result != B_OK) {
		// a type without attributes of its own still has the ones of all relations
		PRINT(("no attribute info for relation with type %s: %s\n", relationType, strerror(result)));
		attrInfo->MakeEmpty();
	}

	// get additional attributes from relation supertype
	BMimeType relationSuperType;
	relationMimeType.GetSupertype(&relationSuperType);

	if (!relationSuperType.IsInstalled()) {
		PRINT(("MIME supertype for relation %s is not installed, check SEN installation!\n", sen::mime::kRelationSupertype));
		return B_ERROR;
	}

	BMessage attrInfoSuperType;
	result = relationSuperType.GetAttrInfo(&attrInfoSuperType);
	if (result != B_OK) {
		PRINT(("error reading attribute info for relation super type: %s\n", strerror(result) ));
		return result;
	}

	// merge with attributes from supertype (relation)
	// TODO: merge relationConfig
	return attrInfo->Append(attrInfoSuperType);
}


status_t
TrackerSenRelations::RelationDirectoryPath(const char* viewId, const char* relationType, const BMessage* relationConfig, BPath* relationsDirPath)
{
	const char* relationName = relationConfig->GetString(sen::key::kRelationName, relationType);	// fall back

	status_t result = find_directory(B_SYSTEM_TEMP_DIRECTORY, relationsDirPath);
	if (result != B_OK) {
		PRINT(("could not find temp directory: %s\n", strerror(result) ));
		return result;
	}

	result = relationsDirPath->Append("sen");
	relationsDirPath->Append(viewId);

	// the view of one relation type (the menu path of the view starts with the type, see ViewId): its folder is the folder of the relation, with the targets in it
	// and nothing between (a folder for the type that holds one folder for the relation would show it twice)
	{
		BString typeKey(relationType);
		typeKey.ReplaceAll('/', '_');
		const char* slash = strchr(viewId, '/');
		BString leaf(slash != NULL ? slash + 1 : "");
		if (leaf == typeKey || leaf.StartsWith(BString(typeKey) << "_"))
			return result;
	}

	// else the folder is named after the relation (its name is unique among the relations of a file), not after the MIME type, which is the
	// type of the folder and is not for people to read; below the folder of the view, with the other relations of it
	{
		BString folderName(relationName);
		folderName.ReplaceAll('/', '\\');
		if (folderName.IsEmpty() || folderName[0] == '.')
			folderName.Prepend("_");
		BPath candidate(*relationsDirPath);
		candidate.Append(folderName.String());

		// another relation type with the same name keeps its folder: this one is named after its type, too
		char otherType[B_MIME_TYPE_LENGTH];
		BNode other(candidate.Path());
		if (other.InitCheck() == B_OK && BNodeInfo(&other).GetType(otherType) == B_OK && strcmp(otherType, relationType) != 0) {
			const char* shortType = strrchr(relationType, '/');
			folderName << " (" << (shortType != NULL ? shortType + 1 : relationType) << ")";
		}
		relationsDirPath->Append(folderName.String());
	}
	return result;
}


/**
 * The folder of the relations of a type shows the icon that the type has for it (SEN:ICON:FOLDER in its MIME type: a globe in a folder for the spatial relations), if it has one; else
 * it shows the icon of the type. Nothing is said if there is none (most types have none). @return whether an icon was set.
 */
static bool
ApplyFolderIcon(BNode& folder, const char* relationType)
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK || path.Append("mime_db") != B_OK || path.Append(relationType) != B_OK)
		return false;
	BNode mimeNode(path.Path());
	attr_info info;
	if (mimeNode.InitCheck() != B_OK || mimeNode.GetAttrInfo(sen::attr::kRelationFolderIcon, &info) != B_OK || info.type != B_VECTOR_ICON_TYPE || info.size <= 0
			|| info.size > 64 * 1024)
		return false;
	std::vector<char> icon(info.size);
	if (mimeNode.ReadAttr(sen::attr::kRelationFolderIcon, B_VECTOR_ICON_TYPE, 0, icon.data(), info.size) != info.size)
		return false;
	return folder.WriteAttr("BEOS:ICON", B_VECTOR_ICON_TYPE, 0, icon.data(), info.size) == info.size;
}


status_t
TrackerSenRelations::CreateRelationDirectory(
	const char* viewId,
	const char* sourceId,
	const char* sourceName,
	const char* relationType,
	const BMessage* relationConfig,
	entry_ref* relationDirRef)
{
	const char* relationName = relationConfig->GetString(sen::key::kRelationName, relationType);	// fall back
	BString relationLabel(relationConfig->GetString(sen::key::kRelationLabel, relationName));
	if (relationLabel == relationName)
		relationLabel = TitleLabel(*relationConfig, std::set<BString>(), relationName);

	PRINT(("* creating relation dir for relation '%s' with name '%s' and label '%s'...\n",
			relationType, relationName, relationLabel.String()));

	status_t result;
	BPath relationsDirPath;
	result = RelationDirectoryPath(viewId, relationType, relationConfig, &relationsDirPath);
	if (result != B_OK)
		return result;

	// TODO: prepare suitable folder attribute layout using archived relation attribute columns
	// see PoseView::SaveState() and ViewState::ArchiveToStream()
	// better yet, do this in BPoseView::SetupDefaultColumnsIfNeeded()

	BDirectory relationDir(relationsDirPath.Path());
	BEntry relationDirEntry;
	relationDir.GetEntry(&relationDirEntry);

	if (relationDirEntry.Exists()) {
		// sadly there is no Haiku native wrapper for this (yet?)
		// see https://discuss.haiku-os.org/t/missing-remove-directory-to-complement-create-directory
		PRINT(("* removing existing temp relations dir %s\n", relationsDirPath.Path() ));

		std::filesystem::path path(relationsDirPath.Path());
		uint32 entriesDeleted = std::filesystem::remove_all(path);

		if (entriesDeleted <= 0) {
			PRINT(("failed to remove existing temp relations dir %s\n", relationsDirPath.Path() ));
		}
	} else {
		PRINT(("creating relation temp dir at: %s\n", relationsDirPath.Path() ));
	}

	result = create_directory(relationsDirPath.Path(), B_READ_WRITE);
	if (result != B_OK) {
		PRINT(("failed to create temp relations dir at %s: %s\n", relationsDirPath.Path(), strerror(result) ));
		return result;
	}

	// update Dir and ref
	relationDir.SetTo(relationsDirPath.Path());	// force update
	relationDir.GetEntry(&relationDirEntry);

	// add a friendly display name
	// (the targets are named when they are in the folder, see WriteTargetRelations)
	BString folderLabel = RelationTitle(relationLabel.String(), NULL, sourceName);
	BNode relationNode(&relationDirEntry);

	result = relationNode.InitCheck();

	// write file and meta type for relation dir
	if (result == B_OK) {
		BNodeInfo relationNodeInfo(&relationNode);

		if (result == B_OK) result = relationNodeInfo.InitCheck();
		if (result == B_OK) result = relationNodeInfo.SetType(relationType);
		// mark as relation folder for some special features in Tracker (e.g. add/remove relations)
		if (result == B_OK) result = relationNode.WriteAttrString("META:TYPE", new BString(sen::mime::kRelationFolder));
		// add relation properties so we can populate the folder later with proper relation targets
		// todo: move to SEN:ID for easier uniform handling here?
		if (result == B_OK) result = relationNode.WriteAttrString(sen::attr::kRelationSource, new BString(sourceId));
		// TODO: also attach relation message for self relations
		if (result == B_OK) result = relationNode.WriteAttrString(sen::attr::kFolderName, &folderLabel);
		if (result == B_OK) ApplyFolderIcon(relationNode, relationType);
	}

	// return ref
	relationDirEntry.GetRef(relationDirRef);

	return result;
}


/** The vocabularies (attribute name prefixes) that relation properties are named with, see the ontologies of SEN. */
static bool
IsRelationPropertyAttribute(const char* name)
{
	static const char* const kVocabularies[] = {"SEN:", "schema:", "oa:", "be:", "dc:", "dcterms:", "foaf:"};
	for (const char* prefix : kVocabularies) {
		if (strncmp(name, prefix, strlen(prefix)) == 0)
			return true;
	}
	return false;
}


status_t
TrackerSenRelations::ConvertAttributesToMessage(const entry_ref* ref, BMessage* params)
{
	status_t result;

	BNode node(ref);
	BPath path(ref);

	if ((result = node.InitCheck()) != B_OK) {
		ERROR("failed to init node for ref %s: %s\n", path.Path(), strerror(result));
		return result;
	}

	char attrName[B_ATTR_NAME_LENGTH];
	int32 attrCount = 0;
	attr_info attrInfo;

	// iterate through relation target attributes and convert based on the attrInfo
	while ((result = node.GetNextAttrName(attrName)) == B_OK) {
	    if ((result = node.GetAttrInfo(attrName, &attrInfo)) != B_OK) {
		    ERROR("error reading attr_info of attribute %s of ref %s: %s\n", attrName, path.Path(), strerror(result));
		    return result;
        }
		// relation properties are named by the vocabularies of the relation types (SEN:REL:*, schema:*, oa:*, be:*, ...);
		// everything else (BEOS:TYPE, ...) belongs to the file
		if (! IsRelationPropertyAttribute(attrName)) {
			PRINT(("skipping non-managed attribute '%s' of file %s...\n", attrName, path.Leaf()) );
			continue;
		}
		PRINT(("adding attribute %s of file %s...\n", attrName, path.Leaf()) );
		const void *data[attrInfo.size];
		ssize_t bytesRead = node.ReadAttr(attrName, attrInfo.type, 0, data, attrInfo.size);

		if (bytesRead <= 0) {
			ERROR("failed to read attribute value of attribute %s from file %s: %s\n",
				attrName, path.Path(), strerror(result));
			return result;
		}
		// now add to message as typed field
		params->AddData(attrName, attrInfo.type, data, bytesRead);
		attrCount++;
	}
	if (result != B_ENTRY_NOT_FOUND) {
		ERROR("failed to read attributes of ref %s: %s\n", path.Path(), strerror(result));
		return result;
	}
	PRINT(("converted %d attribute(s) for file %s\n", attrCount, path.Leaf()) );
	params->PrintToStream();

	return B_OK;
}


BString
TrackerSenRelations::DisplayNameOf(const entry_ref& ref)
{
	BNode node(&ref);
	BString name;
	if (node.InitCheck() == B_OK) {
		for (const char* attribute : {"dc:title", "META:S:DESC"}) {
			if (node.ReadAttrString(attribute, &name) == B_OK && !name.IsEmpty()) {
				// (a retracted work is said so after its title, which has no mark: bibo:status says it)
				BString status;
				if (node.ReadAttrString("bibo:status", &status) == B_OK && status == "retracted" && !name.EndsWith(" (retracted)"))
					name << " (retracted)";
				return name;
			}
		}
	}
	return BString(ref.name);
}


/** the ref that an attribute of a relation file holds (SEN:REL:SRC, SEN:REL:TRG), if there is a file where it leads */
static bool
ReadRefAttribute(BNode& node, const char* attribute, entry_ref* target)
{
	attr_info info;
	if (node.GetAttrInfo(attribute, &info) != B_OK || info.type != B_REF_TYPE || info.size <= 0)
		return false;

	// the ref is stored as a message holds it: flattened
	bool found = false;
	char* buffer = new char[info.size];
	if (node.ReadAttr(attribute, B_REF_TYPE, 0, buffer, info.size) == info.size) {
		BMessage holder;
		entry_ref ref;
		if (holder.AddData("ref", B_REF_TYPE, buffer, info.size, false) == B_OK && holder.FindRef("ref", &ref) == B_OK
				&& BEntry(&ref).Exists()) {
			*target = ref;
			found = true;
		}
	}
	delete[] buffer;
	return found;
}


entry_ref
TrackerSenRelations::OpenWithRef(const entry_ref& file)
{
	// (an item that stands for an entity is left as it is: opening it makes the entity; a target that is gone leaves the file of the relation)
	if (IsMaterialisableItem(file))
		return file;
	const entry_ref target = RelationTargetOrSelf(&file);
	return BEntry(&target).Exists() ? target : file;
}


entry_ref
TrackerSenRelations::RelationTargetOrSelf(const entry_ref* ref)
{
	// a folder is a nested (n-ary) relation: what is done with it is done with that relation
	BEntry entry(ref);
	if (entry.InitCheck() != B_OK || entry.IsDirectory())
		return *ref;

	BNode node(ref);
	entry_ref target;
	if (node.InitCheck() != B_OK || !ReadRefAttribute(node, sen::attr::kRelationTargetRef, &target))
		return *ref;
	return target;
}


bool
TrackerSenRelations::HasRelationSource(const entry_ref& entry)
{
	BNode node(&entry);
	attr_info info;
	return node.InitCheck() == B_OK && node.GetAttrInfo(sen::attr::kRelationSourceRef, &info) == B_OK && info.type == B_REF_TYPE;
}


bool
TrackerSenRelations::RelationSource(const entry_ref& entry, entry_ref* source)
{
	BNode node(&entry);
	if (node.InitCheck() != B_OK)
		return false;
	if (ReadRefAttribute(node, sen::attr::kRelationSourceRef, source))
		return true;

	BString id;
	if (node.ReadAttrString(sen::attr::kRelationSource, &id) != B_OK || id.IsEmpty())
		return false;
	BMessage ask(sen::cmd::kQueryRefForId), reply;
	ask.AddString(sen::attr::kId, id);
	return BMessenger(sen::kServerSignature).SendMessage(&ask, &reply, 5000000, 5000000) == B_OK && reply.FindRef("ref", source) == B_OK
		&& BEntry(source).Exists();
}


bool
TrackerSenRelations::IsEntityFile(const entry_ref& ref, BString* entityType)
{
	BEntry entry(&ref);
	if (entry.InitCheck() != B_OK || entry.IsDirectory())
		return false;
	BNode node(&ref);
	char type[B_MIME_TYPE_LENGTH];
	type[0] = '\0';
	if (node.InitCheck() != B_OK || BNodeInfo(&node).GetType(type) != B_OK || strncmp(type, "entity/", 7) != 0)
		return false;
	if (entityType != NULL)
		*entityType = type;
	return true;
}


/** the configuration of a relation type: a resource of its MIME type, which is an attribute in the MIME database of the user (what the server reads, too) */
static bool
ReadRelationConfig(const char* type, BMessage* config)
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK || path.Append("mime_db") != B_OK || path.Append(type) != B_OK)
		return false;
	BNode mime(path.Path());
	attr_info info;
	if (mime.InitCheck() != B_OK || mime.GetAttrInfo(sen::attr::kRelationConfig, &info) != B_OK || info.size <= 0)
		return false;
	std::vector<char> buffer(info.size);
	return mime.ReadAttr(sen::attr::kRelationConfig, B_MESSAGE_TYPE, 0, buffer.data(), info.size) == info.size
		&& config->Unflatten(buffer.data()) == B_OK;
}


/** the relation attributes of a file whose type says that opening the file leads to a source of the relation */
static std::vector<BString>
LeadingAttributes(const entry_ref& file)
{
	std::vector<BString> attributes;
	BNode node(&file);
	if (node.InitCheck() != B_OK)
		return attributes;
	const size_t prefix = strlen(sen::attr::kRelationPrefix);
	char name[B_ATTR_NAME_LENGTH];
	node.RewindAttrs();
	while (node.GetNextAttrName(name) == B_OK) {
		if (strncmp(name, sen::attr::kRelationPrefix, prefix) != 0)
			continue;
		BString type(sen::mime::kRelationPrefix);
		type << (name + prefix);
		BMessage config;
		if (ReadRelationConfig(type.String(), &config) && config.GetBool(sen::conf::kOpensSource, false))
			attributes.push_back(name);
	}
	return attributes;
}


/** how good a publication is to read: 0 a document, 1 a preprint (its type says so, or its DOI is the one that arXiv gives), 2 the bookmark of a web page */
static int
ReadingRank(const entry_ref& file)
{
	BNode node(&file);
	char type[B_MIME_TYPE_LENGTH];
	if (node.InitCheck() == B_OK && BNodeInfo(&node).GetType(type) == B_OK && strcasecmp(type, "application/x-vnd.Be-bookmark") == 0)
		return 2;
	BString kind, identifier;
	node.ReadAttrString("dc:type", &kind);
	node.ReadAttrString("dc:identifier", &identifier);
	return kind == "preprint" || identifier.IFindFirst("10.48550/arxiv.") >= 0 ? 1 : 0;
}


bool
TrackerSenRelations::HasDefaultTarget(const entry_ref& entity)
{
	return IsEntityFile(entity) && !LeadingAttributes(entity).empty();
}


bool
TrackerSenRelations::DefaultTarget(const entry_ref& entity, entry_ref* target)
{
	if (!IsEntityFile(entity))
		return false;
	BMessenger server(sen::kServerSignature);
	BNode node(&entity);
	int best = INT_MAX;
	for (const BString& attribute : LeadingAttributes(entity)) {
		attr_info info;
		if (node.GetAttrInfo(attribute.String(), &info) != B_OK || info.size <= 0)
			continue;
		std::vector<char> buffer(info.size);
		BMessage relations;
		if (node.ReadAttr(attribute.String(), info.type, 0, buffer.data(), info.size) != info.size || relations.Unflatten(buffer.data()) != B_OK)
			continue;
		// (the attribute has a message for each file at the other end, named after its SEN:ID)
		char* id;
		type_code code;
		for (int32 index = 0; relations.GetInfo(B_MESSAGE_TYPE, index, &id, &code) == B_OK; index++) {
			BMessage ask(sen::cmd::kQueryRefForId), reply;
			ask.AddString(sen::attr::kId, id);
			entry_ref file;
			if (server.SendMessage(&ask, &reply, 5000000, 5000000) != B_OK || reply.FindRef("ref", &file) != B_OK || !BEntry(&file).Exists()
					|| IsEntityFile(file) || sen::trash::IsInTrash(file))
				continue;
			const int rank = ReadingRank(file);
			if (rank < best) {
				best = rank;
				*target = file;
			}
		}
	}
	return best != INT_MAX;
}


bool
TrackerSenRelations::IsMaterialisableItem(const entry_ref& ref, BString* entityType)
{
	BEntry entry(&ref);
	if (entry.InitCheck() != B_OK || entry.IsDirectory())
		return false;
	BNode node(&ref);
	char type[B_MIME_TYPE_LENGTH];
	type[0] = '\0';
	if (node.InitCheck() != B_OK || BNodeInfo(&node).GetType(type) != B_OK || strncmp(type, "relation/", 9) != 0)
		return false;
	entry_ref target;
	if (!ReadRefAttribute(node, sen::attr::kRelationTargetRef, &target))
		return false;

	// an item may say itself what it stands for (of a relation type that many plugins use: a work that a bibliography lists)
	BString own;
	if (node.ReadAttrString(sen::conf::kMaterialiseAs, &own) == B_OK && own.StartsWith("entity/")) {
		if (entityType != NULL)
			*entityType = own;
		return true;
	}

	BMessage config;
	BString materialiseAs;
	// (of a lazy relation, the citations, an entry is the entity or the file itself: only what is pending is not, and that is no entry of a folder)
	if (!ReadRelationConfig(type, &config) || config.FindString(sen::conf::kMaterialiseAs, &materialiseAs) != B_OK || materialiseAs.IsEmpty()
			|| config.GetBool(sen::conf::kLazy, false))
		return false;
	if (entityType != NULL)
		*entityType = materialiseAs;
	return true;
}


status_t
TrackerSenRelations::MaterialiseItems(const std::vector<entry_ref>& items, std::vector<entry_ref>* entities, const entry_ref* destination)
{
	entities->assign(items.size(), entry_ref());
	BMessenger server(sen::kServerSignature);
	if (!server.IsValid())
		return B_ERROR;

	// the items that hold the same file (the events of one calendar) are asked for at once
	std::vector<bool> done(items.size(), false);
	status_t status = B_OK;
	for (size_t first = 0; first < items.size(); first++) {
		if (done[first])
			continue;
		BNode node(&items[first]);
		entry_ref source;
		char type[B_MIME_TYPE_LENGTH];
		type[0] = '\0';
		if (node.InitCheck() != B_OK || BNodeInfo(&node).GetType(type) != B_OK || !ReadRefAttribute(node, sen::attr::kRelationTargetRef, &source)) {
			done[first] = true;
			continue;
		}
		BMessage request(sen::cmd::kRelationsMaterialise);
		request.AddRef(sen::key::kSourceRef, &source);
		request.AddString(sen::key::kRelationType, type);
		if (destination != NULL)
			request.AddRef(sen::key::kDestinationRef, destination);
		std::vector<size_t> group;
		std::vector<BString> ids;
		for (size_t each = first; each < items.size(); each++) {
			if (done[each])
				continue;
			BNode other(&items[each]);
			entry_ref otherSource;
			char otherType[B_MIME_TYPE_LENGTH];
			otherType[0] = '\0';
			if (other.InitCheck() != B_OK || BNodeInfo(&other).GetType(otherType) != B_OK || strcmp(otherType, type) != 0
					|| !ReadRefAttribute(other, sen::attr::kRelationTargetRef, &otherSource) || !(otherSource == source))
				continue;
			BMessage properties;
			ConvertAttributesToMessage(&items[each], &properties);
			request.AddMessage(sen::key::kRelationProperties, &properties);
			ids.push_back(BString(properties.GetString(sen::key::kItemId, "")));
			group.push_back(each);
			done[each] = true;
		}

		BMessage reply;
		// (the plugin is started and may read a calendar of years: the server gives up on it after 90 s)
		status_t result = server.SendMessage(&request, &reply, 100000000, 100000000);
		if (result == B_OK)
			result = reply.GetInt32(sen::key::kResult, B_ERROR);
		if (result != B_OK) {
			ERROR("the SEN server could not make the entities of the items of %s: %s\n", type, strerror(result));
			status = result;
			continue;
		}
		BMessage target;
		for (int32 index = 0; reply.FindMessage(sensei::key::kTargets, index, &target) == B_OK; index++) {
			entry_ref entity;
			const char* itemId = target.GetString(sen::key::kItemId, "");
			if (target.FindRef(sen::key::kTargetRef, &entity) != B_OK)
				continue;
			for (size_t i = 0; i < group.size(); i++) {
				if (ids[i] == itemId) {
					(*entities)[group[i]] = entity;
					break;
				}
			}
		}
	}
	return status;
}


namespace {

struct ItemToOpen {
	entry_ref	source;
	BString		relationType;
	BMessage	properties;
	bool		reveal;
};

int32
OpenItemThread(void* data)
{
	ItemToOpen* item = static_cast<ItemToOpen*>(data);

	BMessenger server(sen::kServerSignature);
	if (server.IsValid()) {
		BMessage request(sen::cmd::kRelationsMaterialise);
		request.AddRef(sen::key::kSourceRef, &item->source);
		request.AddString(sen::key::kRelationType, item->relationType);
		request.AddMessage(sen::key::kRelationProperties, &item->properties);

		BMessage reply;
		// (the plugin is started and may read a calendar of years: the server gives up on it after 90 s)
		status_t result = server.SendMessage(&request, &reply, 100000000, 100000000);
		if (result == B_OK)
			result = reply.GetInt32(sen::key::kResult, B_ERROR);
		BMessage target;
		entry_ref entity;
		if (result == B_OK && reply.FindMessage(sensei::key::kTargets, 0, &target) == B_OK && target.FindRef(sen::key::kTargetRef, &entity) == B_OK) {
			if (item->reveal)
				RevealFiles(std::vector<entry_ref>(1, entity));
			else {
				// (as any file that is opened: with the default application of its type)
				BMessage* open = new BMessage(B_REFS_RECEIVED);
				open->AddRef("refs", &entity);
				be_app_messenger.SendMessage(open);
			}
		} else
			ERROR("the SEN server could not make the entity of an item of %s: %s\n", item->relationType.String(), strerror(result));
	}
	delete item;
	return 0;
}

}	// namespace


void
TrackerSenRelations::OpenItemAsEntity(const entry_ref& source, const char* relationType, const BMessage& properties, bool reveal)
{
	ItemToOpen* item = new ItemToOpen();
	item->source = source;
	item->relationType = relationType;
	item->properties = properties;
	item->reveal = reveal;
	// (the id of the item as the files of the items have it, which is what the plugin gives back with the entity)
	if (!item->properties.HasString(sen::key::kItemId) && item->properties.HasString(sensei::key::kItemId))
		item->properties.AddString(sen::key::kItemId, item->properties.GetString(sensei::key::kItemId, ""));
	// (what makes the item the same one again, its identifier, as the plugin of the calendar says it in a listing: `uid`)
	if (!item->properties.HasString(sen::onto::temporal::attr::kUid) && item->properties.HasString("uid"))
		item->properties.AddString(sen::onto::temporal::attr::kUid, item->properties.GetString("uid", ""));

	thread_id thread = spawn_thread(OpenItemThread, "open item as entity", B_NORMAL_PRIORITY, item);
	if (thread < B_OK || resume_thread(thread) != B_OK)
		delete item;
}


bool
TrackerSenRelations::SelfRelationNode(const entry_ref* ref, entry_ref* source, BMessage* relations)
{
	BNode node(ref);
	attr_info info;
	// the nodes of the view of a plugin have the id of their item (stored relations have none)
	if (node.InitCheck() != B_OK || node.GetAttrInfo(sen::key::kItemId, &info) != B_OK || !ReadRefAttribute(node, sen::attr::kRelationTargetRef, source))
		return false;

	relations->MakeEmpty();
	if (node.GetAttrInfo(sen::key::kRelations, &info) == B_OK && info.type == B_MESSAGE_TYPE && info.size > 0) {
		char* buffer = new char[info.size];
		if (node.ReadAttr(sen::key::kRelations, B_MESSAGE_TYPE, 0, buffer, info.size) == info.size)
			relations->Unflatten(buffer);
		delete[] buffer;
	}
	return true;
}


uint32
TrackerSenRelations::SenModeKey()
{
	// the key is a setting of SEN (the Settings window of its Deskbar menu); the file is looked at once a second, not at every mouse move
	static BLocker lock("SEN mode key");
	static bigtime_t checked = 0;
	static uint32 key = B_COMMAND_KEY;

	BAutolock locker(lock);
	bigtime_t now = system_time();
	if (checked != 0 && now - checked < 1000000)
		return key;
	checked = now;

	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK && path.Append("sen") == B_OK
			&& path.Append(sen::config::kSettingsFile) == B_OK) {
		BFile file(path.Path(), B_READ_ONLY);
		BMessage settings;
		int32 stored;
		if (file.InitCheck() == B_OK && settings.Unflatten(&file) == B_OK
				&& settings.FindInt32(sen::key::kModifierKey, &stored) == B_OK
				&& (stored == B_COMMAND_KEY || stored == B_OPTION_KEY || stored == B_CONTROL_KEY || stored == B_SHIFT_KEY))
			key = (uint32)stored;
		else
			key = B_COMMAND_KEY;
	}
	return key;
}


bool
TrackerSenRelations::IsSenMode()
{
	return (modifiers() & SenModeKey()) != 0;
}


bool
TrackerSenRelations::HasNoRelations(const entry_ref* ref)
{
	BPath path(ref);
	BVolume volume(ref->device);
	if (path.InitCheck() != B_OK || volume.InitCheck() != B_OK)
		return false;

	BPath trash, desktop;
	if (find_directory(B_TRASH_DIRECTORY, &trash, false, &volume) == B_OK) {
		// the Trash itself and everything below it
		BString trashPath(trash.Path());
		if (trashPath == path.Path() || BString(path.Path()).StartsWith(trashPath << "/"))
			return true;
	}
	if (find_directory(B_DESKTOP_DIRECTORY, &desktop, false, &volume) == B_OK && BString(desktop.Path()) == path.Path())
		return true;

	return false;
}


// How many other files list this one as the target of a relation that they keep only with themselves: in `SEN:TO` a one-way relation (the Affiliation of a person with an institution), in `SEN:META`
// an association (a label, a context, a topic: the file that is referred to is a meta entity). The files are counted once, whatever the query reports. The file that has no `SEN:ID` is the
// target of nothing.
static int32
CountIncomingFrom(const entry_ref& ref, const char* list)
{
	BNode node(&ref);
	BString id;
	if (node.InitCheck() != B_OK || node.ReadAttrString(sen::attr::kId, &id) != B_OK || id.IsEmpty())
		return 0;

	BString predicate("(");
	predicate << sen::idlist::ContainsPredicate(list, id.String()).c_str() << ")";
	std::set<std::string> files;
	BVolumeRoster roster;
	BVolume volume;
	while (roster.GetNextVolume(&volume) == B_OK) {
		if (!volume.KnowsQuery() || !volume.KnowsAttr())
			continue;
		BQuery query;
		if (query.SetVolume(&volume) != B_OK || query.SetPredicate(predicate.String()) != B_OK || query.Fetch() != B_OK)
			continue;
		entry_ref hit;
		while (query.GetNextRef(&hit) == B_OK) {
			if (hit == ref)
				continue;
			BString key;
			key << (int64)hit.device << ":" << (int64)hit.directory << ":" << hit.name;
			files.insert(key.String());
		}
	}
	return (int32)files.size();
}


bool
TrackerSenRelations::IsProtectedFolder(const BEntry& entry, BString* reason)
{
	BPath path;
	BPath contexts;
	if (entry.GetPath(&path) != B_OK || find_directory(B_USER_SETTINGS_DIRECTORY, &contexts) != B_OK || contexts.Append("sen") != B_OK
			|| contexts.Append(sen::config::kContextsDir) != B_OK)
		return false;

	BPath defaultContext(contexts);
	defaultContext.Append(sen::config::kContextDefault);
	if (strcmp(path.Path(), defaultContext.Path()) == 0) {
		if (reason != NULL)
			reason->SetTo("The Default context can't be deleted, renamed, or moved — it represents all files.");
		return true;
	}
	if (strcmp(path.Path(), contexts.Path()) == 0) {
		if (reason != NULL)
			reason->SetTo("This folder holds your contexts, including the Default context, which can't be deleted. Delete an individual context instead.");
		return true;
	}
	return false;
}


bool
TrackerSenRelations::CanDelete(const BObjectList<entry_ref, true>& refs)
{
	// the Default context is never deleted: the whole deletion is refused, and the user is told why
	for (int32 index = 0; index < refs.CountItems(); index++) {
		const entry_ref* ref = refs.ItemAt(index);
		BString reason;
		if (ref != NULL && IsProtectedFolder(BEntry(ref), &reason)) {
			BAlert* alert = new BAlert("", reason.String(), "OK", NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
			alert->Go();
			return false;
		}
	}
	return true;
}


bool
TrackerSenRelations::ConfirmDeletion(const BObjectList<entry_ref, true>& refs, std::function<void(const entry_ref&)> showRelations)
{
	if (!CanDelete(refs))
		return false;

	std::vector<entry_ref> related;		// the files that have relations to files that are there
	std::vector<entry_ref> referenced;	// meta entities (a context, a topic, a label) that other files refer to
	int32 referencingFiles = 0;			// how many files refer to them

	for (int32 index = 0; index < refs.CountItems(); index++) {
		const entry_ref* ref = refs.ItemAt(index);
		if (ref == NULL || HasNoRelations(ref))
			continue;

		// A file that has a label or a context is deleted right away: the tag is with the file. It is the other way round that asks: a meta entity that files refer to.
		const int32 tags = CountIncomingFrom(*ref, sen::attr::kMeta);
		if (tags > 0) {
			referenced.push_back(*ref);
			referencingFiles += tags;
		}

		BNode node(ref);
		std::vector<std::string> ids;
		const bool outgoing = node.InitCheck() == B_OK && sen::lookup::TargetIds(node, &ids) == B_OK && !ids.empty();
		// (what other files have to this one and keep only with themselves: the file is the target of relations that its own lists do not show)
		const bool incoming = CountIncomingFrom(*ref, sen::attr::kTo) > 0;
		if (!outgoing && !incoming)
			continue;

		// (relations to files that are gone are no reason to ask: they are removed with the file, without a word)
		bool anyThere = incoming;		// (the files that point to it are there)
		for (const std::string& id : ids) {
			entry_ref target;
			if (sen::lookup::EntryForId(id, &target) == B_OK) {
				anyThere = true;
				break;
			}
		}
		if (anyThere)
			related.push_back(*ref);
	}

	if (related.empty() && referenced.empty())
		return true;

	BString message;
	if (referenced.empty()) {
		if (related.size() == 1)
			message << "This file still has relations.\n\nDeleting it will also remove those relations. Delete it anyway?";
		else
			message << "These files still have relations.\n\nDeleting them will also remove those relations. Delete them anyway?";
	} else {
		// what is said once for everything that is deleted: the relations, and the files that refer to a meta entity
		bool several = (related.size() + referenced.size()) > 1;
		if (!related.empty()) {
			message << (related.size() == 1 ? "This file still has relations. Deleting it will also remove them." :
				"These files still have relations. Deleting them will also remove them.");
			message << "\n\n";
		}
		if (referenced.size() == 1) {
			BNode node(&referenced[0]);
			char type[B_MIME_TYPE_LENGTH], description[B_MIME_TYPE_LENGTH];
			type[0] = description[0] = '\0';
			BNodeInfo(&node).GetType(type);
			BMimeType mime(type);
			mime.GetShortDescription(description);
			message << "This " << (description[0] != '\0' ? description : "item") << " is referenced by " << referencingFiles
				<< (referencingFiles == 1 ? " file." : " files.");
		} else {
			message << "These " << (int32)referenced.size() << " items are referenced by " << referencingFiles << " files in total.";
		}
		message << " Are you sure you want to delete " << (several ? "them?" : "it?");
	}

	const bool offerShow = showRelations && !related.empty();
	for (;;) {
		BAlert* alert;
		if (offerShow) {
			alert = new BAlert("", message.String(), "Show in Tracker", "Cancel", "Delete", B_WIDTH_AS_USUAL, B_OFFSET_SPACING, B_WARNING_ALERT);
			alert->SetShortcut(1, B_ESCAPE);
		} else {
			alert = new BAlert("", message.String(), "Cancel", "Delete", NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
			alert->SetShortcut(0, B_ESCAPE);
		}
		int32 button = alert->Go();
		if (offerShow && button == 0) {
			// (the windows are opened by the file manager; the question is asked again)
			for (size_t i = 0; i < related.size() && i < 5; i++)
				showRelations(related[i]);
			continue;
		}
		return button == (offerShow ? 2 : 1);
	}
}


BString
TrackerSenRelations::SenIdOf(const BEntry& entry)
{
	BNode node(&entry);
	BString id;
	if (node.InitCheck() != B_OK || node.ReadAttrString(sen::attr::kId, &id) != B_OK)
		id.SetTo("");
	return id;
}


void
TrackerSenRelations::ForgetDeleted(const BString& senId, const entry_ref& ref)
{
	if (senId.IsEmpty())
		return;
	BMessenger server(sen::kServerSignature);
	if (!server.IsValid())
		return;		// (the references stay behind: Check & Repair of the SEN menu finds and removes them)
	BMessage forget(sen::cmd::kRelationsRemoveReferences);
	forget.AddString(sen::attr::kId, senId);
	forget.AddRef(sen::key::kSourceRef, &ref);
	// (not waited for: the server does it in its own time, and the file is gone already)
	server.SendMessage(&forget);
}


void
TrackerSenRelations::ApplySticky(const entry_ref& ref)
{
	BMessenger server(sen::kServerSignature);
	if (!server.IsValid())
		return;
	BMessage apply(sen::cmd::kClassificationApplySticky);
	apply.AddRef(sen::key::kSourceRef, &ref);
	server.SendMessage(&apply);
}


// copied from SEN SelfRelationHandler
status_t
TrackerSenRelations::GetInodeForRef(const entry_ref* srcRef, BString* inode)
{
	// get inode as folder ID instead of SEN:ID, no need to create one for now
	BEntry srcEntry(srcRef);
	status_t result = srcEntry.InitCheck();

	if (result == B_OK) {
		struct stat srcStat;
		result = srcEntry.GetStat(&srcStat);

		if (result == B_OK) {
			*inode << srcStat.st_ino;
		}
	}
	if (result != B_OK) {
		PRINT(("WARNING: could not get inode for srcRef %s: %s\n", srcRef->name, strerror(result) ));
		// fall back
		*inode << srcRef->device << "_" << srcRef->directory << "_" << srcRef->name;
	}

	return result;
}


// todo: move to library or SEN core later
status_t
TrackerSenRelations::GetSenIcon(const char* mimeType, const char* iconType, void** iconBuffer, size_t* iconSize) {
	status_t result;

	// check for supported icon types
	BString type(iconType);
	if (type != sen::attr::kRelationFolderIcon && type != "META:ICON") {
		return B_BAD_VALUE;
	}

	BPath path;
	result = find_directory(B_USER_SETTINGS_DIRECTORY, &path);
	if (result != B_OK) {
		fprintf(stderr, "could not find user settings directory: %s\n", strerror(result));
		return result;
	}

	path.Append("mime_db");

	BDirectory mimeDir(path.Path());
	BEntry mimeEntry(&mimeDir, mimeType);

	result = mimeEntry.InitCheck();
	if (result != B_OK) {
		fprintf(stderr, "error accessing MIME type %s in MIME DB: %s\n", mimeType, strerror(result));
		return result;
	}
	if (! mimeEntry.Exists()) {
		fprintf(stderr, "could not find MIME type %s in MIME DB: %s\n", mimeType, strerror(result));
		return B_ENTRY_NOT_FOUND;
	}

	// read icon attribute from MIME type file directly
	BNode mimeNode(&mimeEntry);
	if (mimeNode.InitCheck() != B_OK) {
		fprintf(stderr, "error accessing MIME DB file %s: %s\n", mimeType, strerror(result));
		return result;
	}

	// get size for icon attribute
	attr_info attrInfo;
	result = mimeNode.GetAttrInfo(iconType, &attrInfo);
	if (result != B_OK) {
		PRINT(("  x failed to get attr_info of type '%s' for icon attribute '%s': %s\n",
			mimeType, iconType, strerror(result) ));
		return result;
	}

	*iconBuffer = new char[attrInfo.size];
	*iconSize   = attrInfo.size;

	ssize_t sizeRead = mimeNode.ReadAttr(iconType, B_VECTOR_ICON_TYPE, 0, *iconBuffer, *iconSize);
	if (sizeRead < 0) {
		result = sizeRead;	// can be interpreted as error code

		fprintf(stderr, "error reading %s icon from MIME DB type %s: %s\n",
				iconType, mimeType, strerror(result));
		return result;
	}

	return result;
}


BBitmap*
TrackerSenRelations::FolderIconBitmap(const char* relationType, icon_size which)
{
	BBitmap* bitmap = new BBitmap(BRect(BPoint(0, 0), be_control_look->ComposeIconSize(which)), B_RGBA32);
	if (bitmap->InitCheck() != B_OK) {
		delete bitmap;
		return NULL;
	}

	// the folder of the relations of the type (a type that has none is not told: most have none yet)
	void* buffer = NULL;
	size_t size = 0;
	if (relationType != NULL && relationType[0] != '\0'
			&& GetSenIcon(relationType, sen::attr::kRelationFolderIcon, &buffer, &size) == B_OK && buffer != NULL) {
		const status_t drawn = BIconUtils::GetVectorIcon((const uint8*)buffer, size, bitmap);
		delete[] (char*)buffer;
		if (drawn == B_OK)
			return bitmap;
	} else if (buffer != NULL) {
		delete[] (char*)buffer;
	}

	// else the folder of the system: a relation is a folder of what it relates
	if (BMimeType("application/x-vnd.Be-directory").GetIcon(bitmap, which) == B_OK)
		return bitmap;
	delete bitmap;
	return NULL;
}


/** A name for a file or folder that has no `/` and does not start with a dot (that is how Tracker hides it). */
static void
SafeViewName(BString* name)
{
	name->ReplaceAll('/', '_');
	if (name->IsEmpty() || (*name)[0] == '.')
		name->Prepend("_");
}


/** The anchor of the views of a file: its SEN:ID, a file that has none by its inode (with the device, the inodes of two volumes are not unique). */
static BString
ViewAnchorOf(const entry_ref& source)
{
	BString anchor;
	BNode node(&source);
	if (node.InitCheck() == B_OK && node.ReadAttrString(sen::attr::kId, &anchor) == B_OK && !anchor.IsEmpty()) {
		SafeViewName(&anchor);
		return anchor;
	}
	anchor.SetTo("i");
	struct stat st;
	if (BEntry(&source).GetStat(&st) == B_OK)
		anchor << st.st_dev << "_" << st.st_ino;
	else
		anchor << source.device << "_" << source.directory << "_" << source.name;
	SafeViewName(&anchor);
	return anchor;
}


void
TrackerSenRelations::ViewId(const entry_ref& source, const char* menuPath, BString* viewId)
{
	BString key(menuPath != NULL ? menuPath : "");
	SafeViewName(&key);
	viewId->SetTo(ViewAnchorOf(source));
	*viewId << "/" << key;
	ClearView(viewId->String());
}


void
TrackerSenRelations::ViewIdOfSelection(const std::vector<entry_ref>& sources, const char* menuPath, BString* viewId)
{
	std::vector<std::string> anchors;
	for (const entry_ref& source : sources)
		anchors.push_back(ViewAnchorOf(source).String());
	std::sort(anchors.begin(), anchors.end());

	// FNV-1a of all the ids: the same files are the same folder
	uint64 hash = 1469598103934665603ULL;
	for (const std::string& anchor : anchors) {
		for (char c : anchor) {
			hash ^= (uint8) c;
			hash *= 1099511628211ULL;
		}
		hash ^= '/';
		hash *= 1099511628211ULL;
	}
	char text[32];
	snprintf(text, sizeof(text), "common_%012llx", (unsigned long long) (hash & 0xffffffffffffULL));

	BString key(menuPath != NULL ? menuPath : "");
	SafeViewName(&key);
	viewId->SetTo(text);
	*viewId << "/" << key;
	ClearView(viewId->String());
}


/** Forget the folders of a tree and delete it, deepest first. */
static void
RemoveViewTree(const entry_ref& folder)
{
	BDirectory directory(&folder);
	if (directory.InitCheck() != B_OK)
		return;
	node_ref node;
	if (directory.GetNodeRef(&node) == B_OK)
		RelationFolders::Instance().Forget(node);

	std::vector<BEntry> entries;
	BEntry entry;
	while (directory.GetNextEntry(&entry) == B_OK)
		entries.push_back(entry);
	for (BEntry& each : entries) {
		entry_ref ref;
		if (each.IsDirectory() && each.GetRef(&ref) == B_OK)
			RemoveViewTree(ref);
		each.Remove();
	}
}


void
TrackerSenRelations::ClearView(const char* viewId)
{
	BPath path;
	if (find_directory(B_SYSTEM_TEMP_DIRECTORY, &path) != B_OK || path.Append("sen") != B_OK || path.Append(viewId) != B_OK)
		return;
	BEntry entry(path.Path());
	entry_ref ref;
	if (entry.InitCheck() != B_OK || !entry.Exists() || entry.GetRef(&ref) != B_OK)
		return;
	if (entry.IsDirectory())
		RemoveViewTree(ref);
	entry.Remove();
}


bool
TrackerSenRelations::IsDirectionKind(const BMessage& relationConfig, const char* kind)
{
	if (kind == NULL || kind[0] == '\0')
		return false;
	BMessage direction;
	for (const char* name : { sen::conf::kRelation, sen::conf::kInverse }) {
		if (relationConfig.FindMessage(name, &direction) == B_OK && strcmp(direction.GetString(sen::attr::kRelationLabel, ""), kind) == 0)
			return true;
	}
	return false;
}


void
TrackerSenRelations::GroupByDirection(const BMessage& relationConfig, BMessage* list)
{
	std::vector<std::pair<BString, BMessage>> directions;	// kind, the relations of it
	BMessage grouped;
	BMessage item;
	for (int32 index = 0; list->FindMessage(sen::key::kRelations, index, &item) == B_OK; index++) {
		BString kind(item.GetString(sen::attr::kRelationKind, ""));
		if (!IsDirectionKind(relationConfig, kind.String())) {
			grouped.AddMessage(sen::key::kRelations, &item);
			continue;
		}
		BMessage* children = NULL;
		for (auto& each : directions) {
			if (each.first == kind)
				children = &each.second;
		}
		if (children == NULL) {
			directions.push_back(std::make_pair(kind, BMessage()));
			children = &directions.back().second;
		}
		children->AddMessage(sen::key::kRelations, &item);
	}
	if (directions.empty())
		return;

	for (const auto& each : directions) {
		BMessage node;
		node.AddString(sensei::key::kName, each.first);
		node.AddString(sen::attr::kRelationLabel, each.first);
		node.AddString(sen::attr::kRelationKind, each.first);
		node.AddMessage(sen::key::kRelations, &each.second);
		grouped.AddMessage(sen::key::kRelations, &node);
	}
	*list = grouped;
}


void
TrackerSenRelations::RelationsToList(const BMessage& relations, const BMessage& idToRef, const BMessage& idToName,
	BMessage* list)
{
	char* targetId;
	type_code type;
	int32 count;
	for (int32 i = 0; relations.GetInfo(B_MESSAGE_TYPE, i, &targetId, &type, &count) == B_OK; i++) {
		for (int32 set = 0; set < count; set++) {
			BMessage properties;
			if (relations.FindMessage(targetId, set, &properties) != B_OK)
				continue;

			properties.RemoveName(sen::attr::kTo);
			properties.AddString(sen::attr::kTo, targetId);

			entry_ref target;
			BString name;
			if (idToRef.FindRef(targetId, &target) == B_OK) {
				// the title of the target, not its file name (the name of a MIME type is not what a user knows it by)
				if (idToName.FindString(targetId, &name) != B_OK || name.IsEmpty())
					name = target.name;
				// the file of the relation stands for it: the menus of the relation are about the target
				properties.RemoveName(sen::attr::kRelationTargetRef);
				properties.AddRef(sen::attr::kRelationTargetRef, &target);
			} else {
				// a relation to a file that does not exist (any more)
				// (named by its label, else as what it is: the ID of the target is nothing a user knows it by)
				name = properties.GetString(sen::attr::kRelationLabel, "");
				if (name.IsEmpty())
					name = "Missing file";
				else
					name << " (missing)";
				properties.RemoveName(sen::key::kTargetMissing);
				properties.AddBool(sen::key::kTargetMissing, true);
			}
			// a relation that has a title of its own (a place inside its target: an event of a calendar file, a page of a document) is named by it: the title of the target is that of
			// the whole file and is the same for all of them. This holds for any relation type: nothing here knows what the relation is about.
			BString itemTitle(properties.GetString("dc:title", ""));
			itemTitle.Trim();
			if (!itemTitle.IsEmpty())
				name = itemTitle;
			properties.RemoveName(sensei::key::kName);
			properties.AddString(sensei::key::kName, name);

			list->AddMessage(sen::key::kRelations, &properties);
		}
	}
}


/**
 * The files that have a classification (a label, a topic...) as a query for its ID, titled "Files with Label "Homework"": for the SEN server, when a classification is
 * chosen in one of its menus. The menu "Open related" of a classification opens the folder of the relation, as for any other file.
 */
static status_t
MakeFilesWithQuery(const entry_ref& source, const char* viewId, entry_ref* queryRef)
{
	BPath folder;
	status_t result = find_directory(B_SYSTEM_TEMP_DIRECTORY, &folder);
	if (result == B_OK)
		result = folder.Append("sen");
	if (result == B_OK)
		result = folder.Append(viewId);
	if (result == B_OK)
		result = create_directory(folder.Path(), 0777);
	if (result != B_OK)
		return result;

	BNode node(&source);
	char type[B_MIME_TYPE_LENGTH], description[B_MIME_TYPE_LENGTH];
	BString title("Files with ");
	title << (BMimeType(BNodeInfo(&node).GetType(type) == B_OK ? type : "").GetShortDescription(description) == B_OK ? description : "classification")
		<< " \"" << TrackerSenRelations::DisplayNameOf(source) << "\"";
	title.ReplaceAll('/', '-');

	// the files that have the classification as a target (an association is in SEN:META, any other relation in SEN:TO)
	BString id;
	node.ReadAttrString(sen::attr::kId, &id);
	BString predicate;
	if (id.IsEmpty())
		predicate = "SEN:ID==\"-\"";		// (a classification that nothing was ever related to: no file has it)
	else
		predicate << "(" << sen::idlist::ContainsPredicate(sen::attr::kMeta, id.String()).c_str() << ") || ("
			<< sen::idlist::ContainsPredicate(sen::attr::kTo, id.String()).c_str() << ")";

	BDirectory directory(folder.Path());
	BFile file;
	result = directory.CreateFile(title.String(), &file, false);
	if (result == B_FILE_EXISTS) {
		BEntry old(&directory, title.String());
		old.Remove();
		result = directory.CreateFile(title.String(), &file, false);
	}
	if (result != B_OK)
		return result;

	// what the query window of Tracker reads: the predicate, and how to show it again for editing (by formula)
	file.WriteAttrString("_trk/qrystr", &predicate);
	file.WriteAttrString("_trk/qryinitstr", &predicate);
	int32 mode = 'Fbyq';
	file.WriteAttr("_trk/qryinitmode", B_INT32_TYPE, 0, &mode, sizeof(int32));
	BNodeInfo(&file).SetType("application/x-vnd.Be-query");

	BEntry entry(&directory, title.String());
	return entry.GetRef(queryRef);
}


bool
TrackerSenRelations::IsInRelationView(const entry_ref* ref)
{
	return ref != NULL && sen::views::IsInRelationViews(*ref);
}


/**
 * The self relations of a file in a folder: asked of the server (which lets the plugin of the type of the file extract them), written as the view of one self relation is.
 * Not those that ask a service on the internet (kRemote): the folder of the relation itself does.
 */
void
TrackerSenRelations::MaterializeSelfRelations(const entry_ref& sourceRef, const BString& sourceId, entry_ref* folderRef)
{
	BMessenger server(sen::kServerSignature);
	BMessage askAll(sen::cmd::kRelationsGetAllSelf);
	askAll.AddRef(sen::key::kSourceRef, &sourceRef);
	BMessage all;
	if (!server.IsValid() || server.SendMessage(&askAll, &all, 10000000, 10000000) != B_OK
			|| all.GetInt32(sen::key::kResult, B_ERROR) != B_OK)
		return;

	BMessage pluginConfig, typesPlugins, configs, relationConfig;
	BString defaultType;
	if (all.FindMessage(sensei::key::kPluginConfig, &pluginConfig) != B_OK
			|| pluginConfig.FindString(sensei::key::kDefaultType, &defaultType) != B_OK
			|| pluginConfig.FindMessage(sensei::key::kTypesPlugins, &typesPlugins) != B_OK
			|| all.FindMessage(sen::key::kRelationConfigMap, &configs) != B_OK
			|| configs.FindMessage(defaultType.String(), &relationConfig) != B_OK
			|| relationConfig.GetBool(sen::conf::kRemote, false))
		return;

	int32 count = typesPlugins.CountNames(B_STRING_TYPE);
	for (int32 index = 0; index < count; index++) {
		char* fileType;
		type_code type;
		int32 pluginCount;
		BString plugin;
		if (typesPlugins.GetInfo(B_STRING_TYPE, index, &fileType, &type, &pluginCount) != B_OK
				|| typesPlugins.FindString(fileType, &plugin) != B_OK)
			continue;

		BMessage request(sen::cmd::kRelationsGetSelf);
		request.AddRef(sen::key::kSourceRef, &sourceRef);
		request.AddString(sen::key::kRelationType, defaultType);
		request.AddString(sensei::key::kPlugin, plugin);
		request.AddMessage(sensei::key::kPluginConfig, &pluginConfig);
		BMessage tree;
		if (server.SendMessage(&request, &tree, 10000000, 10000000) != B_OK || tree.IsEmpty())
			continue;

		// as the view of a self relation has it (see TTracker::PrepareRelationTargetFolder)
		BMessage config(relationConfig);
		config.AddString(sen::key::kSourceId, sourceId);
		config.AddRef(sen::key::kSourceRef, &sourceRef);
		config.AddRef(sen::key::kTargetRef, &sourceRef);
		config.AddString(sen::key::kItemId, "");
		config.AddString(sen::key::kRelationType, defaultType);
		entry_ref workingRef(*folderRef), openRef(*folderRef);
		WriteTargetRelations(&tree, &config, &workingRef, &openRef);
	}
}


/**
 * The empty folder of a relation type inside the folder of all the relations of a file: named after the relation, of the type of the relation (so it has its icon), a relation folder
 * of the source, with the title that the other folders of relations have.
 */
status_t
TrackerSenRelations::CreateLazyTypeFolderIn(const entry_ref& parentRef, const entry_ref& sourceRef, const BString& sourceId, const char* viewId, const char* relationType,
	const BMessage& relationConfig, entry_ref* typeRef)
{
	BDirectory parent(&parentRef);
	status_t result = parent.InitCheck();
	if (result != B_OK)
		return result;

	const char* relationName = relationConfig.GetString(sen::key::kRelationName, relationType);
	BString relationLabel(relationConfig.GetString(sen::key::kRelationLabel, relationName));
	if (relationLabel == relationName)
		relationLabel = TitleLabel(relationConfig, std::set<BString>(), relationName);
	BString folderName(relationName);
	folderName.ReplaceAll('/', '\\');
	if (folderName.IsEmpty() || folderName[0] == '.')
		folderName.Prepend("_");

	BDirectory folder;
	result = parent.CreateDirectory(folderName.String(), &folder);
	if (result == B_FILE_EXISTS) {
		// (a file of a relation has this name: the folder is named after its type, too)
		const char* shortType = strrchr(relationType, '/');
		folderName << " (" << (shortType != NULL ? shortType + 1 : relationType) << ")";
		result = parent.CreateDirectory(folderName.String(), &folder);
	}
	if (result != B_OK)
		return result;

	BEntry entry;
	folder.GetEntry(&entry);
	BNode node(&entry);
	BString title = RelationTitle(relationLabel.String(), NULL, DisplayNameOf(sourceRef));
	BNodeInfo info(&node);
	if (info.InitCheck() == B_OK)
		info.SetType(relationType);
	node.WriteAttrString("META:TYPE", new BString(sen::mime::kRelationFolder));
	node.WriteAttrString(sen::attr::kRelationSource, new BString(sourceId));
	node.WriteAttrString(sen::attr::kFolderName, &title);
	ApplyFolderIcon(node, relationType);
	return entry.GetRef(typeRef);
}


status_t
TrackerSenRelations::MaterializeAll(const entry_ref& sourceRef, const char* viewId, entry_ref* folderRef, const char* group)
{
	BMessenger server(sen::kServerSignature);
	BMessage ask(sen::cmd::kRelationsGetAll);
	ask.AddRef(sen::key::kSourceRef, &sourceRef);
	BMessage all;
	status_t result = server.IsValid() ? server.SendMessage(&ask, &all, 5000000, 5000000) : B_ERROR;
	if (result == B_OK)
		result = all.GetInt32(sen::key::kResult, B_ERROR);
	if (result != B_OK)
		return result;

	BStringList types;
	all.FindStrings(sen::key::kRelations, &types);
	BString sourceId(all.GetString(sen::key::kSourceId, ""));
	if (sourceId.IsEmpty())
		GetInodeForRef(&sourceRef, &sourceId);

	// the folder (in the folder of the view, like the folder of all the types)
	BPath path;
	result = find_directory(B_SYSTEM_TEMP_DIRECTORY, &path);
	if (result == B_OK)
		result = path.Append("sen");
	if (result == B_OK)
		result = path.Append(viewId);
	if (result == B_OK)
		result = path.Append("all");
	const bool ofGroup = group != NULL && group[0] != '\0';
	BString folderName(ofGroup ? group : "All");
	folderName << " relations of " << DisplayNameOf(sourceRef);
	folderName.ReplaceAll('/', '-');
	BString title = AllRelationsTitle(group, DisplayNameOf(sourceRef));
	if (result == B_OK)
		result = path.Append(folderName.String());
	if (result == B_OK)
		result = create_directory(path.Path(), 0777);
	if (result != B_OK)
		return result;

	BEntry folderEntry(path.Path());
	result = folderEntry.GetRef(folderRef);
	if (result != B_OK)
		return result;
	{
		BNode node(&folderEntry);
		node.WriteAttrString("META:TYPE", new BString(sen::mime::kRelationFolder));
		node.WriteAttrString(sen::attr::kRelationSource, new BString(sourceId));
		node.WriteAttrString(sen::attr::kFolderName, &title);
	}

	// a file for each relation of each type. Dynamic ones (a plugin or a query works them out) are not different: they are asked for as the stored ones. Not asked for are the self
	// relations (what a document contains: below) and the remote ones, which ask a service on the internet (slow, may need a permission): each would be asked of every file whose
	// "all relations" is opened. A remote relation gets its folder, empty: it is asked for when that is opened (and again at every opening after the cache time, see
	// RelationFolders::FolderOpened), whatever the plugin makes of it.
	BMessage typeConfigs;
	all.FindMessage(sen::key::kRelationConfigMap, &typeConfigs);
	for (int32 i = 0; i < types.CountStrings(); i++) {
		const BString& relationType = types.StringAt(i);
		BMessage listedConfig;
		if (ofGroup) {
			// (the relations of the group of a submenu: what has no config has no group)
			if (typeConfigs.FindMessage(relationType.String(), &listedConfig) != B_OK || strcmp(listedConfig.GetString(sen::conf::kGroup, ""), group) != 0)
				continue;
		}
		if (typeConfigs.FindMessage(relationType.String(), &listedConfig) == B_OK) {
			if (listedConfig.GetBool(sen::conf::kSelf, false))
				continue;
			if (listedConfig.GetBool(sen::conf::kRemote, false)) {
				entry_ref typeRef;
				if (CreateLazyTypeFolderIn(*folderRef, sourceRef, sourceId, viewId, relationType.String(), listedConfig, &typeRef) == B_OK)
					RegisterTypeFolder(sourceRef, viewId, relationType.String(), listedConfig, sourceId.String(), typeRef, true);
				continue;
			}
		}
		BMessage askType(sen::cmd::kRelationsGet);
		askType.AddRef(sen::key::kSourceRef, &sourceRef);
		askType.AddString(sen::key::kRelationType, relationType);
		askType.AddBool(sen::key::kIdToRefMap, true);
		// (the folders of all the relations are filled: nothing is asked for one of them, and nothing private is looked up)
		askType.AddBool(sen::key::kNoQuestion, true);
		BMessage reply;
		if (server.SendMessage(&askType, &reply, 5000000, 5000000) != B_OK || reply.GetInt32(sen::key::kResult, B_ERROR) != B_OK)
			continue;

		BMessage relations, idToRef, idToName, configs, relationConfig;
		reply.FindMessage(sen::key::kRelations, &relations);
		reply.FindMessage(sen::key::kIdToRefMap, &idToRef);
		reply.FindMessage(sen::key::kIdToNameMap, &idToName);
		if (reply.FindMessage(sen::key::kRelationConfigMap, &configs) != B_OK || configs.FindMessage(relationType.String(), &relationConfig) != B_OK
				|| relationConfig.GetBool(sen::conf::kRemote, false) || relationConfig.GetBool(sen::conf::kSelf, false))
			continue;

		BMessage list;
		RelationsToList(relations, idToRef, idToName, &list);

		BMessage config(relationConfig);
		config.AddString(sen::key::kSourceId, sourceId);
		config.AddRef(sen::key::kSourceRef, &sourceRef);
		config.AddString(sen::key::kRelationType, relationType);

		entry_ref workingRef(*folderRef), openRef(*folderRef);
		WriteTargetRelations(&list, &config, &workingRef, &openRef);
	}

	// the folder of a group has the icon that its relations have for their folders (the same for all of a group: the globe in a folder of the spatial ones)
	if (ofGroup) {
		BNode node(&folderEntry);
		for (int32 i = 0; i < types.CountStrings(); i++) {
			BMessage groupConfig;
			if (typeConfigs.FindMessage(types.StringAt(i).String(), &groupConfig) == B_OK && strcmp(groupConfig.GetString(sen::conf::kGroup, ""), group) == 0
					&& ApplyFolderIcon(node, types.StringAt(i).String()))
				break;
		}
	}

	// the self relations (what a document contains: the top level of the TOC of a PDF, with what is below it as folders), which a plugin extracts (not those of a group)
	if (!ofGroup)
		MaterializeSelfRelations(sourceRef, sourceId, folderRef);

	// like the folder of all types: files that are dropped on it become generic relations (not in the folder of a group: they would not belong to it)
	RelationFolders::FolderInfo folder;
	if (ofGroup && folderEntry.GetNodeRef(&folder.node) == B_OK)
		RelationFolders::Instance().FollowSource(folder.node, *folderRef, sourceRef);
	if (!ofGroup && folderEntry.GetNodeRef(&folder.node) == B_OK) {
		folder.ref = *folderRef;
		folder.sourceRef = sourceRef;
		folder.sourceId = sourceId;
		folder.viewId = viewId;
		folder.all = true;
		RelationFolders::Instance().RegisterFolder(folder);
	}
	return B_OK;
}


status_t
TrackerSenRelations::MaterializeTypeOfSelection(const std::vector<entry_ref>& sources, const char* viewId, const char* relationType,
	entry_ref* typeDirRef)
{
	if (sources.empty())
		return B_NOT_SUPPORTED;
	if (strcmp(relationType, sen::mime::kAssociationRelation) == 0) {
		// (what is associated with a label is found by query for each label, which a view of several files does not do: the labels of files are)
		for (const entry_ref& source : sources) {
			BNode node(&source);
			char type[B_MIME_TYPE_LENGTH];
			if (BNodeInfo(&node).GetType(type) == B_OK && BString(type).StartsWith(sen::mime::kClassificationPrefix))
				return B_NOT_SUPPORTED;
		}
	}

	BMessage ask(sen::cmd::kRelationsGet);
	for (const entry_ref& source : sources)
		ask.AddRef(sen::key::kSourceRef, &source);
	ask.AddString(sen::key::kRelationType, relationType);
	ask.AddBool(sen::key::kIdToRefMap, true);

	BMessenger server(sen::kServerSignature);
	BMessage reply;
	status_t result = server.IsValid() ? server.SendMessage(&ask, &reply, 100000000, 100000000) : B_ERROR;
	if (result == B_OK)
		result = reply.GetInt32(sen::key::kResult, B_ERROR);
	if (result != B_OK) {
		ERROR("could not get the relations of type %s of the files from the SEN server: %s\n", relationType, strerror(result));
		return result;
	}

	BMessage relations, idToRef, idToName, configs, relationConfig;
	reply.FindMessage(sen::key::kRelations, &relations);
	reply.FindMessage(sen::key::kIdToRefMap, &idToRef);
	reply.FindMessage(sen::key::kIdToNameMap, &idToName);
	if (reply.FindMessage(sen::key::kRelationConfigMap, &configs) != B_OK
			|| configs.FindMessage(relationType, &relationConfig) != B_OK) {
		return B_NAME_NOT_FOUND;
	}
	// (a self relation, dynamic or not, is a tree that its menu hands over: see MaterializeSelfRelations. Any other is a folder of what the server answers now, stored or worked out)
	if (relationConfig.GetBool(sen::conf::kSelf, false))
		return B_NOT_SUPPORTED;

	// (a folder of the common view is named after the files and "common": it is not the folder of the relations of one of them)
	const BString sourceName = FilesInCommon(sources.size());
	result = CreateRelationDirectory(viewId, "", sourceName.String(), relationType, &relationConfig, typeDirRef);
	if (result != B_OK)
		return result;

	BMessage list;
	RelationsToList(relations, idToRef, idToName, &list);

	// no source in the config: the files of the relations are not registered, what is done to them is not done to a relation
	BMessage fileConfig(relationConfig);
	fileConfig.AddString(sen::key::kRelationType, relationType);
	fileConfig.AddString(sen::key::kSourceId, "");
	fileConfig.AddString(kTitleSource, sourceName);
	entry_ref workingRef(*typeDirRef), openRef(*typeDirRef);
	result = WriteTargetRelations(&list, &fileConfig, &workingRef, &openRef);
	if (result != B_OK)
		return result;

	RelationFolders::FolderInfo folder;
	BEntry folderEntry(typeDirRef);
	if (folderEntry.GetNodeRef(&folder.node) == B_OK) {
		folder.ref = *typeDirRef;
		folder.relationType = relationType;
		folder.viewId = viewId;
		folder.relationConfig = relationConfig;
		folder.common = true;
		RelationFolders::Instance().RegisterFolder(folder);
	}
	return B_OK;
}


namespace {

/** Asks the SEN server for the relations of one type of a file (kRelationsGet) for a folder of them; with @p configOnly only for the config of the type, which the server answers at once. */
status_t
AskServerForType(const entry_ref& sourceRef, const char* relationType, bool configOnly, BMessage* reply)
{
	BMessage ask(sen::cmd::kRelationsGet);
	ask.AddRef(sen::key::kSourceRef, &sourceRef);
	ask.AddString(sen::key::kRelationType, relationType);
	ask.AddBool(sen::key::kIdToRefMap, true);
	if (configOnly)
		ask.AddBool(sen::key::kConfigOnly, true);
	else
		ask.AddBool(sen::key::kMaterialisePending, true);	// (a folder: the pending items of a lazy relation become entities in it; other relations have none)

	BMessenger server(sen::kServerSignature);
	// (a stored relation is answered at once; one that a plugin works out may ask a web service: the server gives up on it after 90 s)
	status_t result = server.IsValid() ? server.SendMessage(&ask, reply, configOnly ? 10000000 : 100000000, configOnly ? 10000000 : 100000000) : B_ERROR;
	if (result == B_OK)
		result = reply->GetInt32(sen::key::kResult, B_ERROR);
	return result;
}

/** the name of the file that says that they could not be fetched starts with this */
const char* const kFailedPrefix = "Couldn't load relations";

}	// namespace


/**
 * The files of a folder of the relations of one type, from the answer of the server. The folder is registered with the views of relations when it has its files.
 */
status_t
TrackerSenRelations::FillTypeFolder(const BMessage& reply, const entry_ref& sourceRef, const char* viewId, const char* relationType,
	const BMessage& relationConfig, const char* sourceId, entry_ref* typeDirRef)
{
	BMessage relations, idToRef, idToName;
	reply.FindMessage(sen::key::kRelations, &relations);
	reply.FindMessage(sen::key::kIdToRefMap, &idToRef);
	reply.FindMessage(sen::key::kIdToNameMap, &idToName);

	BMessage list;
	RelationsToList(relations, idToRef, idToName, &list);
	// (the folders of the directions can only be made for a relation that is worked out: what it says is not stored, so nothing is done to a file of it)
	if (relationConfig.GetBool(sen::conf::kDynamic, false))
		GroupByDirection(relationConfig, &list);

	BMessage config(relationConfig);
	config.AddString(sen::key::kSourceId, sourceId);
	config.AddRef(sen::key::kSourceRef, &sourceRef);
	config.AddString(sen::key::kRelationType, relationType);

	entry_ref workingRef(*typeDirRef), openRef(*typeDirRef);
	return WriteTargetRelations(&list, &config, &workingRef, &openRef);
}


void
TrackerSenRelations::RegisterTypeFolder(const entry_ref& sourceRef, const char* viewId, const char* relationType, const BMessage& relationConfig,
	const char* sourceId, const entry_ref& typeDirRef, bool lazy)
{
	RelationFolders::FolderInfo folder;
	folder.lazy = lazy;
	BEntry folderEntry(&typeDirRef);
	if (lazy) {
		// a folder that a person keeps (copied to the Desktop or the home folder) must know where its relations come from when it is opened later, in another session: the SEN:ID
		// of the source (written when the folder is made; an inode if it has none) and its ref
		BNode node(&folderEntry);
		BMessage holder;
		const void* flat;
		ssize_t flatSize;
		if (node.InitCheck() == B_OK && holder.AddRef("ref", &sourceRef) == B_OK && holder.FindData("ref", B_REF_TYPE, &flat, &flatSize) == B_OK)
			node.WriteAttr(sen::attr::kRelationSourceRef, B_REF_TYPE, 0, flat, flatSize);
	}
	if (folderEntry.GetNodeRef(&folder.node) == B_OK) {
		folder.ref = typeDirRef;
		folder.sourceRef = sourceRef;
		folder.sourceId = sourceId;
		folder.relationType = relationType;
		folder.viewId = viewId;
		folder.relationConfig = relationConfig;
		RelationFolders::Instance().RegisterFolder(folder);
	}
}


bool
TrackerSenRelations::LooksLikeKeptFolder(const entry_ref& folderRef)
{
	BNode node(&folderRef);
	if (node.InitCheck() != B_OK)
		return false;
	BString kind, sourceId;
	char type[B_MIME_TYPE_LENGTH];
	return node.ReadAttrString("META:TYPE", &kind) == B_OK && kind == sen::mime::kRelationFolder
		&& node.ReadAttrString(sen::attr::kRelationSource, &sourceId) == B_OK && !sourceId.IsEmpty()
		&& BNodeInfo(&node).GetType(type) == B_OK && BString(type).StartsWith(sen::mime::kRelationPrefix);
}


bool
TrackerSenRelations::AdoptKeptFolder(const entry_ref& folderRef)
{
	BNode node(&folderRef);
	BString sourceId;
	char type[B_MIME_TYPE_LENGTH];
	if (node.InitCheck() != B_OK || node.ReadAttrString(sen::attr::kRelationSource, &sourceId) != B_OK || sourceId.IsEmpty()
			|| BNodeInfo(&node).GetType(type) != B_OK)
		return false;

	// the source: by its SEN:ID (the file may have moved, the ref of the folder's attribute is then out of date), else the ref that the folder keeps
	entry_ref sourceRef;
	bool found = false;
	BMessenger server(sen::kServerSignature);
	if (!server.IsValid())
		return false;
	{
		BMessage ask(sen::cmd::kQueryRefForId), reply;
		ask.AddString(sen::attr::kId, sourceId);
		found = server.SendMessage(&ask, &reply, 5000000, 5000000) == B_OK && reply.FindRef("ref", &sourceRef) == B_OK;
	}
	if (!found) {
		attr_info info;
		if (node.GetAttrInfo(sen::attr::kRelationSourceRef, &info) == B_OK && info.type == B_REF_TYPE && info.size > 0 && info.size < 4096) {
			char buffer[4096];
			BMessage holder;
			if (node.ReadAttr(sen::attr::kRelationSourceRef, B_REF_TYPE, 0, buffer, info.size) == info.size
					&& holder.AddData("ref", B_REF_TYPE, buffer, info.size) == B_OK && holder.FindRef("ref", &sourceRef) == B_OK)
				found = BEntry(&sourceRef).Exists();
		}
	}
	if (!found)
		return false;

	// the config of the relation: only the relations that a plugin works out are kept like this (the folder of a stored relation is an editor of it, which a copy is not)
	BMessage configReply, configs, config;
	if (AskServerForType(sourceRef, type, true, &configReply) != B_OK || configReply.FindMessage(sen::key::kRelationConfigMap, &configs) != B_OK
			|| configs.FindMessage(type, &config) != B_OK)
		return false;
	if (config.GetBool(sen::conf::kSelf, false) || !(config.GetBool(sen::conf::kDynamic, false) || config.GetBool(sen::conf::kRemote, false)))
		return false;

	RegisterTypeFolder(sourceRef, "", type, config, sourceId.String(), folderRef, true);
	return true;
}


status_t
TrackerSenRelations::MaterializeLater(const entry_ref& sourceRef, const char* viewId, const char* relationType, const BMessage& relationConfig,
	const char* knownSourceId, entry_ref* typeDirRef)
{
	BString sourceId(knownSourceId);
	if (sourceId.IsEmpty())
		GetInodeForRef(&sourceRef, &sourceId);

	status_t result = CreateRelationDirectory(viewId, sourceId.String(), DisplayNameOf(sourceRef).String(), relationType, &relationConfig, typeDirRef);
	if (result != B_OK)
		return result;
	// (chosen again while the answer is on its way: the same folder, which is not asked for twice)
	node_ref folderNode;
	if (BEntry(typeDirRef).GetNodeRef(&folderNode) == B_OK && RelationFolders::Instance().IsFetching(folderNode))
		return B_OK;
	// (only a dynamic relation is asked again at a later opening: what is stored is in the folder)
	RegisterTypeFolder(sourceRef, viewId, relationType, relationConfig, sourceId.String(), *typeDirRef, relationConfig.GetBool(sen::conf::kDynamic, false));

	// the folder opens at once and says that the relations are on their way; they appear in it as the answer comes (and it asks again when it is opened later, after the cache time)
	FetchInto(sourceRef, viewId, relationType, relationConfig, sourceId.String(), *typeDirRef);
	return B_OK;
}


void
TrackerSenRelations::FetchInto(const entry_ref& sourceRef, const char* viewId, const char* relationType, const BMessage& relationConfig,
	const char* sourceId, const entry_ref& folderRef)
{
	node_ref folderNode;
	BEntry(&folderRef).GetNodeRef(&folderNode);
	RelationFolders::Instance().FetchStarted(folderNode);

	BDirectory folder(&folderRef);
	// (what an earlier fetch said about its failure is out of date now)
	{
		BEntry old;
		char name[B_FILE_NAME_LENGTH];
		std::vector<BString> stale;
		while (folder.GetNextEntry(&old) == B_OK) {
			if (old.GetName(name) == B_OK && strncmp(name, kFailedPrefix, strlen(kFailedPrefix)) == 0)
				stale.push_back(name);
		}
		for (const BString& name : stale)
			BEntry(&folder, name.String()).Remove();
	}
	// (no file for it: the window that shows the folder says in its status bar that the relations are resolved, see BCountView and RelationFolders::WatchFetches)

	const BString viewIdCopy(viewId), typeCopy(relationType), sourceIdCopy(sourceId);
	std::thread([sourceRef, viewIdCopy, typeCopy, relationConfig, sourceIdCopy, folderRef, folderNode]() {
		// (for the tests: AKITA_FETCH_DELAY=<seconds> lets the fetch wait before it asks, so that the state "resolving" of the window can be looked at)
		if (const char* delay = getenv("AKITA_FETCH_DELAY"))
			snooze((bigtime_t)(atof(delay) * 1000000));
		BMessage reply;
		status_t result = AskServerForType(sourceRef, typeCopy.String(), false, &reply);
		// (a relation that has no targets, as an older server says it, is an empty folder: no file says that something failed)
		if (result == B_ENTRY_NOT_FOUND)
			result = B_OK;

		BDirectory folder(&folderRef);
		if (result == B_OK) {
			// the folder shows what the plugin finds now: what an earlier fetch left goes when the new answer is in (the files of a dynamic relation are not registered as
			// stored ones, so taking them away removes no relation; those of a stored one stay)
			std::vector<BString> older;
			BEntry entry;
			BPath path;
			while (relationConfig.GetBool(sen::conf::kDynamic, false) && folder.GetNextEntry(&entry) == B_OK) {
				if (entry.GetPath(&path) == B_OK)
					older.push_back(path.Path());
			}
			for (const BString& each : older)
				std::filesystem::remove_all(std::filesystem::path(each.String()));

			entry_ref typeDir(folderRef);
			// (a source that had no SEN:ID got one with the answer)
			const char* answeredId = reply.GetString(sen::key::kSourceId, "");
			result = FillTypeFolder(reply, sourceRef, viewIdCopy.String(), typeCopy.String(), relationConfig, answeredId[0] != '\0' ? answeredId : sourceIdCopy.String(), &typeDir);
		}
		if (result != B_OK) {
			ERROR("could not get the relations of type %s from the SEN server: %s\n", typeCopy.String(), strerror(result));
			// the one file that stays: it says in the folder itself that the relations could not be resolved (a time out of a web service, no answer), with the icon of a broken link, so that
			// the message is not one that is easy to miss or one that blocks the window
			BFile failed;
			// (not looked up, as the user did not allow it: that is no failure of a service)
			BString why(strerror(result));
			if (reply.GetBool(sen::key::kHeldBack, false))
				why = "not looked up, restricted or private";
			if (folder.CreateFile((BString(kFailedPrefix) << " (" << why << ")").String(), &failed, true) == B_OK)
				BNodeInfo(&failed).SetType(B_LINK_MIMETYPE);
		}
		RelationFolders::Instance().FetchFinished(folderNode);
	}).detach();
}


status_t
TrackerSenRelations::MaterializeFilesWith(const entry_ref& source, const char* viewId, const char* relationType, entry_ref* queryRef)
{
	BNode node(&source);
	char type[B_MIME_TYPE_LENGTH];
	if (strcmp(relationType, sen::mime::kAssociationRelation) != 0 || BNodeInfo(&node).GetType(type) != B_OK
			|| !BString(type).StartsWith(sen::mime::kClassificationPrefix))
		return B_NOT_SUPPORTED;
	return MakeFilesWithQuery(source, viewId, queryRef);
}


status_t
TrackerSenRelations::MaterializeTypeGroup(const entry_ref& source, const char* relationType, const BMessage& relationConfig, const BMessage& menuItem,
	entry_ref* folderRef)
{
	const char* group = menuItem.GetString(kTypeGroup, "");
	BString viewPath(relationType);
	viewPath << "/" << group;
	BString viewId;
	ViewId(source, viewPath.String(), &viewId);

	// the menu has the part of its answer that is of this type: the folder is made of it, and says which part it is
	BMessage relations, idToRef, idToName;
	if (menuItem.FindMessage(sen::key::kRelations, &relations) != B_OK || menuItem.FindMessage(sen::key::kIdToRefMap, &idToRef) != B_OK)
		return B_BAD_VALUE;
	menuItem.FindMessage(sen::key::kIdToNameMap, &idToName);

	BMessage config(relationConfig);
	BString label(relationConfig.GetString(sen::key::kRelationName, relationType));
	label << ": " << group;
	config.RemoveName(sen::key::kRelationLabel);
	config.AddString(sen::key::kRelationLabel, label);
	BMessage configs, answer;
	configs.AddMessage(relationType, &config);
	answer.AddMessage(sen::key::kRelations, &relations);
	answer.AddMessage(sen::key::kIdToRefMap, &idToRef);
	answer.AddMessage(sen::key::kIdToNameMap, &idToName);
	answer.AddMessage(sen::key::kRelationConfigMap, &configs);
	answer.AddString(sen::key::kSourceId, menuItem.GetString(sen::key::kSourceId, ""));
	answer.AddInt32(sen::key::kResult, B_OK);
	return MaterializeType(source, viewId.String(), relationType, folderRef, &answer);
}


status_t
TrackerSenRelations::MaterializeType(const entry_ref& sourceRef, const char* viewId, const char* relationType,
	entry_ref* typeDirRef, const BMessage* answer)
{
	// the answer that the menu got is the one that the folder shows (asking again would ask a service on the internet again, for a remote relation)
	BMessage reply;
	status_t result = B_OK;
	if (answer != NULL) {
		reply = *answer;
	} else {
		// A relation that takes a plugin (dynamic, or lazy: the citations of a paper) can take long, a web service: the config is asked first (it is answered at once), the folder is
		// made and opened, and the relations are fetched meanwhile and added to it. This is also what a click does while the menu is still "Fetching relations...".
		BMessage configReply, configs, config;
		if (AskServerForType(sourceRef, relationType, true, &configReply) == B_OK && configReply.FindMessage(sen::key::kRelationConfigMap, &configs) == B_OK
				&& configs.FindMessage(relationType, &config) == B_OK && (config.GetBool(sen::conf::kDynamic, false) || config.GetBool(sen::conf::kLazy, false))
				&& !config.GetBool(sen::conf::kSelf, false))
			return MaterializeLater(sourceRef, viewId, relationType, config, configReply.GetString(sen::key::kSourceId, ""), typeDirRef);
		result = AskServerForType(sourceRef, relationType, false, &reply);
	}
	if (result != B_OK) {
		ERROR("could not get the relations of type %s from the SEN server: %s\n", relationType, strerror(result));
		return result;
	}

	BMessage configs, relationConfig;
	if (reply.FindMessage(sen::key::kRelationConfigMap, &configs) != B_OK || configs.FindMessage(relationType, &relationConfig) != B_OK)
		return B_NAME_NOT_FOUND;

	// a self relation (what a document contains), dynamic or not, is a tree that its menu hands over (PrepareRelationTargetFolder, MaterializeSelfRelations). Any other relation is made
	// into a folder of what the server answers now: if it is dynamic (worked out by a plugin or a query, whether remote or not) its files cannot be changed, and asked again later the
	// folder is made again.
	// (unless the menu has handed over its answer: a relation of the menu "Open related" is a list of what the server answered, whatever it says about itself: Composition)
	if (answer == NULL && relationConfig.GetBool(sen::conf::kSelf, false))
		return B_NOT_SUPPORTED;

	BString sourceId(reply.GetString(sen::key::kSourceId, ""));
	if (sourceId.IsEmpty())
		GetInodeForRef(&sourceRef, &sourceId);

	result = CreateRelationDirectory(viewId, sourceId.String(), DisplayNameOf(sourceRef).String(), relationType, &relationConfig, typeDirRef);
	if (result != B_OK)
		return result;

	result = FillTypeFolder(reply, sourceRef, viewId, relationType, relationConfig, sourceId.String(), typeDirRef);
	if (result != B_OK)
		return result;
	RegisterTypeFolder(sourceRef, viewId, relationType, relationConfig, sourceId.String(), *typeDirRef);
	return B_OK;
}
