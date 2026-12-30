/*
 * SPDX-License-Identifier: MIT
 * SPDX-FileCopyrightText: 2026 SEN Labs e.U.
 */
#pragma once

/**
 * @file SenPrivacyWatcher.h
 * @brief Akita notices that private files are to be shown or hidden: the current context changes, or its access level (header only).
 *
 * The SEN server keeps the current context in its settings file, the level of a context is an attribute of its folder. Both are watched, and after a moment of quiet (a settings file
 * that is being written is empty for a moment) the windows are told when the answer is another one than before (kPrivateViewChanged to the application).
 */

#include <Application.h>
#include <Directory.h>
#include <FindDirectory.h>
#include <Handler.h>
#include <Message.h>
#include <MessageRunner.h>
#include <Messenger.h>
#include <NodeMonitor.h>
#include <Path.h>

#include <sen/SenContexts.h>

#include "Commands.h"

class SenPrivacyWatcher : public BHandler {
public:
	SenPrivacyWatcher()
		:
		BHandler("sen privacy watcher")
	{
	}

	virtual ~SenPrivacyWatcher()
	{
		stop_watching(this);
		delete fRunner;
	}

	/** The application is the looper of the handler. */
	void Start()
	{
		be_app->Lock();
		be_app->AddHandler(this);
		fShows = ::sen::contexts::ShowsPrivate();
		_Watch();
		be_app->Unlock();
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case B_NODE_MONITOR:
			{
				delete fRunner;
				BMessage check(kCheck);
				fRunner = new BMessageRunner(BMessenger(this), &check, 300000, 1);
				break;
			}
			case kCheck:
			{
				_Watch();	// (another context has another folder, and a file that was made new another node)
				const bool shows = ::sen::contexts::ShowsPrivate();
				if (shows != fShows) {
					fShows = shows;
					BMessage changed(BPrivate::kPrivateViewChanged);
					changed.AddBool("shows", shows);
					be_app->PostMessage(&changed);
				}
				break;
			}
			default:
				BHandler::MessageReceived(message);
		}
	}

private:
	enum { kCheck = 'Spck' };

	void _Watch()
	{
		stop_watching(this);
		BPath settings;
		if (find_directory(B_USER_SETTINGS_DIRECTORY, &settings) != B_OK || settings.Append("sen") != B_OK)
			return;
		_WatchPath(settings.Path(), B_WATCH_DIRECTORY);
		BPath file(settings);
		if (file.Append(::sen::config::kSettingsFile) == B_OK)
			_WatchPath(file.Path(), B_WATCH_STAT);
		BPath context(settings);
		if (context.Append(::sen::config::kContextsDir) == B_OK && context.Append(::sen::contexts::Current().c_str()) == B_OK)
			_WatchPath(context.Path(), B_WATCH_ATTR);
	}

	void _WatchPath(const char* path, uint32 flags)
	{
		node_ref node;
		BNode file(path);
		if (file.InitCheck() == B_OK && file.GetNodeRef(&node) == B_OK)
			watch_node(&node, flags, this);
	}

	BMessageRunner*	fRunner = NULL;
	bool			fShows = false;
};
