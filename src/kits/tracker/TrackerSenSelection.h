/*
 * SPDX-License-Identifier: MIT
 * SPDX-FileCopyrightText: 2026 SEN Labs e.U.
 */
#ifndef _TRACKER_SEN_SELECTION_H
#define _TRACKER_SEN_SELECTION_H


#include <SupportDefs.h>


namespace BPrivate {

class BContainerWindow;

//! to TTracker: a folder window did something, what is open or selected may have changed
const uint32 kSenCheckSelection = 'Scks';

//! to TTracker: wait for a file that was asked to be shown (refs, int32 "tries") to be selected, then tell the observers
const uint32 kSenAwaitShown = 'Sawt';

/** Called by a folder window after it handled a message: what observes the selection (sen::cmd::kSelectionNotice) is told after a short moment if it changed. */
void SenFolderWindowUsed(BContainerWindow* window);

}	// namespace BPrivate


#endif	// _TRACKER_SEN_SELECTION_H
