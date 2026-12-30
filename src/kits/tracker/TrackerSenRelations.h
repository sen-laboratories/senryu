/*
 * SPDX-License-Identifier: MIT
 * SPDX-FileCopyrightText: 2026 SEN Labs e.U.
 */

#pragma once

#include <vector>
#include <Entry.h>
#include <InterfaceDefs.h>
#include <Message.h>
#include <ObjectList.h>
#include <functional>
#include <Path.h>
#include <String.h>
#include <SupportDefs.h>

// Stateless SEN relation attribute/filesystem I/O, factored out of TTracker
// so it can be exercised without a live Tracker instance (see TemplateUtils
// for the reference pattern).
class BBitmap;

class TrackerSenRelations {
public:
	static bool		ResolveRelation(const entry_ref* ref, BString* srcId,
						BString* targetId);
	/**
	 * The file of a relation in a relation view is a proxy: it stands for the target of the relation, and what is done with it
	 * (the relation menus, opening it) is done with the target. Returns the ref of the target if this file is a relation file
	 * with one (the attribute SEN:REL:TRG), else the file itself. A folder (a nested relation) is the relation itself.
	 */
	static entry_ref	RelationTargetOrSelf(const entry_ref* ref);
	/** what "Open with..." hands to the application that is chosen: the target of the file of a relation, else the file */
	static entry_ref	OpenWithRef(const entry_ref& file);
	/** Whether the file is an entry of a relation that says which file it comes from (SEN:REL:SRC). Cheap, so that a menu can ask it. */
	static bool			HasRelationSource(const entry_ref& entry);
	/**
	 * The file that the relation of the entry comes from: where the stored ref leads, or if that file was moved or renamed since, the one with its SEN:ID. That asks the server, so not
	 * in the thread of a window. False if it is gone.
	 */
	static bool			RelationSource(const entry_ref& entry, entry_ref* source);
	/**
	 * Whether the file is the item of a relation whose items stand for entities (the events of a calendar: the relation type has `SEN:materialiseAs`, see sen::conf::kMaterialiseAs),
	 * and which entity type that is. An item can say it itself, in its attribute of the same name (a work that a bibliography lists, an item of Composition). The file is a relation file of a view (it has the type of the relation and a target, the file that holds the items). Cheap: it reads the file and the
	 * MIME database, so that a menu can ask it. A relation without it is a link (a reference into a PDF): what is done with its file is done with the target.
	 */
	static bool			IsMaterialisableItem(const entry_ref& ref, BString* entityType = NULL);
	/** a file of an entity type (a person, a book, an event: `entity/...`); its type is @p type */
	static bool			IsEntityFile(const entry_ref& ref, BString* type = NULL);
	/** set in the message of an item of a menu that lists the targets of a relation: the item stands for the target itself, whatever the relation says about itself (Composition) */
	static constexpr char	kTargetItem[] = "SEN:menuTarget";
	/** bool in the message of a menu item: the item is a pending item of a lazy relation (sen::key::kPendingItems), opened as the entity that it stands for */
	static constexpr char	kPendingItem[] = "SEN:menuPending";
	/** the item of the targets of one type in a menu ("References" under Association): the name of the group */
	static constexpr char	kTypeGroup[] = "SEN:menuTypeGroup";
	/**
	 * Asks the SEN server (the plugin of the relation) for the entities of the items: a file of its own for each, found by its identifier if it was made before. @p entities has an
	 * entry for each of @p items, in the same order; one that has no entity (the calendar has changed, the plugin could not make it) is left empty (name NULL). Runs the server's calls and
	 * may take a while (the plugin is started): not in the thread of a window. @return B_OK if the server answered.
	 * @param destination NULL: the entities are those of the Library (one that is kept is found). A folder: they are made there, a copy of one that is kept elsewhere too (what was dropped in it).
	 */
	static status_t		MaterialiseItems(const std::vector<entry_ref>& items, std::vector<entry_ref>* entities, const entry_ref* destination = NULL);

