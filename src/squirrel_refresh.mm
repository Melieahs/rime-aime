#import <AppKit/AppKit.h>
#import <objc/runtime.h>

#include "squirrel_refresh.h"

#include <cstring>

// Declared only so the compiler emits a normal ObjC message send with the
// correct BOOL return type; Squirrel's SquirrelInputController provides the
// real implementation via the ObjC override of IMKInputController.
@interface NSObject (AICSquirrelBridge)
- (BOOL)handleEvent:(NSEvent*)event client:(id)client;
@end

namespace {

__weak id g_controller = nil;
__weak id g_client = nil;
NSEventModifierFlags g_last_flags = 0;
BOOL g_installed = NO;
BOOL g_supports_reserved = NO;
IMP g_original_handle = nullptr;

Class FindSquirrelInputControllerClass() {
  const char* names[] = {
      "_TtC8Squirrel23SquirrelInputController",
      "Squirrel.SquirrelInputController",
      "SquirrelInputController",
  };
  for (const char* name : names) {
    Class cls = objc_getClass(name);
    if (cls != Nil) {
      return cls;
    }
  }
  return Nil;
}

BOOL ClassHasIvar(Class cls, const char* name) {
  unsigned int count = 0;
  Ivar* ivars = class_copyIvarList(cls, &count);
  BOOL found = NO;
  for (unsigned int i = 0; i < count; ++i) {
    const char* ivar_name = ivar_getName(ivars[i]);
    if (ivar_name && std::strcmp(ivar_name, name) == 0) {
      found = YES;
      break;
    }
  }
  if (ivars) {
    free(ivars);
  }
  return found;
}

BOOL HookedHandleEvent(id self, SEL cmd, NSEvent* event, id client) {
  // Recording happens for real user events and for our synthetic ones (the
  // synthetic pair leaves g_last_flags back at the original modifier state).
  if (self) {
    g_controller = self;
  }
  if (client) {
    g_client = client;
  }
  if (event) {
    g_last_flags = event.modifierFlags;
  }
  using HandleFn = BOOL (*)(id, SEL, NSEvent*, id);
  HandleFn original = reinterpret_cast<HandleFn>(g_original_handle);
  if (!original) {
    return NO;
  }
  return original(self, cmd, event, client);
}

NSEvent* MakeFlagsChangedEvent(NSEventModifierFlags flags, CGKeyCode keycode) {
  return [NSEvent keyEventWithType:NSEventTypeFlagsChanged
                          location:NSZeroPoint
                     modifierFlags:flags
                         timestamp:[[NSProcessInfo processInfo] systemUptime]
                      windowNumber:0
                           context:nil
                        characters:@""
       charactersIgnoringModifiers:@""
                         isARepeat:NO
                           keyCode:keycode];
}

}  // namespace

namespace aic {

void InstallSquirrelUiBridge() {
  if (g_installed) {
    return;
  }
  g_installed = YES;

  Class cls = FindSquirrelInputControllerClass();
  if (cls == Nil) {
    return;  // headless librime or a future Squirrel with a different layout
  }

  // Newer Squirrel (nightly after 2026-06) tracks comment highlights on the
  // controller; it handles the reserved `_refresh_ui` property directly.
  g_supports_reserved = ClassHasIvar(cls, "specialCommentIndices") ? YES : NO;

  SEL selector = sel_registerName("handleEvent:client:");
  Method method = class_getInstanceMethod(cls, selector);
  if (method == nullptr) {
    return;
  }
  g_original_handle = method_getImplementation(method);
  method_setImplementation(method, reinterpret_cast<IMP>(&HookedHandleEvent));
}

bool SquirrelSupportsReservedRefresh() {
  return g_supports_reserved == YES;
}

bool RequestLegacySquirrelRefresh() {
  if (g_supports_reserved || g_original_handle == nullptr) {
    return false;
  }
  id controller = g_controller;
  if (!controller) {
    return false;
  }
  id client = g_client;
  const NSEventModifierFlags base_flags = g_last_flags;

  struct Candidate {
    NSEventModifierFlags flag;
    CGKeyCode keycode;
  };
  // Prefer left Control: Rime's default ascii_composer treats Control_L/R as
  // "noop", whereas a lone Shift would enter inline ASCII mode. The order
  // avoids touching any modifier the user is currently holding.
  const Candidate candidates[] = {
      {NSEventModifierFlagControl, 59},  // left control
      {NSEventModifierFlagOption, 58},   // left option
      {NSEventModifierFlagCommand, 55},  // left command
      {NSEventModifierFlagShift, 56},    // left shift
  };
  Candidate toggle = candidates[0];
  for (const Candidate& candidate : candidates) {
    if ((base_flags & candidate.flag) == 0) {
      toggle = candidate;
      break;
    }
  }

  // Press: modifier flags now include the chosen bit -> Squirrel processes the
  // modifier change and calls rimeUpdate(), repainting the candidate panel.
  NSEvent* press = MakeFlagsChangedEvent(base_flags | toggle.flag, toggle.keycode);
  if (!press) {
    return false;
  }
  [(id)controller handleEvent:press client:client];

  // Release: restore the real modifier state so the user's actual modifier
  // tracking is untouched. This also refreshes once more.
  NSEvent* release = MakeFlagsChangedEvent(base_flags, toggle.keycode);
  if (release) {
    [(id)controller handleEvent:release client:client];
  }
  return true;
}

}  // namespace aic
