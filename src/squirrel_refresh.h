// Legacy UI-refresh bridge for Squirrel 1.1.2 and older.
//
// Squirrel only learned the reserved `_refresh_ui` property in mid-2026
// (librime/Squirrel nightly). On 1.1.2 a plugin's updated composition is not
// painted until the input controller runs its own rimeUpdate(), which normally
// only happens from keyboard events. This bridge captures the active
// SquirrelInputController through its ObjC `handleEvent:client:` entry point
// and, on the main thread, feeds it a pair of synthetic modifier-only
// flag-change events. That makes 1.1.2 call rimeUpdate() without inserting
// text, so asynchronously produced AI candidates appear in the candidate panel.
#ifndef RIME_AI_CANDIDATE_SQUIRREL_REFRESH_H_
#define RIME_AI_CANDIDATE_SQUIRREL_REFRESH_H_

namespace aic {

// Installs the runtime hook once. Safe to call if the host is not Squirrel or
// does not expose SquirrelInputController (headless tests): the functions then
// simply report unavailable. Must be called from the main thread.
void InstallSquirrelUiBridge();

// True when the host Squirrel supports the reserved `_refresh_ui` property
// (no legacy bridge needed).
bool SquirrelSupportsReservedRefresh();

// True if a legacy refresh could be requested (controller captured). Must be
// called on the main thread after the composition has been recomposed.
bool RequestLegacySquirrelRefresh();

}  // namespace aic

#endif  // RIME_AI_CANDIDATE_SQUIRREL_REFRESH_H_