	/**
	 * An item of the menu of a relation whose items stand for entities (an event of a calendar) is opened as the entity: it is made, or found if it is there already (in the temporary folder of the
	 * relation), and handed to Akita to open with the default application of its type. It is done in a thread of its own (the plugin may have to read a calendar of years), the menu goes away at once.
	 * @param properties the item as the menu has it (what the plugin said of it)
	 */
	/** the query of the files that have a classification (@p relationType the association); B_NOT_SUPPORTED for anything else */
	static status_t		MaterializeFilesWith(const entry_ref& source, const char* viewId, const char* relationType, entry_ref* queryRef);
	/** What the item of a type opens: the folder of the relation with only the targets of that type. */
	static status_t		MaterializeTypeGroup(const entry_ref& source, const char* relationType, const BMessage& relationConfig, const BMessage& menuItem,
							entry_ref* folderRef);
	static void			OpenItemAsEntity(const entry_ref& source, const char* relationType, const BMessage& properties, bool reveal = false);
	/**
	 * Whether opening the entity leads on to a file: it has a relation whose type says so (sen::conf::kOpensSource), as a Reference is read in a file that publishes it. Cheap: it reads the
	 * attributes of the file and the MIME database, so that a menu can ask it.
	 */
	static bool			HasDefaultTarget(const entry_ref& entity);
	/**
	 * That file: of several, a document before the bookmark of a web page, and a preprint after the other versions. It asks the server, so not in the thread of a window.
	 * False if the entity leads to none.
	 */
	static bool			DefaultTarget(const entry_ref& entity, entry_ref* target);
	/** The relations of SEN are for files and folders: not for the Trash and what is in it, and not for the Desktop folder itself.
	 *  (The folders are those of find_directory(), on the volume of the item.) */
	static bool			HasNoRelations(const entry_ref* ref);
	/** The key of the SEN mode of a drag (dropping files relates them): the Command key by default, which is the Apple key of a Mac keyboard (and
	 *  Alt on a PC one), or the one that is set in the Settings of the SEN Deskbar menu (SEN:modifierKey in sen.settings). The only place that
	 *  decides it. (Option has its own uses, e.g. Option+O.) */
	static uint32		SenModeKey();
	/** Whether the SEN mode key is pressed now. */
	static bool			IsSenMode();
	/**
	 * A file or folder of a view of contained relations (a bookmark of a document, made by a plugin): its source is the document, the
	 * file stands for the relation to the target, and what it contains is only its subtree. False if this is not such a node;
	 * @param source the document
	 * @param relations the relations of the node (its children), empty for a leaf
	 */
	static bool			SelfRelationNode(const entry_ref* ref, entry_ref* source, BMessage* relations);
	/** The name to show for a file (the title of a window...): its title (dc:title), the short description of a MIME type (the
	 *  file of a type in the MIME database is named like the type), else its file name. The same as the SEN server gives targets. */
	static BString	DisplayNameOf(const entry_ref& ref);

