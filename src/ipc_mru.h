#pragma once

// konCePCja — Recent-list (MRU) entries from IPC loads (beads-00jf).
//
// A successful IPC `load` / `snapshot load` belongs on the Recent list just as
// a File-menu or drag-drop load does. CPC.mru_* is read by the menu every
// frame and pushing to it saves the config, so the IPC thread only stages the
// entry here and the main thread applies it from ipc_drain_input().

#include <string>
#include <vector>

#include "koncepcja.h"

// Main thread: put `path` at the front of a Recent list (deduplicated, capped
// at t_CPC::MRU_MAX) and save the config, so a load followed by a quit or a
// crash keeps the entry.  What every user-initiated load does. While the
// Settings window is open the save waits (koncpc_mru_save_deferred()).
void koncpc_mru_push(std::vector<std::string>& list, const std::string& path);

// Main thread, once Cancel has put the settings back: save the list if an entry
// was pushed while the Settings window was open, when saving had to wait.
void koncpc_mru_save_deferred();

// Main thread, after Save (the file has the entry) and after Apply (the entry
// goes with the next save): the next Cancel has nothing to write.
void koncpc_mru_forget_deferred();

// Which of t_CPC's Recent lists an entry goes on: &t_CPC::mru_disks, ...
using CpcMruList = std::vector<std::string> t_CPC::*;

// `path` made absolute and lexically normal, or returned unchanged when the
// filesystem cannot answer. Exposed so tests can state the expectation.
std::string ipc_mru_canonical_path(const std::string& path);

// Any thread: queue path for `list`. A relative path is canonicalised against
// the current working directory first — a Recent entry outlives the directory
// the emulator happened to be started from.
void ipc_mru_stage(CpcMruList list, const std::string& path);

// Main thread: move the queued entries onto CPC's lists. save_config=true
// also saves the config, as a File-menu load does; false updates the lists
// only (a headless run never rewrites the user's config). While the Options
// dialog is open nothing is applied: CPC then holds the dialog's uncommitted
// edits, which a save would persist and Cancel would roll the entry back
// with. The entries wait for the dialog to close.
void ipc_mru_apply_staged(bool save_config);