	/** The titles of the windows of relations. Each starts with an arrow, so that such a window is seen at once to be one; the words around the names are translated. */
	static BString	AllRelationsTitle(const char* group, const BString& source);	///< all of a file, or of one group of them
	static BString	RelationTypesTitle(const BString& source);
	static BString	FilesInCommon(int32 count);										///< the source of a view of several files
	/**
	 * Whether this folder must never be deleted, renamed or moved away: the Default context (`~/config/settings/sen/contexts/default`: it stands for every file, and what is made new
	 * without a context belongs to it) and the folder of the contexts that holds it. @p reason gets what is said to the user.
	 */
	static bool		IsProtectedFolder(const BEntry& entry, BString* reason = NULL);
	/** Whether the files may be deleted or moved to the Trash at all (the Default context may not): if not, the user is told why. */
	static bool		CanDelete(const BObjectList<entry_ref, true>& refs);
	/**
	 * Before files are deleted for good (a delete on the spot, or a file that cannot be moved to the Trash): a file that has relations to files that are there, or that other
	 * files refer to (a context, a topic, a label), is asked about. The user is told that it has relations and decides; with showRelations the question has a button that shows them (it is
	 * called for each file that has some, and the question is asked again). Nothing is removed here: the relations go when the file is really deleted (ForgetDeleted), so a user who
	 * cancels later loses nothing. A file that is moved to the Trash is not asked about: it keeps its relations, they come back with it when it is restored, and they go when the
	 * Trash is emptied. Files in the Trash are not asked about either (see HasNoRelations).
	 * @return false if the user cancelled or the deletion is refused (nothing was changed)
	 */
	static bool		ConfirmDeletion(const BObjectList<entry_ref, true>& refs,
						std::function<void(const entry_ref&)> showRelations = nullptr);
	/** The `SEN:ID` of a file or folder; empty if it has none. Read BEFORE it is deleted: the id is an attribute of the file. */
	static BString	SenIdOf(const BEntry& entry);
	/**
	 * A file that had the SEN:ID @p senId was deleted for good (@p ref is where it was): the server takes away what other files keep of it in their relations (SEN:TO and SEN:META,
	 * the one-way relations among them), see sen::cmd::kRelationsRemoveReferences. Asynchronous; nothing happens without an id or a server (a server that is not there leaves
	 * the references behind, which Check & Repair finds).
	 */
	static void		ForgetDeleted(const BString& senId, const entry_ref& ref);
	/** A file that Tracker has made (new from a template, new related) is put into the sticky classifications of SEN (the server does it; asynchronous). */
	static void		ApplySticky(const entry_ref& ref);
	static status_t	GetSenIcon(const char* mimeType, const char* iconType,
						void** icon, size_t* iconSize);
	/**
	 * The icon of the folder of the relations of a type, for a menu: SEN:ICON:FOLDER of its MIME type, the folder of the system if it has none. A relation is shown as the folder that
	 * it is (its items are what is related and have the icons of their own types). The caller owns the bitmap; NULL if there is not even the folder of the system.
	 */
	static BBitmap*	FolderIconBitmap(const char* relationType, icon_size which = B_MINI_ICON);
	static status_t	GetInodeForRef(const entry_ref* srcRef, BString* inode);
	static status_t	WriteTargetRelations(BMessage* relations,
						BMessage* relationConf, entry_ref* workingDirRef,
						entry_ref* openDirRef);
	/**
	 * Create the folder that shows the relations of a type, below a folder of the view: `<temp>/sen/<viewId>/<relation type>`.
	 * Every view has its own folder (see ViewId()), so that different views of the same file, or of files of different volumes (whose
	 * inodes are not unique), never share or overwrite one.
	 * @param viewId   the folder of the view, see ViewId()
	 * @param sourceId the SEN:ID of the source of the relations (or its inode, where it has no ID), kept in the folder
	 * @param sourceName the name of the source file, shown in the title of the folder ("<source> → <relation> relations")
	 */
	static status_t	CreateRelationDirectory(const char* viewId, const char* sourceId, const char* sourceName,
						const char* relationType,
						const BMessage* relationConfig,
						entry_ref* relationDirRef);
	/** The path of the folder of a relation type in a view (named after the relation, see CreateRelationDirectory()): where it is, or will be. */
	static status_t	RelationDirectoryPath(const char* viewId, const char* relationType, const BMessage* relationConfig, BPath* path);
	/**
	 * The folder of a view, `<SEN:ID of the source>/<menu path>` below `<temp>/sen`: the SEN:ID is the anchor of everything that is shown of a file (a file without one is
	 * anchored by its inode on its volume), the menu path that led to the view says which view it is, with `_` for `/` so that it can be read ("all", "all_Places", the
	 * relation type, with the item of a self relation after it). The same view of the same file is always the same folder: opening it again does not make another one
	 * (the folders of the views would pile up in the temp folder), but replaces it, see ClearView().
	 * @param source    the file whose relations the view shows
	 * @param menuPath  the path of the menu that opened the view, its parts separated by `/`
	 * @param viewId    receives the folder of the view, relative to `<temp>/sen`. The folder is empty (a view that was there is removed).
	 */
	static void		ViewId(const entry_ref& source, const char* menuPath, BString* viewId);
	/** The same for the view of several files (what they have in common): anchored by a hash of all their ids, so that the same selection is the same folder. */
	static void		ViewIdOfSelection(const std::vector<entry_ref>& sources, const char* menuPath, BString* viewId);
	/**
	 * Remove a view that is there: the placeholders are deleted, but the relations that they stand for stay (RelationFolders forgets the folders first, or the removal of a
	 * placeholder would remove its relation). A window that shows the old folder closes; the view is made again.
	 */
	static void		ClearView(const char* viewId);
	/**
	 * Show the stored relations of a type as files: ask the SEN server, make the folder of the type and a file for each
	 * relation (named after its target, the properties are its attributes). The files are registered with RelationFolders,
	 * which makes them editable. Dynamic relations are not stored and not handled here.
	 * @param sourceRef    the file whose relations are shown
	 * @param viewId       the folder of the view, see ViewId()
	 * @param typeDirRef   receives the folder of the type
	 */
	/**
	 * The outgoing relations of a file of all (stored) types in one folder: a file for each relation, named after its target, with the properties of the
	 * relation as attributes. The folder is a top-level folder of relations (dropped files become generic relations), the files know their relation types.
	 * @param folderRef receives the folder
	 */
	static status_t	MaterializeAll(const entry_ref& sourceRef, const char* viewId, entry_ref* folderRef, const char* group = NULL);
	/**
	 * A folder of a relation that a plugin works out which is not registered (yet): it was copied or moved to a place that stays (the Desktop, the home folder), or Akita was
	 * started again since it was made. It has what is needed in its attributes (the relation type is its type, the source of the relations its SEN:ID and a ref, see RegisterTypeFolder()):
	 * the source and the config of the relation are asked of the server, and the folder is registered as a lazy one, so that it is fetched now and at every opening later on.
	 * Runs the server's calls: not in the thread of a window. @return whether the folder was one and is registered.
	 */
	static bool		AdoptKeptFolder(const entry_ref& folderRef);
	/** Whether the attributes of the folder say that it is a folder of the relations of a source (cheap: for the thread of a window). */
	static bool		LooksLikeKeptFolder(const entry_ref& folderRef);
	/** The empty folder of a relation type in another folder (the folder of all the relations of a file), for a relation that is fetched when the folder is opened. */
	static status_t	CreateLazyTypeFolderIn(const entry_ref& parentRef, const entry_ref& sourceRef, const BString& sourceId, const char* viewId, const char* relationType,
						const BMessage& relationConfig, entry_ref* typeRef);
	/** The self relations of a file (extracted by a plugin) at the root level of a folder, with what is below them as folders. Nothing if there are none. */
	static void		MaterializeSelfRelations(const entry_ref& sourceRef, const BString& sourceId, entry_ref* folderRef);
	/** Whether the folder is one of the views of relations (it is below the folder where they are made), stored or self: its files stand for relations. */
	static bool		IsInRelationView(const entry_ref* ref);
	/**
	 * The folder of the relations of one type of a file, a file for each relation. @param answer what the server said for the type (kRelationsGet with kIdToRefMap: the relations,
	 * the refs and names of the targets and the config of the type), which a menu has already: a relation that asks a service on the internet (remote) is not asked a second time
	 * when its folder is opened. Without it the server is asked. Not for a self relation (B_NOT_SUPPORTED: its tree is the one of its menu).
	 */
	static status_t	MaterializeType(const entry_ref& sourceRef, const char* viewId,
						const char* relationType, entry_ref* typeDirRef, const BMessage* answer = NULL);
	/**
	 * The folder of a relation that takes a plugin (a dynamic one, which it works out; a lazy one, such as the citations, which it works out the first time and whose pending items it
	 * makes into entities) when there is no answer yet: made and registered at once; the relations are asked of the server in a thread, which adds their files as the answer comes (or says that they could not be fetched). While it works the status bar of the window that shows the
	 * folder says "Resolving relations..." with a barber pole (RelationFolders::IsFetching and WatchFetches; no placeholder file).
	 */
	static status_t	MaterializeLater(const entry_ref& sourceRef, const char* viewId, const char* relationType, const BMessage& relationConfig,
						const char* sourceId, entry_ref* typeDirRef);
	/** the files of the relations of an answer of the server, in the folder of the type */
	static status_t	FillTypeFolder(const BMessage& reply, const entry_ref& sourceRef, const char* viewId, const char* relationType,
						const BMessage& relationConfig, const char* sourceId, entry_ref* typeDirRef);
	/** lets the views of relations know the folder of a type */
	static void		RegisterTypeFolder(const entry_ref& sourceRef, const char* viewId, const char* relationType, const BMessage& relationConfig,
						const char* sourceId, const entry_ref& typeDirRef, bool lazy = false);
	/**
	 * Asks the server for the relations of a type in a thread, and adds their files to the folder as the answer comes (a file says that they could not be fetched if that is so).
	 * For a folder that is made already: the one of MaterializeLater(), or a lazy one that was opened. What an earlier fetch put into a folder of a dynamic relation goes when
	 * the new answer is in; the files of a stored relation stay (taking one away would remove its relation).
	 */
	static void		FetchInto(const entry_ref& sourceRef, const char* viewId, const char* relationType, const BMessage& relationConfig,
						const char* sourceId, const entry_ref& folderRef);
	/**
	 * The common view of a selection ("Open related (common)"): one folder of a relation type with the targets of all the files, each once. The SEN server
	 * answers for several files with the targets of all of them (see kRelationsGet), and the menus offered only the types that fit all of them. The folder
	 * belongs to none of the files: its relations cannot be changed here and nothing is dropped into it.
	 */
	static status_t	MaterializeTypeOfSelection(const std::vector<entry_ref>& sources, const char* viewId,
						const char* relationType, entry_ref* typeDirRef);
	/**
	 * Convert the relations of the server (target ID -> properties) into the list that WriteTargetRelations() expects: one
	 * item per relation with the target ID, the name of the target (from the resolved targets) and the properties.
	 */
	static void		RelationsToList(const BMessage& relations, const BMessage& idToRef, const BMessage& idToName, BMessage* list);
	/**
	 * A kind that says which way a relation goes: the label of the relation or the one of its inverse ("contains", "contained in"). Other kinds say what the relation is
	 * (the kinds of a spatial relation, the roles of a contribution) and are not a level of their own.
	 */
	static bool		IsDirectionKind(const BMessage& relationConfig, const char* kind);
	/**
	 * The list of RelationsToList() with the relations of a direction ("contains") below a node of that name, as the folders of the other levels of a relation are: the relation, what it
	 * says, then the targets. What has no direction kind stays where it is.
	 */
	static void		GroupByDirection(const BMessage& relationConfig, BMessage* list);
	static status_t	ConvertAttributesToMessage(const entry_ref* ref,
						BMessage* params);
	static status_t	GetRelationAttributeInfo(const char* relationType,
						BMessage* attrInfo);

	// only static access allowed
	TrackerSenRelations() = delete;
};
